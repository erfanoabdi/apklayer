/* Native host decoding: reuse the existing GStreamer backend, retaining raw
 * samples and dmabuf ownership instead of converting frames into RGBA files. */
#include <apklayer/codec.h>
#include <apklayer/audio_codec.h>
#include <errno.h>
#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <gst/allocators/gstdmabuf.h>
#include <gst/video/video.h>
#include <gst/audio/audio.h>
#include <gst/video/video-info-dma.h>
#include <stdio.h>
#include <string.h>

struct codec_notify { void (*ready)(void *); void *opaque; };
struct apklayer_codec {
    GstElement *pipe;
    GstAppSrc *src;
    GstAppSink *sink;
    GstBuffer *config; /* codec-config bytes (no timestamp) waiting for the next access unit */
    int failed, notify_enabled;
    struct codec_notify *notify;
};
static void notify_ready(struct apklayer_codec *c)
{
    struct codec_notify *notify = g_atomic_pointer_get(&c->notify);
    if (notify && g_atomic_int_get(&c->notify_enabled)) notify->ready(notify->opaque);
}
static GstFlowReturn sample_ready(GstAppSink *sink, gpointer opaque)
{
    (void)sink;
    notify_ready(opaque);
    return GST_FLOW_OK;
}
static void eos_ready(GstAppSink *sink, gpointer opaque)
{
    (void)sink;
    notify_ready(opaque);
}
static void report_error(struct apklayer_codec *c, GstMessage *message)
{
    if (!g_atomic_int_compare_and_exchange(&c->failed, 0, 1)) return;
    GError *error = NULL;
    gchar *detail = NULL;
    gst_message_parse_error(message, &error, &detail);
    fprintf(stderr, "[codec] %s: %s\n", GST_OBJECT_NAME(message->src), error->message);
    g_clear_error(&error);
    g_free(detail);
}
static GstBusSyncReply message_ready(GstBus *bus, GstMessage *message, gpointer opaque)
{
    (void)bus;
    if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR) {
        // The bus sync hook runs before enqueue: publish failure before waking
        // the component, so its nonblocking pull cannot miss the error.
        report_error(opaque, message);
        notify_ready(opaque);
    }
    return GST_BUS_PASS; /* retain errors for the normal pull/check_error path */
}
int apklayer_codec_set_notify(struct apklayer_codec *c, void (*ready)(void *), void *opaque)
{
    if (!c) return -EINVAL;
    if (!ready) { g_atomic_int_set(&c->notify_enabled, 0); return 0; }
    if (g_atomic_pointer_get(&c->notify)) return -EALREADY;
    struct codec_notify *notify = g_new0(struct codec_notify, 1);
    notify->ready = ready;
    notify->opaque = opaque;
    g_atomic_pointer_set(&c->notify, notify);
    g_atomic_int_set(&c->notify_enabled, 1);
    return 0;
}
struct apklayer_codec_frame {
    GstSample *sample;
    GstVideoInfo video;
    GstVideoFrame mapping;
    GstMapInfo pcm_mapping;
    struct apklayer_audio_codec_frame_info audio;
    gboolean is_audio;
    gboolean mapped;
    struct apklayer_codec_frame_info info;
};

static GstCaps *input_caps(const char *mime)
{
    if (!mime) return NULL;
    const char *caps = NULL;
    if (!strcmp(mime, "video/x-vnd.on2.vp8")) caps = "video/x-vp8";
    if (!strcmp(mime, "video/x-vnd.on2.vp9")) caps = "video/x-vp9";
    if (!strcmp(mime, "video/avc")) caps = "video/x-h264,stream-format=byte-stream,alignment=au";
    if (!strcmp(mime, "video/hevc")) caps = "video/x-h265,stream-format=byte-stream,alignment=au";
    if (!strcmp(mime, "audio/mp4a-latm")) caps = "audio/mpeg,mpegversion=4,stream-format=raw,framed=true";
    if (!strcmp(mime, "video/av01")) caps = "video/x-av1,stream-format=obu-stream,alignment=tu";
    return caps ? gst_caps_from_string(caps) : NULL;
}

