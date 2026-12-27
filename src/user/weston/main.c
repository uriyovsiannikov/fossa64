#include "config.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/mman.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/opensillicon.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <abi/ioctl.h>
#include <abi/drm.h>
#include <linux/input.h>
#include <libweston/libweston.h>
#include <libweston/backend-headless.h>
#include <libweston/windowed-output-api.h>
#include "libweston-internal.h"
#include "backend.h"
#include "weston.h"
#include "keymap.h"

static struct os_framebuffer_info fb;
static volatile sig_atomic_t stopping;
static int failed, checking, painted;
int demo_client(int check);

int kiosk_shell_init(struct weston_compositor *, int *, char **);
static pid_t panel_pid = -1;

static void compositor_exit(struct weston_compositor *ec)
{
	failed |= ec->exit_code != 0;
	stopping = 1;
}

char *wet_get_libexec_path(const char *name)
{
	/* No on-screen keyboard on the console. */
	return strdup(!strcmp(name, WESTON_SHELL_CLIENT) ? name : "");
}

/* Weston grants the private desktop-shell protocol only to this wl_client.
 * Keep the socketpair separate from the public wayland-0 listener. */
struct wl_client *weston_client_start(struct weston_compositor *ec, const char *path)
{
	int pair[2];
	if (strcmp(path, WESTON_SHELL_CLIENT) ||
	    socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair))
		goto fail;
	pid_t pid = fork();
	if (!pid) {
		char socket_fd[24];
		snprintf(socket_fd, sizeof socket_fd, "%d", pair[1]);
		if (fcntl(pair[1], F_SETFD, 0) || setenv("WAYLAND_SOCKET", socket_fd, 1))
			_exit(126);
		execl("/usr/bin/weston-desktop-shell", WESTON_SHELL_CLIENT, (char *)NULL);
		_exit(127);
	}
	close(pair[1]);
	if (pid > 0) {
		panel_pid = pid;
		struct wl_client *client = wl_client_create(ec->wl_display, pair[0]);
		if (client)
			return client;
	}
	close(pair[0]);
fail:
	failed = stopping = 1;
	return NULL;
}

static void stop(int sig)
{
	stopping = 1;
}

static int logger(const char *fmt, va_list args)
{
	return vfprintf(stderr, fmt, args);
}

struct weston_config *wet_get_config(struct weston_compositor *ec)
{
	return NULL;
}

/* The headless backend emulates completion with a timer. Weston schedules
 * the next repaint one repaint window before the following frame. */
static int finish_delay_ms = 16;
static bool track_frames, waiting_frame;
static uint32_t presented_sequence;
static unsigned retries_left;
static int drm_fd = -1, vblank_fd = -1;
static bool waiting_vblank, vblank_unavailable;
static uint64_t vblank_cookie;

static void stop_vblank(void)
{
	if (vblank_fd >= 0)
		close(vblank_fd);
	vblank_fd = -1;
	waiting_vblank = false;
	vblank_unavailable = true;
}

/* Keep asynchronous notifications separate from PAGE_FLIP completions. */
static bool request_vblank(void)
{
	if (drm_fd < 0 || vblank_unavailable)
		return false;
	if (vblank_fd < 0)
		vblank_fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC | O_NONBLOCK);
	union drm_wait_vblank arg = { .request = {
		.type = _DRM_VBLANK_RELATIVE | _DRM_VBLANK_EVENT,
		.sequence = 1, .signal = ++vblank_cookie
	}};
	if (vblank_fd < 0 || ioctl(vblank_fd, DRM_IOCTL_WAIT_VBLANK, &arg)) {
		stop_vblank();
		return false;
	}
	waiting_vblank = true;
	retries_left = fb.refresh_millihz ?
	    (2000000U + fb.refresh_millihz - 1) / fb.refresh_millihz : 40;
	return true;
}

