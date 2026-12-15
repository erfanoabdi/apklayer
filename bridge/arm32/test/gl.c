/* GLES 2 and 3 through the generated libraries, drawn off-screen and read back: every way a pointer crosses (client arrays, buffer offsets, mapped
 * buffers, string arrays, pixel buffers, textures, sync objects, eglGetProcAddress). Each check returns its name on failure. */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include <jni.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
static char report[4096];
static int bad;
static void check(const char *what, int ok) { size_t n = strlen(report); snprintf(report + n, sizeof report - n, "%s %s (gl error 0x%x)\n", ok ? "ok  " : "FAIL", what, glGetError()); bad += !ok; }
static unsigned px(int x, int y) { unsigned p = 0; glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &p); return p; }
static GLuint program(const char *const *vs, int n, const char *fs)
{
    GLuint v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER), p = glCreateProgram();
    glShaderSource(v, n, vs, NULL); glCompileShader(v);
    GLint len = (GLint)strlen(fs);
    glShaderSource(f, 1, &fs, &len); glCompileShader(f);
    glAttachShader(p, v); glAttachShader(p, f);
    glBindAttribLocation(p, 0, "pos");
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { char log[400] = ""; glGetShaderInfoLog(v, sizeof log, NULL, log); __android_log_print(ANDROID_LOG_ERROR, "arm32gl", "link: %s", log); return 0; }
    return p;
}
static const GLfloat quad[] = {-1, -1, 1, -1, -1, 1, 1, 1};
static const GLushort order[] = {0, 1, 2, 2, 1, 3};
static void clear(void) { glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); }
JNIEXPORT jstring JNICALL Java_hello_arm32_Gl_run0(JNIEnv *env, jclass c)
{
    (void)c;
    EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint major = 0, n = 0, want[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_RED_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLConfig cfg[4];
    if (!eglInitialize(d, &major, NULL) || !eglChooseConfig(d, want, cfg, 4, &n) || !n) return (*env)->NewStringUTF(env, "no EGL");
    EGLint size[] = {EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE}, ctx3[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLSurface s = eglCreatePbufferSurface(d, cfg[0], size);
    EGLContext x = eglCreateContext(d, cfg[0], EGL_NO_CONTEXT, ctx3);
    if (!eglMakeCurrent(d, s, s, x)) return (*env)->NewStringUTF(env, "no context");
    snprintf(report, sizeof report, "%s | %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    check("same context back", eglGetCurrentContext() == x && eglGetCurrentDisplay() == d && eglGetCurrentSurface(EGL_DRAW) == s);
    glViewport(0, 0, 64, 64);

    const char *vs[] = {"#version 300 es\n", "in vec2 pos; out vec2 uv; uniform mat4 m;\n", "void main() { gl_Position = m * vec4(pos, 0.0, 1.0); uv = pos * 0.5 + 0.5; }\n"};
    GLuint p = program(vs, 3, "#version 300 es\nprecision mediump float; in vec2 uv; uniform vec4 tint; uniform sampler2D t; uniform float mixer; out vec4 o;\nvoid main() { o = mix(tint, texture(t, uv), mixer); }\n");
    check("program", p != 0);
    glUseProgram(p);
    GLfloat m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    GLint tint = glGetUniformLocation(p, "tint"), mixer = glGetUniformLocation(p, "mixer");
    glUniformMatrix4fv(glGetUniformLocation(p, "m"), 1, GL_FALSE, m);
    glUniform4f(tint, 1, 0, 0, 1);
    glUniform1f(mixer, 0);
    glEnableVertexAttribArray(0);

    clear(); glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad); glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    check("client array", px(32, 32) == 0xff0000ff);
    clear(); glUniform4f(tint, 0, 1, 0, 1); glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, order);
    check("client indices", px(60, 60) == 0xff00ff00);

    GLuint b[3];
    glGenBuffers(3, b);
    GLfloat shifted[10] = {9, 9};
    memcpy(shifted + 2, quad, sizeof quad);
    glBindBuffer(GL_ARRAY_BUFFER, b[0]); glBufferData(GL_ARRAY_BUFFER, sizeof shifted, shifted, GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, b[1]); glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof order, order, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, (void *)8);
    clear(); glUniform4f(tint, 0, 0, 1, 1); glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, 0);
    check("buffer offsets", px(3, 60) == 0xffff0000);
    void *back = NULL;
    glGetVertexAttribPointerv(0, GL_VERTEX_ATTRIB_ARRAY_POINTER, &back);
    check("pointer query", back == (void *)8);

    GLfloat *w = glMapBufferRange(GL_ARRAY_BUFFER, 8, sizeof quad, GL_MAP_WRITE_BIT);
    if (w) for (int i = 0; i < 8; i += 2) w[i] = quad[i] * 0.5f;  /* x halved only: what is not written stays */
    check("map for writing", w && glUnmapBuffer(GL_ARRAY_BUFFER));
    clear(); glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, 0);
    check("mapped write drawn", px(32, 60) == 0xffff0000 && px(3, 60) == 0xff000000);
    GLfloat *r = glMapBufferRange(GL_ARRAY_BUFFER, 0, sizeof shifted, GL_MAP_READ_BIT);
    check("mapped read", r && r[0] == 9 && r[2] == -0.5f && r[3] == -1);
    glUnmapBuffer(GL_ARRAY_BUFFER);
    GLfloat *e = glMapBufferRange(GL_ARRAY_BUFFER, 8, sizeof quad, GL_MAP_WRITE_BIT | GL_MAP_FLUSH_EXPLICIT_BIT | GL_MAP_UNSYNCHRONIZED_BIT);
    if (e) { memcpy(e, quad, sizeof quad); glFlushMappedBufferRange(GL_ARRAY_BUFFER, 0, sizeof quad); glUnmapBuffer(GL_ARRAY_BUFFER); }
    clear(); glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, 0);
    check("explicit flush", px(3, 60) == 0xffff0000);

    GLuint t, texels[4] = {0xff112233, 0xff112233, 0xff445566, 0xff445566};
    glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    glUniform1f(mixer, 1);
    clear(); glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, 0);
    check("texture", px(10, 10) == 0xff112233 && px(10, 50) == 0xff445566);
    GLuint part[2] = {0xff778899, 0xff778899};
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, b[2]); glBufferData(GL_PIXEL_UNPACK_BUFFER, sizeof part, part, GL_STREAM_DRAW);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 1, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, 0);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    clear(); glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, 0);
    check("pixel buffer", px(10, 10) == 0xff112233 && px(10, 50) == 0xff778899);

    GLsync f = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    GLenum done = glClientWaitSync(f, GL_SYNC_FLUSH_COMMANDS_BIT, 5000000000ull);
    check("sync with a 64-bit timeout", f && (done == GL_CONDITION_SATISFIED || done == GL_ALREADY_SIGNALED));
    glDeleteSync(f);
    void (*clearColor)(GLfloat, GLfloat, GLfloat, GLfloat) = (void (*)(GLfloat, GLfloat, GLfloat, GLfloat))eglGetProcAddress("glClearColor");
    check("eglGetProcAddress", clearColor && !eglGetProcAddress("glNoSuchFunction"));
    if (clearColor) { clearColor(1, 1, 0, 1); glClear(GL_COLOR_BUFFER_BIT); check("its function", px(1, 1) == 0xff00ffff); }
    GLint ext = 0, hidden = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &ext);
    for (GLint i = 0; i < ext; i++) hidden += !strcmp((const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i), "GL_EXT_buffer_storage");
    check("extensions", ext > 5 && !hidden && strstr(eglQueryString(d, EGL_EXTENSIONS), "EGL_KHR"));
    struct timespec a, z;
    glUniform1f(mixer, 0);
    clock_gettime(CLOCK_MONOTONIC, &a);
    for (int i = 0; i < 100000; i++) glUniform4f(tint, (float)i, 0, 0, 1);
    clock_gettime(CLOCK_MONOTONIC, &z);
    size_t l = strlen(report);
    snprintf(report + l, sizeof report - l, "one glUniform4f %ld ns\n%s\n", ((z.tv_sec - a.tv_sec) * 1000000000l + z.tv_nsec - a.tv_nsec) / 100000, bad ? "FAIL" : "PASS");
    eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT); eglDestroyContext(d, x); eglDestroySurface(d, s);
    return (*env)->NewStringUTF(env, report);
}