/* gst-droid's amc decoders (Ubuntu Touch, Halium phones: the device's MediaCodec through libhybris, "amcvideodec-c2mtkavcdecoder2") rank above the
 * software ones, and inside these processes they fail with "a general supporting library error" before the first frame. The device's own
 * codecs belong to the media provider (Codec2 over the host binder context, docs/HALIUM.md); the host path decodes in software, unless
 * APKLAYER_GST_AMC is set. */
static void gst_start(void)
{
    gst_init(NULL, NULL);
    GList *all = gst_element_factory_list_get_elements(GST_ELEMENT_FACTORY_TYPE_DECODER, GST_RANK_NONE);
    /* The instance's GPU (APKLAYER_RENDER_NODE, cli/env.cpp): the va plugin names the first device's decoders plainly (vah264dec) and the others'
     * after the node (varenderD129h264dec); decodebin takes the highest rank, so the instance's own decoders go first and, when the plain ones
     * are another GPU's, they go off. A node with no decoders of its own is the first device (or has no VA): nothing changes. */
    const char *node = g_getenv("APKLAYER_RENDER_NODE");
    if (node && strrchr(node, '/')) {
        char *own = g_strconcat("va", strrchr(node, '/') + 1, NULL);
        gboolean other = FALSE;
        for (GList *l = all; l; l = l->next)
            if (g_str_has_prefix(GST_OBJECT_NAME(l->data), own)) other = TRUE, gst_plugin_feature_set_rank(GST_PLUGIN_FEATURE(l->data), GST_RANK_PRIMARY + 2);
        for (GList *l = all; other && l; l = l->next) {
            const char *name = GST_OBJECT_NAME(l->data);
            if (g_str_has_prefix(name, "va") && !g_str_has_prefix(name, "varenderD") && !g_str_has_prefix(name, own)) gst_plugin_feature_set_rank(GST_PLUGIN_FEATURE(l->data), GST_RANK_NONE);
        }
        g_free(own);
    }
    if (g_getenv("APKLAYER_GST_AMC")) { gst_plugin_feature_list_free(all); return; }
    for (GList *l = all; l; l = l->next)
        if (g_str_has_prefix(GST_OBJECT_NAME(l->data), "amc")) gst_plugin_feature_set_rank(GST_PLUGIN_FEATURE(l->data), GST_RANK_NONE);
    gst_plugin_feature_list_free(all);
}

/* HEVC and AV1 go to the host only where it decodes them fast: a hardware decoder (nvcodec, va, v4l2: "Hardware" in the class) or, for AV1, dav1d.
 * Otherwise Android's own software decoders (c2.android.hevc/av1) take them, as before. APKLAYER_CODEC_HOST_SOFTWARE=1 lets any host decoder take
 * them (tests on hosts without one). */
static gboolean fast_only(const char *mime)
{
    return (!strcmp(mime, "video/hevc") || !strcmp(mime, "video/av01")) && !g_getenv("APKLAYER_CODEC_HOST_SOFTWARE");
}
static gboolean fast_decoder(GstElementFactory *factory)
{
    const char *klass = gst_element_factory_get_metadata(factory, GST_ELEMENT_METADATA_KLASS);
    return (klass && strstr(klass, "Hardware")) || !strcmp(GST_OBJECT_NAME(factory), "dav1ddec");
}
/* decodebin's autoplug-select (GstAutoplugSelectResult: 0 try, 2 skip): parsers pass, a decoder only when fast_decoder() */
static int select_fast(GstElement *bin, GstPad *pad, GstCaps *caps, GstElementFactory *factory, gpointer opaque)
{
    (void)bin; (void)pad; (void)caps; (void)opaque;
    return gst_element_factory_list_is_type(factory, GST_ELEMENT_FACTORY_TYPE_DECODER) && !fast_decoder(factory) ? 2 : 0;
}

/* Whether a ranked decoder takes caps (any, or only a fast_decoder()); gst_start() has already ranked other GPUs' VA decoders out. */
static gboolean has_decoder(GstCaps *caps, gboolean fast)
{
    GList *all = gst_element_factory_list_get_elements(GST_ELEMENT_FACTORY_TYPE_DECODER, GST_RANK_MARGINAL);
    GList *matches = gst_element_factory_list_filter(all, caps, GST_PAD_SINK, FALSE);
    gboolean found = FALSE;
    for (GList *l = matches; l && !found; l = l->next) found = !fast || fast_decoder(l->data);
    gst_plugin_feature_list_free(matches);
    gst_plugin_feature_list_free(all);
    return found;
}
int apklayer_codec_supports(const char *mime)
{
    gst_start();
    GstCaps *caps = input_caps(mime);
    if (!caps) return 0;
    int supported = has_decoder(caps, fast_only(mime));
    gst_caps_unref(caps);
    return supported;
}

