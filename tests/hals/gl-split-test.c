/* Does a render pass that ANGLE submits in pieces (patches/angle/0009, ANGLE_SPLIT_RENDER_PASS_MS) draw the same picture? One long pass a frame: many draws with
 * depth, stencil and blending, a clear halfway, uniforms changed between draws, an occlusion query over a part of it, transform feedback, then the same multisampled
 * and with two colour targets. Prints a hash of each result; tests/vm/gl-split.py runs it with and without the pieces and compares.
 *   gl-split-test <render node> */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <fcntl.h>
#include <gbm.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define N 512
static const char *VS = "#version 300 es\nuniform vec4 o; out vec3 c; flat out vec4 fb;\n"
    "void main() { vec2 p = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1)); c = vec3(p, o.w); fb = vec4(o.xyz, float(gl_VertexID)); gl_Position = vec4(o.xy + (p - 0.5) * o.w, o.z, 1.0); }\n";
static const char *FS = "#version 300 es\nprecision highp float; in vec3 c; flat in vec4 fb; layout(location = 0) out vec4 a;\nvoid main() { a = vec4(c * (0.5 + 0.5 * fb.z), 0.3); }\n";
static const char *FS2 = "#version 300 es\nprecision highp float; in vec3 c; flat in vec4 fb; layout(location = 0) out vec4 a; layout(location = 1) out vec4 b;\nvoid main() { a = vec4(c * (0.5 + 0.5 * fb.z), 0.3); b = vec4(c.zyx, 0.6); }\n";
static GLuint program(const char *fs)
{
    GLuint p = glCreateProgram();
    GLint ok;
    for (int i = 0; i < 2; i++) {
        GLuint s = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        const char *src = i ? fs : VS;
        glShaderSource(s, 1, &src, NULL); glCompileShader(s); glAttachShader(p, s);
    }
    const char *v = "fb";
    glTransformFeedbackVaryings(p, 1, &v, GL_INTERLEAVED_ATTRIBS);
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { printf("error program\n"); exit(2); }
    return p;
}
static unsigned long hash(const void *p, size_t n) { const unsigned char *b = p; unsigned long h = 1469598103934665603ul; while (n--) h = (h ^ *b++) * 1099511628211ul; return h; }
static float rnd(unsigned *s) { *s = *s * 1103515245u + 12345u; return (float)((*s >> 8) & 0xffff) / 65535.0f; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }

