/* Frame generation's GPU side (apklayer patch; split out of sharpen.c): the in-between picture of two app buffers or two filtered pictures (output slots)
 * at t, by ZeroFG (sharpen_zfg.h) where it runs, else our motion pass (sharpen_flow.c), else a plain blend; and (framegen_up_render_async) the same at the
 * app buffers' own size with the render filter upscaling it after (SGSR 1's one pass), so the motion estimate and the picture
 * cost the game's pixels and not the window's (mp100's Vega 8, Endfield at 1376x576 in 3440x1440: framegen over the filter's window-sized pictures took the
 * GPU to 99 % and the game to 17 fps; CHANGELOG 2026-12-12). The scheduler is framegen.c. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "sharpen_int.h"
#include "sharpen_flow.h"
#include "sharpen_feather.h"

/* ZeroFG's contexts all busy for so long (s): the picture goes on without it; the draw fails, so the app's own buffers are shown for a while (framegen.c's latch_off),
 * as GL may wait for the same work; it is ended and started again later */
#define ZFG_HANG_S 0.25
#define ZFG_FAIL_S 1
#define ZFG_END_S 2

static int fg_into(struct sharpen *s, int a, int b, float t, struct slot *o, int ow, int oh, int src_slots);

/* glFinish, but not for ever: it waits for ZeroFG's work too, which may hang */
static void gl_finish(struct sharpen *s) { if (sh_gpu_done(s, 500) != 0) glFinish(); }

/* the end of a framegen draw: the timer's before the fence, so one flush submits both; a picture the filter upscales next (fg_chain) ends with that pass,
 * whose GL commands come after these anyway: no flush and no fence here */
static void fg_end(struct sharpen *s)
{
    gt_stop(&s->fg_time);
    if (s->fg_chain) s->fence = -1;
    else sh_gpu_end(s);
}

/* Feather (framegen-engine feather) draws the pictures: made when one first needs it. 0: not wanted, or this GPU cannot (no half-float targets): ZeroFG, as without the setting */
static int feather_on(const struct sharpen *s) { return s->feather && (s->feather_want & FEATHER_FG); }
static int feather_ready(struct sharpen *s)
{
    if (!(s->feather_want & FEATHER_FG)) return 0;
    if (!s->feather_tried) {
        s->feather_tried = 1;
        s->feather = sfeather_create(sh_program_start, sh_program_start_2d, sh_program_start_vs, sh_program_built);
        if (!s->feather) fprintf(stderr, "[sharpen] frame generation: Feather cannot run on this GPU\n");
    }
    return s->feather != NULL;
}

/* our motion pass, made when a picture first needs it (framegen_prepare's, on the helper thread: its ~35 GL
 * programs take NVIDIA's driver 2 s the first time; ZeroFG alone never uses it): NULL without */
static struct sflow *flow_ensure(struct sharpen *s)
{
    if (!s->flow_tried) {  /* APKLAYER_FRAMEGEN_FLOW=0: the plain blend (a test knob) */
        const char *e = getenv("APKLAYER_FRAMEGEN_FLOW");
        s->flow_tried = 1;
        if (!(e && !strcmp(e, "0"))) { s->flow = sflow_create(sh_program_start, sh_program_start_2d, sh_program_built); if (!s->flow) fprintf(stderr, "[sharpen] frame generation: no motion pass (a shader did not build): plain blends\n"); }
    }
    return s->flow;
}

#ifdef HAVE_SHARPEN_ZFG
static struct zfg_buf slot_zbuf(const struct slot *o)
{
    struct zfg_buf z = { o->fd, DRM_FORMAT_XRGB8888, o->w, o->h, o->stride, o->bo ? gbm_bo_get_offset(o->bo, 0) : 0, o->modifier };
    return z;
}

/* GL's last read of zmid / gmid ends with the work just fenced (s->fence; -1: waited for): kept for ZeroFG's next picture, which writes them. Without it
 * each picture began with a GL submission of its own, only to get a fence */
static void zrd_keep(struct sharpen *s)
{
    int *rd = &s->zrd[s->mid];
    if (*rd >= 0) close(*rd);
    *rd = s->fence >= 0 ? fcntl(s->fence, F_DUPFD_CLOEXEC, 3) : -1;
    if (s->fence >= 0 && *rd < 0) glFinish();
}

/* that end as a sync fd to wait for, or -1: it is over */
static int zrd_wait(struct sharpen *s)
{
    int *rd = &s->zrd[s->mid];
    if (*rd < 0) return -1;
    struct pollfd p = { *rd, POLLIN, 0 };
    if (poll(&p, 1, 0) == 0) {
        int fd = fcntl(*rd, F_DUPFD_CLOEXEC, 3);
        if (fd >= 0) return fd;
        poll(&p, 1, 1000);
    }
    close(*rd);
    *rd = -1;
    return -1;
}

/* the zmid / gmid for the next picture: the first one GL has read to the end, else the one that waits longest. One alone tied all pictures into a chain: ZeroFG's work
 * waited for GL's of the picture before, and behind a game that fills the GPU such a wait costs a turn (RTX 5060 Ti: about a game frame). Four were no better than
 * two at two pictures a pair. APKLAYER_FRAMEGEN_MIDS=1: one (a test knob) */
static void mid_next(struct sharpen *s)
{
    static int max;
    if (!max) { const char *e = getenv("APKLAYER_FRAMEGEN_MIDS"); max = e ? atoi(e) : MIDS; max = max < 1 ? 1 : max > MIDS ? MIDS : max; }
    int last = s->mid;
    for (int i = 0; i < max && s->async; i++) {  /* waited for (framegen_warm): in turn, so that all are made before the first picture is due */
        struct pollfd p = { s->zrd[i], POLLIN, 0 };
        s->mid = i;
        if (s->zrd[i] < 0 || poll(&p, 1, 0) != 0) return;  /* read, or never used: the ones in use come first */
    }
    s->mid = (last + 1) % max;
}

