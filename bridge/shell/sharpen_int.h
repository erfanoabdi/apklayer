/* The render filter's state, shared by sharpen.c (the upscale passes, slots, EGL) and sharpen_fg.c (frame generation). Not a public header: sharpen.h
 * has the interface. Apklayer patch (split out of sharpen.c). */
#ifndef APKLAYER_SHARPEN_INT_H
#define APKLAYER_SHARPEN_INT_H
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <gbm.h>
#include <pthread.h>
#include <stdint.h>
#include <time.h>
#include "sharpen.h"
#include "sharpen_smaa.h"     /* struct rt */
#include "sharpen_gputime.h"
#ifdef HAVE_SHARPEN_ZFG
#include "sharpen_zfg.h"
#endif

#define BUFS 8
#define SLOTS 16  /* 8 before frame generation, which holds up to three filtered pictures as blend sources and draws up to 9 ahead (apklayer patch); slots are made on demand */
#define DRM_FORMAT_XRGB8888 0x34325258u

struct slot {
    struct gbm_bo *bo;
    EGLImage image;
    GLuint tex, fbo;
    int fd, w, h, busy;
    uint64_t used;  /* the render count of its last use (the least recently used free slot is drawn into next) */
    uint32_t stride;
    uint64_t modifier;
};


#define MIDS 2  /* pictures between ZeroFG and GL (zmid, gmid): with one, every ZeroFG picture waited for GL's end of the picture before (mid_next) */
struct sharpen {
    pthread_mutex_t lock;                         /* recursive: the neural window renders on its own thread (sharpen_win.c) while the main thread imports and forgets buffers; the context is bound only inside a locked call */
    int drm_fd;
    struct gbm_device *gbm;
    EGLDisplay dpy;
    EGLContext ctx;
    int ready;
    int lost;                                     /* the GPU was reset: the context and all in it are gone (sharpen_reset.c); every call then draws nothing */
    GLenum (*reset_status)(void);                 /* glGetGraphicsResetStatus, or NULL */
    struct { int on; GLuint buf[2]; unsigned n; void *sync; double t; } mark;  /* a plain context: the number the GPU copies now and then (sharpen_reset.c) */
    PFNEGLCREATEIMAGEKHRPROC create_image;
    PFNEGLDESTROYIMAGEKHRPROC destroy_image;
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC image_target;
    PFNEGLCREATESYNCKHRPROC create_sync;      /* native fences: wait for the GPU asleep in poll(), glFinish spins a CPU core on NVIDIA */
    PFNEGLDESTROYSYNCKHRPROC destroy_sync;
    PFNEGLDUPNATIVEFENCEFDANDROIDPROC dup_fence;
    PFNEGLWAITSYNCKHRPROC wait_sync;
    struct { EGLImage image; GLuint tex; int w, h; uint32_t fourcc; GLuint tex2d; int no2d; } in[BUFS];  /* tex2d: the image as a plain 2D texture (sh_fast_bind), no2d: refused */
#ifdef HAVE_SHARPEN_ZFG
    struct zfg_buf zin[BUFS];                     /* the app buffers as ZeroFG imports them (one plane; fd -1: none) */
    struct zfg *zfg; int zfg_tried, zfg_fail;     /* frame generation by ZeroFG (sharpen_zfg.h); NULL: our motion pass; zfg_fail: failures in a row, 3 or more: given up (zfg_impl) */
    double zfg_until, zfg_s;                      /* then: when it is started again and the wait in use (s) */
    struct slot zmid[MIDS];                       /* ZeroFG's picture at its own size, before FS_ZCAS sharpens it into the output slot */
    int zmid_new[MIDS];                           /* zmid made since its last draw: one glFinish before FS_ZCAS reads it (sharpen_fg.c) */
    int zrd[MIDS];                                /* the end of GL's last read of each zmid / gmid (a sync fd; -1: over), which ZeroFG's next picture in it waits for */
    struct slot omid;                             /* the hybrid's other half: our motion pass's picture at the output size (APKLAYER_FRAMEGEN_HYBRID) */
    int zfg_hyb;                                  /* the hybrid ran: fg_time holds our pass's GL time (framegen_gpu_us adds it) */
    float zfg_hybw;                               /* the hybrid's weight (-1: not read yet; zfg_impl) */
    GLuint zcas_prog;
    struct slot zst[BUFS]; long long zst_id[BUFS]; /* an app buffer without an explicit modifier (Vulkan cannot import it) copied to one, per frame number */
#endif
    GLuint cas_prog, down_prog, mid_tex, mid_fbo, vbo;
    int mid_w, mid_h;
    uint64_t tick;
    struct cmaa *cmaa;                            /* CMAA2 (ultra), NULL without an ES 3.1 context (then SMAA ultra runs) */
    struct smaa *smaa;                            /* SMAA 1x (sharpen_smaa.c), NULL when its tables or shaders failed */
    GLuint blit_prog;                             /* a copy (FS_BLIT), where SMAA / CMAA2 fail */
    struct sfeather *feather; int feather_tried;        /* Feather, the cheap motion engine (sharpen_feather.c), in ZeroFG's and flow's place where FEATHER_FG is wanted */
    int feather_want, up_feather, gather;                       /* sharpen_set_feather; the filter's three programs below are Feather's upscaler, not SGSR 1 */
    struct sflow *flow; int flow_tried;           /* the motion pass of frame generation (sharpen_flow.c); NULL: blends without motion */
    int fg_window_only;                           /* the hybrid's small objects (sharpen_obj.c) not searched for, new windows still shown whole: for a full GPU; taken per pair */
    int fg_untimed;                               /* framegen_set_timed(0): this picture goes without timer queries */
    struct gtimer fg_time;                        /* framegen pictures' GPU execution time (framegen_gpu_us) */
    long long fg_ida, fg_idb;                     /* the frame numbers of the next framegen draw's pair (framegen_set_pair; -1 unknown: no motion) */
    int fg_light;                                 /* framegen_set_light: the hybrid leaves ZeroFG's half out; fg_lit: it did for the last picture */
    int fg_lit;
    int fg_sharp;                                 /* the motion pass's samples sharp (framegen_set_sharp; on by default) */
    GLuint mix2d_prog;                            /* FS_MIX2D: the same blend of two output slots (filtered pictures; framegen_slots_render) */
    GLuint mix_prog;                              /* FS_MIX: mix(in[a], in[b], t), the frame-generation blend (framegen_render, GLES backend only; apklayer patch) */
    struct tmpl *tmpl_nn;                         /* the temporal pass of the neural output (its source is the snapshot, a plain texture), NULL where it does not build or APKLAYER_SHARPEN_TEMPORAL=off (a test knob) */
    struct rt t0;                                 /* the shrunk picture before SMAA / CMAA2 on it */
    int tmp_off;
    int nn_fail;                                  /* neural frames that failed in a row: at 3 the pass is switched off for this window */
    int nn_want, nn_want_env, nn_tried, nn_slow;  /* nn_slow: frames in a row over the budget; at 12 the pass is switched off for this window */
    double nn_ms;                                 /* moving average of a neural frame, ms */
    double flt_ms;                                /* the same for an SGSR 1 frame (the pass and the GPU wait); flt_slow: frames in a row over the budget, at 12 the window is shown unfiltered */
    int flt_slow;
    int plain;                                   /* SGSR 1 alone (sharpen_plain) */
    int flt_ow, flt_oh, flt_skip;                 /* the output size the guard measures (a new one starts it again) and the warm-up frames it does not count */
    struct gmarks passes;                         /* APKLAYER_SHARPEN_PASSTIME=N: each pass's GPU time, printed every N frames (a test knob) */
    struct gtimer flt_time;                       /* the pass's GPU execution time: the budget's measure where timer queries work (the fence's wall time
                                                   * also holds the wait behind the game's own work in the queue: a busy AMD iGPU tripped the guard on it) */
    double flt_gms;                               /* its moving average, ms (flt_ms: the wall time's) */
    int flt_nogpu;                                /* frames in a row without a GPU time (still in flight): at 8 the wall time decides */
    double nn_busy, nn_t0;                        /* ms spent in neural frames since nn_t0 (ms, CLOCK_MONOTONIC): the duty-cycle guard */                        /* sharpen_set_neural; the network is made at the first frame that wants it */
    struct nn *nn;                                /* the neural upscale pass (sharpen_nn.c), NULL unless APKLAYER_SHARPEN_NN=1 and ES 3.1 compute and the weights are there */
    GLuint fast_prog;                             /* FS_FAST (sharpen_fast.h): SGSR 1, one pass (apklayer patch) */
    int aa_off, aa_smaa;                          /* APKLAYER_SHARPEN_AA=off|smaa: test knobs (no anti-aliasing; SMAA ultra where CMAA2 would run), not settings */
    int fp32;                                     /* RCAS in highp: APKLAYER_SHARPEN_FP16=0 (A/B) */
    struct slot out[SLOTS];
    uint32_t trimmed;                             /* slots whose buffer was freed or made again (sharpen_trimmed): their wl_buffers go too */
    int peak, peak0, picks;                       /* output slots held at once, at most, in this stretch of picks and the one before (slots_trim) */
    int nobuf_w, nobuf_h;                         /* the output size no buffer could be made for (pick_slot does not try it again before nobuf_until) */
    double nobuf_until, nobuf_s;                  /* CLOCK_MONOTONIC s; the wait in use: 2 s, four times as long after each failure, at most 300 */
    int last;
    uint64_t accept[64];
    int accept_n;
    int async, fence;                             /* sharpen_render_async: the pass is submitted, not waited for; fence: its native fence fd (-1: done already) */
    struct timespec pend_t0;                      /* the submitted frame's start and sizes, for the budget guard when its fence signals (sharpen_render_done) */
    int pend_timed, pend_fresh, pend_iw, pend_ih, pend_ow, pend_oh;
    /* frame generation at the game's size (sharpen_fg.c, framegen_up_render_async; apklayer patch) */
    int mid;                                      /* the zmid / gmid in use (mid_next) */
    struct slot gmid[MIDS];                       /* the picture at the app buffers' size, before the filter upscales it into the output slot */
    GLuint fast31_prog;                           /* FS_FAST31: the same with textureGather (ES 3.1, a GL_TEXTURE_2D); 0: the two above and below */
    void (*discard)(GLenum, GLsizei, const GLenum *);  /* glDiscardFramebufferEXT / glInvalidateFramebuffer, or NULL (sh_discard) */
    GLuint fast2d_prog;                           /* FS_FAST reading a GL_TEXTURE_2D (gmid) */
    struct gends ends;                            /* framegen_trace_ends */
    struct gtimer up_time;                        /* the upscale pass's GPU time (framegen_gpu_us adds it to the picture's) */
    GLuint still_prog[2], still_pbo; struct rt still_rt; int still_n, still_off;  /* the stillness probe (sharpen_still.c): app buffers' and slots' program, its result */
    int fg_chain;                                 /* a framegen draw into gmid is upscaled after it: ZeroFG waits for GL's work on gmid before it writes it */
};

