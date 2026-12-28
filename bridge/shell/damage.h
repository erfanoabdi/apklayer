/* damage in buffer coordinates; wl_compositor v3 (Lipstick) has only surface coordinates: the whole surface then. Every commit's damage goes
 * through here: wl_surface.damage_buffer on a v3 surface is a protocol error, which ends the shell and every window */
#pragma once

#include <stdint.h>
#include <wayland-client.h>

static inline void surface_damage(struct wl_surface *s, int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (wl_surface_get_version(s) >= WL_SURFACE_DAMAGE_BUFFER_SINCE_VERSION) wl_surface_damage_buffer(s, x, y, w, h);
    else wl_surface_damage(s, 0, 0, INT32_MAX, INT32_MAX);
}