static struct zfg_buf slot_buf(struct sharpen *s, int k) { return slot_zbuf(&s->out[k]); }

/* app buffer buf (frame number id, -1 unknown) as ZeroFG can import it: copied by FS_MIX at t = 0 (exactly in[buf]) into a buffer of a listed modifier at
 * size ow x oh (the caller gives the buffer's own), once per frame number: 1 drawn now, 0 there already, -1 */
static int zfg_stage(struct sharpen *s, int buf, long long id, int ow, int oh, struct zfg_buf *z)
{
    struct slot *o = &s->zst[buf];
    int drawn = 0;
    if (!o->bo || o->w != ow || o->h != oh) {
        if (o->bo) sh_slot_free(s, o);
        if (sh_slot_make(s, o, ow, oh) < 0) { sh_slot_free(s, o); return -1; }
        s->zst_id[buf] = -2;
    }
    if (id < 0 || s->zst_id[buf] != id) {
        glBindFramebuffer(GL_FRAMEBUFFER, o->fbo);
        glViewport(0, 0, ow, oh);
        glUseProgram(s->mix_prog);
        for (int u = 0; u < 2; u++) { glActiveTexture(GL_TEXTURE0 + u); glBindTexture(GL_TEXTURE_EXTERNAL_OES, s->in[buf].tex); }
        glUniform1i(glGetUniformLocation(s->mix_prog, "texA"), 0);
        glUniform1i(glGetUniformLocation(s->mix_prog, "texB"), 1);
        glActiveTexture(GL_TEXTURE0);
        glUniform1f(glGetUniformLocation(s->mix_prog, "t"), 0.0f);
        glUniform1f(glGetUniformLocation(s->mix_prog, "ag"), 0.0f);
        sh_draw();
        s->zst_id[buf] = id;
        drawn = 1;
    }
    struct zfg_buf r = { o->fd, DRM_FORMAT_XRGB8888, o->w, o->h, o->stride, gbm_bo_get_offset(o->bo, 0), o->modifier };
    *z = r;
    return drawn;
}

/* the engine for picture b's size: started with framegen's first picture (a real frame: before the first pair is there) and made on a thread, as is another
 * size's. 1 ready, 0 not yet (the caller shows the nearer real frame), -1 no ZeroFG, -5 it hangs (the draw fails). APKLAYER_FRAMEGEN_ZFG_WAIT=1 waits for it (sharpen-test) */
static uint32_t zfg_source(const struct sharpen *s, int b, int src_slots, int *w, int *h)
{
    const struct zfg_buf *z = &s->zin[src_slots ? 0 : b];
    *w = src_slots ? s->out[b].w : s->in[b].w; *h = src_slots ? s->out[b].h : s->in[b].h;
    return src_slots || z->modifier == 0x00ffffffffffffffull || z->fd < 0 ? DRM_FORMAT_XRGB8888 : z->fourcc;  /* the former: a picture in a buffer of ours (zfg_stage's copy) */
}

/* ZeroFG failed: ended, and started again after 30 s, then ever later (APKLAYER_FRAMEGEN_ZFG_RETRY: the first wait, a test knob) */
static void zfg_drop(struct sharpen *s, const char *why)
{
    const char *e = getenv("APKLAYER_FRAMEGEN_ZFG_RETRY");
    s->zfg_s = s->zfg_s <= 0 ? (e && atof(e) > 0 ? atof(e) : 30) : s->zfg_s * 4 > 1800 ? 1800 : s->zfg_s * 4;
    s->zfg_until = sh_now() + s->zfg_s;
    if (s->zfg_fail < 3) s->zfg_fail = 3;
    fprintf(stderr, "[sharpen] ZeroFG %s: our motion pass for %.0f s\n", why, s->zfg_s);
    zfg_close(s->zfg);
    s->zfg = NULL;
}

static int zfg_want(struct sharpen *s, int b, struct slot *o, int src_slots)
{
    static int wait = -1;
    if (wait < 0) { const char *e = getenv("APKLAYER_FRAMEGEN_ZFG_WAIT"); wait = e && !strcmp(e, "1"); }
    int w, h;
    uint32_t fourcc = zfg_source(s, b, src_slots, &w, &h);
    if (!s->zfg && s->zfg_fail >= 3 && sh_now() >= s->zfg_until) { s->zfg_tried = 0; s->zfg_until = sh_now() + 1800; }  /* it worked and then failed: once more */
    if (!s->zfg_tried) {
        s->zfg_tried = 1;
        struct zfg_buf probe = slot_zbuf(o);  /* a buffer of ours: the app's may have no explicit modifier */
        if (probe.fd >= 0) s->zfg = zfg_start(&probe, w, h, fourcc);
    }
    int r = s->zfg ? zfg_ready(s->zfg, w, h, fourcc, wait || !s->async) : -1;
    if (r < 0 && s->zfg) {
        if (r == -2 || s->zfg_fail >= 3) zfg_drop(s, "failed");  /* for now, or it worked before */
        else { zfg_close(s->zfg); s->zfg = NULL; }
    }
    double busy = r > 0 && s->async ? zfg_busy(s->zfg) : 0;
    if (busy > ZFG_END_S) zfg_drop(s, "hangs");
    return busy > ZFG_FAIL_S ? -5 : r;
}

static float hybrid_weight(struct sharpen *s)
{
    float hyb = s->zfg_hybw;
    if (hyb < 0) { const char *e = getenv("APKLAYER_FRAMEGEN_HYBRID"); hyb = e && *e ? (float)atof(e) : zfg_device(s->zfg) == 1 ? 0.5f : 0.0f; hyb = hyb < 0 ? 0 : hyb > 1 ? 1 : hyb; s->zfg_hybw = hyb; }
    return hyb;
}