/* The appsink honours GstVideoMeta (apklayer_codec_pull takes strides and offsets from it, gst_video_frame_map maps by it), so it says so in
 * the ALLOCATION query. Without it a VA decoder copies every frame once more into a system-memory pool of the default layout (its surfaces
 * are padded: aligned pitch, 1088 rows for 1080p), and avdec/vp9dec copy out of their padded buffers. videoconvert in passthrough forwards
 * the query. Added before the sink answers (PUSH), so the meta is there even when appsink's own answer is "no hints".
 * APKLAYER_CODEC_VIDEO_META=0 leaves it out (A/B). */
static GstPadProbeReturn offer_video_meta(GstPad *pad, GstPadProbeInfo *info, gpointer opaque)
{
    (void)pad; (void)opaque;
    GstQuery *query = GST_PAD_PROBE_INFO_QUERY(info);
    if (GST_QUERY_TYPE(query) == GST_QUERY_ALLOCATION && !gst_query_find_allocation_meta(query, GST_VIDEO_META_API_TYPE, NULL))
        gst_query_add_allocation_meta(query, GST_VIDEO_META_API_TYPE, NULL);
    return GST_PAD_PROBE_OK;
}
static void add_video_meta_probe(GstAppSink *sink)
{
    if (!g_strcmp0(g_getenv("APKLAYER_CODEC_VIDEO_META"), "0")) return;
    GstPad *pad = gst_element_get_static_pad(GST_ELEMENT(sink), "sink");
    if (!pad) return;
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_QUERY_DOWNSTREAM | GST_PAD_PROBE_TYPE_PUSH, offer_video_meta, NULL, NULL);
    gst_object_unref(pad);
}

static int check_error(struct apklayer_codec *c)
{
    if (g_atomic_int_get(&c->failed)) return -EIO;
    GstBus *bus = gst_element_get_bus(c->pipe);
    GstMessage *msg = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
    gst_object_unref(bus);
    if (!msg) return g_atomic_int_get(&c->failed) ? -EIO : 0;
    report_error(c, msg);
    gst_message_unref(msg);
    return -EIO;
}

static int open_caps(GstCaps *input, const char *pipeline, const char *output, gboolean fast, struct apklayer_codec **out)
{
    *out = NULL;
    struct apklayer_codec *c = g_new0(struct apklayer_codec, 1);
    GError *error = NULL;
    c->pipe = gst_parse_launch(pipeline, &error);
    if (!c->pipe || error) {
        if (error) fprintf(stderr, "[codec] %s\n", error->message);
        g_clear_error(&error);
        apklayer_codec_close(c);
        return -ENOTSUP;
    }
    GstElement *decoder = fast ? gst_bin_get_by_name(GST_BIN(c->pipe), "decoder") : NULL;
    if (decoder) { g_signal_connect(decoder, "autoplug-select", G_CALLBACK(select_fast), NULL); gst_object_unref(decoder); }
    c->src = GST_APP_SRC(gst_bin_get_by_name(GST_BIN(c->pipe), "input"));
    c->sink = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(c->pipe), "output"));
    GstAppSinkCallbacks callbacks = {.eos = eos_ready, .new_sample = sample_ready};
    gst_app_sink_set_callbacks(c->sink, &callbacks, c, NULL);
    if (g_str_has_prefix(output, "video/")) add_video_meta_probe(c->sink);
    GstBus *bus = gst_element_get_bus(c->pipe);
    gst_bus_set_sync_handler(bus, message_ready, c, NULL);
    gst_object_unref(bus);
    gst_app_src_set_caps(c->src, input);
    gst_app_src_set_max_bytes(c->src, 8 * 1024 * 1024);
    GstCaps *caps = gst_caps_from_string(output);
    gst_app_sink_set_caps(c->sink, caps);
    gst_caps_unref(caps);
    if (gst_element_set_state(c->pipe, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        check_error(c);
        apklayer_codec_close(c);
        return -EIO;
    }
    *out = c;
    return 0;
}

