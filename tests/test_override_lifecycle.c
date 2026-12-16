#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <wayland-client.h>

#include "gamescope-swapchain-client-protocol.h"
#include "gamescope-xwayland-client-protocol.h"

struct wl_state {
	struct wl_display *display;
	struct wl_registry *registry;
	struct wl_compositor *compositor;
	struct gamescope_swapchain_factory_v2 *swapchain_factory;
	struct gamescope_xwayland *gamescope_xwayland;
};

static void registry_global(void *data, struct wl_registry *reg, uint32_t name,
                            const char *iface, uint32_t version)
{
	(void)version;
	struct wl_state *st = data;
	if (strcmp(iface, wl_compositor_interface.name) == 0) {
		st->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, 1);
	} else if (strcmp(iface, gamescope_swapchain_factory_v2_interface.name) == 0) {
		st->swapchain_factory = wl_registry_bind(reg, name, &gamescope_swapchain_factory_v2_interface, 1);
	} else if (strcmp(iface, gamescope_xwayland_interface.name) == 0) {
		st->gamescope_xwayland = wl_registry_bind(reg, name, &gamescope_xwayland_interface, 1);
	}
}

static void registry_global_remove(void *data, struct wl_registry *reg, uint32_t name)
{
	(void)data;
	(void)reg;
	(void)name;
}

static const struct wl_registry_listener reg_listener = {
	.global = registry_global,
	.global_remove = registry_global_remove,
};

static uint32_t get_server_id(Display *dpy)
{
	Atom atom = XInternAtom(dpy, "GAMESCOPE_XWAYLAND_SERVER_ID", True);
	if (atom == None)
		return 0;

	Atom actual_type = None;
	int actual_format = 0;
	unsigned long nitems = 0;
	unsigned long bytes_after = 0;
	unsigned char *prop = NULL;
	uint32_t id = 0;

	if (XGetWindowProperty(dpy, DefaultRootWindow(dpy), atom, 0, 1, False,
	                       XA_CARDINAL, &actual_type, &actual_format,
	                       &nitems, &bytes_after, &prop) == Success && prop) {
		if (nitems >= 1 && actual_format == 32)
			id = *(uint32_t *)prop;
		XFree(prop);
	}
	return id;
}

static void tick_keepalive(Display *dpy, Window k, GC gc, int iters)
{
	for (int i = 0; i < iters; i++) {
		XSetForeground(dpy, gc, (i & 1) ? 0x00ff00UL : 0x0000ffUL);
		XFillRectangle(dpy, k, gc, 0, 0, 64, 64);
		XSync(dpy, False);
		usleep(20000);
	}
}

