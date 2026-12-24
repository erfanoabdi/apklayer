/* GPU work of a chosen length for the frame generation tests under load (gpu-load.c, framegen-client.c): full-screen passes of arithmetic into a small
 * offscreen texture. One iteration count costs the same time on one GPU at one clock; burn_rate() finds how many a millisecond takes. GLES 3, current context. */
#ifndef APKLAYER_GPU_BURN_H
#define APKLAYER_GPU_BURN_H
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <stdlib.h>
#include <string.h>

#define BURN_SIZE 512
struct burn { GLuint program, fbo, tex, vao; GLint n; };

/* level: the priority to ask for (EGL_CONTEXT_PRIORITY_LOW_IMG: as an app's own context, aosp/hals/graphics/GpuPriority.h; 0: none); got: what the driver says it gave */
static EGLContext burn_context(EGLDisplay dpy, EGLConfig config, EGLint level, EGLint *got)
{
    const char *ext = eglQueryString(dpy, EGL_EXTENSIONS);
    int can = level && ext && strstr(ext, "EGL_IMG_context_priority");
    const EGLint a[] = { EGL_CONTEXT_CLIENT_VERSION, 3, can ? EGL_CONTEXT_PRIORITY_LEVEL_IMG : EGL_NONE, level, EGL_NONE };
    EGLContext c = eglCreateContext(dpy, config, EGL_NO_CONTEXT, a);
    *got = 0;
    if (c && can) eglQueryContext(dpy, c, EGL_CONTEXT_PRIORITY_LEVEL_IMG, got);
    return c;
}

static int burn_init(struct burn *b)
{
    static const char *vs = "#version 300 es\nvoid main() { gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0); }\n";
    static const char *fs = "#version 300 es\nprecision highp float; uniform int n; out vec4 color;\n"
        "void main() { vec4 v = gl_FragCoord.xyxy * 0.001; for (int i = 0; i < n; i++) v = fract(v.yzwx * 1.37 + v * 0.71 + 0.13); color = v; }\n";
    GLint ok = 0;
    b->program = glCreateProgram();
    for (int i = 0; i < 2; i++) {
        GLuint s = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(s, 1, i ? &fs : &vs, NULL);
        glCompileShader(s);
        glAttachShader(b->program, s);
    }
    glLinkProgram(b->program);
    glGetProgramiv(b->program, GL_LINK_STATUS, &ok);
    b->n = glGetUniformLocation(b->program, "n");
    glGenVertexArrays(1, &b->vao);
    glGenTextures(1, &b->tex);
    glBindTexture(GL_TEXTURE_2D, b->tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, BURN_SIZE, BURN_SIZE);
    glGenFramebuffers(1, &b->fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, b->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, b->tex, 0);
    return ok && glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE ? 0 : -1;
}

/* draws passes of n iterations each; changes the program, the framebuffer, the vertex array and the viewport */
static void burn_draw(const struct burn *b, int n, int draws)
{
    glUseProgram(b->program);
    glBindVertexArray(b->vao);
    glBindFramebuffer(GL_FRAMEBUFFER, b->fbo);
    glViewport(0, 0, BURN_SIZE, BURN_SIZE);
    glUniform1i(b->n, n);
    for (int i = 0; i < draws; i++) glDrawArrays(GL_TRIANGLES, 0, 3);
}

/* a frame's passes, all one submission; FG_FLUSH=n: n passes each. NVIDIA lets other processes in between submissions only, and its driver starts a new one
 * wherever the render target changes (GL and Vulkan, measured 2026-12-24): a game's frame is many, this load's was one, the worst case */
static void burn_pieces(const struct burn *b, int n, int draws)
{
    const char *e = getenv("FG_FLUSH");
    int piece = e && atoi(e) > 0 ? atoi(e) : draws;
    for (int i = 0; i < draws; i += piece) {
        burn_draw(b, n, draws - i < piece ? draws - i : piece);
        if (piece < draws) glFlush();
    }
}
#endif
