/* Frame generation's stillness probe (apklayer patch; framegen.c still_begin): how much of the picture changed between two app buffers (or two filtered
 * pictures), read back without a stall. One small pass: a texel holds four 16x16 blocks, each the largest colour difference of its 16 bilinear samples
 * (every 4th pixel both ways, staggered, each the mean of 2x2: ~1/16 of the fetches of one full-size pass), read into a pixel buffer the CPU maps once the fence
 * signals. Needs GLES 3 (pixel buffers); without it nothing is ever still. */
#include <GLES3/gl3.h>
#include <stdio.h>
#include <unistd.h>
#include "sharpen_int.h"

#define STILL_DIFF 6  /* of 255: a block whose samples all differ less is unchanged (dither, temporal anti-aliasing's flicker, a slow fade's step) */

static const char *FS_STILL =
    "#extension GL_OES_EGL_image_external : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES texA; uniform samplerExternalOES texB; uniform vec2 px; varying vec2 uv;\n"
    "float D(vec2 o) {\n"
    "  float m = 0.0;\n"
    "  for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++) {\n"
    "    vec2 c = (o + vec2(float(x), float(y)) * 4.0 + 2.0 + 2.0 * mod(vec2(float(y), float(x)), 2.0)) * px;\n"  /* every second row and column 2 pixels on: no column or row of pixels is passed over */
    "    vec3 d = abs(texture2D(texA, c).rgb - texture2D(texB, c).rgb);\n"
    "    m = max(m, max(d.r, max(d.g, d.b)));\n"
    "  }\n"
    "  return m;\n"
    "}\n"
    "void main() {\n"
    "  vec2 o = floor(gl_FragCoord.xy) * vec2(64.0, 16.0);\n"
    "  gl_FragColor = vec4(D(o), D(o + vec2(16.0, 0.0)), D(o + vec2(32.0, 0.0)), D(o + vec2(48.0, 0.0)));\n"
    "}\n";

static int still_draw(struct sharpen *s, int a, int b, int slots)
{
    if (!s->ready || s->still_off || a < 0 || b < 0 || a >= (slots ? SLOTS : BUFS) || b >= (slots ? SLOTS : BUFS)) return -1;
    GLuint ta = slots ? s->out[a].tex : s->in[a].tex, tb = slots ? s->out[b].tex : s->in[b].tex;
    int w = slots ? s->out[b].w : s->in[b].w, h = slots ? s->out[b].h : s->in[b].h;
    if (!ta || !tb || w <= 0 || h <= 0 || w != (slots ? s->out[a].w : s->in[a].w) || h != (slots ? s->out[a].h : s->in[a].h)) return -1;
    eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, s->ctx);
    GLuint *prog = &s->still_prog[slots != 0];
    if (!*prog) {
        GLint major = 0;
        glGetIntegerv(GL_MAJOR_VERSION, &major);  /* an ES 2 context: GL_INVALID_ENUM, 0 */
        if (major >= 3) *prog = slots ? sh_program_2d(FS_STILL) : sh_program(FS_STILL);
        if (!*prog) { while (glGetError() != GL_NO_ERROR) {} s->still_off = 1; return -1; }
        if (!s->still_pbo) glGenBuffers(1, &s->still_pbo);
    }
    int tw = (w + 63) / 64, th = (h + 15) / 16;
    GLuint fbo = sh_rt_ensure(&s->still_rt, tw, th);
    if (!fbo) { s->still_off = 1; return -1; }
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, tw, th);
    glDisable(GL_BLEND);
    glBindBuffer(GL_ARRAY_BUFFER, s->vbo);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glUseProgram(*prog);
    for (int u = 1; u >= 0; u--) {
        GLenum tgt = slots ? GL_TEXTURE_2D : GL_TEXTURE_EXTERNAL_OES;
        glActiveTexture(GL_TEXTURE0 + (GLenum)u);
        glBindTexture(tgt, u ? tb : ta);
        if (slots) {
            glTexParameteri(tgt, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(tgt, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(tgt, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(tgt, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
    }
    glUniform1i(glGetUniformLocation(*prog, "texA"), 0);
    glUniform1i(glGetUniformLocation(*prog, "texB"), 1);
    glUniform2f(glGetUniformLocation(*prog, "px"), 1.0f / (float)w, 1.0f / (float)h);
    sh_draw();
    glBindBuffer(GL_PIXEL_PACK_BUFFER, s->still_pbo);
    glBufferData(GL_PIXEL_PACK_BUFFER, tw * th * 4, NULL, GL_STREAM_READ);
    glReadPixels(0, 0, tw, th, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    s->still_n = tw * th * 4;
    sh_gpu_end(s);
    return 0;
}

int framegen_still_async(struct sharpen *s, int a, int b, int slots, int *fence)
{
    *fence = -1;
    if (!s || pthread_mutex_trylock(&s->lock) != 0) return -1;  /* the neural pass holds the context: never wait for it here */
    int rc = -1;
    s->async = 1;
    s->fence = -1;
    LOCKED(s, rc = still_draw(s, a, b, slots));
    s->async = 0;
    if (rc == 0) *fence = s->fence;
    s->fence = -1;
    pthread_mutex_unlock(&s->lock);
    return rc;
}

static double still_read(struct sharpen *s)
{
    int moved = 0, n = s->still_n;
    if (!s->ready || n <= 0) return -1;
    s->still_n = 0;
    eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, s->ctx);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, s->still_pbo);
    const unsigned char *p = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, n, GL_MAP_READ_BIT);
    if (p) for (int i = 0; i < n; i++) moved += p[i] > STILL_DIFF;
    if (p) glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    return p ? (double)moved / n : -1;
}

double framegen_still_take(struct sharpen *s)
{
    double r = -1;
    if (!s || pthread_mutex_trylock(&s->lock) != 0) return -1;
    LOCKED(s, r = still_read(s));
    pthread_mutex_unlock(&s->lock);
    return r;
}