/* the two halves of the setup side by side (framegen_prepare): ZeroFG's device and engine on its thread, the motion pass's programs here; the first picture made them one
 * after the other. o: a buffer of ours */
static void both_start(struct sharpen *s, int b, const struct slot *o, int src_slots)
{
    struct zfg_buf probe = slot_zbuf(o);
    int w, h;
    uint32_t fourcc = zfg_source(s, b, src_slots, &w, &h);
    if (feather_ready(s) || s->zfg_tried || probe.fd < 0) return;
    s->zfg_tried = 1;
    s->zfg = zfg_start(&probe, w, h, fourcc);
    if (zfg_device(s->zfg) < 0 || hybrid_weight(s) > 0) flow_ensure(s);  /* no ZeroFG: our motion pass alone */
}

/* Frame generation by ZeroFG (sharpen_zfg.h) into slot o (an output slot, or gmid): the pictures are the app's buffers or (src_slots) the filter's output slots, whose GL work it waits
 * for. Its sync fd becomes s->fence (the async callers hand it on; a plain call waits for it). 0, or -1: our motion pass draws it (ZeroFG declined; three
 * failures in a row switch ZeroFG off for this window, and it is started again after 30 s, then ever later); -3: later; -4: it hangs */
static int zfg_impl(struct sharpen *s, int a, int b, float t, struct slot *o, int src_slots)
{
    struct zfg_buf za = src_slots ? slot_buf(s, a) : s->zin[a], zb = src_slots ? slot_buf(s, b) : s->zin[b], zo = slot_zbuf(o);
    int gl = src_slots, da = 0, db = 0;
    double busy = s->async ? zfg_busy(s->zfg) : 0;
    if (busy > 0) return busy < ZFG_HANG_S ? -3 : -4;  /* pictures drawn ahead fill its contexts: later, never a wait on the main thread */
    /* an app buffer of no explicit modifier, or with metadata planes (fd -1: ZeroFG takes one plane), goes through a copy of ours */
    if (!src_slots && (za.modifier == 0x00ffffffffffffffull || zb.modifier == 0x00ffffffffffffffull || za.fd < 0 || zb.fd < 0)) {
        /* at the app's own size: ZeroFG works on the game's pixels, the blit into the slot scales (a render scale below 100 %: fewer pixels) */
        if (!s->in[a].tex || !s->in[b].tex || (da = zfg_stage(s, a, s->fg_ida, s->in[a].w, s->in[a].h, &za)) < 0 || (db = zfg_stage(s, b, s->fg_idb, s->in[b].w, s->in[b].h, &zb)) < 0) return -1;
        gl = da || db;  /* a copy made for an earlier picture: that one's submission waited for it */
    }
    /* APKLAYER_FRAMEGEN_HYBRID: the weight of our motion pass's picture averaged into ZeroFG's (0 off). Default 0.5 on a dedicated GPU, our
     * pass in its light form (sharpen_flow.c), off on an integrated one (our pass alone takes ~3 ms on mp100's Vega 8, its budget is 3.3) */
    float hyb = hybrid_weight(s);
    static float amt_env = -2;  /* APKLAYER_FRAMEGEN_ZFG_SHARP=0..1: CAS on the generated picture. Default 0, none (owner, 2026-12-22): without the hybrid the pass is skipped and ZeroFG
                                  * draws into the slot itself. 0.6 (0.5 with the hybrid) was the default before: 0.95-0.98 of the real frames' detail */
    if (amt_env < -1) { const char *e = getenv("APKLAYER_FRAMEGEN_ZFG_SHARP"); amt_env = e && *e ? (float)atof(e) : -1; }
    float amt = amt_env > 0 ? (amt_env > 1 ? 1 : amt_env) : 0.0f;
    int cas = (amt > 0 || hyb > 0) && s->zcas_prog && s->create_sync && s->wait_sync && za.w == zb.w && za.h == zb.h;
    if (cas && !s->fg_chain) mid_next(s);
    struct slot *zm = &s->zmid[s->mid];
    int direct = cas && hyb <= 0 && zfg_sharpens(s->zfg, &zo);  /* apklayer patch: ZeroFG sharpens into the slot itself: no zmid, no blit, no GL pass */
    if (direct) cas = 0;
    if (cas && (!zm->bo || zm->w != za.w || zm->h != za.h)) {
        /* one of the modifiers ZeroFG's compute writes, where there is one (NVIDIA's compressed ones are not): no copy into zmid. Else any: a compositor that lists
         * only compressed ones and LINEAR leaves LINEAR here, which NVIDIA cannot draw to */
        uint64_t all[64], can[64];
        int n = s->accept_n, m = 0;
        memcpy(all, s->accept, sizeof all);
        for (int i = 0; i < n; i++) if (zfg_writes(s->zfg, DRM_FORMAT_XRGB8888, all[i])) can[m++] = all[i];
        if (m > 0) { memcpy(s->accept, can, (size_t)m * sizeof can[0]); s->accept_n = m; }
        int made = sh_slot_make(s, zm, za.w, za.h);
        memcpy(s->accept, all, sizeof all); s->accept_n = n;
        if (made < 0 && m > 0) { sh_slot_free(s, zm); made = sh_slot_make(s, zm, za.w, za.h); }
        if (made < 0) { sh_slot_free(s, zm); cas = 0; }
        else s->zmid_new[s->mid] = 1;
    }
    struct zfg_buf zk = zo;  /* where ZeroFG's picture goes: zmid, then FS_ZCAS into slot k */
    if (cas) zk = (struct zfg_buf){ zm->fd, DRM_FORMAT_XRGB8888, zm->w, zm->h, zm->stride, gbm_bo_get_offset(zm->bo, 0), zm->modifier };
    if (za.fd < 0 || zb.fd < 0 || zk.fd < 0) return -1;
    int wait = -1;
    if (gl) {  /* the filter drew those slots with GL, or the copies above: a native fence after that work, else all of it finished here */
        EGLSyncKHR sy = s->create_sync && s->dup_fence ? s->create_sync(s->dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, NULL) : EGL_NO_SYNC_KHR;
        if (sy != EGL_NO_SYNC_KHR) { glFlush(); wait = s->dup_fence(s->dpy, sy); s->destroy_sync(s->dpy, sy); }
        if (wait < 0) glFinish();
    } else if (cas || s->fg_chain) wait = zrd_wait(s);  /* GL may still read zmid or gmid for the picture before */
    int fence = -1;
    if (zfg_draw(s->zfg, &za, &zb, s->fg_ida >= 0 ? (uint64_t)s->fg_ida + 1 : 0, s->fg_idb >= 0 ? (uint64_t)s->fg_idb + 1 : 0, t, &zk, direct ? amt : 0.0f, wait, &fence) < 0) {
        if (da > 0) s->zst_id[a] = -2;  /* no submission waited for the copies: made again */
        if (db > 0) s->zst_id[b] = -2;
        if (++s->zfg_fail >= 3) zfg_drop(s, "failed 3 times in a row");
        return -1;
    }
    s->zfg_fail = 0;
    int ours = 0;  /* the hybrid's other half, drawn by GL while ZeroFG's Vulkan work runs */
    if (cas && hyb > 0 && flow_ensure(s) && ((s->omid.bo && s->omid.w == o->w && s->omid.h == o->h) || (sh_slot_free(s, &s->omid), sh_slot_make(s, &s->omid, o->w, o->h) == 0))) {
        static float ag = -1;
        if (ag < 0) { const char *e = getenv("APKLAYER_FRAMEGEN_ANTIGHOST"); ag = e && *e ? (float)atof(e) : 1.0f; ag = ag < 0 ? 0 : ag > 1 ? 1 : ag; }
        int cr = amt <= 0 && s->fg_sharp && (src_slots || (s->in[a].w == o->w && s->in[a].h == o->h && s->in[b].w == o->w && s->in[b].h == o->h));  /* nothing sharpens after: sharp samples (+0.03 ms on an RTX 5060 Ti, detail 0.75 -> 0.79) */
        if (!s->fg_untimed) gt_begin(&s->fg_time);
        ours = sflow_draw(s->flow, sh_rt_ensure, !src_slots, src_slots ? s->out[a].tex : s->in[a].tex, src_slots ? s->out[b].tex : s->in[b].tex, s->fg_ida, s->fg_idb, t, ag, cr ? -2 : -1,  /* light */
                          o->w, o->h, s->omid.fbo) == 0;
        if (ours) sflow_objects(s->flow, sh_rt_ensure, !src_slots, src_slots ? s->out[a].tex : s->in[a].tex, src_slots ? s->out[b].tex : s->in[b].tex, s->fg_ida, s->fg_idb, t, o->w, o->h, 0, 0, 0, s->fg_window_only);
        gt_end(&s->fg_time);  /* the GL timer holds our pass alone (not the wait for ZeroFG below): framegen_gpu_us adds it to ZeroFG's time */
        if (s->fg_untimed) glFlush();  /* as gt_end does: our pass runs beside ZeroFG's work, not after the wait below */
        s->zfg_hyb = 1;
        glBindBuffer(GL_ARRAY_BUFFER, s->vbo);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
        glDisable(GL_BLEND);
    }
    if (cas) {  /* GL waits for ZeroFG's work on the GPU (its sync fd as an EGL native fence), then sharpens zmid into slot k */
        if (fence >= 0) {
            const EGLint at[] = { EGL_SYNC_NATIVE_FENCE_FD_ANDROID, fence, EGL_NONE };
            EGLSyncKHR sy = s->create_sync(s->dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, at);  /* owns the fd now */
            if (sy == EGL_NO_SYNC_KHR) { struct pollfd p = { fence, POLLIN, 0 }; poll(&p, 1, 1000); close(fence); }
            else { s->wait_sync(s->dpy, sy, 0); s->destroy_sync(s->dpy, sy); }
        }
        /* apklayer patch: the first draw from a new zmid reads ZeroFG's picture only after a glFinish (NVIDIA, RTX 5060 Ti: without it about half the
         * first pictures came out black, also with ZeroFG's fence waited for on the CPU; every later picture was right). Once per zmid: no stall per picture */
        if (s->zmid_new[s->mid]) { gl_finish(s); s->zmid_new[s->mid] = 0; }
        glBindFramebuffer(GL_FRAMEBUFFER, o->fbo);
        glViewport(0, 0, o->w, o->h);
        glUseProgram(s->zcas_prog);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, ours ? s->omid.tex : zm->tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glUniform1i(glGetUniformLocation(s->zcas_prog, "tex2"), 1);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, ours ? sflow_static(s->flow, s->fg_ida, s->fg_idb) : 0);
        glUniform1i(glGetUniformLocation(s->zcas_prog, "sm"), 2);
        GLuint ht[3] = { 0, 0, 0 };  /* HUD pixels kept out of the picture's moving part: the mask of the pair before, this pair's motion, the camera's */
        if (ours) { ht[0] = sflow_static_before(s->flow, s->fg_ida); sflow_motion(s->flow, s->fg_ida, s->fg_idb, &ht[1], &ht[2]); }
        static const char *const hn[3] = { "sp", "mv", "gmv" };
        for (int i = 0; i < 3; i++) { glActiveTexture(GL_TEXTURE3 + i); glBindTexture(GL_TEXTURE_2D, ht[i]); glUniform1i(glGetUniformLocation(s->zcas_prog, hn[i]), 3 + i); }
        glUniform1f(glGetUniformLocation(s->zcas_prog, "hist"), ht[0] ? 1.0f : 0.0f);
        glUniform1f(glGetUniformLocation(s->zcas_prog, "t"), t);
        glActiveTexture(GL_TEXTURE6);
        glBindTexture(GL_TEXTURE_2D, ours ? sflow_cut(s->flow, s->fg_ida, s->fg_idb) : 0);
        glUniform1i(glGetUniformLocation(s->zcas_prog, "ct"), 6);
        float hs[2] = { 1, 1 };
        glActiveTexture(GL_TEXTURE7);
        glBindTexture(GL_TEXTURE_2D, ht[0] ? sflow_hud_cells(s->flow, s->fg_ida, s->fg_idb, &hs[0], &hs[1]) : 0);
        glUniform1i(glGetUniformLocation(s->zcas_prog, "hc"), 7);
        glUniform2f(glGetUniformLocation(s->zcas_prog, "hs"), hs[0], hs[1]);
        glUniform2f(glGetUniformLocation(s->zcas_prog, "px2"), 1.0f / (float)o->w, 1.0f / (float)o->h);
        glUniform1f(glGetUniformLocation(s->zcas_prog, "w2"), ours ? hyb : 0.0f);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, zm->tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glUniform1i(glGetUniformLocation(s->zcas_prog, "tex"), 0);
        glUniform2f(glGetUniformLocation(s->zcas_prog, "px"), 1.0f / (float)zm->w, 1.0f / (float)zm->h);
        glUniform1f(glGetUniformLocation(s->zcas_prog, "amt"), amt);
        sh_draw();
        if (ours) sflow_objects(s->flow, sh_rt_ensure, !src_slots, src_slots ? s->out[a].tex : s->in[a].tex, src_slots ? s->out[b].tex : s->in[b].tex, s->fg_ida, s->fg_idb, t, o->w, o->h, o->fbo, zm->tex, s->omid.tex, s->fg_window_only);
        fg_end(s);  /* s->fence for the async callers, else waited for */
        if (!s->fg_chain) zrd_keep(s);
        return 0;
    }
    if (s->async) s->fence = fence;
    else if (fence >= 0) { struct pollfd p = { fence, POLLIN, 0 }; poll(&p, 1, 1000); close(fence); }
    return 0;
}
#endif