static void track_present(void)
{
	static bool reported;
	if (request_vblank() || !track_frames)
		return;
	if (ioctl(1, OS_TIOCGFRAME, &presented_sequence) < 0) {
		track_frames = false;
		return;
	}
	if (!reported) {
		fprintf(stderr, "weston: scanout frame counter active\n");
		reported = true;
	}
	waiting_frame = true;
	/* At most two nominal periods of one-millisecond timer retries. */
	retries_left = (2000000U + fb.refresh_millihz - 1) / fb.refresh_millihz;
}

int os_frame_pending(void)
{
	uint32_t current;
	if (waiting_vblank) {
		struct drm_event_vblank event;
		ssize_t n = read(vblank_fd, &event, sizeof(event));
		if (n < 0 && (errno == EAGAIN || errno == EINTR) && retries_left) {
			retries_left--;
			return 1;
		}
		if (n == sizeof(event) && event.base.type == DRM_EVENT_VBLANK &&
		    event.base.length == sizeof(event) && event.user_data == vblank_cookie) {
			static bool reported;
			if (!reported)
				fprintf(stderr, "weston: DRM vblank event sequence %u\n", event.sequence);
			reported = true;
			waiting_vblank = false;
			return 0;
		}
		stop_vblank();
	}
	if (!waiting_frame)
		return 0;
	if (ioctl(1, OS_TIOCGFRAME, &current) < 0) {
		track_frames = false;
	} else if (current == presented_sequence) {
		if (retries_left) {
			retries_left--;
			return 1;
		}
		fprintf(stderr, "weston: frame counter stalled, using timer\n");
		track_frames = false;
	}
	waiting_frame = false;
	return 0;
}

int os_finish_delay_ms(void)
{
	return finish_delay_ms;
}

/* This frontend owns a single output. Pixman draws directly into its
 * persistent system-memory buffer. The descriptor can close after mmap. */
static void *shared_output;
static bool batch_enabled;
static size_t shared_length;
static uint32_t drm_fb, drm_crtc;
static bool flip_complete, first_frame;
static uint64_t flip_cookie;

static void drm_output_release(void)
{
	stop_vblank();
	if (drm_fd >= 0) {
		ioctl(drm_fd, DRM_IOCTL_MODE_RMFB, &drm_fb);
		close(drm_fd);
		drm_fd = -1;
		drm_fb = drm_crtc = 0;
		flip_complete = false;
	}
}

static void *drm_output_alloc(void)
{
	int fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC | O_NONBLOCK);
	if (fd < 0)
		return MAP_FAILED;
	struct drm_get_cap cap = { .capability = DRM_CAP_DUMB_BUFFER };
	struct drm_mode_create_dumb create = {
		.width = fb.width, .height = fb.height, .bpp = 32,
	};
	void *pixels = MAP_FAILED;
	if (!ioctl(fd, DRM_IOCTL_GET_CAP, &cap) && cap.value &&
	    !ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &create)) {
		struct drm_mode_map_dumb map = { .handle = create.handle };
		/* The headless Pixman backend expects tightly packed rows. */
		if (create.pitch == fb.width * 4 &&
		    create.size >= (uint64_t)create.pitch * fb.height &&
		    !ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &map))
			pixels = mmap(NULL, create.size, PROT_READ | PROT_WRITE,
			    MAP_SHARED, fd, map.offset);
		if (pixels != MAP_FAILED) {
			struct drm_mode_fb_cmd2 cmd = {
				.width = create.width, .height = create.height,
				.pixel_format = DRM_FORMAT_XRGB8888,
				.handles = { create.handle }, .pitches = { create.pitch },
			};
			if (!ioctl(fd, DRM_IOCTL_MODE_ADDFB2, &cmd)) {
				vblank_unavailable = false;
				drm_fd = fd;
				drm_fb = cmd.fb_id;
				first_frame = true;
				uint32_t crtc = 0;
				struct drm_mode_card_res res = {
					.count_crtcs = 1, .crtc_id_ptr = (uintptr_t)&crtc
				};
				if (!ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) &&
				    res.count_crtcs == 1)
					drm_crtc = crtc;
			}
		}
		struct drm_gem_close release = { .handle = create.handle };
		ioctl(fd, DRM_IOCTL_GEM_CLOSE, &release);
		if (pixels != MAP_FAILED)
			shared_length = create.size;
	}
	if (drm_fd < 0)
		close(fd);
	return pixels;
}

