/* A file's video through apklayer_codec (the way Codec2 feeds it) against the same file through a software decoder: every picture's luma and chroma
 * within a small mean difference, all pictures there, in order. Prints frames per second; the library logs the decoder it took.
 * codec-hw-test <mime> <file> <demuxer and parser elements> <reference decoder>
 *   codec-hw-test video/avc clip.mp4 "qtdemux ! h264parse config-interval=-1" avdec_h264 */
#include <apklayer/codec.h>
#include <errno.h>
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static GstElement *start(char *desc, GstAppSink **sink)
{
    GError *error = NULL;
    GstElement *pipe = gst_parse_launch(desc, &error);
    if (!pipe || error) { fprintf(stderr, "FAIL %s: %s\n", desc, error ? error->message : "?"); exit(1); }
    g_free(desc);
    *sink = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(pipe), "out"));
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    return pipe;
}
/* mean absolute difference of a plane; step: bytes between samples of each side */
static double diff(const guint8 *a, int as, int ai, const guint8 *b, int bs, int bi, int w, int h)
{
    guint64 sum = 0;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) sum += abs(a[y * as + x * ai] - b[y * bs + x * bi]);
    return (double)sum / w / h;
}
int main(int argc, char **argv)
{
    if (argc != 5) return 2;
    gst_init(NULL, NULL);
    const char *mime = argv[1], *caps = !strcmp(mime, "video/avc") ? "video/x-h264,stream-format=byte-stream,alignment=au"
        : !strcmp(mime, "video/hevc") ? "video/x-h265,stream-format=byte-stream,alignment=au"
        : !strcmp(mime, "video/av01") ? "video/x-av1,stream-format=obu-stream,alignment=tu" : !strcmp(mime, "video/x-vnd.on2.vp9") ? "video/x-vp9" : "video/x-vp8";
    GstAppSink *units, *refs;
    GstElement *feed = start(g_strdup_printf("filesrc location=%s ! %s ! %s ! appsink name=out sync=false", argv[2], argv[3], caps), &units);
    GstElement *ref = start(g_strdup_printf("filesrc location=%s ! %s ! %s ! videoconvert ! video/x-raw,format=I420 ! appsink name=out sync=false max-buffers=4", argv[2], argv[3], argv[4]), &refs);
    struct apklayer_codec *codec = NULL;
    GstSample *unit = gst_app_sink_try_pull_sample(units, 5 * GST_SECOND);
    if (!unit) { puts("FAIL no input"); return 1; }
    int w = 0, h = 0;
    GstStructure *st = gst_caps_get_structure(gst_sample_get_caps(unit), 0);
    gst_structure_get_int(st, "width", &w); gst_structure_get_int(st, "height", &h);
    struct apklayer_codec_config cfg = { .mime = mime, .width = w, .height = h };
    int r = apklayer_codec_open_output(&cfg, APKLAYER_CODEC_OUTPUT_NV12, &codec);
    if (r) { printf("FAIL open %s %dx%d: %d\n", mime, w, h, r); return 1; }
    int in = 0, out = 0, ended = 0;
    double worst = 0;
    gint64 busy = 0, last_pts = -1;
    for (;;) {
        gint64 t = g_get_monotonic_time();
        while (unit) {
            GstBuffer *b = gst_sample_get_buffer(unit);
            GstMapInfo map;
            gst_buffer_map(b, &map, GST_MAP_READ);
            r = apklayer_codec_queue(codec, map.data, map.size, GST_BUFFER_PTS(b));
            gst_buffer_unmap(b, &map);
            if (r == -EAGAIN) break;
            if (r) { printf("FAIL queue %d after %d units\n", r, in); return 1; }
            in++;
            gst_sample_unref(unit);
            unit = gst_app_sink_try_pull_sample(units, 5 * GST_SECOND);
            if (in - out > 24) break;
        }
        if (!unit && !ended) { apklayer_codec_end(codec); ended = 1; }
        struct apklayer_codec_frame *f = NULL;
        r = apklayer_codec_pull(codec, 5 * GST_SECOND, &f);
        if (r == -ENODATA) break;
        if (r) { printf("FAIL pull %d after %d pictures (%d units)\n", r, out, in); return 1; }
        struct apklayer_codec_frame_info i;
        const void *p[4];
        apklayer_codec_frame_describe(f, &i);
        if (apklayer_codec_frame_map(f, p)) { printf("FAIL map %s\n", i.format); return 1; }
        busy += g_get_monotonic_time() - t;
        GstSample *s = gst_app_sink_try_pull_sample(refs, 5 * GST_SECOND);
        if (!s) { printf("FAIL picture %d has no reference\n", out); return 1; }
        GstVideoInfo vi;
        GstVideoFrame vf;
        gst_video_info_from_caps(&vi, gst_sample_get_caps(s));
        gst_video_frame_map(&vf, &vi, gst_sample_get_buffer(s), GST_MAP_READ);
        if ((int)i.width != vi.width || (int)i.height != vi.height) { printf("FAIL size %ux%u, reference %dx%d\n", i.width, i.height, vi.width, vi.height); return 1; }
        int nv = !strcmp(i.format, "NV12"), cw = (vi.width + 1) / 2, ch = (vi.height + 1) / 2;
        double d = diff(p[0], i.stride[0], 1, GST_VIDEO_FRAME_PLANE_DATA(&vf, 0), GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 0), 1, vi.width, vi.height);
        for (int c = 1; c < 3; c++) {
            double e = diff(nv ? (const guint8 *)p[1] + c - 1 : p[c], nv ? i.stride[1] : i.stride[c], nv ? 2 : 1, GST_VIDEO_FRAME_PLANE_DATA(&vf, c), GST_VIDEO_FRAME_PLANE_STRIDE(&vf, c), 1, cw, ch);
            if (e > d) d = e;
        }
        if (d > worst) worst = d;
        if (i.pts_ns <= last_pts) { printf("FAIL picture %d out of order: pts %ld after %ld\n", out, (long)i.pts_ns, (long)last_pts); return 1; }
        last_pts = i.pts_ns;
        gst_video_frame_unmap(&vf);
        gst_sample_unref(s);
        apklayer_codec_frame_release(f);
        out++;
    }
    apklayer_codec_close(codec);
    gst_element_set_state(feed, GST_STATE_NULL);
    gst_element_set_state(ref, GST_STATE_NULL);
    int ok = out == in && out > 0 && worst < 1.0;
    printf("%s %s %dx%d: %d units, %d pictures, worst mean difference %.3f, %.0f pictures/s\n", ok ? "PASS" : "FAIL", mime, w, h, in, out, worst, out * 1e6 / (busy ? busy : 1));
    return !ok;
}