/* Frame generation (apklayer patch): a straight blend mix(in[a], in[b], t) into an output slot, t clamped to 0..1 (0 = a, 1 = b). A single fullscreen-triangle
 * pass with FS_MIX, modelled on render_impl's shrink branch (no filter/AA/neural/budget).  Returns the same
 * 0/-1/-2 contract as render_impl. */
static int framegen_impl(struct sharpen *s, int a, int b, float t, int ow, int oh, int *slot, int *fresh, int src_slots)
{
    if (src_slots) {  /* a and b are output slots (filtered pictures at the output size), held by the caller */
        if (!s || !s->ready || !s->mix2d_prog || a < 0 || a >= SLOTS || b < 0 || b >= SLOTS || !s->out[a].fbo || !s->out[b].fbo ||
            s->out[a].w != ow || s->out[a].h != oh || s->out[b].w != ow || s->out[b].h != oh)
            return -1;
    }
    if (!src_slots && (!s || !s->ready || !s->mix_prog || a < 0 || a >= BUFS || b < 0 || b >= BUFS ||
        !s->in[a].image || !s->in[b].image || ow <= 0 || oh <= 0))
        return -1;
    eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, s->ctx);
    int k = sh_pick_slot(s, ow, oh, fresh);
    if (k < 0) return k;
    struct slot *o = &s->out[k];
    int rc = fg_into(s, a, b, t, o, ow, oh, src_slots);
    if (rc < 0) return rc;
    o->busy = 1;
    o->used = ++s->tick;
    s->last = k;
    *slot = k;
    return 0;
}