void *os_output_alloc(size_t bytes)
{
	if (!shared_output && bytes <= 64U * 1024 * 1024 &&
	    bytes == fb.width * fb.height * 4) {
		void *drm = drm_output_alloc();
		if (drm != MAP_FAILED) {
			fprintf(stderr, "weston: DRM dumb buffer active\n");
			shared_output = drm;
			batch_enabled = true;
			return drm;
		}
		int fd = shm_open(SHM_ANON, O_RDWR, 0600);
		if (fd >= 0) {
			void *p = MAP_FAILED;
			if (ftruncate(fd, bytes) == 0)
				p = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
			close(fd);
			if (p != MAP_FAILED) {
				shared_length = bytes;
				shared_output = p;
				batch_enabled = true;
				return p;
			}
		}
	}
	return calloc(1, bytes);
}

void os_output_free(void *pixels)
{
	if (pixels && pixels == shared_output) {
		drm_output_release();
		munmap(pixels, shared_length);
		shared_length = 0;
		shared_output = NULL;
		batch_enabled = false;
	} else {
		free(pixels);
	}
}

/* The current driver queues completion before returning from PAGE_FLIP.
 * Never block the compositor on a missing event or a stale cookie. */
static bool present_flip(void)
{
	struct drm_mode_crtc_page_flip flip = {
		.crtc_id = drm_crtc, .fb_id = drm_fb,
		.flags = DRM_MODE_PAGE_FLIP_EVENT, .user_data = ++flip_cookie,
	};
	if (ioctl(drm_fd, DRM_IOCTL_MODE_PAGE_FLIP, &flip) < 0) {
		drm_crtc = 0;
		return false;
	}
	struct pollfd pfd = { .fd = drm_fd, .events = POLLIN };
	struct drm_event_vblank event;
	if (poll(&pfd, 1, 0) == 1 && (pfd.revents & POLLIN) &&
	    read(drm_fd, &event, sizeof(event)) == sizeof(event) &&
	    event.base.length == sizeof(event) && event.base.type == DRM_EVENT_FLIP_COMPLETE &&
	    event.user_data == flip.user_data && event.crtc_id == drm_crtc) {
		static bool reported;
		if (!reported)
			fprintf(stderr, "weston: DRM flip event sequence %u\n", event.sequence);
		reported = true;
		flip_complete = true;
		waiting_frame = false;
	} else {
		fprintf(stderr, "weston: missing DRM flip event, using damage updates\n");
		drm_crtc = 0;
	}
	/* The ioctl already presented this frame, even on a read error. */
	return true;
}

static int present_shared(uint32_t *pixels, const pixman_box32_t *boxes, int n)
{
	flip_complete = false;
	if (drm_fd >= 0) {
		bool full = first_frame || n > (int)OS_FB_MAX_DAMAGE ||
		    (n == 1 && !boxes[0].x1 && !boxes[0].y1 &&
		    boxes[0].x2 == (int)fb.width && boxes[0].y2 == (int)fb.height);
		first_frame = false;
		if (full && drm_crtc && present_flip())
			return 0;
		struct drm_clip_rect clips[OS_FB_MAX_DAMAGE];
		struct drm_mode_fb_dirty_cmd cmd = { .fb_id = drm_fb };
		if (n <= (int)OS_FB_MAX_DAMAGE) {
			cmd.num_clips = n;
			cmd.clips_ptr = (uintptr_t)clips;
			for (int i = 0; i < n; i++)
				clips[i] = (struct drm_clip_rect){
					boxes[i].x1, boxes[i].y1, boxes[i].x2, boxes[i].y2
				};
		}
		if (!ioctl(drm_fd, DRM_IOCTL_MODE_DIRTYFB, &cmd)) {
			static bool reported;
			if (!reported)
				fprintf(stderr, "weston: DRM DIRTYFB active\n");
			reported = true;
			return 0;
		}
		perror("weston: DRM DIRTYFB");
		drm_output_release();
	}
	struct os_framebuffer_present req = {
		.base = (uintptr_t)pixels, .pitch = fb.width * 4,
	};
	if (n > (int)OS_FB_MAX_DAMAGE) {
		req.count = 1;
		req.damage[0] = (struct os_framebuffer_damage){0, 0, fb.width, fb.height};
	} else {
		req.count = n;
		for (int i = 0; i < n; i++) {
			pixman_box32_t b = boxes[i];
			req.damage[i] = (struct os_framebuffer_damage){
				b.x1, b.y1, b.x2 - b.x1, b.y2 - b.y1,
			};
		}
	}
	return ioctl(1, OS_TIOCPRESENT, &req);
}