static void codec_data(GstCaps *caps, const void *bytes, size_t size)
{
    if (!size) return;
    GstBuffer *data = gst_buffer_new_allocate(NULL, size, NULL);
    gst_buffer_fill(data, 0, bytes, size);
    gst_caps_set_simple(caps, "codec_data", GST_TYPE_BUFFER, data, NULL);
    gst_buffer_unref(data);
}
int apklayer_codec_open_output(const struct apklayer_codec_config *cfg, unsigned output, struct apklayer_codec **out)
{
    if (!cfg || !out || !cfg->mime || strncmp(cfg->mime, "video/", 6) || !cfg->width || !cfg->height ||
        cfg->width > INT_MAX || cfg->height > INT_MAX || (cfg->codec_data_size && !cfg->codec_data)) return -EINVAL;
    *out = NULL;
    if (!apklayer_codec_supports(cfg->mime)) return -ENOTSUP;
    GstCaps *caps = input_caps(cfg->mime);
    gst_caps_set_simple(caps, "width", G_TYPE_INT, (int)cfg->width, "height", G_TYPE_INT, (int)cfg->height, NULL);
    codec_data(caps, cfg->codec_data, cfg->codec_data_size);
    /* VP9: libvpx (vp9dec, low delay) unless a fast (hardware) decoder takes it; then decodebin limited to those, as for HEVC. Codec2 feeds
     * VP8/VP9 through the asynchronous ReorderedDecoder, which does not wait for each picture, so a decoder that holds frames is fine.
     * Skylake (iHD without VP9) and hosts without VA keep vp9dec. APKLAYER_CODEC_VP9_SOFTWARE=1 keeps vp9dec everywhere (A/B). */
    const char *pipeline = "appsrc name=input format=time ! decodebin name=decoder ! videoconvert ! appsink name=output sync=false max-buffers=8";
    gboolean fast = fast_only(cfg->mime);
    if (!strcmp(cfg->mime, "video/x-vnd.on2.vp9")) {
        GstElementFactory *vp9 = gst_element_factory_find("vp9dec");
        fast = !g_getenv("APKLAYER_CODEC_VP9_SOFTWARE") && has_decoder(caps, TRUE);
        if (vp9 && !fast) pipeline = "appsrc name=input format=time ! vp9dec ! videoconvert ! appsink name=output sync=false max-buffers=8";
        if (vp9) gst_object_unref(vp9);
    }
    /* A caller that copies NV12 takes it as the decoder gives it (hardware decoders do; videoconvert passes it through) and I420 as software
     * decoders give it; anything else is converted to the first. The plain open() keeps I420 only (an older Codec2 frontend copies only that). */
    int result = open_caps(caps, pipeline,
                           output & APKLAYER_CODEC_OUTPUT_NV12 ? "video/x-raw,format={NV12,I420}" : "video/x-raw,format=I420",
                           fast, out);
    gst_caps_unref(caps);
    return result;
}
int apklayer_codec_open(const struct apklayer_codec_config *cfg, struct apklayer_codec **out)
{
    return apklayer_codec_open_output(cfg, 0, out);
}
int apklayer_audio_codec_open(const struct apklayer_audio_codec_config *cfg, struct apklayer_codec **out)
{
    if (!cfg || !out || !cfg->mime || strcmp(cfg->mime, "audio/mp4a-latm") ||
        !cfg->sample_rate || cfg->sample_rate > INT_MAX || !cfg->channels || cfg->channels > 8 ||
        !cfg->codec_data || !cfg->codec_data_size || cfg->codec_data_size > 65536) return -EINVAL;
    *out = NULL;
    if (!apklayer_codec_supports(cfg->mime)) return -ENOTSUP;
    GstCaps *caps = input_caps(cfg->mime);
    gst_caps_set_simple(caps, "rate", G_TYPE_INT, (int)cfg->sample_rate, "channels", G_TYPE_INT, (int)cfg->channels, NULL);
    codec_data(caps, cfg->codec_data, cfg->codec_data_size);
    int result = open_caps(caps, "appsrc name=input format=time ! decodebin ! audioconvert ! "
                          "appsink name=output sync=false max-buffers=8",
                          "audio/x-raw,format=S16LE,layout=interleaved", FALSE, out);
    gst_caps_unref(caps);
    return result;
}