static int run_child(void)
{
	const char *runtime_dir = getenv("XDG_RUNTIME_DIR");
	if (runtime_dir && *runtime_dir) {
		char sentinel[PATH_MAX];
		snprintf(sentinel, sizeof(sentinel), "%s/child-started", runtime_dir);
		int fd = open(sentinel, O_CREAT | O_WRONLY | O_TRUNC, 0600);
		if (fd >= 0)
			close(fd);
	}

	Display *dpy = XOpenDisplay(NULL);
	if (!dpy) {
		fprintf(stderr, "override_lifecycle child: XOpenDisplay failed\n");
		return 1;
	}

	const char *wl_name = getenv("GAMESCOPE_WAYLAND_DISPLAY");
	if (!wl_name || !*wl_name)
		wl_name = getenv("WAYLAND_DISPLAY");

	struct wl_state st = {0};
	st.display = wl_display_connect(wl_name);
	if (!st.display) {
		fprintf(stderr, "override_lifecycle child: wl_display_connect(%s) failed\n",
		        wl_name ? wl_name : "(null)");
		XCloseDisplay(dpy);
		return 1;
	}

	st.registry = wl_display_get_registry(st.display);
	wl_registry_add_listener(st.registry, &reg_listener, &st);
	wl_display_roundtrip(st.display);

	if (!st.compositor || !st.swapchain_factory || !st.gamescope_xwayland) {
		fprintf(stderr,
		        "override_lifecycle child: missing globals (comp=%p sc=%p gxw=%p)\n",
		        (void *)st.compositor, (void *)st.swapchain_factory,
		        (void *)st.gamescope_xwayland);
		wl_registry_destroy(st.registry);
		wl_display_disconnect(st.display);
		XCloseDisplay(dpy);
		return 1;
	}

	Window root = DefaultRootWindow(dpy);
	uint32_t server_id = get_server_id(dpy);

	Window k = XCreateSimpleWindow(dpy, root, 0, 0, 64, 64, 0, 0, 0);
	XMapWindow(dpy, k);
	GC gc = XCreateGC(dpy, k, 0, NULL);
	XSync(dpy, False);
	tick_keepalive(dpy, k, gc, 3);

	for (int iter = 0; iter < 3; iter++) {
		/* 1. reparent_self: ReparentNotify(parent=root) while override is active */
		{
			Window w = XCreateSimpleWindow(dpy, root, 10, 10, 128, 128, 0, 0, 0);
			XMapWindow(dpy, w);
			XSync(dpy, False);
			usleep(30000);

			struct wl_surface *s1 = wl_compositor_create_surface(st.compositor);
			struct gamescope_swapchain *sc1 =
				gamescope_swapchain_factory_v2_create_swapchain(st.swapchain_factory, s1);
			gamescope_swapchain_override_window_content(sc1, server_id, (uint32_t)w);
			wl_display_roundtrip(st.display);

			XReparentWindow(dpy, w, root, 0, 0);
			XSync(dpy, False);
			usleep(50000);

			gamescope_swapchain_destroy(sc1);
			wl_surface_destroy(s1);
			wl_display_roundtrip(st.display);

			XDestroyWindow(dpy, w);
			XSync(dpy, False);
			tick_keepalive(dpy, k, gc, 4);
		}

		/* 2. reparent_child: child reparented to root delivers two ReparentNotify events */
		{
			Window p = XCreateSimpleWindow(dpy, root, 0, 0, 200, 200, 0, 0, 0);
			XMapWindow(dpy, p);
			XSync(dpy, False);
			usleep(30000);

			Window c = XCreateSimpleWindow(dpy, p, 10, 10, 128, 128, 0, 0, 0);
			XMapWindow(dpy, c);
			XSync(dpy, False);
			usleep(30000);

			XReparentWindow(dpy, c, root, 0, 0);
			XSync(dpy, False);
			usleep(50000);

			struct wl_surface *s1 = wl_compositor_create_surface(st.compositor);
			struct gamescope_swapchain *sc1 =
				gamescope_swapchain_factory_v2_create_swapchain(st.swapchain_factory, s1);
			gamescope_swapchain_override_window_content(sc1, server_id, (uint32_t)c);
			wl_display_roundtrip(st.display);

			gamescope_swapchain_destroy(sc1);
			wl_surface_destroy(s1);
			wl_display_roundtrip(st.display);

			XDestroyWindow(dpy, c);
			XDestroyWindow(dpy, p);
			XSync(dpy, False);
			tick_keepalive(dpy, k, gc, 4);
		}

		/* 3. reassign_and_replace: cross-window override move + replacement */
		{
			Window w1 = XCreateSimpleWindow(dpy, root, 10, 10, 128, 128, 0, 0, 0);
			Window w2 = XCreateSimpleWindow(dpy, root, 20, 20, 128, 128, 0, 0, 0);
			XMapWindow(dpy, w1);
			XMapWindow(dpy, w2);
			XSync(dpy, False);
			usleep(30000);

			struct wl_surface *s1 = wl_compositor_create_surface(st.compositor);
			struct wl_surface *s2 = wl_compositor_create_surface(st.compositor);

			gamescope_xwayland_override_window_content(st.gamescope_xwayland, s1, (uint32_t)w1);
			wl_display_roundtrip(st.display);

			gamescope_xwayland_override_window_content(st.gamescope_xwayland, s1, (uint32_t)w2);
			wl_display_roundtrip(st.display);

			gamescope_xwayland_override_window_content(st.gamescope_xwayland, s2, (uint32_t)w1);
			wl_display_roundtrip(st.display);

			wl_surface_destroy(s1);
			wl_surface_destroy(s2);
			wl_display_roundtrip(st.display);

			tick_keepalive(dpy, k, gc, 6);

			XDestroyWindow(dpy, w1);
			XDestroyWindow(dpy, w2);
			XSync(dpy, False);
			tick_keepalive(dpy, k, gc, 4);
		}

		/* 4. destroy_x11_first: XDestroyWindow while override swapchain is still active */
		{
			Window w = XCreateSimpleWindow(dpy, root, 10, 10, 128, 128, 0, 0, 0);
			XMapWindow(dpy, w);
			XSync(dpy, False);
			usleep(30000);

			struct wl_surface *s1 = wl_compositor_create_surface(st.compositor);
			struct gamescope_swapchain *sc1 =
				gamescope_swapchain_factory_v2_create_swapchain(st.swapchain_factory, s1);
			gamescope_swapchain_override_window_content(sc1, server_id, (uint32_t)w);
			wl_display_roundtrip(st.display);

			XDestroyWindow(dpy, w);
			XSync(dpy, False);
			tick_keepalive(dpy, k, gc, 4);

			gamescope_swapchain_destroy(sc1);
			wl_surface_destroy(s1);
			wl_display_roundtrip(st.display);
			tick_keepalive(dpy, k, gc, 4);
		}
	}

	gamescope_xwayland_destroy(st.gamescope_xwayland);
	gamescope_swapchain_factory_v2_destroy(st.swapchain_factory);
	wl_compositor_destroy(st.compositor);
	wl_registry_destroy(st.registry);
	wl_display_disconnect(st.display);

	XFreeGC(dpy, gc);
	XDestroyWindow(dpy, k);
	XCloseDisplay(dpy);

	if (runtime_dir && *runtime_dir) {
		char passed[PATH_MAX];
		snprintf(passed, sizeof(passed), "%s/child-passed", runtime_dir);
		int fd = open(passed, O_CREAT | O_WRONLY | O_TRUNC, 0600);
		if (fd < 0)
			return 1;
		close(fd);
	}
	return 0;
}

