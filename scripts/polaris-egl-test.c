/* Offscreen GLES2 readback oracle, also runnable on the Debian reference. */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "FAIL %s EGL=%x GL=%x\n", \
    #x, eglGetError(), glGetError()); exit(1); } } while (0)
enum { N = 32 };
static const GLubyte texels[4][4] = {
    {19, 51, 233, 255}, {108, 3, 217, 255},
    {240, 23, 88, 255}, {12, 221, 72, 255}
};

static GLuint compile(GLenum type, const char *src) {
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &src, NULL);
    glCompileShader(shader);
    GLint ok;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512];
        glGetShaderInfoLog(shader, sizeof log, NULL, log);
        fprintf(stderr, "%s\n", log);
    }
    REQUIRE(ok);
    return shader;
}

static void verify(int pass) {
    GLubyte pixels[N][N][4];
    glReadPixels(0, 0, N, N, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    REQUIRE(glGetError() == GL_NO_ERROR);
    for (int y = 0; y < N; ++y) for (int x = 0; x < N; ++x) {
        int ref[] = {255, 0, 255, 255};
        double green = (x + 0.5) / 30, blue = (y + 0.5) / 24;
        if (pass == 1 && green + blue < 1) {
            ref[0] = (int)(255 * (1 - green - blue) + 0.5);
            ref[1] = (int)(255 * green + 0.5);
            ref[2] = (int)(255 * blue + 0.5);
        }
        for (int c = 0; c < 4; ++c) {
            int expected = pass == 2 ? texels[2 * (y >= N/2) + (x >= N/2)][c] : ref[c];
            if (abs(pixels[y][x][c] - expected) > (pass == 1)) {
                fprintf(stderr, "FAIL pass=%d xy=%d,%d channel=%d got=%d expected=%d\n",
                        pass, x, y, c, pixels[y][x][c], expected);
                exit(1);
            }
        }
    }
    puts(pass == 0 ? "magenta [255,0,255,255] PASS" :
         pass == 1 ? "RGB triangle PASS" : "textured quad PASS");
}

static void render(void) {
    GLuint textures[2], fbo;
    glGenTextures(2, textures);
    for (int i = 0; i < 2; ++i) {
        int side = i ? 2 : N;
        glBindTexture(GL_TEXTURE_2D, textures[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, side, side, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, i ? texels : NULL);
    }
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[0], 0);
    REQUIRE(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glViewport(0, 0, N, N);
    glDisable(GL_DITHER);
    glClearColor(1, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    verify(0);
    GLuint vs = compile(GL_VERTEX_SHADER,
        "attribute vec2 p; attribute vec3 rgb; varying mediump vec3 color;"
        "varying mediump vec2 uv; void main(){gl_Position=vec4(p,0.,1.);"
        "color=rgb; uv=(p+1.)*.5;}");
    GLuint fs = compile(GL_FRAGMENT_SHADER,
        "precision mediump float; varying vec3 color; varying vec2 uv;"
        "uniform sampler2D tex; uniform bool useTex;"
        "void main(){gl_FragColor=useTex?texture2D(tex,uv):vec4(color,1.);}");
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glBindAttribLocation(prog, 0, "p");
    glBindAttribLocation(prog, 1, "rgb");
    glLinkProgram(prog);
    GLint ok;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    REQUIRE(ok);
    glUseProgram(prog);
    const GLfloat tri[] = {-1,-1, .875,-1, -1,.5};
    const GLfloat rgb[] = {1,0,0, 0,1,0, 0,0,1};
    const GLfloat quad[] = {-1,-1, 1,-1, -1,1, 1,1};
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, tri);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 0, rgb);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    verify(1);
    glDisableVertexAttribArray(1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
    glUniform1i(glGetUniformLocation(prog, "useTex"), 1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    verify(2);
    glDeleteProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(2, textures);
}

/* Synchronize two independent displays only after both contexts are current. */
static void stress(void) {
    int ready[2], start[2];
    REQUIRE(!pipe(ready) && !pipe(start));
    pid_t children[2];
    for (int i = 0; i < 2; ++i) {
        children[i] = fork();
        REQUIRE(children[i] >= 0);
        if (!children[i]) {
            close(ready[0]);
            close(start[1]);
            char out[16], in[16];
            snprintf(out, sizeof out, "%d", ready[1]);
            snprintf(in, sizeof in, "%d", start[0]);
            char *args[] = {i ? "/bin/egl-peer" : "/bin/egl-test", "3", out, in, NULL};
            execv(args[0], args);
            _exit(127);
        }
    }
    close(ready[1]);
    close(start[0]);
    char ids[2];
    for (int i = 0; i < 2; ++i) REQUIRE(read(ready[0], ids+i, 1) == 1);
    REQUIRE(ids[0] != ids[1] && write(start[1], "go", 2) == 2);
    close(ready[0]);
    close(start[1]);
    for (int i = 0; i < 2; ++i) {
        int status;
        REQUIRE(waitpid(children[i], &status, 0) == children[i]);
        REQUIRE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
    puts("STAGE9: concurrent EGL users PASS");
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "stress")) {
        stress();
        return 0;
    }
    int cycles = argc == 1 ? 1 : atoi(argv[1]);
#ifdef NATIVE
    /* The GPU of the host in QEMU, with its own driver or the one asked for. */
    if (argc == 3) setenv("MESA_LOADER_DRIVER_OVERRIDE", argv[2], 1);
#else
    REQUIRE(getuid() != 0);
#endif
    REQUIRE(cycles >= 1 && cycles <= 100);
    EGLDisplay d = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, NULL, NULL);
    REQUIRE(d != EGL_NO_DISPLAY && eglInitialize(d, NULL, NULL));
    const EGLint attrs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                            EGL_SURFACE_TYPE, 0, EGL_NONE};
    EGLConfig config;
    EGLint count;
    REQUIRE(eglChooseConfig(d, attrs, &config, 1, &count) && count == 1);
    const EGLint ctx_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    for (int i = 0; i < cycles; ++i) {
        EGLContext ctx = eglCreateContext(d, config, EGL_NO_CONTEXT, ctx_attrs);
        REQUIRE(ctx != EGL_NO_CONTEXT);
        REQUIRE(eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx));
        const char *renderer = (const char *)glGetString(GL_RENDERER);
        REQUIRE(renderer);
        if (!i) printf("uid=%u renderer=%s\n", (unsigned)geteuid(), renderer);
        if (!i && argc == 4) {
            REQUIRE(geteuid() == 1000 || geteuid() == 1001);
            char id = (char)(geteuid() - 1000);
            REQUIRE(write(atoi(argv[2]), &id, 1) == 1);
            REQUIRE(read(atoi(argv[3]), &id, 1) == 1);
        }
        int virgl = !strncmp(renderer, "virgl", 5);
#ifdef NATIVE
        REQUIRE(virgl == (argc == 3));
#else
        REQUIRE(virgl || strstr(renderer, "polaris10") || strstr(renderer, "POLARIS10"));
#endif
#ifdef __saeos__
        REQUIRE(virgl || strstr(renderer, "ACO"));
#endif
        render();
        REQUIRE(eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT));
        REQUIRE(eglDestroyContext(d, ctx));
    }
    REQUIRE(eglTerminate(d));
    printf("polaris-egl-test PASS cycles=%d\n", cycles);
    return 0;
}