int main(int argc, char **argv)
{
    struct gbm_device *gbm = gbm_create_device(open(argc > 1 ? argv[1] : "/dev/dri/renderD128", O_RDWR));
    PFNEGLGETPLATFORMDISPLAYEXTPROC getpd = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDisplay dpy = gbm && getpd ? getpd(EGL_PLATFORM_GBM_KHR, gbm, NULL) : EGL_NO_DISPLAY;
    EGLConfig cfg;
    EGLint n = 0;
    if (!eglInitialize(dpy, NULL, NULL) || !eglBindAPI(EGL_OPENGL_ES_API) || !eglChooseConfig(dpy, (EGLint[]){ EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, 0, EGL_NONE }, &cfg, 1, &n) || n < 1) { printf("error EGL\n"); return 2; }
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, (EGLint[]){ EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE });
    if (!eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) { printf("error context\n"); return 2; }
    printf("renderer %s\n", glGetString(GL_RENDERER));
    static unsigned char px[N * N * 4];
    GLuint prog[2] = { program(FS), program(FS2) }, vao, query, xfb;
    glGenVertexArrays(1, &vao); glBindVertexArray(vao);
    glGenQueries(1, &query);
    glGenBuffers(1, &xfb);
    for (int kind = 0; kind < 3; kind++) {  /* plain, two targets, multisampled */
        GLuint f, r, rb[3];
        glUseProgram(prog[kind == 1]);
        const GLint at = glGetUniformLocation(prog[kind == 1], "o");
        glGenFramebuffers(1, &f); glBindFramebuffer(GL_FRAMEBUFFER, f);
        glGenRenderbuffers(3, rb);
        for (int i = 0; i < 3; i++) {
            glBindRenderbuffer(GL_RENDERBUFFER, rb[i]);
            glRenderbufferStorageMultisample(GL_RENDERBUFFER, kind == 2 ? 4 : 0, i == 2 ? GL_DEPTH24_STENCIL8 : GL_RGBA8, N, N);
            if (i != 1 || kind == 1) glFramebufferRenderbuffer(GL_FRAMEBUFFER, i == 2 ? GL_DEPTH_STENCIL_ATTACHMENT : GL_COLOR_ATTACHMENT0 + (GLenum)i, GL_RENDERBUFFER, rb[i]);
        }
        glDrawBuffers(kind == 1 ? 2 : 1, (GLenum[]){ GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 });
        glGenFramebuffers(1, &r);
        glViewport(0, 0, N, N);
        glEnable(GL_DEPTH_TEST); glEnable(GL_STENCIL_TEST); glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glStencilOp(GL_KEEP, GL_KEEP, GL_INCR);
        int frames = 0;
        for (double t0 = now(); now() - t0 < 0.6; frames++) {  /* the same frame again: the pieces' length is known after 0.1 s */
            unsigned seed = 7;
            glClearColor(0.1f, 0.2f, 0.3f, 1); glClearStencil(0);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
            for (int i = 0; i < 600; i++) {
                if (i == 200) glBeginQuery(GL_ANY_SAMPLES_PASSED, query);
                if (i == 260) glEndQuery(GL_ANY_SAMPLES_PASSED);
                if (i == 300) { glEnable(GL_SCISSOR_TEST); glScissor(100, 50, 200, 300); glClear(GL_DEPTH_BUFFER_BIT); glClear(GL_COLOR_BUFFER_BIT); glDisable(GL_SCISSOR_TEST); }
                if (i == 400) {
                    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, xfb);
                    glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, 40 * 6 * 16, NULL, GL_STREAM_READ);
                    glBeginTransformFeedback(GL_TRIANGLES);
                }
                if (i == 440) glEndTransformFeedback();
                glStencilFunc(GL_GEQUAL, i % 9 + 1, 0xff);
                float x = rnd(&seed) * 2 - 1, y = rnd(&seed) * 2 - 1, z = rnd(&seed) * 1.8f - 0.9f, s = rnd(&seed) * 0.8f + 0.05f;
                glUniform4f(at, x, y, z, s);
                if (i >= 400 && i < 440) glDrawArrays(GL_TRIANGLES, 0, 3); else glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            }
            glFlush();
        }
        GLuint any = 0;
        glGetQueryObjectuiv(query, GL_QUERY_RESULT, &any);
        const void *m = glMapBufferRange(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 40 * 3 * 16, GL_MAP_READ_BIT);
        printf("frames %d\n", frames);
        const unsigned long hx = m ? hash(m, 40 * 3 * 16) : 0;
        glUnmapBuffer(GL_TRANSFORM_FEEDBACK_BUFFER);
        for (int i = 0; i < (kind == 1 ? 2 : 1); i++) {
            GLuint from = f, t = 0;
            if (kind == 2) {
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, r);
                glGenRenderbuffers(1, &t); glBindRenderbuffer(GL_RENDERBUFFER, t); glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, N, N);
                glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, t);
                glBlitFramebuffer(0, 0, N, N, 0, 0, N, N, GL_COLOR_BUFFER_BIT, GL_NEAREST);
                from = r;
            }
            glBindFramebuffer(GL_READ_FRAMEBUFFER, from);
            glReadBuffer(GL_COLOR_ATTACHMENT0 + (GLenum)i);
            glReadPixels(0, 0, N, N, GL_RGBA, GL_UNSIGNED_BYTE, px);
            printf("picture %d.%d %016lx query %u feedback %016lx error 0x%x\n", kind, i, hash(px, sizeof px), any, hx, glGetError());
        }
    }
    return 0;
}
