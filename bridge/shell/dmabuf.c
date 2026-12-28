/* Zero-copy window contents (PLAN archive P7.1): dmabufs from apklayer's HWC go to the compositor through zwp_linux_dmabuf_v1. The shell
 * imports each buffer once (first DMABUF_FRAME naming it carries the fds), then shows it by index; the compositor's
 * wl_buffer.release is passed back as DMABUF_RELEASE so the producer knows when it may draw into the buffer again. */
#include <string.h>
#include <time.h>
#include "shell.h"

struct zwp_linux_dmabuf_v1 *dmabuf_mgr;

/* Buffer buf goes back to the app: once for each frame it sent. A size change gives every old buffer back, also those the app has already: it may have drawn the
 * next frame into one and sent it, and took this release for that frame's (the buffer on screen was drawn into) */
void window_dmabuf_release(struct window *w, int buf)
{
    if (buf < 0 || buf >= DBUF_MAX || !(w->dbuf_held & 1u << buf)) return;
    w->dbuf_held &= ~(1u << buf);
    send_msg(w->client, MSG_DMABUF_RELEASE, (int32_t[]){ w->id, buf }, 2);
}

static void dbuf_release(void *data, struct wl_buffer *b)
{
    struct window *w = data;
    for (int i = 0; i < DBUF_MAX; i++)
        if (w->dbufs[i] == b) {
            if (w->plain_buf == i) w->plain_buf = -1;  /* no longer on screen as it is */
            if (!fgwin_holds(w, i)) window_dmabuf_release(w, i);
        }
}
static const struct wl_buffer_listener dbuf_listener = { dbuf_release };

void window_dmabuf_destroy(struct window *w)
{
    fgwin_destroy(w);  /* releases framegen's in-flight slot before the sharpen instance is closed */
    sharpen_win_destroy(w);
    dshm_destroy(w);
    for (int i = 0; i < DBUF_MAX; i++) {
        if (w->dbufs[i]) wl_buffer_destroy(w->dbufs[i]);
        w->dbufs[i] = NULL;
    }
}