int present_frame(uint32_t *pixels, pixman_region32_t *damage)
{
	int n;
	pixman_box32_t *boxes = pixman_region32_rectangles(damage, &n);
	if (n && batch_enabled && pixels == shared_output) {
		if (present_shared(pixels, boxes, n) == 0) {
			if (!flip_complete)
				track_present();
			static bool reported;
			if (!reported) {
				fprintf(stderr, "weston: shared framebuffer active\n");
				reported = true;
			}
			n = 0;
		} else if (errno == ENOTTY || errno == ENOSYS || errno == EOPNOTSUPP) {
			batch_enabled = false;
		} else {
			perror("weston: shared present");
			failed = stopping = 1;
			return -1;
		}
	}
	for (int i = 0; i < n; i++) {
		pixman_box32_t b = boxes[i];
		struct os_framebuffer_rect rect = {
			.source = (uintptr_t)(pixels + b.y1 * fb.width + b.x1),
			.source_pitch = fb.width * 4,
			.x = b.x1, .y = b.y1,
			.width = b.x2 - b.x1, .height = b.y2 - b.y1,
		};
		if (os_framebuffer_present_rect(&rect) < 0) {
			perror("weston: present");
			failed = stopping = 1;
			return -1;
		}
	}
	if (checking && (pixels[fb.width * (fb.height / 2) + fb.width / 2] &
			 0xffffff) == 0x3f3f7f)
		painted = 1;
	return 0;
}

static int output_init(struct weston_compositor *ec)
{
	struct weston_headless_backend_config config = {
		.base.struct_version = WESTON_HEADLESS_BACKEND_CONFIG_VERSION,
		.base.struct_size = sizeof config,
		.use_pixman = true,
	};
	if (weston_compositor_load_backend(ec, WESTON_BACKEND_HEADLESS, &config.base))
		return -1;
	const struct weston_windowed_output_api *api = weston_windowed_output_get_api(ec);
	if (!api || api->create_head(ec, "OpenSillicon") < 0)
		return -1;
	struct weston_head *head = weston_compositor_iterate_heads(ec, NULL);
	struct weston_output *out = weston_compositor_create_output_with_head(ec, head);
	if (!out)
		return -1;
	weston_output_set_scale(out, 1);
	weston_output_set_transform(out, WL_OUTPUT_TRANSFORM_NORMAL);
	if (api->output_set_size(out, fb.width, fb.height) < 0)
		return -1;
	if (fb.refresh_millihz >= 48000 && fb.refresh_millihz <= 240000) {
		out->current_mode->refresh = fb.refresh_millihz;
		/* Keep half a period for rendering at high refresh rates. */
		int half_ms = 500000 / fb.refresh_millihz;
		if (ec->repaint_msec > half_ms)
			ec->repaint_msec = half_ms;
		finish_delay_ms = ec->repaint_msec;
		track_frames = true;
		fprintf(stderr, "weston: framebuffer refresh %u mHz\n",
		    fb.refresh_millihz);
	}
	return weston_output_enable(out);
}

