"""Check RadeonSI rendering in a headless Linux reference guest."""
import ctypes as c
import os

os.environ["EGL_PLATFORM"] = "surfaceless"
egl = c.CDLL("libEGL.so.1")
gl = c.CDLL("libGLESv2.so.2")
EGL_NONE = 0x3038
EGL_WIDTH, EGL_HEIGHT = 0x3057, 0x3056
EGL_SURFACE_TYPE, EGL_PBUFFER_BIT = 0x3033, 1
EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT = 0x3040, 4
EGL_ALPHA_SIZE, EGL_CONTEXT_CLIENT_VERSION = 0x3021, 0x3098
GL_RENDERER, GL_COLOR_BUFFER_BIT = 0x1F01, 0x4000
GL_RGBA, GL_UNSIGNED_BYTE = 0x1908, 0x1401


def attrs(*values):
    return (c.c_int * (len(values) + 1))(*values, EGL_NONE)


def require(result, operation):
    if not result:
        raise SystemExit(f"{operation} failed with EGL error {egl.eglGetError():#x}")


def handle(function, *args):
    function.restype = c.c_void_p
    value = function(*args)
    require(value, function.__name__)
    return c.c_void_p(value)


display = handle(egl.eglGetDisplay, None)
require(egl.eglInitialize(display, None, None), "eglInitialize")
config = c.c_void_p()
count = c.c_int()
criteria = attrs(EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE,
                 EGL_OPENGL_ES2_BIT, EGL_ALPHA_SIZE, 8)
require(egl.eglChooseConfig(display, criteria, c.byref(config), 1, c.byref(count))
        and count.value, "eglChooseConfig")
surface = handle(egl.eglCreatePbufferSurface, display, config,
                 attrs(EGL_WIDTH, 16, EGL_HEIGHT, 16))
context = handle(egl.eglCreateContext, display, config, None,
                 attrs(EGL_CONTEXT_CLIENT_VERSION, 2))
require(egl.eglMakeCurrent(display, surface, surface, context), "eglMakeCurrent")
gl.glGetString.restype = c.c_char_p
renderer = gl.glGetString(GL_RENDERER) or b""
if b"polaris10" not in renderer.lower() or b"radeonsi" not in renderer.lower():
    raise SystemExit(f"Unexpected renderer {renderer!r}")
gl.glClearColor(*map(c.c_float, [1, 0, 1, 1]))
gl.glClear(GL_COLOR_BUFFER_BIT)
pixel = (c.c_ubyte * 4)()
gl.glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel)
if list(pixel) != [255, 0, 255, 255] or gl.glGetError():
    raise SystemExit(f"Bad pixel readback {list(pixel)}")
print("PASS", renderer.decode(), list(pixel))