/* the picture of a and b at t drawn into slot o (ow x oh), ended by sh_gpu_end (s->fence for the async callers): 0, -1 nothing drawn, -3 ZeroFG busy */
static int fg_into(struct sharpen *s, int a, int b, float t, struct slot *o, int ow, int oh, int src_slots)
{
    glBindBuffer(GL_ARRAY_BUFFER, s->vbo);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glDisable(GL_BLEND);
    glBindFramebuffer(GL_FRAMEBUFFER, o->fbo);
    glViewport(0, 0, ow, oh);
    static float ag = -1;
    if (ag < 0) { const char *e = getenv("APKLAYER_FRAMEGEN_ANTIGHOST"); ag = e && *e ? (float)atof(e) : 1.0f; ag = ag < 0 ? 0 : ag > 1 ? 1 : ag; }
#ifdef HAVE_SHARPEN_ZFG
    int zw = feather_ready(s) ? -1 : zfg_want(s, b, o, src_slots);
    if (zw == -5) return -1;
    int lit = s->fg_light && zw > 0 && s->zfg_hyb && s->flow;  /* framegen_set_light: the hybrid's own half of the picture, its programs and this pair's motion are there */
    s->fg_lit = lit;
    int zr = zw > 0 && !lit && a != b && t > 0.0f && t < 1.0f ? zfg_impl(s, a, b, t, o, src_slots) : -1;
    if ((zw == 0 && s->zfg_fail < 3) || zr == -4) t = t < 0.5f ? 0.0f : 1.0f;  /* the engine is still being made (made again after failures: our motion pass goes on), or its GPU work hangs: the nearer real frame */
    if (zr == -3) return -3;  /* ZeroFG busy with pictures drawn ahead: the caller draws this one later */
    if (zr == 0) return 0;
#endif
    if (!s->fg_untimed) gt_begin(&s->fg_time);  /* our own passes only (ZeroFG has its timestamps): a query around them cost each ZeroFG picture two GL submissions. Ended by fg_end */
    int sharp = s->fg_sharp && (src_slots || (s->in[a].w == ow && s->in[a].h == oh && s->in[b].w == ow && s->in[b].h == oh));  /* the sharp samples work on the source's texels */
#ifdef HAVE_SHARPEN_ZFG
    if (lit) sharp = sharp ? -4 : -3;
#endif
    int mid = a != b && t > 0.0f && t < 1.0f;
    if (mid && feather_ready(s) && sfeather_draw(s->feather, !src_slots, src_slots ? s->out[a].tex : s->in[a].tex, src_slots ? s->out[b].tex : s->in[b].tex, s->fg_ida, s->fg_idb, t, ow, oh, o->fbo) == 0) {
        fg_end(s);
        return 0;
    }
    if (mid && flow_ensure(s) &&
        sflow_draw(s->flow, sh_rt_ensure, !src_slots, src_slots ? s->out[a].tex : s->in[a].tex, src_slots ? s->out[b].tex : s->in[b].tex, s->fg_ida, s->fg_idb, t, ag, sharp, ow, oh, o->fbo) == 0) {
        fg_end(s);
        return 0;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, o->fbo);
    glViewport(0, 0, ow, oh);
    GLuint prog = src_slots ? s->mix2d_prog : s->mix_prog;
    GLenum target = src_slots ? GL_TEXTURE_2D : GL_TEXTURE_EXTERNAL_OES;
    glUseProgram(prog);
    for (int u = 0; u < 2; u++) {
        glActiveTexture(GL_TEXTURE0 + u);
        glBindTexture(target, src_slots ? s->out[u ? b : a].tex : s->in[u ? b : a].tex);
    }
    glUniform1i(glGetUniformLocation(prog, "texA"), 0);
    glUniform1i(glGetUniformLocation(prog, "texB"), 1);
    glActiveTexture(GL_TEXTURE0);
    glUniform1f(glGetUniformLocation(prog, "t"), t < 0 ? 0 : t > 1 ? 1 : t);
    glUniform1f(glGetUniformLocation(prog, "ag"), ag);
    sh_draw();
    fg_end(s);  /* waited for, or a native fence in s->fence for the async wrapper */
    return 0;
}
int framegen_render(struct sharpen *s, int a, int b, float t, int ow, int oh, int *slot, int *fresh)
{
    int rc = -1;
    if (!s) return -1;
    LOCKED(s, (rc = framegen_impl(s, a, b, t, ow, oh, slot, fresh, 0), gt_end(&s->fg_time)));  /* LOCKED releases the context: the end inside it */
    return rc;
}

