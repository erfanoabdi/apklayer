/* GPU timer queries for frame generation (apklayer patch; sharpen_gputime.h). Written here: a few calls of GL_EXT_disjoint_timer_query, nothing to reuse. */
#include "sharpen_gputime.h"
#include <EGL/egl.h>
#include <GLES2/gl2ext.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void collect(struct gtimer *g)
{
    PFNGLGETQUERYOBJECTUIVEXTPROC get_u = (PFNGLGETQUERYOBJECTUIVEXTPROC)g->get_u;
    PFNGLGETQUERYOBJECTUI64VEXTPROC get_u64 = (PFNGLGETQUERYOBJECTUI64VEXTPROC)g->get_u64;
    GLint disjoint = 0;
    glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);  /* reading it clears it: a disjoint period spoils the queries in flight */
    for (int i = 0; i < 4; i++) {
        if (!g->pending[i]) continue;
        GLuint ok = 0;
        get_u(g->q[i], GL_QUERY_RESULT_AVAILABLE_EXT, &ok);
        if (!ok) continue;
        GLuint64 ns = 0;
        get_u64(g->q[i], GL_QUERY_RESULT_EXT, &ns);
        g->pending[i] = 0;
        if (!disjoint) g->last_us = (double)ns / 1000.0;
    }
}

void gt_begin(struct gtimer *g)
{
    if (g->state == 0) {
        const char *ext = (const char *)glGetString(GL_EXTENSIONS);
        g->state = -1;
        g->last_us = -1;
        if (ext && strstr(ext, "GL_EXT_disjoint_timer_query")) {
            g->gen = (void *)eglGetProcAddress("glGenQueriesEXT");
            g->begin = (void *)eglGetProcAddress("glBeginQueryEXT");
            g->end = (void *)eglGetProcAddress("glEndQueryEXT");
            g->get_u = (void *)eglGetProcAddress("glGetQueryObjectuivEXT");
            g->get_u64 = (void *)eglGetProcAddress("glGetQueryObjectui64vEXT");
            if (g->gen && g->begin && g->end && g->get_u && g->get_u64) { ((PFNGLGENQUERIESEXTPROC)g->gen)(4, g->q); g->state = 1; }
        }
        fprintf(stderr, "[sharpen] GPU timer queries %s\n", g->state == 1 ? "on" : "unavailable (the fence time is measured)");
    }
    if (g->state != 1 || g->active) return;
    collect(g);
    int k = g->head;
    if (g->pending[k]) return;  /* four still in flight: this one goes untimed */
    ((PFNGLBEGINQUERYEXTPROC)g->begin)(GL_TIME_ELAPSED_EXT, g->q[k]);
    g->active = 1;
}

int gt_stop(struct gtimer *g)
{
    if (g->state != 1 || !g->active) return 0;
    ((PFNGLENDQUERYEXTPROC)g->end)(GL_TIME_ELAPSED_EXT);
    g->pending[g->head] = 1;
    g->head = (g->head + 1) % 4;
    g->active = 0;
    return 1;
}

void gt_end(struct gtimer *g)
{
    if (gt_stop(g)) glFlush();  /* the end in the command stream now, not with the next picture */
}

double gt_take(struct gtimer *g)
{
    double v = g->last_us;
    g->last_us = -1;
    return v;
}

void gm_mark(struct gmarks *m, const char *name)
{
    if (m->state == 0) {
        const char *e = getenv("APKLAYER_SHARPEN_PASSTIME"), *ext = (const char *)glGetString(GL_EXTENSIONS);
        m->state = -1;
        if (e && atoi(e) > 0 && ext && strstr(ext, "GL_EXT_disjoint_timer_query")) {
            PFNGLGENQUERIESEXTPROC gen = (PFNGLGENQUERIESEXTPROC)eglGetProcAddress("glGenQueriesEXT");
            m->counter = (void *)eglGetProcAddress("glQueryCounterEXT");
            m->get_u64 = (void *)eglGetProcAddress("glGetQueryObjectui64vEXT");
            if (gen && m->counter && m->get_u64) { gen(GM_MAX, m->q); m->state = 1; m->every = atoi(e); }
        }
    }
    if (m->state != 1) return;
    if (!strcmp(name, "start")) m->n = 0;
    if (m->n >= GM_MAX) return;
    m->name[m->n] = name;
    ((PFNGLQUERYCOUNTEREXTPROC)m->counter)(m->q[m->n++], GL_TIMESTAMP_EXT);
}

void gm_frame(struct gmarks *m)
{
    if (m->state != 1 || m->n < 2) return;
    GLuint64 t[GM_MAX];
    for (int i = 0; i < m->n; i++) ((PFNGLGETQUERYOBJECTUI64VEXTPROC)m->get_u64)(m->q[i], GL_QUERY_RESULT_EXT, &t[i]);
    for (int i = 1; i < m->n; i++) m->sum[i] += (double)(t[i] - t[i - 1]) / 1000.0;
    m->sum[0] += (double)(t[m->n - 1] - t[0]) / 1000.0;
    int n = m->n;
    m->n = 0;
    if (++m->frames < m->every) return;
    char line[512];
    int o = snprintf(line, sizeof line, "[sharpen] passes, GPU us a frame over %d frames: all %.0f", m->frames, m->sum[0] / m->frames);
    for (int i = 1; i < n && o < (int)sizeof line; i++) o += snprintf(line + o, sizeof line - o, ", %s %.0f", m->name[i], m->sum[i] / m->frames);
    fprintf(stderr, "%s\n", line);
    memset(m->sum, 0, sizeof m->sum);
    m->frames = 0;
}

static double mono_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3; }

void ge_mark(struct gends *g)
{
    if (!g->on || g->state < 0) return;
    if (g->state == 0) {
        const char *ext = (const char *)glGetString(GL_EXTENSIONS);
        PFNGLGENQUERIESEXTPROC gen = (PFNGLGENQUERIESEXTPROC)eglGetProcAddress("glGenQueriesEXT");
        g->counter = (void *)eglGetProcAddress("glQueryCounterEXT");
        g->get_u = (void *)eglGetProcAddress("glGetQueryObjectuivEXT");
        g->get_u64 = (void *)eglGetProcAddress("glGetQueryObjectui64vEXT");
        g->state = ext && strstr(ext, "GL_EXT_disjoint_timer_query") && gen && g->counter && g->get_u && g->get_u64 ? 1 : -1;
        if (g->state < 0) return;
        gen(GE_MAX, g->q);
    }
    for (int i = 0; i < GE_MAX; i++) {
        GLuint ok = 0;
        GLuint64 ns = 0;
        if (!g->sub[i]) continue;
        ((PFNGLGETQUERYOBJECTUIVEXTPROC)g->get_u)(g->q[i], GL_QUERY_RESULT_AVAILABLE_EXT, &ok);
        if (!ok) continue;
        ((PFNGLGETQUERYOBJECTUI64VEXTPROC)g->get_u64)(g->q[i], GL_QUERY_RESULT_EXT, &ns);
        if (g->n_out < GE_MAX) { g->out_sub[g->n_out] = g->sub[i]; g->out_end[g->n_out++] = (long long)(ns / 1000); }
        g->sub[i] = 0;
    }
    if (g->sub[g->head]) return;  /* all in flight: this one goes unmarked */
    ((PFNGLQUERYCOUNTEREXTPROC)g->counter)(g->q[g->head], GL_TIMESTAMP_EXT);
    g->sub[g->head] = (long long)mono_us();
    g->head = (g->head + 1) % GE_MAX;
}