int apklayer_codec_queue(struct apklayer_codec *c, const void *data, size_t size, int64_t pts)
{
    if (!c || !data || !size || size > 8 * 1024 * 1024) return -EINVAL;
    if (check_error(c)) return -EIO;
    if (gst_app_src_get_current_level_bytes(c->src) + size > 8 * 1024 * 1024) return -EAGAIN;
    GstBuffer *b = gst_buffer_new_allocate(NULL, size, NULL);
    if (!b) return -ENOMEM;
    gst_buffer_fill(b, 0, data, size);
    /* Codec config (H.264 SPS/PPS, pts < 0) goes out with the next access unit: avdec_h264's frame threads report a config-only unit as an
     * error, and when that error surfaces in the end-of-stream drain (fewer units than threads: a thumbnail's one sync sample) it ends the
     * drain and every pending picture is dropped ("No valid frames decoded before end of stream"). */
    if (pts < 0) { c->config = c->config ? gst_buffer_append(c->config, b) : b; return 0; }
    if (c->config) { b = gst_buffer_append(c->config, b); c->config = NULL; }
    GST_BUFFER_PTS(b) = (GstClockTime)pts;
    GstFlowReturn r = gst_app_src_push_buffer(c->src, b);
    return r == GST_FLOW_OK ? 0 : r == GST_FLOW_EOS ? -ENODATA : -EIO;
}

int apklayer_codec_end(struct apklayer_codec *c)
{
    if (!c) return -EINVAL;
    return gst_app_src_end_of_stream(c->src) == GST_FLOW_OK ? 0 : -EIO;
}

int apklayer_codec_pull(struct apklayer_codec *c, uint64_t wait, struct apklayer_codec_frame **out)
{
    if (!c || !out) return -EINVAL;
    *out = NULL;
    GstSample *sample = gst_app_sink_try_pull_sample(c->sink, wait);
    if (!sample) {
        if (check_error(c)) return -EIO;
        return gst_app_sink_is_eos(c->sink) ? -ENODATA : -EAGAIN;
    }
    struct apklayer_codec_frame *f = g_new0(struct apklayer_codec_frame, 1);
    f->sample = sample;
    GstCaps *caps = gst_sample_get_caps(sample);
    if (gst_structure_has_name(gst_caps_get_structure(caps, 0), "audio/x-raw")) {
        GstAudioInfo audio;
        GstBuffer *buffer = gst_sample_get_buffer(sample);
        if (!gst_audio_info_from_caps(&audio, caps) || GST_AUDIO_INFO_FORMAT(&audio) != GST_AUDIO_FORMAT_S16LE ||
            GST_AUDIO_INFO_LAYOUT(&audio) != GST_AUDIO_LAYOUT_INTERLEAVED ||
            !GST_AUDIO_INFO_BPF(&audio) || gst_buffer_get_size(buffer) % GST_AUDIO_INFO_BPF(&audio)) {
            apklayer_codec_frame_release(f); return -ENOTSUP;
        }
        f->is_audio = TRUE;
        f->audio.sample_rate = GST_AUDIO_INFO_RATE(&audio);
        f->audio.channels = GST_AUDIO_INFO_CHANNELS(&audio);
        f->audio.bytes = gst_buffer_get_size(buffer);
        f->audio.frames = f->audio.bytes / GST_AUDIO_INFO_BPF(&audio);
        f->audio.pts_ns = GST_BUFFER_PTS_IS_VALID(buffer) ? (int64_t)GST_BUFFER_PTS(buffer) : -1;
        g_strlcpy(f->audio.format, "S16LE", sizeof f->audio.format);
        *out = f; return 0;
    }
    GstVideoInfoDmaDrm drm;
    gst_video_info_dma_drm_init(&drm);
    gboolean valid;
    if (gst_video_is_dma_drm_caps(caps)) {
        valid = gst_video_info_dma_drm_from_caps(&drm, caps) &&
                gst_video_info_dma_drm_to_video_info(&drm, &f->video);
    } else {
        valid = gst_video_info_from_caps(&f->video, caps) &&
                gst_video_info_dma_drm_from_video_info(&drm, &f->video, 0);
    }
    if (!valid) {
        apklayer_codec_frame_release(f);
        return -ENOTSUP;
    }
    struct apklayer_codec_frame_info *i = &f->info;
    i->width = GST_VIDEO_INFO_WIDTH(&f->video);
    i->height = GST_VIDEO_INFO_HEIGHT(&f->video);
    i->planes = GST_VIDEO_INFO_N_PLANES(&f->video);
    i->fourcc = drm.drm_fourcc;
    i->modifier = drm.drm_modifier;
    g_strlcpy(i->format, gst_video_format_to_string(GST_VIDEO_INFO_FORMAT(&f->video)), sizeof i->format);
    GstBuffer *buffer = gst_sample_get_buffer(sample);
    i->pts_ns = GST_BUFFER_PTS_IS_VALID(buffer) ? (int64_t)GST_BUFFER_PTS(buffer) : -1;
    GstVideoMeta *meta = gst_buffer_get_video_meta(buffer);
    for (unsigned p = 0; p < 4; p++) i->fd[p] = -1;
    for (unsigned p = 0; p < i->planes; p++) {
        gsize offset = meta ? meta->offset[p] : f->video.offset[p];
        i->stride[p] = meta ? meta->stride[p] : f->video.stride[p];
        i->offset[p] = offset;
        guint index, length;
        gsize skip;
        if (gst_buffer_find_memory(buffer, offset, 1, &index, &length, &skip)) {
            GstMemory *memory = gst_buffer_peek_memory(buffer, index);
            if (gst_is_dmabuf_memory(memory)) {
                gsize start;
                gst_memory_get_sizes(memory, &start, NULL);
                i->fd[p] = gst_dmabuf_memory_get_fd(memory);
                i->offset[p] = start + skip;
            }
        }
    }
    *out = f;
    return 0;
}