/* sharpen.c's helpers, for sharpen_fg.c (the context current) */
GLuint sh_program(const char *fs);                                 /* a fragment shader on the fullscreen triangle; 0 if it does not build */
void sh_discard(struct sharpen *s);
GLuint sh_fast_bind(struct sharpen *s, int buf);
void sh_up_sync(struct sharpen *s);
float sh_sgsr_sharpness(float v);
GLuint sh_program_2d(const char *fs);                              /* the same, its samplerExternalOES made sampler2D */
GLuint sh_program_start(const char *fs);                           /* sh_program and _2d without waiting: sh_program_built */
GLuint sh_program_start_2d(const char *fs);
GLuint sh_program_start_vs(const char *vs, const char *fs, int is2d);  /* with a vertex shader of its own (attribute p, the corners at -1 .. 3); is2d: as _2d */
void sh_context_new(struct sharpen *s);                             /* sharpen_ahead.c: its context was made and is current */
GLuint sh_program_built(GLuint prog);                              /* waits for a started program; 0 if it does not build */
GLuint sh_rt_ensure(struct rt *r, int w, int h);                   /* a w x h RGBA8 render target (0: failed) */
int sh_pick_slot(struct sharpen *s, int ow, int oh, int *fresh);   /* a free output slot made at ow x oh; -2 all held, -1 no buffer */
int sh_slot_make(struct sharpen *s, struct slot *o, int w, int h); /* a dmabuf of a modifier the compositor takes, imported as a GL target */
void sh_slot_free(struct sharpen *s, struct slot *o);
void sh_slot_trim(struct sharpen *s, int i);                       /* free output slot i gives its buffer back (sharpen_trimmed tells the window) */
void sh_gpu_end(struct sharpen *s);                                /* waited for, or (s->async) a native fence in s->fence */
int sh_gpu_done(struct sharpen *s, int ms);
double sh_now(void);                                               /* CLOCK_MONOTONIC, s */
void sh_up_pass(struct sharpen *s, GLenum tgt, GLuint tex, int sw, int sh, struct slot *o, int ow, int oh, float sharp);  /* sharpen_fg.c: SGSR 1 from a texture into o */
void sh_draw(void);                                                /* the fullscreen triangle */

/* sharpen_reset.c */
EGLContext sh_context(EGLDisplay dpy, int major, int minor);       /* a context that reports GPU resets where the driver can */
void sh_reset_open(struct sharpen *s, const char *gl);
void sh_reset_look(struct sharpen *s);                             /* the context current: sets s->lost after a reset */
void sh_reset_mark(struct sharpen *s);                             /* before a pass's end goes to the GPU: the plain context's number */
int sh_drawn(struct sharpen *s, int rc, const int *slot);          /* a render call's result: -1 and the slot back where the context is lost */
void sh_errors_clear(void);

/* the public calls: one at a time, nothing once the context is lost, the context released at the end so another thread can bind it */
#define LOCKED(s, call) do { pthread_mutex_lock(&(s)->lock); if (!(s)->lost) { call; } if ((s)->ready) sh_reset_look(s); if ((s)->ready) eglMakeCurrent((s)->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT); pthread_mutex_unlock(&(s)->lock); } while (0)
#endif
