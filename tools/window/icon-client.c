// SPDX-License-Identifier: GPL-2.0
/*
 * icon-client: a window whose own icon (xdg-toplevel-icon-v1) is a name in
 * the icon themes, or a picture: red, 128 pixels square. For window-test.py,
 * which builds it in the environment:
 *   icon-client name thunar | icon-client pixels
 * Its app id is one nobody knows, so that the Dock's icon can only come from
 * the window's own. It runs until it is ended.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell-client-protocol.h"
#include "xdg-toplevel-icon-v1-client-protocol.h"

static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct xdg_toplevel_icon_manager_v1 *icons;
static int configured;

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v)
{
	(void)d; (void)v;
	if (!strcmp(iface, wl_compositor_interface.name))
		comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
	else if (!strcmp(iface, wl_shm_interface.name))
		shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	else if (!strcmp(iface, xdg_wm_base_interface.name))
		wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
	else if (!strcmp(iface, xdg_toplevel_icon_manager_v1_interface.name))
		icons = wl_registry_bind(r, name, &xdg_toplevel_icon_manager_v1_interface, 1);
}
static void global_gone(void *d, struct wl_registry *r, uint32_t name) { (void)d; (void)r; (void)name; }
static const struct wl_registry_listener reg = { global, global_gone };

static void ping(void *d, struct xdg_wm_base *b, uint32_t serial) { (void)d; xdg_wm_base_pong(b, serial); }
static const struct xdg_wm_base_listener wm_l = { ping };

static void configure(void *d, struct xdg_surface *s, uint32_t serial)
{
	(void)d;
	xdg_surface_ack_configure(s, serial);
	configured = 1;
}
static const struct xdg_surface_listener xs_l = { configure };

static void top_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *states)
{
	(void)d; (void)t; (void)w; (void)h; (void)states;
}
static void top_close(void *d, struct xdg_toplevel *t) { (void)d; (void)t; exit(0); }
static const struct xdg_toplevel_listener top_l = { top_configure, top_close };

/* SIZE square, every pixel PIXEL (premultiplied ARGB) */
static struct wl_buffer *picture(int size, uint32_t pixel)
{
	size_t n = (size_t)size * (size_t)size * 4;
	int fd = memfd_create("icon-client", MFD_CLOEXEC);
	uint32_t *p;

	if (fd < 0 || ftruncate(fd, (off_t)n))
		exit(1);
	p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (p == MAP_FAILED)
		exit(1);
	for (size_t i = 0; i < n / 4; i++)
		p[i] = pixel;
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)n);
	struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, size, size, size * 4, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	return b;
}

int main(int argc, char **argv)
{
	struct wl_display *d = wl_display_connect(NULL);

	if (argc < 2 || !d)
		return 2;
	wl_registry_add_listener(wl_display_get_registry(d), &reg, NULL);
	wl_display_roundtrip(d);
	if (!comp || !shm || !wm || !icons) {
		fprintf(stderr, "icon-client: no %s\n", !icons ? "xdg_toplevel_icon_manager_v1" : "compositor");
		return 1;
	}
	xdg_wm_base_add_listener(wm, &wm_l, NULL);
	struct wl_surface *s = wl_compositor_create_surface(comp);
	struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm, s);
	xdg_surface_add_listener(xs, &xs_l, NULL);
	struct xdg_toplevel *t = xdg_surface_get_toplevel(xs);
	xdg_toplevel_add_listener(t, &top_l, NULL);
	xdg_toplevel_set_app_id(t, "nobody-knows-this-either");
	xdg_toplevel_set_title(t, "icon-client");

	struct xdg_toplevel_icon_v1 *icon = xdg_toplevel_icon_manager_v1_create_icon(icons);
	if (!strcmp(argv[1], "name") && argc > 2)
		xdg_toplevel_icon_v1_set_name(icon, argv[2]);
	else
		xdg_toplevel_icon_v1_add_buffer(icon, picture(128, 0xffff0000), 1);
	xdg_toplevel_icon_manager_v1_set_icon(icons, t, icon);

	wl_surface_commit(s);
	while (!configured && wl_display_dispatch(d) >= 0)
		;
	wl_surface_attach(s, picture(200, 0xff3060a0), 0, 0);
	wl_surface_damage(s, 0, 0, 200, 200);
	wl_surface_commit(s);
	while (wl_display_dispatch(d) >= 0)
		;
	return 0;
}
