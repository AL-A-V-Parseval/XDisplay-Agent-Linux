/* Unprivileged, output-bound single-point helper. Never opens uinput/DRM.
 * Wire input: M|D|u x y width height. D moves and presses; u only releases.
 * S x y width height dx dy repositions to an accepted anchor, then scrolls.
 * Only Virtual-1 is accepted. EOF/signal/error releases the held button. */
#define _POSIX_C_SOURCE 200809L
#include <wayland-client.h>
#include "virtual-pointer-client.h"
#include <linux/input-event-codes.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <poll.h>

struct output { struct wl_output *proxy; uint32_t id; int width, height, transform; char name[80]; };
static struct output outputs[32];
static size_t count;
static struct zwlr_virtual_pointer_manager_v1 *manager;
static uint32_t manager_id;
static struct output *selected;
static volatile sig_atomic_t stopping;
static void stop(int sig) { (void)sig; stopping = 1; }
static void geometry(void *data, struct wl_output *o, int32_t x, int32_t y,
                     int32_t pw, int32_t ph, int32_t sub, const char *make,
                     const char *model, int32_t transform) {
    (void)o; (void)x; (void)y; (void)pw; (void)ph; (void)sub; (void)make; (void)model;
    ((struct output *)data)->transform = transform;
}
static void mode(void *data, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t refresh) {
    (void)o; (void)refresh;
    if (flags & WL_OUTPUT_MODE_CURRENT) { ((struct output *)data)->width = w; ((struct output *)data)->height = h; }
}
static void done(void *data, struct wl_output *o) { (void)data; (void)o; }
static void scale(void *data, struct wl_output *o, int32_t factor) { (void)data; (void)o; (void)factor; }
static void name(void *data, struct wl_output *o, const char *s) {
    (void)o; snprintf(((struct output *)data)->name, 80, "%s", s);
}
static void description(void *data, struct wl_output *o, const char *s) { (void)data; (void)o; (void)s; }
static const struct wl_output_listener output_listener = { geometry, mode, done, scale, name, description };
static void global(void *data, struct wl_registry *r, uint32_t id, const char *interface, uint32_t version) {
    (void)data;
    if (!strcmp(interface, "zwlr_virtual_pointer_manager_v1") && version >= 2 && !manager) {
        manager = wl_registry_bind(r, id, &zwlr_virtual_pointer_manager_v1_interface, 2);
        manager_id = id;
    } else if (!strcmp(interface, "wl_output") && version >= 4 && count < 32) {
        struct output *o = &outputs[count++];
        o->id = id; o->proxy = wl_registry_bind(r, id, &wl_output_interface, 4);
        wl_output_add_listener(o->proxy, &output_listener, o);
    }
}
static void removed(void *data, struct wl_registry *r, uint32_t id) {
    (void)data; (void)r;
    if (id == manager_id || (selected && selected->id == id)) stopping = 1;
    for (size_t i = 0; i < count; ++i) if (outputs[i].id == id) outputs[i].name[0] = '\0';
}
static const struct wl_registry_listener registry_listener = { global, removed };
static uint32_t stamp(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint32_t)(t.tv_sec * 1000ULL + t.tv_nsec / 1000000); }
int main(int argc, char **argv) {
    if (argc != 2 || strcmp(argv[1], "Virtual-1")) { fprintf(stderr, "only explicit Virtual-1 is allowed\n"); return 2; }
    if (geteuid() == 0) { fprintf(stderr, "pointer helper must run unprivileged\n"); return 2; }
    setvbuf(stdin, NULL, _IONBF, 0); /* poll must not miss stdio-buffered commands */
    struct sigaction action = {0}; action.sa_handler = stop; sigemptyset(&action.sa_mask);
    sigaction(SIGTERM, &action, NULL); sigaction(SIGINT, &action, NULL); sigaction(SIGALRM, &action, NULL);
    signal(SIGPIPE, SIG_IGN); alarm(120);
    struct wl_display *display = wl_display_connect(NULL);
    if (!display) { fprintf(stderr, "Wayland connect failed\n"); return 1; }
    struct wl_registry *registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &registry_listener, NULL);
    int result = 1, held = 0;
    struct zwlr_virtual_pointer_v1 *pointer = NULL;
    if (wl_display_roundtrip(display) < 0 || wl_display_roundtrip(display) < 0 || stopping) goto cleanup;
    for (size_t i = 0; i < count; ++i) if (!strcmp(outputs[i].name, argv[1])) {
        if (selected) { fprintf(stderr, "ambiguous output\n"); goto cleanup; }
        selected = &outputs[i];
    }
    if (!manager || !selected || selected->width < 16 || selected->height < 16 ||
        selected->width > 4096 || selected->height > 4096 || selected->transform != WL_OUTPUT_TRANSFORM_NORMAL) {
        fprintf(stderr, "output or v2 pointer manager unavailable/unsupported\n"); goto cleanup;
    }
    pointer = zwlr_virtual_pointer_manager_v1_create_virtual_pointer_with_output(manager, NULL, selected->proxy);
    if (!pointer || wl_display_roundtrip(display) < 0 || stopping) goto cleanup;
    printf("READY %d %d\n", selected->width, selected->height); fflush(stdout);
    for (unsigned int n = 0; !stopping && n < 10000; ++n) {
        struct pollfd fds[2] = { {STDIN_FILENO, POLLIN, 0}, {wl_display_get_fd(display), POLLIN, 0} };
        int ready = poll(fds, 2, 1000);
        if (ready < 0) { if (stopping) break; goto cleanup; }
        if (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL)) goto cleanup;
        if (fds[1].revents & POLLIN) if (wl_display_dispatch(display) < 0) goto cleanup;
        if (stopping) break;
        if (!(fds[0].revents & (POLLIN | POLLHUP))) continue;
        /* Drain output removal/mode notifications before sending each event. */
        if (wl_display_roundtrip(display) < 0 || stopping) goto cleanup;
        char line[128], op, extra; int x, y, w, h, dx = 0, dy = 0;
        if (!fgets(line, sizeof line, stdin)) { result = 0; break; }
        int scroll = line[0] == 'S';
        int fields = scroll ? sscanf(line, "%c %d %d %d %d %d %d %c", &op, &x, &y, &w, &h, &dx, &dy, &extra)
                            : sscanf(line, "%c %d %d %d %d %c", &op, &x, &y, &w, &h, &extra);
        if (!strchr(line, '\n') || fields != (scroll ? 7 : 5) ||
            !strchr("MDuS", op) || w != selected->width ||
            h != selected->height || selected->transform != WL_OUTPUT_TRANSFORM_NORMAL ||
            x < 0 || y < 0 || x >= w || y >= h ||
            (scroll && (held || dx < -120 || dx > 120 || dy < -120 || dy > 120 || (!dx && !dy)))) {
            fprintf(stderr, "invalid event or output geometry changed\n"); goto cleanup;
        }
        /* Mapping uses original canvas/physical extents. Compositor handles scale 1.5. */
        uint32_t now = stamp();
        if (scroll) {
            zwlr_virtual_pointer_v1_motion_absolute(pointer, now, x, y, w, h);
            zwlr_virtual_pointer_v1_frame(pointer);
            if (wl_display_roundtrip(display) < 0 || stopping || w != selected->width ||
                h != selected->height || selected->transform != WL_OUTPUT_TRANSFORM_NORMAL) goto cleanup;
            zwlr_virtual_pointer_v1_axis_source(pointer, WL_POINTER_AXIS_SOURCE_CONTINUOUS);
            if (dx) zwlr_virtual_pointer_v1_axis(pointer, now, WL_POINTER_AXIS_HORIZONTAL_SCROLL, wl_fixed_from_int(dx));
            if (dy) zwlr_virtual_pointer_v1_axis(pointer, now, WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_int(dy));
        }
        if ((op == 'M' && held) || (op == 'D' && !held))
            zwlr_virtual_pointer_v1_motion_absolute(pointer, now, x, y, w, h);
        if (op == 'D' && !held) {
            zwlr_virtual_pointer_v1_button(pointer, now, BTN_LEFT, WL_POINTER_BUTTON_STATE_PRESSED);
            held = 1;
        } else if (op == 'u' && held) {
            zwlr_virtual_pointer_v1_button(pointer, now, BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
            held = 0;
        }
        zwlr_virtual_pointer_v1_frame(pointer);
        if (wl_display_roundtrip(display) < 0) goto cleanup;
        puts("OK"); fflush(stdout);
    }
    if (stopping) result = 0;
cleanup:
    if (pointer) {
        if (held) {
            zwlr_virtual_pointer_v1_button(pointer, stamp(), BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
            zwlr_virtual_pointer_v1_frame(pointer);
        }
        zwlr_virtual_pointer_v1_destroy(pointer);
        wl_display_flush(display);
    }
    if (manager) zwlr_virtual_pointer_manager_v1_destroy(manager);
    for (size_t i = 0; i < count; ++i) wl_output_release(outputs[i].proxy);
    wl_registry_destroy(registry);
    wl_display_flush(display); wl_display_disconnect(display);
    return result;
}
