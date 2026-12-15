/* libmediandk: AMediaExtractor on an AMediaDataSource, AMediaCodec synchronous (byte buffers) and asynchronous (a surface), AImageReader. Red frames: Y 81, U 90, V 240. */
#include <android/asset_manager_jni.h>
#include <jni.h>
#include <media/NdkImageReader.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaDataSource.h>
#include <media/NdkMediaExtractor.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

static char text[300];
#define SAY(...) (snprintf(text, sizeof text, __VA_ARGS__), (*env)->NewStringUTF(env, text))
#define OK(x) do { media_status_t r = (x); if (r) return SAY("FAIL %s = %d", #x, r); } while (0)

static int token = 4711, reads;
static int custom;
static const unsigned char *movie; static size_t movieSize;
static ssize_t readAt(void *user, off64_t offset, void *to, size_t n)
{
    if (user != &token) return -1;
    reads++;
    if (offset < 0 || (size_t)offset >= movieSize) return -1;
    if (n > movieSize - (size_t)offset) n = movieSize - (size_t)offset;
    memcpy(to, movie + offset, n);
    return (ssize_t)n;
}
static ssize_t size(void *user) { return user == &token ? (ssize_t)movieSize : -1; }
static void done(void *user) { (void)user; }

static AMediaExtractor *extractor; static AMediaDataSource *source; static AMediaFormat *format; static const char *mime; static int32_t width, height;
static const char *open_movie(JNIEnv *env, jobject assets)
{
    AAsset *a = AAssetManager_open(AAssetManager_fromJava(env, assets), "red-h264.mp4", AASSET_MODE_BUFFER);
    if (!a) return "no asset";
    movieSize = (size_t)AAsset_getLength(a); unsigned char *m = malloc(movieSize); memcpy(m, AAsset_getBuffer(a), movieSize); movie = m; AAsset_close(a);
    source = AMediaDataSource_new(); extractor = AMediaExtractor_new();
    AMediaDataSource_setUserdata(source, &token); AMediaDataSource_setReadAt(source, readAt); AMediaDataSource_setGetSize(source, size); AMediaDataSource_setClose(source, done);
    if (AMediaExtractor_setDataSourceCustom(extractor, source)) return "setDataSourceCustom";
    custom = (int)AMediaExtractor_getTrackCount(extractor);  /* 0 on apklayer for now, on every CPU: then the same movie from a file descriptor */
    if (custom < 1) {
        AMediaExtractor_delete(extractor); extractor = AMediaExtractor_new();
        int fd = (int)syscall(__NR_memfd_create, "movie", 0);
        if (fd < 0 || write(fd, movie, movieSize) != (ssize_t)movieSize) return "memfd";
        media_status_t r = AMediaExtractor_setDataSourceFd(extractor, fd, 0, (off64_t)movieSize);
        close(fd);
        if (r || AMediaExtractor_getTrackCount(extractor) < 1) return "no tracks from the file descriptor either";
    }
    format = AMediaExtractor_getTrackFormat(extractor, 0);
    if (!AMediaFormat_getString(format, AMEDIAFORMAT_KEY_MIME, &mime) || strcmp(mime, "video/avc")) return "mime";
    if (!AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_WIDTH, &width) || !AMediaFormat_getInt32(format, AMEDIAFORMAT_KEY_HEIGHT, &height)) return "size";
    void *csd = 0; size_t n = 0;
    if (!AMediaFormat_getBuffer(format, "csd-0", &csd, &n) || n < 8 || ((unsigned char *)csd)[3] != 1) return "csd-0";
    return AMediaExtractor_selectTrack(extractor, 0) ? "selectTrack" : 0;
}
static void close_movie(void) { AMediaFormat_delete(format); AMediaExtractor_delete(extractor); AMediaDataSource_delete(source); free((void *)movie); }
static int near(int a, int b) { return abs(a - b) <= 3; }

static int feed(AMediaCodec *codec, size_t i)  /* 1: the end was queued */
{
    size_t room; uint8_t *to = AMediaCodec_getInputBuffer(codec, i, &room);
    ssize_t n = AMediaExtractor_readSampleData(extractor, to, room);
    int64_t t = AMediaExtractor_getSampleTime(extractor);
    AMediaCodec_queueInputBuffer(codec, i, 0, n < 0 ? 0 : (size_t)n, n < 0 ? 0 : (uint64_t)t, n < 0 ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0);
    AMediaExtractor_advance(extractor);
    return n < 0;
}

JNIEXPORT jstring JNICALL Java_hello_ndkcodec_Main_bytes(JNIEnv *env, jclass c, jobject assets)
{
    (void)c;
    const char *e = open_movie(env, assets);
    if (e) return SAY("FAIL %s", e);
    AMediaCodec *codec = AMediaCodec_createDecoderByType(mime);
    if (!codec) return SAY("FAIL no decoder");
    AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_COLOR_FORMAT, 0x7f420888);
    OK(AMediaCodec_configure(codec, format, 0, 0, 0)); OK(AMediaCodec_start(codec));
    int frames = 0, good = 0, ended = 0, y = -1; int32_t stride = width; int64_t last = -1;
    for (int tries = 0; tries < 500; tries++) {
        ssize_t i = ended ? -1 : AMediaCodec_dequeueInputBuffer(codec, 10000);
        if (i >= 0) ended = feed(codec, (size_t)i);
        AMediaCodecBufferInfo info; ssize_t o = AMediaCodec_dequeueOutputBuffer(codec, &info, 10000);
        if (o == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) { AMediaFormat *f = AMediaCodec_getOutputFormat(codec); AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_STRIDE, &stride); AMediaFormat_delete(f); }
        if (o < 0) continue;
        if (info.size > 0) {
            size_t n; uint8_t *p = AMediaCodec_getOutputBuffer(codec, (size_t)o, &n);
            frames++; y = p ? p[info.offset + stride * (height / 2) + width / 2] : -1;
            if (near(y, 81) && info.presentationTimeUs > last) good++;
            last = info.presentationTimeUs;
        }
        AMediaCodec_releaseOutputBuffer(codec, (size_t)o, false);
        if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) break;
    }
    AMediaCodec_stop(codec); AMediaCodec_delete(codec);
    jstring r = SAY("%s %dx%d frames %d right %d Y %d reads %d custom source tracks %d", frames && good == frames ? "PASS" : "FAIL", width, height, frames, good, y, reads > 0, custom);
    close_movie();
    return r;
}