static int framegen_async(struct sharpen *s, int a, int b, float t, int ow, int oh, int *slot, int *fresh, int *fence, int src_slots)
{
    int rc = -1;
    *fence = -1;
    if (!s) return -1;
    /* slot blends (apklayer patch): never wait for the neural pass, which holds the lock for its whole run on its own thread: -3, the caller shows the
     * picture it has once more this refresh */
    if (src_slots) { if (pthread_mutex_trylock(&s->lock) != 0) return -3; }
    else pthread_mutex_lock(&s->lock);
    s->async = 1;
    s->fence = -1;
    LOCKED(s, (rc = framegen_impl(s, a, b, t, ow, oh, slot, fresh, src_slots), gt_end(&s->fg_time)));
    rc = sh_drawn(s, rc, slot);
    s->async = 0;
    if (rc == 0) *fence = s->fence;
    else if (s->fence >= 0) close(s->fence);
    s->fence = -1;
    pthread_mutex_unlock(&s->lock);
    return rc;
}

static double fg_gpu_us(struct sharpen *s)
{
#ifdef HAVE_SHARPEN_ZFG
    if (s && s->zfg && !feather_on(s) && !s->fg_lit && zfg_name(s->zfg)[0]) {  /* (no name yet: still being made) ZeroFG's own timestamps (its work is on its Vulkan queue); the hybrid's: plus our pass's GL time (zfg_impl) */
        double g = gt_take(&s->fg_time), z = zfg_gpu_us(s->zfg);
        return s->zfg_hyb && g > 0 && z >= 0 ? z + g : z;
    }
#endif
    return s ? gt_take(&s->fg_time) : -1;
}

double framegen_gpu_us(struct sharpen *s)
{
    if (!s) return -1;
    double g = fg_gpu_us(s), u = gt_take(&s->up_time);  /* at the game's size: plus the filter's upscale of the picture (a real frame: that alone) */
    return g >= 0 && u >= 0 ? g + u : g >= 0 ? g : u;
}

/* the pictures frame generation works in go back (the free output slots, the intermediate and staging copies, ZeroFG's working memory; off: its Vulkan
 * device too): all made again by the next draw. -1: the neural pass holds the instance, nothing done (never waited for) */
int framegen_release(struct sharpen *s, int off)
{
    if (!s || pthread_mutex_trylock(&s->lock) != 0) return -1;
    if (s->ready) {
        eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, s->ctx);
#ifdef HAVE_SHARPEN_ZFG
        if (!off) zfg_release(s->zfg);
        else if (s->zfg) { zfg_close(s->zfg); s->zfg = NULL; s->zfg_tried = 0; }
        for (int i = 0; i < MIDS; i++) if (s->zmid[i].bo) sh_slot_free(s, &s->zmid[i]);
        if (s->omid.bo) sh_slot_free(s, &s->omid);
        for (int i = 0; i < BUFS; i++) if (s->zst[i].bo) { sh_slot_free(s, &s->zst[i]); s->zst_id[i] = -2; }
#endif
        for (int i = 0; i < MIDS; i++) if (s->gmid[i].bo) sh_slot_free(s, &s->gmid[i]);
        sflow_trim(s->flow);
        sfeather_trim(s->feather);
        for (int i = 0; i < SLOTS; i++) if (!s->out[i].busy && s->out[i].bo) sh_slot_trim(s, i);
        glFlush();
        eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
    pthread_mutex_unlock(&s->lock);
    return 0;
}

