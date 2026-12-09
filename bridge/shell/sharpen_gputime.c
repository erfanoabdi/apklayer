/* GPU timer queries for frame generation (apklayer patch; sharpen_gputime.h). Written here: a few calls of GL_EXT_disjoint_timer_query, nothing to reuse. */
#include "sharpen_gputime.h"
#include <EGL/egl.h>
#include <GLES2/gl2ext.h>
#include <stdio.h>
#include <string.h>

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
        fprintf(stderr, "[sharpen] frame generation: GPU timer queries %s\n", g->state == 1 ? "on" : "unavailable (the guard measures the fence time)");
    }
    if (g->state != 1 || g->active) return;
    collect(g);
    int k = g->head;
    if (g->pending[k]) return;  /* four still in flight: this one goes untimed */
    ((PFNGLBEGINQUERYEXTPROC)g->begin)(GL_TIME_ELAPSED_EXT, g->q[k]);
    g->active = 1;
}

void gt_end(struct gtimer *g)
{
    if (g->state != 1 || !g->active) return;
    ((PFNGLENDQUERYEXTPROC)g->end)(GL_TIME_ELAPSED_EXT);
    glFlush();  /* the end in the command stream now, not with the next picture */
    g->pending[g->head] = 1;
    g->head = (g->head + 1) % 4;
    g->active = 0;
}

double gt_take(struct gtimer *g)
{
    double v = g->last_us;
    g->last_us = -1;
    return v;
}