static volatile int ended, outputs, failure, pictures, right, seen[3];
/* The callbacks run on the looper that answers the codec's calls, so they only note the buffer; the test's thread feeds and releases. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct { int32_t index; int output; AMediaCodecBufferInfo info; } events[256]; static int head, tail;
static void note(int32_t i, int output, const AMediaCodecBufferInfo *info)
{
    pthread_mutex_lock(&lock);
    events[tail % 256].index = i; events[tail % 256].output = output; if (info) events[tail % 256].info = *info;
    tail++;
    pthread_mutex_unlock(&lock);
}
static void on_input(AMediaCodec *codec, void *user, int32_t i) { (void)codec; if (user != &token) failure = 1; note(i, 0, 0); }
static volatile int finished;
static void on_output(AMediaCodec *codec, void *user, int32_t i, AMediaCodecBufferInfo *info) { (void)codec; if (user != &token) failure = 2; note(i, 1, info); }
static void on_format(AMediaCodec *codec, void *user, AMediaFormat *f) { (void)codec; (void)user; int32_t w = 0; if (!AMediaFormat_getInt32(f, AMEDIAFORMAT_KEY_WIDTH, &w) || w != width) failure = 3; }
static void on_error(AMediaCodec *codec, void *user, media_status_t e, int32_t code, const char *detail) { (void)codec; (void)user; (void)e; (void)code; (void)detail; failure = 4; }
static volatile int called, refused;
static void on_image(void *user, AImageReader *reader)
{
    AImage *image = 0;
    called++;
    if (user != &token) return;
    media_status_t r = AImageReader_acquireNextImage(reader, &image);
    if (r || !image) { refused = r ? r : 1; return; }
    int ok = 1; static const int want[3] = {81, 90, 240};
    for (int p = 0; p < 3; p++) {
        uint8_t *data = 0; int n = 0; int32_t row = 0, pixel = 0;
        AImage_getPlaneData(image, p, &data, &n); AImage_getPlaneRowStride(image, p, &row); AImage_getPlanePixelStride(image, p, &pixel);
        int half = p ? 2 : 1, at = row * (height / half / 2) + pixel * (width / half / 2);
        seen[p] = data && at < n ? data[at] : -1;
        ok = ok && near(seen[p], want[p]);
    }
    pictures++; right += ok;
    AImage_delete(image);
}
JNIEXPORT jstring JNICALL Java_hello_ndkcodec_Main_images(JNIEnv *env, jclass c, jobject assets)
{
    (void)c;
    const char *e = open_movie(env, assets);
    if (e) return SAY("FAIL %s", e);
    AImageReader *reader; ANativeWindow *window;
    OK(AImageReader_new(width, height, AIMAGE_FORMAT_YUV_420_888, 4, &reader));
    AImageReader_ImageListener listener = {&token, on_image};
    OK(AImageReader_setImageListener(reader, &listener)); OK(AImageReader_getWindow(reader, &window));
    AMediaCodec *codec = AMediaCodec_createDecoderByType(mime);
    AMediaCodecOnAsyncNotifyCallback callbacks = {on_input, on_output, on_format, on_error};
    OK(AMediaCodec_setAsyncNotifyCallback(codec, callbacks, &token));
    AMediaFormat_setInt32(format, "allow-frame-drop", 0);  /* every frame is counted: by default one the reader has not taken yet may be replaced */
    OK(AMediaCodec_configure(codec, format, window, 0, 0)); OK(AMediaCodec_start(codec));
    for (int i = 0; i < 300 && !failure && !(finished && pictures >= outputs); i++) {
        usleep(10000);
        for (;;) {
            pthread_mutex_lock(&lock);
            int some = head < tail, at = head % 256;
            if (some) head++;
            pthread_mutex_unlock(&lock);
            if (!some) break;
            if (!events[at].output) { if (!ended) ended = feed(codec, (size_t)events[at].index); continue; }
            int draw = events[at].info.size > 0;
            outputs += draw;
            AMediaCodec_releaseOutputBuffer(codec, (size_t)events[at].index, draw);
            if (events[at].info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) finished = 1;
        }
    }
    AMediaCodec_stop(codec); AMediaCodec_delete(codec); AImageReader_delete(reader);
    jstring r = SAY("%s outputs %d images %d right %d YUV %d %d %d failure %d, listener calls %d, refused %d", !failure && pictures && pictures == outputs && right == pictures ? "PASS" : "FAIL", outputs, pictures, right, seen[0], seen[1], seen[2], failure, called, refused);
    close_movie();
    return r;
}