static int input_init(struct weston_seat *seat)
{
	struct weston_compositor *ec = seat->compositor;
	ec->xkb_context = xkb_context_new(XKB_CONTEXT_NO_DEFAULT_INCLUDES);
	if (!ec->xkb_context)
		return -1;
	if (weston_seat_init_pointer(seat) || weston_compositor_set_xkb_rule_names(ec, NULL))
		return -1;
	struct xkb_keymap *map = xkb_keymap_new_from_buffer(ec->xkb_context,
		(const char *)gen_us_xkb, gen_us_xkb_len, XKB_KEYMAP_FORMAT_TEXT_V1, 0);
	if (!map)
		return -1;
	int rc = weston_seat_init_keyboard(seat, map);
	xkb_keymap_unref(map);
	return rc;
}

static void input_poll(struct weston_seat *seat)
{
	static const unsigned char extended[128] = {
		[0x1c]=KEY_KPENTER, [0x1d]=KEY_RIGHTCTRL, [0x35]=KEY_KPSLASH,
		[0x37]=KEY_SYSRQ, [0x38]=KEY_RIGHTALT, [0x47]=KEY_HOME,
		[0x48]=KEY_UP, [0x49]=KEY_PAGEUP, [0x4b]=KEY_LEFT,
		[0x4d]=KEY_RIGHT, [0x4f]=KEY_END, [0x50]=KEY_DOWN,
		[0x51]=KEY_PAGEDOWN, [0x52]=KEY_INSERT, [0x53]=KEY_DELETE,
		[0x5b]=KEY_LEFTMETA, [0x5c]=KEY_RIGHTMETA, [0x5d]=KEY_COMPOSE,
	};
	static const int buttons[] = { BTN_LEFT, BTN_RIGHT, BTN_MIDDLE };
	static int previous, x, y;
	struct os_keyboard_event k;
	struct os_mouse_event m;
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	for (int i = 0; i < 32 && os_keyboard_poll(&k) == 1; i++) {
		if (k.scancode >= 128)
			continue;
		int key = k.extended ? extended[k.scancode] : k.scancode;
		if (key == KEY_F12 && k.pressed)
			stopping = 1;
		else if (key)
			notify_key(seat, &now, key, k.pressed, STATE_UPDATE_AUTOMATIC);
	}
	for (int i = 0; i < 32 && os_mouse_poll(&m) == 1; i++) {
		x += m.dx;
		y += m.dy;
		if (x < 0) x = 0;
		if (y < 0) y = 0;
		if (x >= fb.width) x = fb.width - 1;
		if (y >= fb.height) y = fb.height - 1;
		notify_motion_absolute(seat, &now, x, y);
		for (int b = 0; b < 3; b++)
			if ((m.buttons ^ previous) & (1 << b))
				notify_button(seat, &now, buttons[b], (m.buttons >> b) & 1);
		previous = m.buttons;
		notify_pointer_frame(seat);
	}
}