/* m: the DMABUF_FRAME payload (see shell.h), fds: its nplanes dmabufs (the caller closes them). */
void window_dmabuf_frame(struct window *w, const int32_t *m, const int *fds, int nfds)
{
    int buf = m[1];
    static unsigned frames;
    static int dbg = -1;
    if (dbg < 0) dbg = getenv("APKLAYER_RUNTIME_DEBUG") != NULL;  /* read once: this runs per frame */
    if (nfds > 0 || dbg) {  /* a buffer import (a window's first frames) always: tests wait for it; every frame with the debug flag */
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        fprintf(stderr, "[shell] t=%ld.%03ld dmabuf frame %u (buffer %d, %dx%d, %d fds, modifier 0x%08x%08x)\n", (long)(ts.tv_sec % 1000), ts.tv_nsec / 1000000, ++frames,
                buf, m[3], m[4], nfds, (uint32_t)m[7], (uint32_t)m[6]);
    }
    if (buf < 0 || buf >= DBUF_MAX) return;
    w->dbuf_held |= 1u << buf;
    if (w->settle) window_task_settle(w);
    sharpen_win_new_frame(w, buf);  /* the render filter gives back the buffers it has drawn */
    if (nfds > 0) {
        if (!dmabuf_mgr) {  /* dmabuf_shm.c: the frames are copied */
            if (dshm_import(w, m, fds[0]) < 0) return;
            if (m[3] > 0 && m[4] > 0 && (m[3] != w->w || m[4] != w->h)) { w->w = m[3]; w->h = m[4]; if (w->configured) window_layout(w); }
            goto pending;
        }
        struct zwp_linux_buffer_params_v1 *p = zwp_linux_dmabuf_v1_create_params(dmabuf_mgr);
        uint64_t modifier = ((uint64_t)(uint32_t)m[7] << 32) | (uint32_t)m[6];
        /* Mutter lists only the implicit modifier for the 8888 formats: an explicit LINEAR it did not advertise makes the import fail (a black window) */
        if (modifier == 0) {
            int ok = 0;
            for (int i = 0; i < dmabuf_linear_n; i++) ok |= dmabuf_linear[i] == (uint32_t)m[2];
            if (!ok) modifier = 0x00ffffffffffffffull;  /* DRM_FORMAT_MOD_INVALID */
        } else if (modifier != 0x00ffffffffffffffull && dmabuf_pairs_n && dmabuf_tracked_format((uint32_t)m[2]) && !dmabuf_compositor_lists((uint32_t)m[2], modifier)) {
            /* a tiled modifier the compositor did not list: create_immed would be a fatal protocol error (every window of the shell gone) */
            fprintf(stderr, "[shell] the compositor does not list fourcc 0x%x modifier 0x%llx: buffer %d not shown\n", (uint32_t)m[2], (unsigned long long)modifier, buf);
            zwp_linux_buffer_params_v1_destroy(p);
            /* the index no longer names what it named before: its later frames (no fds) are released below, never shown as the old buffer */
            if (w->dbufs[buf]) {
                if (w->plain_buf == buf) w->plain_buf = -1;
                sharpen_win_forget(w, buf);
                fgwin_forget(w, buf);
                wl_buffer_destroy(w->dbufs[buf]);
                w->dbufs[buf] = NULL;
            }
            window_dmabuf_release(w, buf);
            return;
        }
        for (int i = 0; i < nfds; i++)
            zwp_linux_buffer_params_v1_add(p, fds[i], i, (uint32_t)m[12 + i], (uint32_t)m[8 + i], (uint32_t)(modifier >> 32), (uint32_t)modifier);
        if (w->dbufs[buf]) wl_buffer_destroy(w->dbufs[buf]);
        if (w->plain_buf == buf) w->plain_buf = -1;  /* the wl_buffer that was on screen: no release comes for it any more */
        if (m[3] > 0 && m[4] > 0 && (m[3] != w->w || m[4] != w->h)) {  /* the display changed size */
            /* the app's other buffers are of the old size and will not be shown again, yet the display sink keeps them acquired until their slots are replaced:
             * with the new buffers that passes its six ("max acquired buffer count reached: 7", the app then waits for ever: PGR going fullscreen). Given back now. */
            for (int i = 0; i < DBUF_MAX; i++) {
                if (i == buf || !w->dbufs[i]) continue;
                if (w->plain_buf == i) w->plain_buf = -1;
                sharpen_win_forget(w, i);  /* the render filter's copy of it too */
                fgwin_forget(w, i);
                wl_buffer_destroy(w->dbufs[i]);
                w->dbufs[i] = NULL;
                window_dmabuf_release(w, i);
            }
            w->w = m[3]; w->h = m[4]; if (w->configured) window_layout(w);
        }
        w->dbufs[buf] = zwp_linux_buffer_params_v1_create_immed(p, m[3], m[4], (uint32_t)m[2], 0);
        zwp_linux_buffer_params_v1_destroy(p);
        wl_buffer_add_listener(w->dbufs[buf], &dbuf_listener, w);
        if (!w->parked) sharpen_win_import(w, buf, m, fds, nfds);  /* the render filter's own import of the same buffer (it may fail: the buffer is shown as it is) */
    }
    if (!w->dbufs[buf] && !(w->dshm && !dmabuf_mgr)) {
        /* an index the shell cannot show (its import was refused, or it was given back at a resize): the producer still holds this frame until a release */
        if (dmabuf_mgr) window_dmabuf_release(w, buf);
        return;
    }
pending:
    if (!w->configured) {  // the first configure has not been acknowledged yet: show it from there
        if (w->pending_dbuf >= 0 && w->pending_dbuf != buf)
            window_dmabuf_release(w, w->pending_dbuf);
        w->pending_dbuf = buf;
        memcpy(w->pending_ddamage, m + 16, sizeof w->pending_ddamage);
        return;
    }
    window_dmabuf_show(w, buf, m + 16);
}

void window_dmabuf_show(struct window *w, int buf, const int32_t *damage)
{
    if (!dmabuf_mgr && w->dshm) { dshm_show(w, buf, damage); return; }  /* without linux-dmabuf only a copied dmabuf frame has its own path; a gralloc buffer (android_wlegl, Lomiri) is attached below */
    fgwin_rate(w, buf);                    /* a game at a whole multiple of the display's rate: its frames go the plain way */
    if (sharpen_win_show(w, buf)) return;  /* the render filter: frame generation, when on, takes its pictures (fgwin_picture) */
    if (fgwin_frame(w, buf)) return;       /* frame generation over the app's own buffers (no filter on this frame) */
    window_dmabuf_attach(w, buf, damage);
}

/* the app's own buffer, as it is */
void window_dmabuf_attach(struct window *w, int buf, const int32_t *damage)
{
    if (buf < 0 || buf >= DBUF_MAX || !w->dbufs[buf]) return;  /* a stale index (a waiting frame of a buffer the app replaced): attaching NULL would unmap the window */
    w->framed = 1;
    w->plain_buf = buf;
    vsync_buffer_commit(w);
    wl_surface_attach(w->surface, w->dbufs[buf], 0, 0);
    surface_damage(w->surface, damage[0], damage[1], damage[2], damage[3]);
    wl_surface_commit(w->surface);
}