void framegen_set_pair(struct sharpen *s, long long a, long long b) { if (s) { s->fg_ida = a; s->fg_idb = b; } }
int framegen_trace_ends(struct sharpen *s, long long *submitted, long long *ended)
{
    s->ends.on = 1;
    if (!s->ends.n_out) return 0;
    *submitted = s->ends.out_sub[--s->ends.n_out];
    *ended = s->ends.out_end[s->ends.n_out];
    return 1;
}
void framegen_set_window_only(struct sharpen *s, int on) { if (s) s->fg_window_only = on; }
int framegen_set_light(struct sharpen *s, int on)
{
#ifdef HAVE_SHARPEN_ZFG
    if (s) { s->fg_light = on; return s->zfg && s->zfg_hyb && !feather_on(s); }
#endif
    (void)s; (void)on;
    return 0;
}
void framegen_set_timed(struct sharpen *s, int on) { if (s) s->fg_untimed = !on; }
void framegen_set_sharp(struct sharpen *s, int on) { if (s) s->fg_sharp = on; }

int framegen_render_async(struct sharpen *s, int a, int b, float t, int ow, int oh, int *slot, int *fresh, int *fence)
{
    return framegen_async(s, a, b, t, ow, oh, slot, fresh, fence, 0);
}

int framegen_slots_render_async(struct sharpen *s, int a, int b, float t, int ow, int oh, int *slot, int *fresh, int *fence)
{
    *fence = -1;
    return framegen_async(s, a, b, t, ow, oh, slot, fresh, fence, 1);
}
/* SGSR 1 on frame generation's picture (or a real frame) at the game's size, into output slot o (ow x oh). The source is an app buffer (external) or gmid (2D),
 * sampled as the filter samples the app's buffer (bilinear, clamped): the same pixels as filtering a frame. */
void sh_up_pass(struct sharpen *s, GLenum tgt, GLuint tex, int sw, int sh, struct slot *o, int ow, int oh, float sharp)
{
    GLuint prog = tgt != GL_TEXTURE_2D ? s->fast_prog : s->fast31_prog ? s->fast31_prog : s->fast2d_prog;
    glBindBuffer(GL_ARRAY_BUFFER, s->vbo);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glDisable(GL_BLEND);
    glBindFramebuffer(GL_FRAMEBUFFER, o->fbo);
    sh_discard(s);
    glViewport(0, 0, ow, oh);
    glUseProgram(prog);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(tgt, tex);
    if (tgt == GL_TEXTURE_2D) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    glUniform1i(glGetUniformLocation(prog, "tex"), 0);
    glUniform2f(glGetUniformLocation(prog, "src"), (float)sw, (float)sh);
    glUniform1f(glGetUniformLocation(prog, "sharp"), sh_sgsr_sharpness(sharp));
    sh_draw();
}

/* GL waits on the GPU for the picture's end (ZeroFG's sync fd, or GL's own fence: s->fence, taken) */
static void gl_wait_fence(struct sharpen *s)
{
    if (s->fence < 0) return;
    const EGLint at[] = { EGL_SYNC_NATIVE_FENCE_FD_ANDROID, s->fence, EGL_NONE };
    EGLSyncKHR sy = s->create_sync && s->wait_sync ? s->create_sync(s->dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, at) : EGL_NO_SYNC_KHR;  /* owns the fd now */
    if (sy == EGL_NO_SYNC_KHR) { struct pollfd p = { s->fence, POLLIN, 0 }; while (poll(&p, 1, 1000) < 0 && errno == EINTR) {} close(s->fence); }
    else { s->wait_sync(s->dpy, sy, 0); s->destroy_sync(s->dpy, sy); }
    s->fence = -1;
}

/* framegen_up_render_async's work, the context current: 0 with the slot, -1, -2 (all output slots held), -3 (ZeroFG's contexts full) */
static int up_impl(struct sharpen *s, int a, int b, float t, int ow, int oh, float sharp, int *slot, int *fresh)
{
    if (!s || !s->ready || a < 0 || a >= BUFS || b < 0 || b >= BUFS || !s->in[a].image || !s->in[b].image || ow <= 0 || oh <= 0 || !s->mix_prog) return -1;
    int gw = s->in[a].w, gh = s->in[a].h;
    if (s->in[b].w != gw || s->in[b].h != gh) return -1;
    eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, s->ctx);
    sh_up_sync(s);
    if (!s->fast_prog || !s->fast2d_prog) return -1;
    int k = sh_pick_slot(s, ow, oh, fresh);
    if (k < 0) return k;
    struct slot *o = &s->out[k];
    sharp = sharp < 0 ? 0 : sharp > 1 ? 1 : sharp;
    int made = a != b && t > 0.0f && t < 1.0f;
    if (!made) {  /* a real frame: the filter on the app's buffer itself, as the filter alone draws it */
        if (!s->fg_untimed) gt_begin(&s->up_time);
        int buf = t <= 0.0f && a != b ? a : b, plain = sh_fast_bind(s, buf) != s->fast_prog;
        sh_up_pass(s, plain ? GL_TEXTURE_2D : GL_TEXTURE_EXTERNAL_OES, plain ? s->in[buf].tex2d : s->in[buf].tex, gw, gh, o, ow, oh, sharp);
        gt_stop(&s->up_time);
    } else {
#ifdef HAVE_SHARPEN_ZFG
        mid_next(s);
#endif
        struct slot *g = &s->gmid[s->mid];
        int fresh_g = !g->bo || g->w != gw || g->h != gh;
        if (fresh_g && (sh_slot_free(s, g), sh_slot_make(s, g, gw, gh) < 0)) { sh_slot_free(s, g); return -1; }
        s->fg_chain = 1;
        int rc = fg_into(s, a, b, t, g, gw, gh, 0);  /* the picture at the game's size (ZeroFG, our motion pass or the blend), its end in s->fence */
        s->fg_chain = 0;
        gt_end(&s->fg_time);
        if (rc < 0) { if (s->fence >= 0) close(s->fence); s->fence = -1; return rc; }
        gl_wait_fence(s);
        if (fresh_g) gl_finish(s);  /* as zmid's first read (zfg_impl): ZeroFG may have written gmid itself */
        if (!s->fg_untimed) gt_begin(&s->up_time);
        sh_up_pass(s, GL_TEXTURE_2D, g->tex, gw, gh, o, ow, oh, sharp);  /* gmid is written again only after this read: GL keeps the order, ZeroFG waits (fg_chain) */
        gt_stop(&s->up_time);
    }
    sh_gpu_end(s);  /* waited for, or s->fence for the async caller */