int main(int argc, char **argv)
{
	int zero = 0, one = 1, rc = 1;
	struct weston_seat seat;
	pid_t child = -1;
	int kiosk = argc > 1 && !strcmp(argv[1], "--kiosk");
	if (kiosk) {
		argv++;
		argc--;
	}
	checking = (argc == 2 && !strcmp(argv[1], "--check"));
	int demo = checking || (argc == 2 && !strcmp(argv[1], "--demo"));
	int launch = argc >= 3 && !strcmp(argv[1], "--");
	if (argc == 2 && !strcmp(argv[1], "--client"))
		return demo_client(0);
	if (!demo && !launch && argc > 1) {
		fprintf(stderr, "usage: weston [--kiosk] [--demo | --check | --client | -- program [args...]]\n");
		return 1;
	}
	if (os_framebuffer_info(&fb) || !fb.width || !fb.height ||
	    fb.width > 8192 || fb.height > 8192 || fb.bits_per_pixel != 32 ||
	    fb.red_mask_size != 8 || fb.green_mask_size != 8 || fb.blue_mask_size != 8 ||
	    fb.red_mask_shift != 16 || fb.green_mask_shift != 8 || fb.blue_mask_shift) {
		fprintf(stderr, "weston: requires a 32-bit XRGB framebuffer\n");
		return 1;
	}
	char dir[64];
	snprintf(dir, sizeof dir, "/tmp/weston-%u", getuid());
	if (mkdir(dir, 0700) && errno != EEXIST) {
		perror(dir);
		return 1;
	}
	struct stat st;
	if (lstat(dir, &st) || !S_ISDIR(st.st_mode) || st.st_uid != getuid() ||
	    (st.st_mode & 077) || setenv("XDG_RUNTIME_DIR", dir, 1) ||
	    setenv("WAYLAND_DISPLAY", "wayland-0", 1) || unsetenv("WAYLAND_SOCKET")) {
		fprintf(stderr, "weston: cannot set up private runtime directory %s\n", dir);
		return 1;
	}
	signal(SIGPIPE, SIG_IGN);
	signal(SIGINT, stop);
	signal(SIGTERM, stop);
	weston_log_set_handler(logger, logger);
	struct wl_display *display = wl_display_create();
	struct weston_log_context *log = weston_log_ctx_create();
	if (!display || !log)
		return 1;
	struct weston_compositor *ec = weston_compositor_create(display, log, NULL, NULL);
	if (!ec || output_init(ec))
		goto done;
	ec->exit = compositor_exit;
	ec->idle_time = 0;
	ec->kb_repeat_rate = 25;
	ec->kb_repeat_delay = 400;
	weston_seat_init(&seat, ec, "seat0");
	int (*shell_init)(struct weston_compositor *, int *, char **) =
		kiosk || checking ? kiosk_shell_init : wet_shell_init;
	if (input_init(&seat) || shell_init(ec, &argc, argv) ||
	    wl_display_add_socket(display, "wayland-0")) {
		perror("weston: session setup");
		goto release;
	}
	if (ioctl(1, OS_TIOCSFB, &zero) < 0) {
		perror("weston: console");
		goto release;
	}
	if (ioctl(0, OS_TIOCSINPUT, &one) < 0) {
		perror("weston: input");
		goto restore;
	}
	fprintf(stderr, "Weston 10.0.1 Pixman %lux%lu %s/wayland-0 (F12 exits)\n",
		fb.width, fb.height, dir);
	weston_compositor_wake(ec);
	if (demo || launch) {
		child = fork();
		if (!child) {
			if (demo)
				_exit(demo_client(checking));
			signal(SIGPIPE, SIG_DFL);
			execvp(argv[2], &argv[2]);
			perror(argv[2]);
			_exit(127);
		}
		if (child < 0)
			failed = stopping = 1;
	}
	while (!stopping) {
		input_poll(&seat);
		wl_display_flush_clients(display);
		if (wl_event_loop_dispatch(wl_display_get_event_loop(display), 8) < 0 &&
		    errno != EINTR) {
			perror("weston: dispatch");
			failed = 1;
			break;
		}
		int status;
		if (panel_pid > 0 && waitpid(panel_pid, &status, WNOHANG) == panel_pid) {
			panel_pid = -1;
			failed = 1;
			break;
		}
		if (child > 0 && waitpid(child, &status, WNOHANG) == child) {
			child = -1;
			failed |= !WIFEXITED(status) || WEXITSTATUS(status);
			break;
		}
	}
	rc = failed || (checking && (!painted || child > 0));
	if (child > 0) {
		kill(child, SIGKILL);
		waitpid(child, NULL, 0);
	}
	ioctl(0, OS_TIOCSINPUT, &zero);
restore:
	ioctl(1, OS_TIOCSFB, &one);
release:
	ec->state = WESTON_COMPOSITOR_OFFSCREEN;
	wl_display_destroy_clients(display);
	if (panel_pid > 0) {
		kill(panel_pid, SIGTERM);
		waitpid(panel_pid, NULL, 0);
	}
	weston_seat_release(&seat);
done:
	if (ec)
		weston_compositor_destroy(ec);
	wl_display_destroy(display);
	weston_log_ctx_destroy(log);
	if (checking && !rc)
		fprintf(stderr, "WESTON_PASS\n");
	return rc;
}