void apklayer_codec_frame_describe(const struct apklayer_codec_frame *f, struct apklayer_codec_frame_info *out)
{ if (f && out) *out = f->info; }

int apklayer_codec_frame_map(struct apklayer_codec_frame *f, const void *planes[4])
{
    if (!f || !planes || f->is_audio) return -EINVAL;
    if (f->info.modifier != 0) return -ENOTSUP;
    if (!f->mapped) {
        if (!gst_video_frame_map(&f->mapping, &f->video, gst_sample_get_buffer(f->sample), GST_MAP_READ)) return -EIO;
        f->mapped = TRUE;
    }
    for (unsigned p = 0; p < 4; p++) planes[p] = p < f->info.planes ? GST_VIDEO_FRAME_PLANE_DATA(&f->mapping, p) : NULL;
    return 0;
}

int apklayer_audio_codec_frame_describe(const struct apklayer_codec_frame *f, struct apklayer_audio_codec_frame_info *out)
{
    if (!f || !out || !f->is_audio) return -EINVAL;
    *out = f->audio; return 0;
}
int apklayer_audio_codec_frame_map(struct apklayer_codec_frame *f, const void **data, size_t *size)
{
    if (!f || !data || !size || !f->is_audio) return -EINVAL;
    if (!f->mapped) {
        if (!gst_buffer_map(gst_sample_get_buffer(f->sample), &f->pcm_mapping, GST_MAP_READ)) return -EIO;
        f->mapped = TRUE;
    }
    *data = f->pcm_mapping.data; *size = f->pcm_mapping.size;
    return 0;
}

void apklayer_codec_frame_release(struct apklayer_codec_frame *f)
{
    if (!f) return;
    if (f->mapped) {
        if (f->is_audio) gst_buffer_unmap(gst_sample_get_buffer(f->sample), &f->pcm_mapping);
        else gst_video_frame_unmap(&f->mapping);
    }
    gst_sample_unref(f->sample);
    g_free(f);
}

void apklayer_codec_close(struct apklayer_codec *c)
{
    if (!c) return;
    g_atomic_int_set(&c->notify_enabled, 0);
    if (c->pipe) gst_element_set_state(c->pipe, GST_STATE_NULL);
    if (c->config) gst_buffer_unref(c->config);
    if (c->src) gst_object_unref(c->src);
    if (c->sink) gst_object_unref(c->sink);
    if (c->pipe) gst_object_unref(c->pipe);
    g_free(c->notify);
    g_free(c);
}