#ifdef HAVE_SHARPEN_ZFG
    if (made) zrd_keep(s);
#endif
    o->busy = 1;
    o->used = ++s->tick;
    s->last = k;
    *slot = k;
    return 0;
}

int framegen_up_render_async(struct sharpen *s, int a, int b, float t, int ow, int oh, float sharp, int *slot, int *fresh, int *fence)
{
    int rc = -1;
    *fence = -1;
    if (!s) return -1;
    pthread_mutex_lock(&s->lock);
    s->async = 1;
    s->fence = -1;
    LOCKED(s, rc = up_impl(s, a, b, t, ow, oh, sharp, slot, fresh));
    rc = sh_drawn(s, rc, slot);
    s->async = 0;
    if (rc == 0) *fence = s->fence;
    else if (s->fence >= 0) close(s->fence);
    s->fence = -1;
    pthread_mutex_unlock(&s->lock);
    return rc;
}

/* the picture of a and b at t (a == b: the real frame) as the window's will be drawn: its slot, or below 0. The context is released after it */
static int unseen(struct sharpen *s, int a, int b, float t, enum framegen_how how, int ow, int oh, float sharp)
{
    int k = -1, fresh, rc = -1;
    if (how == FRAMEGEN_UP) LOCKED(s, rc = up_impl(s, a, b, t, ow, oh, sharp, &k, &fresh));
    else LOCKED(s, (rc = framegen_impl(s, a, b, t, ow, oh, &k, &fresh, how == FRAMEGEN_SLOTS), gt_end(&s->fg_time)));
    return rc < 0 ? rc : k;
}

/* Pictures nobody sees from the imported app buffers bufs (n, 2 or more): the driver's work at each buffer's, each output slot's and each program's first draw, and the
 * motion pass's memory for both pairs it keeps. On the main thread that work made the first real pairs take 8 to 40 ms */
void framegen_warm(struct sharpen *s, const int *bufs, int n, enum framegen_how how, int ow, int oh, float sharp)
{
    static int calls;
    long long id = (1LL << 40) + 16LL * __atomic_fetch_add(&calls, 1, __ATOMIC_RELAXED);  /* numbers no frame of the window has */
    int src[BUFS], held[BUFS + 2], nh = 0, fresh, fence = -1;
    if (!s || !s->ready || n < 2) return;
    if (n > BUFS) n = BUFS;
    if (how == FRAMEGEN_SLOTS && n > 3) n = 3;  /* the filter's pictures: framegen holds as many */
    for (int i = 0; i < n; i++) {
        src[i] = bufs[i];
        if (how == FRAMEGEN_SLOTS && sharpen_render(s, bufs[i], ow, oh, sharp, &src[i], &fresh) < 0) { for (int k = 0; k < i; k++) sharpen_slot_release(s, src[k]); return; }
    }
    if (how == FRAMEGEN_SLOTS) { s->nn_ms = 0; s->nn_slow = 0; }  /* the network's first frames say nothing about its pace */
#ifdef HAVE_SHARPEN_ZFG
    LOCKED(s, eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, s->ctx); int k = sh_pick_slot(s, ow, oh, &fresh); if (k >= 0) both_start(s, src[1], &s->out[k], how == FRAMEGEN_SLOTS));
#endif
    for (int i = 0; i <= n; i++) {  /* each pair, the last one going round; then a real frame */
        int a = src[i < n ? i : 0], b = src[(i + 1) % n];
        framegen_set_pair(s, id + i, id + i + 1);
        int k = unseen(s, i < n ? a : b, b, i < n ? 0.5f : 1.0f, how, ow, oh, sharp);
        if (k >= 0 && nh < 4) held[nh++] = k;  /* held to the end: that many slots are made */
        else if (k >= 0) sharpen_slot_release(s, k);
    }
    if (framegen_still_async(s, src[0], src[1], how == FRAMEGEN_SLOTS, &fence) == 0) {
        if (fence >= 0) { struct pollfd p = { fence, POLLIN, 0 }; poll(&p, 1, 1000); close(fence); }
        framegen_still_take(s);
    }
    framegen_set_pair(s, -1, -1);
    while (nh > 0) sharpen_slot_release(s, held[--nh]);
    if (how == FRAMEGEN_SLOTS) for (int i = 0; i < n; i++) sharpen_slot_release(s, src[i]);
}

/* Everything a window's first pictures need, made and used once on the helper thread that prepares the pass (sharpen_win.c), from two imports of the sample buffer:
 * ZeroFG's device and engine, our motion pass's programs, the driver's work at each one's first draw. All of it on the main thread, or beside its GL calls (NVIDIA's
 * driver makes them wait while it compiles), stopped the window and the app for up to 2 s. Nothing here must succeed: what is missing is made by the first picture */
void framegen_prepare(struct sharpen *s, uint32_t fourcc, int w, int h, int n, const int *fds, const uint32_t *strides, const uint32_t *offsets, uint64_t mod,
                      enum framegen_how how, int ow, int oh, float sharp)
{
    static const int two[2] = { 0, 1 };
    if (!s || !s->ready) return;
    if (sharpen_import(s, 0, fourcc, w, h, n, fds, strides, offsets, mod) == 0 && sharpen_import(s, 1, fourcc, w, h, n, fds, strides, offsets, mod) == 0)
        framegen_warm(s, two, 2, how, ow, oh, sharp);
    sharpen_forget(s, 0);
    sharpen_forget(s, 1);
}