static bool env_is_set(const char *name)
{
	const char *val = getenv(name);
	return val && *val && strcmp(val, "0") != 0;
}

int main(int argc, char **argv)
{
	if (argc >= 2 && strcmp(argv[1], "--child") == 0)
		return run_child();

	if (argc < 2) {
		fprintf(stderr, "Usage: %s <gamescope-exe>\n", argv[0]);
		return 1;
	}

	const bool require_headless = env_is_set("GAMESCOPE_TEST_REQUIRE_HEADLESS");
	const char *gamescope_exe = argv[1];

	struct stat st;
	if (stat("/tmp/.X11-unix", &st) != 0 || !S_ISDIR(st.st_mode) ||
	    !(st.st_mode & S_ISVTX) || access("/tmp/.X11-unix", W_OK) != 0) {
		fprintf(stderr,
		        "override_lifecycle: /tmp/.X11-unix unavailable or missing sticky/write permissions\n");
		return require_headless ? 1 : 77;
	}

	char runtime_dir[] = "/tmp/gamescope-override-test-XXXXXX";
	if (!mkdtemp(runtime_dir)) {
		perror("mkdtemp");
		return 1;
	}

	pid_t pid = fork();
	if (pid < 0) {
		perror("fork");
		rmdir(runtime_dir);
		return 1;
	}

	if (pid == 0) {
		unsetenv("WAYLAND_DISPLAY");
		unsetenv("DISPLAY");
		setenv("XDG_RUNTIME_DIR", runtime_dir, 1);
		setenv("GLIBC_TUNABLES", "glibc.malloc.tcache_count=0:glibc.malloc.perturb=170", 0);

		char *const child_argv[] = {
			(char *)gamescope_exe,
			(char *)"--backend",
			(char *)"headless",
			(char *)"--expose-wayland",
			(char *)"--",
			argv[0],
			(char *)"--child",
			NULL,
		};
		execv(gamescope_exe, child_argv);
		perror("execv");
		_exit(127);
	}

	int status = 0;
	while (waitpid(pid, &status, 0) < 0) {
		if (errno != EINTR) {
			perror("waitpid");
			rmdir(runtime_dir);
			return 1;
		}
	}

	char sentinel[PATH_MAX];
	snprintf(sentinel, sizeof(sentinel), "%s/child-started", runtime_dir);
	bool child_started = access(sentinel, F_OK) == 0;
	if (child_started)
		unlink(sentinel);

	char passed[PATH_MAX];
	snprintf(passed, sizeof(passed), "%s/child-passed", runtime_dir);
	bool child_passed = access(passed, F_OK) == 0;
	if (child_passed)
		unlink(passed);

	rmdir(runtime_dir);

	if (WIFSIGNALED(status)) {
		fprintf(stderr, "override_lifecycle: gamescope crashed with signal %d\n",
		        WTERMSIG(status));
		return 1;
	}

	if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
		if (!child_passed) {
			if (!require_headless && !child_started) {
				fprintf(stderr,
				        "override_lifecycle: gamescope exited (0) before child started; skipping\n");
				return 77;
			}
			fprintf(stderr,
			        "override_lifecycle: child did not complete cleanly (child_started=%d)\n",
			        child_started ? 1 : 0);
			return 1;
		}
		return 0;
	}

	if (!require_headless && !child_started) {
		fprintf(stderr,
		        "override_lifecycle: gamescope exited (%d) before child started; skipping\n",
		        WIFEXITED(status) ? WEXITSTATUS(status) : -1);
		return 77;
	}

	fprintf(stderr, "override_lifecycle: gamescope failed (status=%d, child_started=%d)\n",
	        WIFEXITED(status) ? WEXITSTATUS(status) : -1, child_started ? 1 : 0);
	return 1;
}
