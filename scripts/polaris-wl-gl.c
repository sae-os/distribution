/* Live Wayland EGL/GLES2 client (zwp_linux_dmabuf_v1 + RadeonSI ACO) for Stage 10. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-egl.h>
#include "xdg-shell-client-protocol.h"

#define REQUIRE(x)                                                             \
    do {                                                                       \
        if (!(x)) {                                                            \
            printf("WAYLAND_GL_FAIL %s EGL=%#x GL=%#x\n", #x, eglGetError(),   \
                   glGetError());                                              \
            fflush(stdout);                                                    \
            exit(1);                                                           \
        }                                                                      \
    } while (0)

struct app {
    struct wl_display *wl_display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct xdg_wm_base *wm_base;
    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *xdg_toplevel;
    struct wl_egl_window *egl_window;

    EGLDisplay egl_display;
    EGLContext egl_ctx;
    EGLSurface egl_surface;
    GLuint prog;
    GLint u_angle;

    int width;
    int height;
    int pending_width;
    int pending_height;
    bool configured;
    bool running;
    uint32_t frames;
    uint32_t target_frames;
};

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static void xdg_wm_base_ping(void *data, struct xdg_wm_base *base, uint32_t serial) {
    (void)data;
    xdg_wm_base_pong(base, serial);
}

static const struct xdg_wm_base_listener wm_base_listener = {
    .ping = xdg_wm_base_ping,
};

static void registry_global(void *data, struct wl_registry *reg, uint32_t name,
                            const char *iface, uint32_t version) {
    struct app *a = data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        uint32_t v = version < 4 ? version : 4;
        a->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, v);
    } else if (strcmp(iface, xdg_wm_base_interface.name) == 0) {
        uint32_t v = version < 2 ? version : 2;
        a->wm_base = wl_registry_bind(reg, name, &xdg_wm_base_interface, v);
        xdg_wm_base_add_listener(a->wm_base, &wm_base_listener, a);
    }
}

static void registry_global_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)data;
    (void)reg;
    (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_global_remove,
};

static void toplevel_configure(void *data, struct xdg_toplevel *tl, int32_t w, int32_t h,
                               struct wl_array *states) {
    (void)tl;
    (void)states;
    struct app *a = data;
    if (w > 0 && h > 0) {
        a->pending_width = w;
        a->pending_height = h;
    }
}

static void toplevel_close(void *data, struct xdg_toplevel *tl) {
    (void)tl;
    struct app *a = data;
    a->running = false;
}

static const struct xdg_toplevel_listener toplevel_listener = {
    .configure = toplevel_configure,
    .close = toplevel_close,
};

static void xdg_surface_configure(void *data, struct xdg_surface *xs, uint32_t serial) {
    struct app *a = data;
    xdg_surface_ack_configure(xs, serial);
    if (a->pending_width > 0 && a->pending_height > 0 &&
        (a->pending_width != a->width || a->pending_height != a->height)) {
        a->width = a->pending_width;
        a->height = a->pending_height;
        if (a->egl_window) {
            wl_egl_window_resize(a->egl_window, a->width, a->height, 0, 0);
        }
    }
    a->configured = true;
}

static const struct xdg_surface_listener xdg_surface_listener = {
    .configure = xdg_surface_configure,
};

static GLuint compile_shader(GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    REQUIRE(ok);
    return s;
}

static void draw_frame(struct app *a);

static void frame_done(void *data, struct wl_callback *cb, uint32_t time_ms) {
    (void)time_ms;
    wl_callback_destroy(cb);
    struct app *a = data;
    if (!a->running || g_stop) {
        return;
    }
    if (a->target_frames > 0 && a->frames >= a->target_frames) {
        a->running = false;
        return;
    }
    draw_frame(a);
}

static const struct wl_callback_listener frame_listener = {
    .done = frame_done,
};

static void draw_frame(struct app *a) {
    glViewport(0, 0, a->width, a->height);
    glClearColor(0.05f, 0.09f, 0.16f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glUseProgram(a->prog);
    float angle = (float)a->frames * 0.045f;
    glUniform1f(a->u_angle, angle);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    struct wl_callback *cb = wl_surface_frame(a->surface);
    wl_callback_add_listener(cb, &frame_listener, a);
    REQUIRE(eglSwapBuffers(a->egl_display, a->egl_surface));

    a->frames++;
    if (a->frames == 1 || a->frames == 60) {
        printf("WAYLAND_GL_FRAME count=%u size=%dx%d\n", a->frames, a->width, a->height);
        fflush(stdout);
    }
}

int main(int argc, char **argv) {
    struct app a;
    memset(&a, 0, sizeof a);
    a.width = 640;
    a.height = 480;
    a.running = true;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            a.target_frames = (uint32_t)atoi(argv[++i]);
        }
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    a.wl_display = wl_display_connect(NULL);
    REQUIRE(a.wl_display != NULL);
    a.registry = wl_display_get_registry(a.wl_display);
    wl_registry_add_listener(a.registry, &registry_listener, &a);
    wl_display_roundtrip(a.wl_display);
    REQUIRE(a.compositor && a.wm_base);

    a.surface = wl_compositor_create_surface(a.compositor);
    a.xdg_surface = xdg_wm_base_get_xdg_surface(a.wm_base, a.surface);
    xdg_surface_add_listener(a.xdg_surface, &xdg_surface_listener, &a);
    a.xdg_toplevel = xdg_surface_get_toplevel(a.xdg_surface);
    xdg_toplevel_add_listener(a.xdg_toplevel, &toplevel_listener, &a);
    xdg_toplevel_set_title(a.xdg_toplevel, "Polaris GLES2");
    xdg_toplevel_set_app_id(a.xdg_toplevel, "polaris-wl-gl");
    wl_surface_commit(a.surface);

    while (!a.configured && wl_display_dispatch(a.wl_display) != -1) {
    }
    REQUIRE(a.configured);

    a.egl_window = wl_egl_window_create(a.surface, a.width, a.height);
    REQUIRE(a.egl_window != NULL);

    PFNEGLGETPLATFORMDISPLAYEXTPROC get_platform_display =
        (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    a.egl_display = get_platform_display
        ? get_platform_display(EGL_PLATFORM_WAYLAND_KHR, a.wl_display, NULL)
        : eglGetDisplay((EGLNativeDisplayType)a.wl_display);
    REQUIRE(a.egl_display != EGL_NO_DISPLAY && eglInitialize(a.egl_display, NULL, NULL));
    REQUIRE(eglBindAPI(EGL_OPENGL_ES_API));

    const EGLint cfg_attrs[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_NONE,
    };
    EGLConfig cfg;
    EGLint ncfg = 0;
    REQUIRE(eglChooseConfig(a.egl_display, cfg_attrs, &cfg, 1, &ncfg) && ncfg >= 1);

    const EGLint ctx_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    a.egl_ctx = eglCreateContext(a.egl_display, cfg, EGL_NO_CONTEXT, ctx_attrs);
    REQUIRE(a.egl_ctx != EGL_NO_CONTEXT);
    a.egl_surface = eglCreateWindowSurface(a.egl_display, cfg, (EGLNativeWindowType)a.egl_window, NULL);
    REQUIRE(a.egl_surface != EGL_NO_SURFACE);
    REQUIRE(eglMakeCurrent(a.egl_display, a.egl_surface, a.egl_surface, a.egl_ctx));
    eglSwapInterval(a.egl_display, 1);

    const char *renderer = (const char *)glGetString(GL_RENDERER);
    printf("WAYLAND_GL_READY renderer=%s size=%dx%d\n",
           renderer ? renderer : "(null)", a.width, a.height);
    fflush(stdout);
    REQUIRE(renderer && (!strncmp(renderer, "virgl", 5) ||
        (strstr(renderer, "polaris10") && strstr(renderer, "ACO"))));

    GLuint vs = compile_shader(GL_VERTEX_SHADER,
        "attribute vec2 p; attribute vec3 c; uniform float angle;"
        "varying mediump vec3 vc;"
        "void main() {"
        "  float ca = cos(angle), sa = sin(angle);"
        "  vec2 r = vec2(p.x * ca - p.y * sa, p.x * sa + p.y * ca);"
        "  gl_Position = vec4(r, 0.0, 1.0); vc = c;"
        "}");
    GLuint fs = compile_shader(GL_FRAGMENT_SHADER,
        "precision mediump float; varying vec3 vc;"
        "void main() { gl_FragColor = vec4(vc, 1.0); }");
    a.prog = glCreateProgram();
    glAttachShader(a.prog, vs);
    glAttachShader(a.prog, fs);
    glBindAttribLocation(a.prog, 0, "p");
    glBindAttribLocation(a.prog, 1, "c");
    glLinkProgram(a.prog);
    GLint linked = 0;
    glGetProgramiv(a.prog, GL_LINK_STATUS, &linked);
    REQUIRE(linked);
    a.u_angle = glGetUniformLocation(a.prog, "angle");

    const GLfloat verts[] = {0.0f, 0.72f, -0.62f, -0.52f, 0.62f, -0.52f};
    const GLfloat colors[] = {1.0f, 0.15f, 0.15f, 0.15f, 1.0f, 0.2f, 0.15f, 0.35f, 1.0f};
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, verts);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 0, colors);

    draw_frame(&a);
    while (a.running && !g_stop) {
        if (wl_display_dispatch(a.wl_display) == -1) {
            break;
        }
    }

    glFinish();
    glDeleteProgram(a.prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    eglMakeCurrent(a.egl_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(a.egl_display, a.egl_surface);
    eglDestroyContext(a.egl_display, a.egl_ctx);
    eglTerminate(a.egl_display);
    wl_egl_window_destroy(a.egl_window);
    xdg_toplevel_destroy(a.xdg_toplevel);
    xdg_surface_destroy(a.xdg_surface);
    wl_surface_destroy(a.surface);
    xdg_wm_base_destroy(a.wm_base);
    wl_compositor_destroy(a.compositor);
    wl_registry_destroy(a.registry);
    wl_display_disconnect(a.wl_display);

    printf("WAYLAND_GL_PASS frames=%u\n", a.frames);
    fflush(stdout);
    return 0;
}
