/*
 * Copyright (c) 2026 Cumlimited LLC
 * SPDX-License-Identifier: MIT
 *
 * glsuite.c: Self-contained Win32 OpenGL 1.x compatibility + 3.3 core +
 * multi-context/threading test suite for MinGW-w64 (link -lopengl32 -lgdi32).
 * Reports results to COM1 as "@@gl NAME: PASS" / "@@gl NAME: FAIL (...)".
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

/* ---- OpenGL 1.2 - 3.3 / WGL typedefs and constants ---- */
typedef ptrdiff_t GLintptr;
typedef ptrdiff_t GLsizeiptr;
typedef char GLchar;
typedef int64_t GLint64;
typedef uint64_t GLuint64;
typedef struct __GLsync *GLsync;

#define WGL_CONTEXT_MAJOR_VERSION_ARB    0x2091
#define WGL_CONTEXT_MINOR_VERSION_ARB    0x2092
#define WGL_CONTEXT_PROFILE_MASK_ARB     0x9126
#define WGL_CONTEXT_CORE_PROFILE_BIT_ARB 0x0001
#define WGL_CONTEXT_COMPAT_PROFILE_BIT   0x0002

#define GL_BGRA                          0x80E1
#define GL_CLAMP_TO_EDGE                 0x812F
#define GL_MIRRORED_REPEAT               0x8370
#define GL_TEXTURE0                      0x84C0
#define GL_TEXTURE1                      0x84C1
#define GL_TEXTURE_3D                    0x806F
#define GL_TEXTURE_CUBE_MAP              0x8513
#define GL_TEXTURE_CUBE_MAP_POSITIVE_X   0x8515
#define GL_TEXTURE_2D_ARRAY              0x8C1A
#define GL_TEXTURE_BUFFER                0x8C2A
#define GL_TEXTURE_COMPARE_MODE          0x884C
#define GL_TEXTURE_COMPARE_FUNC          0x884D
#define GL_COMPARE_REF_TO_TEXTURE        0x884E
#define GL_DEPTH_COMPONENT24             0x81A6
#define GL_RGBA32F                       0x8814
#define GL_RGBA16F                       0x881A
#define GL_R32F                          0x822E
#define GL_R8                            0x8229
#define GL_RED                           0x1903
#define GL_SRGB8_ALPHA8                  0x8C43
#define GL_RGBA8UI                       0x8D7C
#define GL_RGBA_INTEGER                  0x8D99
#define GL_FRAMEBUFFER_SRGB              0x8DB9
#define GL_ARRAY_BUFFER                  0x8892
#define GL_ELEMENT_ARRAY_BUFFER          0x8893
#define GL_UNIFORM_BUFFER                0x8A11
#define GL_TRANSFORM_FEEDBACK_BUFFER     0x8C8E
#define GL_PIXEL_PACK_BUFFER             0x88EB
#define GL_PIXEL_UNPACK_BUFFER           0x88EC
#define GL_STATIC_DRAW                   0x88E4
#define GL_DYNAMIC_DRAW                  0x88E8
#define GL_STREAM_DRAW                   0x88E0
#define GL_STREAM_READ                   0x88E1
#define GL_MAP_READ_BIT                  0x0001
#define GL_MAP_WRITE_BIT                 0x0002
#define GL_MAP_INVALIDATE_BUFFER_BIT     0x0008
#define GL_MAP_UNSYNCHRONIZED_BIT        0x0020
#define GL_VERTEX_SHADER                 0x8B31
#define GL_FRAGMENT_SHADER               0x8B30
#define GL_GEOMETRY_SHADER               0x8DD9
#define GL_COMPILE_STATUS                0x8B81
#define GL_LINK_STATUS                   0x8B82
#define GL_FRAMEBUFFER                   0x8D40
#define GL_READ_FRAMEBUFFER              0x8CA8
#define GL_DRAW_FRAMEBUFFER              0x8CA9
#define GL_RENDERBUFFER                  0x8D41
#define GL_COLOR_ATTACHMENT0             0x8CE0
#define GL_COLOR_ATTACHMENT1             0x8CE1
#define GL_DEPTH_ATTACHMENT              0x8D00
#define GL_FRAMEBUFFER_COMPLETE          0x8CD5
#define GL_PRIMITIVE_RESTART             0x8F9D
#define GL_INTERLEAVED_ATTRIBS           0x8C8C
#define GL_RASTERIZER_DISCARD            0x8C89
#define GL_SAMPLES_PASSED                0x8914
#define GL_TIME_ELAPSED                  0x88BF
#define GL_QUERY_RESULT                  0x8866
#define GL_SYNC_GPU_COMMANDS_COMPLETE    0x9117
#define GL_SYNC_FLUSH_COMMANDS_BIT       0x0001
#define GL_ALREADY_SIGNALED              0x911A
#define GL_CONDITION_SATISFIED           0x911C
#define GL_FUNC_ADD                      0x8006
#define GL_FUNC_SUBTRACT                 0x800A
#define GL_SRC1_COLOR                    0x88F9

#define P(r, n, a) typedef r (WINAPI *PFN_##n) a; static PFN_##n p_##n
P(HGLRC, wglCreateContextAttribsARB, (HDC, HGLRC, const int *));
P(void, glActiveTexture, (GLenum));
P(void, glMultiTexCoord2f, (GLenum, GLfloat, GLfloat));
P(void, glGenerateMipmap, (GLenum));
P(void, glGenBuffers, (GLsizei, GLuint *));
P(void, glDeleteBuffers, (GLsizei, const GLuint *));
P(void, glBindBuffer, (GLenum, GLuint));
P(void, glBufferData, (GLenum, GLsizeiptr, const void *, GLenum));
P(void, glBufferSubData, (GLenum, GLintptr, GLsizeiptr, const void *));
P(void, glCopyBufferSubData, (GLenum, GLenum, GLintptr, GLintptr, GLsizeiptr));
P(void *, glMapBufferRange, (GLenum, GLintptr, GLsizeiptr, GLbitfield));
P(GLboolean, glUnmapBuffer, (GLenum));
P(void, glBindBufferBase, (GLenum, GLuint, GLuint));
P(void, glGenVertexArrays, (GLsizei, GLuint *));
P(void, glDeleteVertexArrays, (GLsizei, const GLuint *));
P(void, glBindVertexArray, (GLuint));
P(void, glEnableVertexAttribArray, (GLuint));
P(void, glVertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *));
P(void, glVertexAttribIPointer, (GLuint, GLint, GLenum, GLsizei, const void *));
P(void, glVertexAttribDivisor, (GLuint, GLuint));
P(GLuint, glCreateShader, (GLenum));
P(void, glDeleteShader, (GLuint));
P(void, glShaderSource, (GLuint, GLsizei, const GLchar **, const GLint *));
P(void, glCompileShader, (GLuint));
P(void, glGetShaderiv, (GLuint, GLenum, GLint *));
P(void, glGetShaderInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *));
P(GLuint, glCreateProgram, (void));
P(void, glDeleteProgram, (GLuint));
P(void, glAttachShader, (GLuint, GLuint));
P(void, glLinkProgram, (GLuint));
P(void, glGetProgramiv, (GLuint, GLenum, GLint *));
P(void, glUseProgram, (GLuint));
P(GLint, glGetUniformLocation, (GLuint, const GLchar *));
P(GLuint, glGetUniformBlockIndex, (GLuint, const GLchar *));
P(void, glUniformBlockBinding, (GLuint, GLuint, GLuint));
P(void, glUniform1i, (GLint, GLint));
P(void, glUniform1f, (GLint, GLfloat));
P(void, glUniform4fv, (GLint, GLsizei, const GLfloat *));
P(void, glBindFragDataLocationIndexed, (GLuint, GLuint, GLuint, const GLchar *));
P(void, glDrawArraysInstanced, (GLenum, GLint, GLsizei, GLsizei));
P(void, glDrawElementsBaseVertex, (GLenum, GLsizei, GLenum, const void *, GLint));
P(void, glGenFramebuffers, (GLsizei, GLuint *));
P(void, glDeleteFramebuffers, (GLsizei, const GLuint *));
P(void, glBindFramebuffer, (GLenum, GLuint));
P(void, glFramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint));
P(GLenum, glCheckFramebufferStatus, (GLenum));
P(void, glDrawBuffers, (GLsizei, const GLenum *));
P(void, glBlitFramebuffer, (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum));
P(void, glGenRenderbuffers, (GLsizei, GLuint *));
P(void, glDeleteRenderbuffers, (GLsizei, const GLuint *));
P(void, glBindRenderbuffer, (GLenum, GLuint));
P(void, glRenderbufferStorage, (GLenum, GLenum, GLsizei, GLsizei));
P(void, glRenderbufferStorageMultisample, (GLenum, GLsizei, GLenum, GLsizei, GLsizei));
P(void, glFramebufferRenderbuffer, (GLenum, GLenum, GLenum, GLuint));
P(void, glTexImage3D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *));
P(void, glTexBuffer, (GLenum, GLenum, GLuint));
P(void, glGenSamplers, (GLsizei, GLuint *));
P(void, glDeleteSamplers, (GLsizei, const GLuint *));
P(void, glBindSampler, (GLuint, GLuint));
P(void, glSamplerParameteri, (GLuint, GLenum, GLint));
P(void, glPrimitiveRestartIndex, (GLuint));
P(void, glTransformFeedbackVaryings, (GLuint, GLsizei, const GLchar **, GLenum));
P(void, glBeginTransformFeedback, (GLenum));
P(void, glEndTransformFeedback, (void));
P(void, glGenQueries, (GLsizei, GLuint *));
P(void, glDeleteQueries, (GLsizei, const GLuint *));
P(void, glBeginQuery, (GLenum, GLuint));
P(void, glEndQuery, (GLenum));
P(void, glGetQueryObjectuiv, (GLuint, GLenum, GLuint *));
P(void, glGetQueryObjectui64v, (GLuint, GLenum, GLuint64 *));
P(GLsync, glFenceSync, (GLenum, GLbitfield));
P(GLenum, glClientWaitSync, (GLsync, GLbitfield, GLuint64));
P(void, glDeleteSync, (GLsync));
P(void, glBlendEquation, (GLenum));

static void load_procs(void) {
#define L(n) p_##n = (PFN_##n)(void *)wglGetProcAddress(#n)
    L(wglCreateContextAttribsARB);
    L(glActiveTexture); L(glMultiTexCoord2f); L(glGenerateMipmap);
    L(glGenBuffers); L(glDeleteBuffers); L(glBindBuffer); L(glBufferData);
    L(glBufferSubData); L(glMapBufferRange); L(glUnmapBuffer); L(glBindBufferBase);
    L(glGenVertexArrays); L(glDeleteVertexArrays); L(glBindVertexArray);
    L(glEnableVertexAttribArray); L(glVertexAttribPointer); L(glVertexAttribIPointer);
    L(glVertexAttribDivisor);
    L(glCreateShader); L(glDeleteShader); L(glShaderSource); L(glCompileShader);
    L(glGetShaderiv); L(glGetShaderInfoLog);
    L(glCreateProgram); L(glDeleteProgram); L(glAttachShader); L(glLinkProgram);
    L(glGetProgramiv); L(glUseProgram);
    L(glGetUniformLocation); L(glGetUniformBlockIndex); L(glUniformBlockBinding);
    L(glUniform1i); L(glUniform1f); L(glUniform4fv); L(glBindFragDataLocationIndexed);
    L(glDrawArraysInstanced); L(glDrawElementsBaseVertex);
    L(glGenFramebuffers); L(glDeleteFramebuffers); L(glBindFramebuffer);
    L(glFramebufferTexture2D); L(glCheckFramebufferStatus); L(glDrawBuffers);
    L(glBlitFramebuffer);
    L(glGenRenderbuffers); L(glDeleteRenderbuffers); L(glBindRenderbuffer);
    L(glRenderbufferStorage); L(glRenderbufferStorageMultisample); L(glFramebufferRenderbuffer);
    L(glTexImage3D); L(glTexBuffer);
    L(glCopyBufferSubData);
    L(glGenSamplers); L(glDeleteSamplers); L(glBindSampler); L(glSamplerParameteri);
    L(glPrimitiveRestartIndex);
    L(glTransformFeedbackVaryings); L(glBeginTransformFeedback); L(glEndTransformFeedback);
    L(glGenQueries); L(glDeleteQueries); L(glBeginQuery); L(glEndQuery);
    L(glGetQueryObjectuiv); L(glGetQueryObjectui64v);
    L(glFenceSync); L(glClientWaitSync); L(glDeleteSync);
    L(glBlendEquation);
#undef L
}

/* ---- Reporting & crash handler ---- */
static FILE *g_com;
static const char *g_cur_test = "init";
static int g_pass = 0, g_fail = 0;

static void say(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (g_com) {
        fputs("@@gl ", g_com);
        fputs(buf, g_com);
        fputs("\r\n", g_com);
        fflush(g_com);
    } else {
        printf("@@gl %s\n", buf);
        fflush(stdout);
    }
}

static LONG WINAPI crash_handler(EXCEPTION_POINTERS *ep) {
    void *addr = ep->ExceptionRecord->ExceptionAddress;
    HMODULE mod = NULL;
    char modname[MAX_PATH] = "unknown";
    unsigned long off = 0;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)addr, &mod) && mod) {
        GetModuleFileNameA(mod, modname, sizeof(modname));
        char *slash = strrchr(modname, '\\');
        if (slash) memmove(modname, slash + 1, strlen(slash + 1) + 1);
        off = (unsigned long)((uintptr_t)addr - (uintptr_t)mod);
    }
    say("%s: CRASH 0x%p %s+0x%lx (code 0x%08lx)", g_cur_test, addr, modname, off,
        (unsigned long)ep->ExceptionRecord->ExceptionCode);
    ExitProcess(2);
    return EXCEPTION_EXECUTE_HANDLER;
}

static void report(const char *name, int ok, const char *detail, ...) {
    GLenum err = glGetError();
    if (ok) {
        g_pass++;
        if (err)
            say("%s: PASS (glGetError=0x%x)", name, (unsigned)err);
        else
            say("%s: PASS", name);
    } else {
        g_fail++;
        char msg[512];
        va_list ap;
        va_start(ap, detail);
        vsnprintf(msg, sizeof(msg), detail, ap);
        va_end(ap);
        if (err)
            say("%s: FAIL (%s; glGetError=0x%x)", name, msg, (unsigned)err);
        else
            say("%s: FAIL (%s)", name, msg);
    }
    while (glGetError() != 0) {}
}

static void read_px(int x, int y, unsigned char rgba[4]) {
    rgba[0] = rgba[1] = rgba[2] = rgba[3] = 0;
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
}

static int near_rgb(const unsigned char p[4], int r, int g, int b, int tol) {
    return abs((int)p[0] - r) <= tol && abs((int)p[1] - g) <= tol && abs((int)p[2] - b) <= tol;
}

static LRESULT CALLBACK wnd_proc(HWND w, UINT m, WPARAM a, LPARAM b) {
    return DefWindowProcA(w, m, a, b);
}

static void pump(void) {
    MSG m;
    while (PeekMessageA(&m, 0, 0, 0, PM_REMOVE))
        DispatchMessageA(&m);
}

static HWND make_win(const char *title, int w, int h, HDC *out_dc) {
    RECT r = {0, 0, w, h};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, 0);
    HWND hw = CreateWindowA("glsuite", title, WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                            40, 40, r.right - r.left, r.bottom - r.top,
                            0, 0, GetModuleHandleA(0), 0);
    HDC dc = GetDC(hw);
    PIXELFORMATDESCRIPTOR pfd;
    memset(&pfd, 0, sizeof(pfd));
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cDepthBits = 24;
    pfd.cStencilBits = 8;
    int pf = ChoosePixelFormat(dc, &pfd);
    SetPixelFormat(dc, pf, &pfd);
    *out_dc = dc;
    return hw;
}

static void ff_reset(void) {
    glViewport(0, 0, 64, 64);
    glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDisable(GL_ALPHA_TEST);
    glDisable(GL_SCISSOR_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_POLYGON_OFFSET_FILL);
    glDisable(GL_CULL_FACE); glDisable(GL_LIGHTING); glDisable(GL_LIGHT0);
    glDisable(GL_COLOR_MATERIAL); glDisable(GL_FOG); glDisable(GL_TEXTURE_2D);
    glShadeModel(GL_SMOOTH);
    glColorMask(1, 1, 1, 1); glDepthMask(1);
    glMatrixMode(GL_PROJECTION); glLoadIdentity();
    glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glClearColor(0, 0, 0, 1); glClearDepth(1.0); glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
}

static void run_section1_compat(HDC dc) {
    unsigned char p[4], p2[4];

    /* 1.1 vertex colors */
    g_cur_test = "ff_vertex_colors";
    ff_reset();
    glBegin(GL_QUADS);
    glColor3f(1, 0, 0); glVertex2f(-1, -1);
    glColor3f(0, 1, 0); glVertex2f( 1, -1);
    glColor3f(0, 1, 0); glVertex2f( 1,  1);
    glColor3f(1, 0, 0); glVertex2f(-1,  1);
    glEnd();
    read_px(32, 32, p);
    report(g_cur_test, near_rgb(p, 128, 128, 0, 12), "read %u,%u,%u exp ~128,128,0", p[0], p[1], p[2]);

    /* 1.2 matrices + glOrtho */
    g_cur_test = "ff_matrices_ortho";
    ff_reset();
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, 64, 0, 64, -1, 1);
    glMatrixMode(GL_MODELVIEW); glLoadIdentity(); glTranslatef(20, 20, 0); glScalef(2, 2, 1);
    glColor3f(0, 1, 1);
    glBegin(GL_QUADS); glVertex2f(0, 0); glVertex2f(12, 0); glVertex2f(12, 12); glVertex2f(0, 12); glEnd();
    read_px(30, 30, p); read_px(4, 4, p2);
    report(g_cur_test, near_rgb(p, 0, 255, 255, 5) && near_rgb(p2, 0, 0, 0, 5),
           "read in=%u,%u,%u out=%u,%u,%u exp 0,255,255 / 0,0,0", p[0], p[1], p[2], p2[0], p2[1], p2[2]);

    /* 1.3 depth test */
    g_cur_test = "ff_depth_test";
    ff_reset();
    glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LESS);
    glColor3f(0, 1, 0);
    glBegin(GL_QUADS); glVertex3f(-1,-1,-0.5f); glVertex3f(1,-1,-0.5f); glVertex3f(1,1,-0.5f); glVertex3f(-1,1,-0.5f); glEnd();
    glColor3f(1, 0, 0);
    glBegin(GL_QUADS); glVertex3f(-1,-1, 0.5f); glVertex3f(1,-1, 0.5f); glVertex3f(1,1, 0.5f); glVertex3f(-1,1, 0.5f); glEnd();
    read_px(32, 32, p);
    report(g_cur_test, near_rgb(p, 0, 255, 0, 5), "read %u,%u,%u exp 0,255,0", p[0], p[1], p[2]);

    /* 1.4 blending */
    g_cur_test = "ff_blending";
    ff_reset();
    glClearColor(0, 0, 1, 1); glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(1, 0, 0, 0.5f);
    glBegin(GL_QUADS); glVertex2f(-1,-1); glVertex2f(1,-1); glVertex2f(1,1); glVertex2f(-1,1); glEnd();
    read_px(32, 32, p);
    report(g_cur_test, near_rgb(p, 128, 0, 128, 8), "read %u,%u,%u exp ~128,0,128", p[0], p[1], p[2]);

    /* 1.5 alpha test */
    g_cur_test = "ff_alpha_test";
    ff_reset();
    glEnable(GL_ALPHA_TEST); glAlphaFunc(GL_GREATER, 0.5f);
    glColor4f(0, 1, 0, 0.8f);
    glBegin(GL_QUADS); glVertex2f(-1,-1); glVertex2f(0,-1); glVertex2f(0,1); glVertex2f(-1,1); glEnd();
    glColor4f(1, 0, 0, 0.2f);
    glBegin(GL_QUADS); glVertex2f(0,-1); glVertex2f(1,-1); glVertex2f(1,1); glVertex2f(0,1); glEnd();
    read_px(16, 32, p); read_px(48, 32, p2);
    report(g_cur_test, near_rgb(p, 0, 255, 0, 5) && near_rgb(p2, 0, 0, 0, 5),
           "read L=%u,%u,%u R=%u,%u,%u exp 0,255,0 / 0,0,0", p[0], p[1], p[2], p2[0], p2[1], p2[2]);

    /* 1.6 scissor */
    g_cur_test = "ff_scissor";
    ff_reset();
    glEnable(GL_SCISSOR_TEST); glScissor(0, 0, 32, 64);
    glClearColor(1, 1, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
    read_px(16, 32, p); read_px(48, 32, p2);
    report(g_cur_test, near_rgb(p, 255, 255, 0, 5) && near_rgb(p2, 0, 0, 0, 5),
           "read L=%u,%u,%u R=%u,%u,%u exp 255,255,0 / 0,0,0", p[0], p[1], p[2], p2[0], p2[1], p2[2]);

    /* 1.7 stencil */
    g_cur_test = "ff_stencil";
    ff_reset();
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_ALWAYS, 1, 0xFF); glStencilOp(GL_REPLACE, GL_REPLACE, GL_REPLACE);
    glColorMask(0, 0, 0, 0);
    glBegin(GL_QUADS); glVertex2f(-1,-1); glVertex2f(0,-1); glVertex2f(0,1); glVertex2f(-1,1); glEnd();
    glColorMask(1, 1, 1, 1);
    glStencilFunc(GL_EQUAL, 1, 0xFF); glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glColor3f(0, 1, 0);
    glBegin(GL_QUADS); glVertex2f(-1,-1); glVertex2f(1,-1); glVertex2f(1,1); glVertex2f(-1,1); glEnd();
    read_px(16, 32, p); read_px(48, 32, p2);
    report(g_cur_test, near_rgb(p, 0, 255, 0, 5) && near_rgb(p2, 0, 0, 0, 5),
           "read L=%u,%u,%u R=%u,%u,%u exp 0,255,0 / 0,0,0", p[0], p[1], p[2], p2[0], p2[1], p2[2]);

    /* 1.8 polygon offset */
    g_cur_test = "ff_polygon_offset";
    ff_reset();
    glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LESS);
    glColor3f(1, 0, 0);
    glBegin(GL_QUADS); glVertex3f(-1,-1,0); glVertex3f(1,-1,0); glVertex3f(1,1,0); glVertex3f(-1,1,0); glEnd();
    glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(-2.0f, -2.0f);
    glColor3f(0, 1, 0);
    glBegin(GL_QUADS); glVertex3f(-1,-1,0); glVertex3f(1,-1,0); glVertex3f(1,1,0); glVertex3f(-1,1,0); glEnd();
    read_px(32, 32, p);
    report(g_cur_test, near_rgb(p, 0, 255, 0, 5), "read %u,%u,%u exp 0,255,0", p[0], p[1], p[2]);

    /* 1.9 culling both ways */
    g_cur_test = "ff_culling";
    ff_reset();
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glColor3f(0, 1, 0); /* CCW -> kept */
    glBegin(GL_TRIANGLES); glVertex2f(-1,-1); glVertex2f(0,-1); glVertex2f(-0.5f,1); glEnd();
    glColor3f(1, 0, 0); /* CW -> culled */
    glBegin(GL_TRIANGLES); glVertex2f(0,-1); glVertex2f(0.5f,1); glVertex2f(1,-1); glEnd();
    read_px(16, 20, p); read_px(48, 20, p2);
    int ok1 = near_rgb(p, 0, 255, 0, 5) && near_rgb(p2, 0, 0, 0, 5);
    glClear(GL_COLOR_BUFFER_BIT);
    glCullFace(GL_FRONT);
    glColor3f(1, 0, 0); /* CCW -> culled */
    glBegin(GL_TRIANGLES); glVertex2f(-1,-1); glVertex2f(0,-1); glVertex2f(-0.5f,1); glEnd();
    glColor3f(0, 0, 1); /* CW -> kept */
    glBegin(GL_TRIANGLES); glVertex2f(0,-1); glVertex2f(0.5f,1); glVertex2f(1,-1); glEnd();
    read_px(16, 20, p); read_px(48, 20, p2);
    int ok2 = near_rgb(p, 0, 0, 0, 5) && near_rgb(p2, 0, 0, 255, 5);
    report(g_cur_test, ok1 && ok2, "ok_back=%d ok_front=%d L=%u,%u,%u R=%u,%u,%u", ok1, ok2, p[0], p[1], p[2], p2[0], p2[1], p2[2]);

    /* 1.10 flat shading */
    g_cur_test = "ff_flat_shading";
    ff_reset();
    glShadeModel(GL_FLAT);
    glBegin(GL_TRIANGLES);
    glColor3f(1, 0, 0); glVertex2f(-1, -1);
    glColor3f(0, 1, 0); glVertex2f( 1, -1);
    glColor3f(0, 0, 1); glVertex2f( 0,  1);
    glEnd();
    read_px(32, 20, p);
    report(g_cur_test, near_rgb(p, 0, 0, 255, 5), "read %u,%u,%u exp 0,0,255", p[0], p[1], p[2]);

    /* 1.11 lighting */
    g_cur_test = "ff_lighting";
    ff_reset();
    glEnable(GL_LIGHTING); glEnable(GL_LIGHT0); glEnable(GL_COLOR_MATERIAL);
    float lpos[4] = {0, 0, 1, 0}, ldiff[4] = {1, 1, 1, 1}, lamb[4] = {0, 0, 0, 1};
    glLightfv(GL_LIGHT0, GL_POSITION, lpos);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, ldiff);
    glLightfv(GL_LIGHT0, GL_AMBIENT, lamb);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, lamb);
    glColor3f(0, 1, 0); glNormal3f(0, 0, 1);
    glBegin(GL_QUADS); glVertex2f(-1,-1); glVertex2f(1,-1); glVertex2f(1,1); glVertex2f(-1,1); glEnd();
    read_px(32, 32, p);
    report(g_cur_test, near_rgb(p, 0, 255, 0, 10), "read %u,%u,%u exp 0,255,0", p[0], p[1], p[2]);

    /* 1.12 fog */
    g_cur_test = "ff_fog";
    ff_reset();
    glEnable(GL_FOG);
    float fcol[4] = {0, 0, 1, 1};
    glFogi(GL_FOG_MODE, GL_LINEAR); glFogf(GL_FOG_START, 0.0f); glFogf(GL_FOG_END, 2.0f);
    glFogfv(GL_FOG_COLOR, fcol);
    glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(-1, 1, -1, 1, 0, 4);
    glMatrixMode(GL_MODELVIEW); glLoadIdentity();
    glColor3f(1, 0, 0);
    glBegin(GL_QUADS); glVertex3f(-1,-1,-1); glVertex3f(1,-1,-1); glVertex3f(1,1,-1); glVertex3f(-1,1,-1); glEnd();
    read_px(32, 32, p);
    report(g_cur_test, near_rgb(p, 128, 0, 128, 12), "read %u,%u,%u exp ~128,0,128", p[0], p[1], p[2]);

    /* 1.13 lines */
    g_cur_test = "ff_lines";
    ff_reset();
    glColor3f(1, 1, 1);
    glBegin(GL_LINES); glVertex2f(-1, 0); glVertex2f(1, 0); glEnd();
    read_px(32, 32, p); read_px(32, 10, p2);
    report(g_cur_test, near_rgb(p, 255, 255, 255, 5) && near_rgb(p2, 0, 0, 0, 5),
           "read on=%u,%u,%u off=%u,%u,%u", p[0], p[1], p[2], p2[0], p2[1], p2[2]);

    /* 1.14 points size 5 */
    g_cur_test = "ff_points_size5";
    ff_reset();
    glPointSize(5.0f);
    glColor3f(1, 0, 1);
    glBegin(GL_POINTS); glVertex2f(0, 0); glEnd();
    read_px(32, 32, p); read_px(33, 33, p2);
    report(g_cur_test, near_rgb(p, 255, 0, 255, 5) && near_rgb(p2, 255, 0, 255, 5),
           "read c=%u,%u,%u c+1=%u,%u,%u", p[0], p[1], p[2], p2[0], p2[1], p2[2]);

    /* 1.15 display list */
    g_cur_test = "ff_display_list";
    ff_reset();
    GLuint dl = glGenLists(1);
    glNewList(dl, GL_COMPILE);
    glColor3f(0.5f, 1.0f, 0.25f);
    glBegin(GL_QUADS); glVertex2f(-1,-1); glVertex2f(1,-1); glVertex2f(1,1); glVertex2f(-1,1); glEnd();
    glEndList();
    glCallList(dl);
    glDeleteLists(dl, 1);
    read_px(32, 32, p);
    report(g_cur_test, near_rgb(p, 128, 255, 64, 6), "read %u,%u,%u exp 128,255,64", p[0], p[1], p[2]);

    /* 1.16 vertex arrays */
    g_cur_test = "ff_vertex_arrays";
    ff_reset();
    float va_pos[8] = {-1,-1, 1,-1, 1,1, -1,1};
    float va_col[12] = {0,1,1, 0,1,1, 0,1,1, 0,1,1};
    glEnableClientState(GL_VERTEX_ARRAY); glEnableClientState(GL_COLOR_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, va_pos); glColorPointer(3, GL_FLOAT, 0, va_col);
    glDrawArrays(GL_QUADS, 0, 4);
    glDisableClientState(GL_VERTEX_ARRAY); glDisableClientState(GL_COLOR_ARRAY);
    read_px(32, 32, p);
    report(g_cur_test, near_rgb(p, 0, 255, 255, 5), "read %u,%u,%u exp 0,255,255", p[0], p[1], p[2]);

    /* 1.17 glDrawPixels */
    g_cur_test = "ff_draw_pixels";
    ff_reset();
    unsigned char img[16 * 16 * 4];
    for (int i = 0; i < 16 * 16; i++) { img[i*4]=200; img[i*4+1]=100; img[i*4+2]=50; img[i*4+3]=255; }
    glRasterPos2f(-0.5f, -0.5f);
    glDrawPixels(16, 16, GL_RGBA, GL_UNSIGNED_BYTE, img);
    read_px(24, 24, p);
    report(g_cur_test, near_rgb(p, 200, 100, 50, 5), "read %u,%u,%u exp 200,100,50", p[0], p[1], p[2]);

    /* 1.18 glBitmap */
    g_cur_test = "ff_bitmap";
    ff_reset();
    unsigned char bmp[8] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
    glColor3f(1, 1, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glRasterPos2f(0.0f, 0.0f);
    glBitmap(8, 8, 0, 0, 0, 0, bmp);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    read_px(34, 34, p);
    report(g_cur_test, near_rgb(p, 255, 255, 0, 5), "read %u,%u,%u exp 255,255,0", p[0], p[1], p[2]);

    /* 1.19 glTexEnv modulate and replace */
    g_cur_test = "ff_texenv_modulate_replace";
    ff_reset();
    GLuint tex = 0; glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex);
    unsigned char tpx[4] = {200, 200, 200, 255};
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, tpx);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glColor3f(1, 0.5f, 0);
    glBegin(GL_QUADS);
    glTexCoord2f(0,0); glVertex2f(-1,-1); glTexCoord2f(1,0); glVertex2f(0,-1);
    glTexCoord2f(1,1); glVertex2f(0,1); glTexCoord2f(0,1); glVertex2f(-1,1);
    glEnd();
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glBegin(GL_QUADS);
    glTexCoord2f(0,0); glVertex2f(0,-1); glTexCoord2f(1,0); glVertex2f(1,-1);
    glTexCoord2f(1,1); glVertex2f(1,1); glTexCoord2f(0,1); glVertex2f(0,1);
    glEnd();
    read_px(16, 32, p); read_px(48, 32, p2);
    report(g_cur_test, near_rgb(p, 200, 100, 0, 8) && near_rgb(p2, 200, 200, 200, 6),
           "mod=%u,%u,%u rep=%u,%u,%u", p[0], p[1], p[2], p2[0], p2[1], p2[2]);

    /* 1.20 two texture units */
    g_cur_test = "ff_multitexture";
    ff_reset();
    if (p_glActiveTexture && p_glMultiTexCoord2f) {
        GLuint t2[2]; glGenTextures(2, t2);
        unsigned char c0[4] = {255, 128, 255, 255}, c1[4] = {128, 255, 0, 255};
        p_glActiveTexture(GL_TEXTURE0); glEnable(GL_TEXTURE_2D); glBindTexture(GL_TEXTURE_2D, t2[0]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, c0);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
        p_glActiveTexture(GL_TEXTURE1); glEnable(GL_TEXTURE_2D); glBindTexture(GL_TEXTURE_2D, t2[1]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, c1);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
        glBegin(GL_QUADS);
        p_glMultiTexCoord2f(GL_TEXTURE0,0,0); p_glMultiTexCoord2f(GL_TEXTURE1,0,0); glVertex2f(-1,-1);
        p_glMultiTexCoord2f(GL_TEXTURE0,1,0); p_glMultiTexCoord2f(GL_TEXTURE1,1,0); glVertex2f( 1,-1);
        p_glMultiTexCoord2f(GL_TEXTURE0,1,1); p_glMultiTexCoord2f(GL_TEXTURE1,1,1); glVertex2f( 1, 1);
        p_glMultiTexCoord2f(GL_TEXTURE0,0,1); p_glMultiTexCoord2f(GL_TEXTURE1,0,1); glVertex2f(-1, 1);
        glEnd();
        p_glActiveTexture(GL_TEXTURE1); glDisable(GL_TEXTURE_2D);
        p_glActiveTexture(GL_TEXTURE0); glDeleteTextures(2, t2);
        read_px(32, 32, p);
        report(g_cur_test, near_rgb(p, 128, 128, 0, 8), "read %u,%u,%u exp ~128,128,0", p[0], p[1], p[2]);
    } else {
        report(g_cur_test, 0, "missing glActiveTexture/glMultiTexCoord2f");
    }

    /* 1.21 glTexSubImage2D + NPOT (37x29) */
    g_cur_test = "ff_tex_subimage_npot";
    ff_reset();
    unsigned char npot[37 * 29 * 4]; memset(npot, 0, sizeof(npot));
    unsigned char sub[10 * 10 * 4];
    for (int i = 0; i < 100; i++) { sub[i*4]=0; sub[i*4+1]=255; sub[i*4+2]=128; sub[i*4+3]=255; }
    glEnable(GL_TEXTURE_2D); glBindTexture(GL_TEXTURE_2D, tex);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 37, 29, 0, GL_RGBA, GL_UNSIGNED_BYTE, npot);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 14, 10, 10, 10, GL_RGBA, GL_UNSIGNED_BYTE, sub);
    glBegin(GL_QUADS);
    glTexCoord2f(0,0); glVertex2f(-1,-1); glTexCoord2f(1,0); glVertex2f(1,-1);
    glTexCoord2f(1,1); glVertex2f(1,1); glTexCoord2f(0,1); glVertex2f(-1,1);
    glEnd();
    read_px(32, 32, p); read_px(2, 2, p2);
    report(g_cur_test, near_rgb(p, 0, 255, 128, 6) && near_rgb(p2, 0, 0, 0, 5),
           "in=%u,%u,%u out=%u,%u,%u", p[0], p[1], p[2], p2[0], p2[1], p2[2]);

    /* 1.22 wrap modes */
    g_cur_test = "ff_wrap_modes";
    ff_reset();
    unsigned char wtex[8] = {255, 0, 0, 255, 0, 255, 0, 255}; /* 2x1: L=red, R=green */
    glEnable(GL_TEXTURE_2D); glBindTexture(GL_TEXTURE_2D, tex);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, wtex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glBegin(GL_QUADS);
    glTexCoord2f(1.25f,0); glVertex2f(-1,-1); glTexCoord2f(1.25f,0); glVertex2f(0,-1);
    glTexCoord2f(1.25f,1); glVertex2f(0,1); glTexCoord2f(1.25f,1); glVertex2f(-1,1);
    glEnd();
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glBegin(GL_QUADS);
    glTexCoord2f(1.25f,0); glVertex2f(0,-1); glTexCoord2f(1.25f,0); glVertex2f(1,-1);
    glTexCoord2f(1.25f,1); glVertex2f(1,1); glTexCoord2f(1.25f,1); glVertex2f(0,1);
    glEnd();
    read_px(16, 32, p); read_px(48, 32, p2);
    report(g_cur_test, near_rgb(p, 0, 255, 0, 5) && near_rgb(p2, 255, 0, 0, 5),
           "clamp=%u,%u,%u repeat=%u,%u,%u", p[0], p[1], p[2], p2[0], p2[1], p2[2]);

    /* 1.23 mipmaps with glGenerateMipmap */
    g_cur_test = "ff_mipmaps";
    ff_reset();
    if (p_glGenerateMipmap) {
        unsigned char mtex[16 * 16 * 4];
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++) {
                int i = (y * 16 + x) * 4;
                int c = ((x ^ y) & 1);
                mtex[i] = c ? 255 : 0; mtex[i+1] = c ? 0 : 255; mtex[i+2] = 0; mtex[i+3] = 255;
            }
        glEnable(GL_TEXTURE_2D); glBindTexture(GL_TEXTURE_2D, tex);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, mtex);
        p_glGenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
        glViewport(0, 0, 2, 2);
        glBegin(GL_QUADS);
        glTexCoord2f(0,0); glVertex2f(-1,-1); glTexCoord2f(1,0); glVertex2f(1,-1);
        glTexCoord2f(1,1); glVertex2f(1,1); glTexCoord2f(0,1); glVertex2f(-1,1);
        glEnd();
        read_px(0, 0, p);
        report(g_cur_test, near_rgb(p, 128, 128, 0, 15), "read %u,%u,%u exp ~128,128,0", p[0], p[1], p[2]);
    } else {
        report(g_cur_test, 0, "missing glGenerateMipmap");
    }

    /* 1.24 glCopyTexImage2D */
    g_cur_test = "ff_copy_tex_image";
    ff_reset();
    glClearColor(0.25f, 0.5f, 1.0f, 1.0f); glClear(GL_COLOR_BUFFER_BIT);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, 16, 16, 0);
    glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_TEXTURE_2D); glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glBegin(GL_QUADS);
    glTexCoord2f(0,0); glVertex2f(-1,-1); glTexCoord2f(1,0); glVertex2f(1,-1);
    glTexCoord2f(1,1); glVertex2f(1,1); glTexCoord2f(0,1); glVertex2f(-1,1);
    glEnd();
    read_px(32, 32, p);
    report(g_cur_test, near_rgb(p, 64, 128, 255, 6), "read %u,%u,%u exp 64,128,255", p[0], p[1], p[2]);

    /* 1.25 glReadPixels BGRA and DEPTH */
    g_cur_test = "ff_readpixels_bgra_depth";
    ff_reset();
    glEnable(GL_DEPTH_TEST); glDepthFunc(GL_ALWAYS);
    glColor3f(1, 0.5f, 0.25f);
    glBegin(GL_QUADS); glVertex3f(-1,-1,0); glVertex3f(1,-1,0); glVertex3f(1,1,0); glVertex3f(-1,1,0); glEnd();
    unsigned char bgra[4] = {0}; float z = -1.0f;
    glReadPixels(32, 32, 1, 1, GL_BGRA, GL_UNSIGNED_BYTE, bgra);
    glReadPixels(32, 32, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &z);
    int ok_bgra = abs((int)bgra[0] - 64) <= 6 && abs((int)bgra[1] - 128) <= 6 && abs((int)bgra[2] - 255) <= 6;
    int ok_z = fabsf(z - 0.5f) < 0.02f;
    report(g_cur_test, ok_bgra && ok_z, "bgra=%u,%u,%u z=%.3f exp 64,128,255 z=0.5", bgra[0], bgra[1], bgra[2], z);

    /* 1.26 glPushAttrib / glPopAttrib */
    g_cur_test = "ff_push_attrib";
    ff_reset();
    glColor3f(0, 1, 0);
    glPushAttrib(GL_CURRENT_BIT | GL_ENABLE_BIT);
    glColor3f(1, 0, 0); glEnable(GL_SCISSOR_TEST); glScissor(0, 0, 1, 1);
    glPopAttrib();
    glBegin(GL_QUADS); glVertex2f(-1,-1); glVertex2f(1,-1); glVertex2f(1,1); glVertex2f(-1,1); glEnd();
    read_px(32, 32, p);
    report(g_cur_test, near_rgb(p, 0, 255, 0, 5), "read %u,%u,%u exp 0,255,0", p[0], p[1], p[2]);

    glDeleteTextures(1, &tex);
    SwapBuffers(dc); pump();
}

/* ---- Section 2 helpers (OpenGL 3.3 Core) ---- */

static GLuint compile_sh(GLenum type, const char *src) {
    GLuint s = p_glCreateShader(type);
    p_glShaderSource(s, 1, &src, NULL);
    p_glCompileShader(s);
    GLint ok = 0; p_glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512] = "";
        p_glGetShaderInfoLog(s, sizeof(log), NULL, log);
        say("%s: shader compile error: %s", g_cur_test, log);
    }
    return s;
}

static GLuint make_prog(const char *vs, const char *gs, const char *fs) {
    GLuint p = p_glCreateProgram();
    GLuint sv = compile_sh(GL_VERTEX_SHADER, vs);
    p_glAttachShader(p, sv); p_glDeleteShader(sv);
    if (gs) {
        GLuint sg = compile_sh(GL_GEOMETRY_SHADER, gs);
        p_glAttachShader(p, sg); p_glDeleteShader(sg);
    }
    if (fs) {
        GLuint sf = compile_sh(GL_FRAGMENT_SHADER, fs);
        p_glAttachShader(p, sf); p_glDeleteShader(sf);
    }
    p_glLinkProgram(p);
    GLint ok = 0; p_glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) say("%s: program link failed", g_cur_test);
    return p;
}

static const char *FSQ_VS =
    "#version 330 core\n"
    "out vec2 uv;\n"
    "void main(){\n"
    "  vec2 p = vec2((gl_VertexID & 1) * 4 - 1, (gl_VertexID & 2) * 2 - 1);\n"
    "  uv = p * 0.5 + 0.5;\n"
    "  gl_Position = vec4(p, 0.0, 1.0);\n"
    "}\n";

static void core_reset(void) {
    p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, 64, 64);
    glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST); glDisable(GL_CULL_FACE);
    glDisable(GL_PRIMITIVE_RESTART); glDisable(GL_RASTERIZER_DISCARD);
    glDisable(GL_FRAMEBUFFER_SRGB);
    glColorMask(1, 1, 1, 1); glDepthMask(1);
    glClearColor(0, 0, 0, 1); glClearDepth(1.0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

static void run_section2_core(HDC dc) {
    unsigned char p[4], p2[4];
    GLuint empty_vao = 0;
    p_glGenVertexArrays(1, &empty_vao);
    p_glBindVertexArray(empty_vao);

    /* 2.1 VBO + IBO (u16, u32) + DrawElementsBaseVertex */
    g_cur_test = "core_vbo_ibo_basevtx";
    core_reset();
    {
        GLuint prog = make_prog(
            "#version 330 core\nlayout(location=0) in vec2 pos; layout(location=1) in vec3 col; out vec3 c;\n"
            "void main(){ c=col; gl_Position=vec4(pos,0,1); }\n", NULL,
            "#version 330 core\nin vec3 c; out vec4 o; void main(){ o=vec4(c,1); }\n");
        GLuint vao, vbo, ibo;
        p_glGenVertexArrays(1, &vao); p_glGenBuffers(1, &vbo); p_glGenBuffers(1, &ibo);
        p_glBindVertexArray(vao);
        float verts[8 * 5] = {
            /* 0..3: left quad red */
            -1,-1, 1,0,0,   0,-1, 1,0,0,   0,1, 1,0,0,  -1,1, 1,0,0,
            /* 4..7: right quad green (drawn via basevertex=4) */
             0,-1, 0,1,0,   1,-1, 0,1,0,   1,1, 0,1,0,   0,1, 0,1,0
        };
        uint16_t idx16[6] = {0,1,2, 0,2,3};
        uint32_t idx32[6] = {0,1,2, 0,2,3};
        p_glBindBuffer(GL_ARRAY_BUFFER, vbo);
        p_glBufferData(GL_ARRAY_BUFFER, sizeof(verts), verts, GL_STATIC_DRAW);
        p_glEnableVertexAttribArray(0); p_glVertexAttribPointer(0, 2, GL_FLOAT, 0, 20, (void *)0);
        p_glEnableVertexAttribArray(1); p_glVertexAttribPointer(1, 3, GL_FLOAT, 0, 20, (void *)8);
        p_glUseProgram(prog);
        p_glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
        p_glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(idx16), idx16, GL_STATIC_DRAW);
        glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, 0);
        p_glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(idx32), idx32, GL_STATIC_DRAW);
        p_glDrawElementsBaseVertex(GL_TRIANGLES, 6, GL_UNSIGNED_INT, 0, 4);
        read_px(16, 32, p); read_px(48, 32, p2);
        report(g_cur_test, near_rgb(p, 255, 0, 0, 5) && near_rgb(p2, 0, 255, 0, 5),
               "L=%u,%u,%u R=%u,%u,%u", p[0], p[1], p[2], p2[0], p2[1], p2[2]);
        p_glBindVertexArray(empty_vao);
        p_glDeleteBuffers(1, &ibo); p_glDeleteBuffers(1, &vbo); p_glDeleteVertexArrays(1, &vao);
        p_glDeleteProgram(prog);
    }

    /* 2.2 glBufferSubData & glMapBufferRange (write, invalidate, unsynchronized) between draws in one frame */
    g_cur_test = "core_bufsub_maprange";
    core_reset();
    {
        GLuint prog = make_prog(
            "#version 330 core\nlayout(location=0) in vec2 pos; layout(location=1) in vec3 col; out vec3 c;\n"
            "void main(){ c=col; gl_Position=vec4(pos,0,1); }\n", NULL,
            "#version 330 core\nin vec3 c; out vec4 o; void main(){ o=vec4(c,1); }\n");
        GLuint vao, vbo;
        p_glGenVertexArrays(1, &vao); p_glGenBuffers(1, &vbo);
        p_glBindVertexArray(vao); p_glBindBuffer(GL_ARRAY_BUFFER, vbo);
        float q1[4 * 5] = {-1,-1, 1,0,0,  0,-1, 1,0,0,  0,1, 1,0,0,  -1,1, 1,0,0};
        p_glBufferData(GL_ARRAY_BUFFER, sizeof(q1), q1, GL_DYNAMIC_DRAW);
        p_glEnableVertexAttribArray(0); p_glVertexAttribPointer(0, 2, GL_FLOAT, 0, 20, (void *)0);
        p_glEnableVertexAttribArray(1); p_glVertexAttribPointer(1, 3, GL_FLOAT, 0, 20, (void *)8);
        p_glUseProgram(prog);
        glDrawArrays(GL_TRIANGLE_FAN, 0, 4); /* left red */

        /* Map with INVALIDATE_BUFFER_BIT before flush: right green */
        float *m = (float *)p_glMapBufferRange(GL_ARRAY_BUFFER, 0, sizeof(q1),
                                               GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT);
        if (m) {
            float q2[4 * 5] = {0,-1, 0,1,0,  1,-1, 0,1,0,  1,0, 0,1,0,  0,0, 0,1,0};
            memcpy(m, q2, sizeof(q2));
            p_glUnmapBuffer(GL_ARRAY_BUFFER);
        }
        glDrawArrays(GL_TRIANGLE_FAN, 0, 4);

        /* glBufferSubData + UNSYNCHRONIZED: top-right blue */
        float q3[4 * 5] = {0,0, 0,0,1,  1,0, 0,0,1,  1,1, 0,0,1,  0,1, 0,0,1};
        p_glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(q3), q3);
        float *m2 = (float *)p_glMapBufferRange(GL_ARRAY_BUFFER, 0, 20,
                                                GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT);
        if (m2) { m2[2] = 0; m2[3] = 0; m2[4] = 1; p_glUnmapBuffer(GL_ARRAY_BUFFER); }
        glDrawArrays(GL_TRIANGLE_FAN, 0, 4);

        unsigned char p3[4];
        /* the second triangle of each fan is left of its diagonal */
        read_px(4, 56, p); read_px(36, 28, p2); read_px(36, 60, p3);
        int second = near_rgb(p, 255, 0, 0, 5) && near_rgb(p2, 0, 255, 0, 5) && near_rgb(p3, 0, 0, 255, 5);
        read_px(16, 32, p); read_px(48, 16, p2); read_px(48, 48, p3);
        report(g_cur_test,
               second && near_rgb(p, 255, 0, 0, 5) && near_rgb(p2, 0, 255, 0, 5) && near_rgb(p3, 0, 0, 255, 5),
               "second=%d L=%u,%u,%u BR=%u,%u,%u TR=%u,%u,%u",
               second, p[0], p[1], p[2], p2[0], p2[1], p2[2], p3[0], p3[1], p3[2]);
        p_glBindVertexArray(empty_vao);
        p_glDeleteBuffers(1, &vbo); p_glDeleteVertexArrays(1, &vao); p_glDeleteProgram(prog);
    }

    /* 2.3 Uniform Buffer Object */
    g_cur_test = "core_ubo";
    core_reset();
    {
        GLuint prog = make_prog(FSQ_VS, NULL,
            "#version 330 core\nlayout(std140) uniform U { vec4 col; }; out vec4 o;\n"
            "void main(){ o = col; }\n");
        GLuint ubo; p_glGenBuffers(1, &ubo);
        float col[4] = {0.25f, 0.75f, 0.5f, 1.0f};
        p_glBindBuffer(GL_UNIFORM_BUFFER, ubo);
        p_glBufferData(GL_UNIFORM_BUFFER, sizeof(col), col, GL_STATIC_DRAW);
        GLuint blk = p_glGetUniformBlockIndex(prog, "U");
        p_glUniformBlockBinding(prog, blk, 0);
        p_glBindBufferBase(GL_UNIFORM_BUFFER, 0, ubo);
        p_glUseProgram(prog); glDrawArrays(GL_TRIANGLES, 0, 3);
        read_px(32, 32, p);
        report(g_cur_test, near_rgb(p, 64, 191, 128, 6), "read %u,%u,%u exp 64,191,128", p[0], p[1], p[2]);
        p_glDeleteBuffers(1, &ubo); p_glDeleteProgram(prog);
    }

    /* 2.4 Instancing with divisor + integer attributes */
    g_cur_test = "core_instancing_int_attribs";
    core_reset();
    {
        GLuint prog = make_prog(
            "#version 330 core\nlayout(location=0) in vec2 pos; layout(location=1) in ivec4 icol;\n"
            "flat out ivec4 fc;\n"
            "void main(){ fc=icol; gl_Position=vec4(pos.x + float(gl_InstanceID), pos.y, 0, 1); }\n", NULL,
            "#version 330 core\nflat in ivec4 fc; out vec4 o;\n"
            "void main(){ o = vec4(fc) / 255.0; }\n");
        GLuint vao, vb0, vb1;
        p_glGenVertexArrays(1, &vao); p_glGenBuffers(1, &vb0); p_glGenBuffers(1, &vb1);
        p_glBindVertexArray(vao);
        float pos[8] = {-1,-1, 0,-1, 0,1, -1,1};
        int32_t icols[8] = {255, 0, 0, 255,  0, 0, 255, 255};
        p_glBindBuffer(GL_ARRAY_BUFFER, vb0); p_glBufferData(GL_ARRAY_BUFFER, sizeof(pos), pos, GL_STATIC_DRAW);
        p_glEnableVertexAttribArray(0); p_glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, 0);
        p_glBindBuffer(GL_ARRAY_BUFFER, vb1); p_glBufferData(GL_ARRAY_BUFFER, sizeof(icols), icols, GL_STATIC_DRAW);
        p_glEnableVertexAttribArray(1); p_glVertexAttribIPointer(1, 4, GL_INT, 0, 0);
        p_glVertexAttribDivisor(1, 1);
        p_glUseProgram(prog); p_glDrawArraysInstanced(GL_TRIANGLE_FAN, 0, 4, 2);
        read_px(16, 32, p); read_px(48, 32, p2);
        report(g_cur_test, near_rgb(p, 255, 0, 0, 5) && near_rgb(p2, 0, 0, 255, 5),
               "inst0=%u,%u,%u inst1=%u,%u,%u", p[0], p[1], p[2], p2[0], p2[1], p2[2]);
        p_glBindVertexArray(empty_vao);
        p_glDeleteBuffers(1, &vb0); p_glDeleteBuffers(1, &vb1);
        p_glDeleteVertexArrays(1, &vao); p_glDeleteProgram(prog);
    }

    /* 2.5 gl_FrontFacing, gl_FragCoord origin, discard, gl_FragDepth */
    g_cur_test = "core_frag_builtins";
    core_reset();
    {
        /* gl_FrontFacing: left CCW -> green, right CW -> red */
        GLuint prog = make_prog(
            "#version 330 core\n"
            "void main(){ vec2 v[6]=vec2[](vec2(-1,-1),vec2(0,-1),vec2(-0.5,1), vec2(0,-1),vec2(0.5,1),vec2(1,-1));"
            " gl_Position=vec4(v[gl_VertexID],0,1); }\n", NULL,
            "#version 330 core\nout vec4 o; void main(){ o = gl_FrontFacing ? vec4(0,1,0,1) : vec4(1,0,0,1); }\n");
        p_glUseProgram(prog); glDrawArrays(GL_TRIANGLES, 0, 6);
        read_px(16, 16, p); read_px(48, 16, p2);
        int ok_ff = near_rgb(p, 0, 255, 0, 5) && near_rgb(p2, 255, 0, 0, 5);
        p_glDeleteProgram(prog);

        /* gl_FragCoord (lower-left origin!) + discard + gl_FragDepth */
        core_reset();
        glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LESS);
        glClearColor(0, 0, 1, 1); glClearDepth(0.5); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        GLuint prog2 = make_prog(FSQ_VS, NULL,
            "#version 330 core\nout vec4 o;\n"
            "void main(){\n"
            "  if (gl_FragCoord.x < 32.0) discard;\n"
            "  gl_FragDepth = (gl_FragCoord.y < 32.0) ? 0.25 : 0.75;\n"
            "  o = vec4(0, 1, 0, 1);\n"
            "}\n");
        p_glUseProgram(prog2); glDrawArrays(GL_TRIANGLES, 0, 3);
        unsigned char p3[4];
        read_px(16, 16, p);  /* discarded -> blue */
        read_px(48, 16, p2); /* y<32, depth 0.25 < 0.5 -> green */
        read_px(48, 48, p3); /* y>=32, depth 0.75 > 0.5 -> blue */
        int ok_fc = near_rgb(p, 0, 0, 255, 5) && near_rgb(p2, 0, 255, 0, 5) && near_rgb(p3, 0, 0, 255, 5);
        report(g_cur_test, ok_ff && ok_fc,
               "ok_ff=%d ok_fc=%d disc=%u,%u,%u botR=%u,%u,%u topR=%u,%u,%u",
               ok_ff, ok_fc, p[0], p[1], p[2], p2[0], p2[1], p2[2], p3[0], p3[1], p3[2]);
        p_glDeleteProgram(prog2);
    }

    /* 2.6 FBO formats: RGBA8, RGBA16F, R32F, R8, SRGB8_ALPHA8 */
    g_cur_test = "core_fbo_formats";
    core_reset();
    {
        GLint fmts[5] = {GL_RGBA8, GL_RGBA16F, GL_R32F, GL_R8, GL_SRGB8_ALPHA8};
        GLuint prog = make_prog(FSQ_VS, NULL,
            "#version 330 core\nout vec4 o; void main(){ o = vec4(0.5, 0.25, 0.75, 1.0); }\n");
        int all_ok = 1;
        char why[256] = "";
        for (int i = 0; i < 5; i++) {
            GLuint fbo, t;
            p_glGenFramebuffers(1, &fbo); glGenTextures(1, &t);
            glBindTexture(GL_TEXTURE_2D, t);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexImage2D(GL_TEXTURE_2D, 0, fmts[i], 16, 16, 0,
                         (fmts[i] == GL_R32F || fmts[i] == GL_R8) ? GL_RED : GL_RGBA,
                         (fmts[i] == GL_RGBA16F || fmts[i] == GL_R32F) ? GL_FLOAT : GL_UNSIGNED_BYTE, NULL);
            p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
            if (p_glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                all_ok = 0; snprintf(why, sizeof(why), "fmt[%d] incomplete", i);
            } else {
                if (fmts[i] == GL_SRGB8_ALPHA8) glEnable(GL_FRAMEBUFFER_SRGB); else glDisable(GL_FRAMEBUFFER_SRGB);
                glViewport(0, 0, 16, 16);
                p_glUseProgram(prog); glDrawArrays(GL_TRIANGLES, 0, 3);
                if (fmts[i] == GL_R32F) {
                    float rf = 0; glReadPixels(8, 8, 1, 1, GL_RED, GL_FLOAT, &rf);
                    if (fabsf(rf - 0.5f) > 0.02f) { all_ok = 0; snprintf(why, sizeof(why), "R32F=%.3f", rf); }
                } else if (fmts[i] == GL_SRGB8_ALPHA8) {
                    read_px(8, 8, p);
                    /* linear 0.5 -> sRGB ~0.735 -> ~188 */
                    if (abs((int)p[0] - 188) > 10) { all_ok = 0; snprintf(why, sizeof(why), "sRGB=%u", p[0]); }
                } else {
                    read_px(8, 8, p);
                    if (abs((int)p[0] - 128) > 8) { all_ok = 0; snprintf(why, sizeof(why), "fmt[%d] r=%u", i, p[0]); }
                }
            }
            p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glDeleteTextures(1, &t); p_glDeleteFramebuffers(1, &fbo);
        }
        glDisable(GL_FRAMEBUFFER_SRGB);
        p_glDeleteProgram(prog);
        report(g_cur_test, all_ok, "%s", why);
    }

    /* 2.7 FBO MRT (2 render targets) */
    g_cur_test = "core_fbo_mrt";
    core_reset();
    {
        GLuint prog = make_prog(FSQ_VS, NULL,
            "#version 330 core\nlayout(location=0) out vec4 o0; layout(location=1) out vec4 o1;\n"
            "void main(){ o0=vec4(1,0,0,1); o1=vec4(0,1,0,1); }\n");
        GLuint fbo, ts[2];
        p_glGenFramebuffers(1, &fbo); glGenTextures(2, ts);
        p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        for (int i = 0; i < 2; i++) {
            glBindTexture(GL_TEXTURE_2D, ts[i]);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
            p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + i, GL_TEXTURE_2D, ts[i], 0);
        }
        GLenum bufs[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
        p_glDrawBuffers(2, bufs);
        glViewport(0, 0, 16, 16);
        p_glUseProgram(prog); glDrawArrays(GL_TRIANGLES, 0, 3);
        glReadBuffer(GL_COLOR_ATTACHMENT0); read_px(8, 8, p);
        glReadBuffer(GL_COLOR_ATTACHMENT1); read_px(8, 8, p2);
        p_glBindFramebuffer(GL_FRAMEBUFFER, 0); glReadBuffer(GL_BACK);
        report(g_cur_test, near_rgb(p, 255, 0, 0, 5) && near_rgb(p2, 0, 255, 0, 5),
               "rt0=%u,%u,%u rt1=%u,%u,%u", p[0], p[1], p[2], p2[0], p2[1], p2[2]);
        glDeleteTextures(2, ts); p_glDeleteFramebuffers(1, &fbo); p_glDeleteProgram(prog);
    }

    /* 2.8 Depth texture sampled & compared (sampler2DShadow) */
    g_cur_test = "core_depth_shadow";
    core_reset();
    {
        GLuint fbo, dt;
        p_glGenFramebuffers(1, &fbo); glGenTextures(1, &dt);
        glBindTexture(GL_TEXTURE_2D, dt);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LESS);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, 16, 16, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL);
        p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, dt, 0);
        glDrawBuffer(GL_NONE); glReadBuffer(GL_NONE);
        glClearDepth(0.5); glClear(GL_DEPTH_BUFFER_BIT);
        p_glBindFramebuffer(GL_FRAMEBUFFER, 0); glDrawBuffer(GL_BACK); glReadBuffer(GL_BACK);

        GLuint prog = make_prog(FSQ_VS, NULL,
            "#version 330 core\nin vec2 uv; uniform sampler2DShadow sh; out vec4 o;\n"
            "void main(){ float r = (uv.x < 0.5) ? 0.25 : 0.75; float v = texture(sh, vec3(uv, r)); o = vec4(v, v, v, 1); }\n");
        p_glUseProgram(prog); p_glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, dt);
        p_glUniform1i(p_glGetUniformLocation(prog, "sh"), 0);
        glViewport(0, 0, 64, 64); glDrawArrays(GL_TRIANGLES, 0, 3);
        read_px(16, 32, p); read_px(48, 32, p2);
        report(g_cur_test, near_rgb(p, 255, 255, 255, 10) && near_rgb(p2, 0, 0, 0, 10),
               "pass=%u fail=%u exp 255 / 0", p[0], p2[0]);
        glDeleteTextures(1, &dt); p_glDeleteFramebuffers(1, &fbo); p_glDeleteProgram(prog);
    }

    /* 2.9 Renderbuffer + glBlitFramebuffer (normal & flipped) + 4x MSAA resolve */
    g_cur_test = "core_rbo_blit_msaa4x";
    core_reset();
    {
        GLuint prog = make_prog(FSQ_VS, NULL,
            "#version 330 core\nin vec2 uv; out vec4 o; void main(){ o = (uv.y < 0.5) ? vec4(1,0,0,1) : vec4(0,1,0,1); }\n");
        GLuint fbo_ms, rb_ms, fbo_s, rb_s;
        p_glGenFramebuffers(1, &fbo_ms); p_glGenRenderbuffers(1, &rb_ms);
        p_glBindRenderbuffer(GL_RENDERBUFFER, rb_ms);
        p_glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_RGBA8, 32, 32);
        p_glBindFramebuffer(GL_FRAMEBUFFER, fbo_ms);
        p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb_ms);
        glViewport(0, 0, 32, 32); p_glUseProgram(prog); glDrawArrays(GL_TRIANGLES, 0, 3);

        p_glGenFramebuffers(1, &fbo_s); p_glGenRenderbuffers(1, &rb_s);
        p_glBindRenderbuffer(GL_RENDERBUFFER, rb_s);
        p_glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 32, 32);
        p_glBindFramebuffer(GL_FRAMEBUFFER, fbo_s);
        p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb_s);

        /* Resolve 4x MSAA -> single-sample FBO */
        p_glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo_ms);
        p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo_s);
        p_glBlitFramebuffer(0, 0, 32, 32, 0, 0, 32, 32, GL_COLOR_BUFFER_BIT, GL_NEAREST);

        /* Blit normal to left half of default FB, flipped to right half */
        p_glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo_s);
        p_glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        p_glBlitFramebuffer(0, 0, 32, 32, 0, 0, 32, 64, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        p_glBlitFramebuffer(0, 0, 32, 32, 32, 64, 64, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
        read_px(16, 16, p);  /* normal bottom -> red */
        read_px(48, 16, p2); /* flipped bottom -> green */
        report(g_cur_test, near_rgb(p, 255, 0, 0, 5) && near_rgb(p2, 0, 255, 0, 5),
               "norm=%u,%u,%u flip=%u,%u,%u", p[0], p[1], p[2], p2[0], p2[1], p2[2]);
        p_glDeleteRenderbuffers(1, &rb_ms); p_glDeleteFramebuffers(1, &fbo_ms);
        p_glDeleteRenderbuffers(1, &rb_s); p_glDeleteFramebuffers(1, &fbo_s);
        p_glDeleteProgram(prog);
    }

    /* 2.10 Cubemap, 3D texture, 2D array texture */
    g_cur_test = "core_cube_3d_array";
    core_reset();
    {
        unsigned char red[4]={255,0,0,255}, grn[4]={0,255,0,255}, blu[4]={0,0,255,255};
        GLuint tc, t3, ta;
        glGenTextures(1, &tc); glBindTexture(GL_TEXTURE_CUBE_MAP, tc);
        glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        for (int f = 0; f < 6; f++)
            glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, f == 0 ? red : grn);

        glGenTextures(1, &t3); glBindTexture(GL_TEXTURE_3D, t3);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        unsigned char d3[8] = {255,0,0,255, 0,0,255,255};
        p_glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, 1, 1, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, d3);

        glGenTextures(1, &ta); glBindTexture(GL_TEXTURE_2D_ARRAY, ta);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        unsigned char da[8] = {0,255,0,255, 255,255,0,255};
        p_glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 1, 1, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, da);

        GLuint prog = make_prog(FSQ_VS, NULL,
            "#version 330 core\nin vec2 uv; uniform samplerCube sc; uniform sampler3D s3; uniform sampler2DArray sa; out vec4 o;\n"
            "void main(){\n"
            "  if (uv.x < 0.33) o = texture(sc, vec3(1,0,0));\n"
            "  else if (uv.x < 0.66) o = texture(s3, vec3(0.5,0.5,0.75));\n"
            "  else o = texture(sa, vec3(0.5,0.5,1.0));\n"
            "}\n");
        p_glUseProgram(prog);
        p_glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_CUBE_MAP, tc); p_glUniform1i(p_glGetUniformLocation(prog, "sc"), 0);
        p_glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_3D, t3); p_glUniform1i(p_glGetUniformLocation(prog, "s3"), 1);
        p_glActiveTexture(GL_TEXTURE0 + 2); glBindTexture(GL_TEXTURE_2D_ARRAY, ta); p_glUniform1i(p_glGetUniformLocation(prog, "sa"), 2);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        unsigned char p3[4];
        read_px(10, 32, p); read_px(32, 32, p2); read_px(54, 32, p3);
        report(g_cur_test, near_rgb(p,255,0,0,5) && near_rgb(p2,0,0,255,5) && near_rgb(p3,255,255,0,5),
               "cube=%u,%u,%u 3d=%u,%u,%u arr=%u,%u,%u", p[0],p[1],p[2], p2[0],p2[1],p2[2], p3[0],p3[1],p3[2]);
        p_glActiveTexture(GL_TEXTURE0);
        glDeleteTextures(1, &tc); glDeleteTextures(1, &t3); glDeleteTextures(1, &ta); p_glDeleteProgram(prog);
    }

    /* 2.11 texelFetch, textureSize, integer texture, buffer texture, sampler object */
    g_cur_test = "core_fetch_size_uint_tbo_sampler";
    core_reset();
    {
        GLuint ti, tb, tbo, samp;
        glGenTextures(1, &ti); glBindTexture(GL_TEXTURE_2D, ti);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        unsigned char ipx[4 * 4] = {10,20,30,255, 40,50,60,255, 70,80,90,255, 100,150,200,255};
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8UI, 2, 2, 0, GL_RGBA_INTEGER, GL_UNSIGNED_BYTE, ipx);

        p_glGenBuffers(1, &tbo); p_glBindBuffer(GL_TEXTURE_BUFFER, tbo);
        float tbdata[4] = {0.0f, 1.0f, 0.5f, 1.0f};
        p_glBufferData(GL_TEXTURE_BUFFER, sizeof(tbdata), tbdata, GL_STATIC_DRAW);
        glGenTextures(1, &tb); glBindTexture(GL_TEXTURE_BUFFER, tb);
        p_glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, tbo);

        p_glGenSamplers(1, &samp);
        p_glSamplerParameteri(samp, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        p_glSamplerParameteri(samp, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        p_glBindSampler(0, samp);

        GLuint prog = make_prog(FSQ_VS, NULL,
            "#version 330 core\nin vec2 uv; uniform usampler2D ui; uniform samplerBuffer sb; out vec4 o;\n"
            "void main(){\n"
            "  ivec2 sz = textureSize(ui, 0);\n"
            "  if (uv.x < 0.5) { uvec4 v = texelFetch(ui, ivec2(sz.x-1, sz.y-1), 0); o = vec4(v)/255.0; }\n"
            "  else { o = texelFetch(sb, 0); }\n"
            "}\n");
        p_glUseProgram(prog);
        p_glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, ti); p_glUniform1i(p_glGetUniformLocation(prog, "ui"), 0);
        p_glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_BUFFER, tb); p_glUniform1i(p_glGetUniformLocation(prog, "sb"), 1);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        read_px(16, 32, p); read_px(48, 32, p2);
        report(g_cur_test, near_rgb(p, 100, 150, 200, 5) && near_rgb(p2, 0, 255, 128, 5),
               "uint=%u,%u,%u tbo=%u,%u,%u", p[0],p[1],p[2], p2[0],p2[1],p2[2]);
        p_glBindSampler(0, 0); p_glDeleteSamplers(1, &samp);
        p_glActiveTexture(GL_TEXTURE0);
        glDeleteTextures(1, &ti); glDeleteTextures(1, &tb); p_glDeleteBuffers(1, &tbo); p_glDeleteProgram(prog);
    }

    /* 2.12 Primitive restart + triangle strips & fans */
    g_cur_test = "core_prim_restart_strips_fans";
    core_reset();
    {
        GLuint prog = make_prog(
            "#version 330 core\nlayout(location=0) in vec2 pos; void main(){ gl_Position=vec4(pos,0,1); }\n", NULL,
            "#version 330 core\nout vec4 o; void main(){ o=vec4(0,1,0,1); }\n");
        GLuint vao, vbo, ibo;
        p_glGenVertexArrays(1, &vao); p_glGenBuffers(1, &vbo); p_glGenBuffers(1, &ibo);
        p_glBindVertexArray(vao);
        float v[8 * 2] = {-1,-1, -0.5f,-1, -1,1, -0.5f,1,  0.5f,-1, 1,-1, 0.5f,1, 1,1};
        uint16_t idx[9] = {0,1,2,3, 0xFFFF, 4,5,6,7};
        p_glBindBuffer(GL_ARRAY_BUFFER, vbo); p_glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, GL_STATIC_DRAW);
        p_glEnableVertexAttribArray(0); p_glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, 0);
        p_glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo); p_glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(idx), idx, GL_STATIC_DRAW);
        glEnable(GL_PRIMITIVE_RESTART); p_glPrimitiveRestartIndex(0xFFFF);
        p_glUseProgram(prog);
        glDrawElements(GL_TRIANGLE_STRIP, 9, GL_UNSIGNED_SHORT, 0);
        unsigned char pm[4];
        read_px(8, 32, p); read_px(32, 32, pm); read_px(56, 32, p2);
        report(g_cur_test, near_rgb(p,0,255,0,5) && near_rgb(pm,0,0,0,5) && near_rgb(p2,0,255,0,5),
               "L=%u,%u,%u M=%u,%u,%u R=%u,%u,%u", p[0],p[1],p[2], pm[0],pm[1],pm[2], p2[0],p2[1],p2[2]);
        glDisable(GL_PRIMITIVE_RESTART);
        p_glBindVertexArray(empty_vao);
        p_glDeleteBuffers(1, &ibo); p_glDeleteBuffers(1, &vbo); p_glDeleteVertexArrays(1, &vao); p_glDeleteProgram(prog);
    }

    /* 2.13 Geometry shader */
    g_cur_test = "core_geometry_shader";
    core_reset();
    {
        GLuint prog = make_prog(
            "#version 330 core\nvoid main(){ gl_Position=vec4(0,0,0,1); }\n",
            "#version 330 core\nlayout(points) in; layout(triangle_strip, max_vertices=4) out;\n"
            "void main(){\n"
            "  gl_Position=vec4(-1,-1,0,1); EmitVertex();\n"
            "  gl_Position=vec4( 1,-1,0,1); EmitVertex();\n"
            "  gl_Position=vec4(-1, 1,0,1); EmitVertex();\n"
            "  gl_Position=vec4( 1, 1,0,1); EmitVertex();\n"
            "  EndPrimitive();\n"
            "}\n",
            "#version 330 core\nout vec4 o; void main(){ o=vec4(1,0,1,1); }\n");
        p_glUseProgram(prog); glDrawArrays(GL_POINTS, 0, 1);
        read_px(32, 32, p);
        report(g_cur_test, near_rgb(p, 255, 0, 255, 5), "read %u,%u,%u exp 255,0,255", p[0], p[1], p[2]);
        p_glDeleteProgram(prog);
    }

    /* 2.14 Transform feedback */
    g_cur_test = "core_transform_feedback";
    core_reset();
    {
        GLuint prog = p_glCreateProgram();
        GLuint sv = compile_sh(GL_VERTEX_SHADER,
            "#version 330 core\nout float outVal;\n"
            "void main(){ outVal = float(gl_VertexID + 1) * 10.0; gl_Position = vec4(0,0,0,1); }\n");
        p_glAttachShader(prog, sv); p_glDeleteShader(sv);
        const char *varyings[1] = {"outVal"};
        p_glTransformFeedbackVaryings(prog, 1, varyings, GL_INTERLEAVED_ATTRIBS);
        p_glLinkProgram(prog);

        GLuint tfb; p_glGenBuffers(1, &tfb);
        p_glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER, tfb);
        p_glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, 3 * sizeof(float), NULL, GL_STATIC_DRAW);
        p_glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, tfb);
        glEnable(GL_RASTERIZER_DISCARD);
        p_glUseProgram(prog);
        p_glBeginTransformFeedback(GL_POINTS);
        glDrawArrays(GL_POINTS, 0, 3);
        p_glEndTransformFeedback();
        glDisable(GL_RASTERIZER_DISCARD);
        float *res = (float *)p_glMapBufferRange(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 3 * sizeof(float), GL_MAP_READ_BIT);
        float r0 = res ? res[0] : -1, r1 = res ? res[1] : -1, r2 = res ? res[2] : -1;
        if (res) p_glUnmapBuffer(GL_TRANSFORM_FEEDBACK_BUFFER);
        report(g_cur_test, fabsf(r0 - 10.0f) < 0.1f && fabsf(r1 - 20.0f) < 0.1f && fabsf(r2 - 30.0f) < 0.1f,
               "read %.1f,%.1f,%.1f exp 10,20,30", r0, r1, r2);
        p_glDeleteBuffers(1, &tfb); p_glDeleteProgram(prog);
    }

    /* 2.14b Copies between buffers: into part of a uniform buffer from memory and from what the GPU wrote, out of it,
     * and inside it, each with a draw in between */
    g_cur_test = "core_buffer_copies";
    core_reset();
    {
        enum { COPY_READ = 0x8F36, COPY_WRITE = 0x8F37 };
        GLuint prog = make_prog(FSQ_VS, NULL,
            "#version 330 core\nlayout(std140) uniform U { vec4 a, b, c; }; out vec4 o;\n"
            "void main(){ o = vec4(a.r, b.g, c.b, 1.0); }\n");
        GLuint xf = p_glCreateProgram(), sv = compile_sh(GL_VERTEX_SHADER,
            "#version 330 core\nout vec4 v;\nvoid main(){ v = vec4(0.0, 0.0, 1.0, 1.0); gl_Position = vec4(0,0,0,1); }\n");
        p_glAttachShader(xf, sv); p_glDeleteShader(sv);
        const char *vary[1] = {"v"};
        p_glTransformFeedbackVaryings(xf, 1, vary, GL_INTERLEAVED_ATTRIBS); p_glLinkProgram(xf);
        float zero[12] = {0}, green[8] = {9, 9, 9, 9, 0, 1, 0, 1}, redd[4] = {1, 0, 0, 1};
        GLuint b[4]; p_glGenBuffers(4, b); /* uniform, source, feedback, result */
        p_glBindBuffer(GL_UNIFORM_BUFFER, b[0]); p_glBufferData(GL_UNIFORM_BUFFER, 48, zero, GL_STATIC_DRAW);
        p_glBindBuffer(COPY_READ, b[1]); p_glBufferData(COPY_READ, 32, green, GL_STATIC_DRAW);
        p_glUniformBlockBinding(prog, p_glGetUniformBlockIndex(prog, "U"), 0);
        p_glBindBufferBase(GL_UNIFORM_BUFFER, 0, b[0]);
        unsigned char q[4][4]; memset(q, 0, sizeof q);
        p_glUseProgram(prog); glDrawArrays(GL_TRIANGLES, 0, 3); read_px(32, 32, q[0]);
        p_glCopyBufferSubData(COPY_READ, GL_UNIFORM_BUFFER, 16, 16, 16);
        glDrawArrays(GL_TRIANGLES, 0, 3); read_px(32, 32, q[1]);
        p_glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, b[2]);
        p_glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, 32, NULL, GL_STATIC_DRAW);
        glEnable(GL_RASTERIZER_DISCARD); p_glUseProgram(xf);
        p_glBeginTransformFeedback(GL_POINTS); glDrawArrays(GL_POINTS, 0, 2); p_glEndTransformFeedback();
        glDisable(GL_RASTERIZER_DISCARD);
        p_glCopyBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, GL_UNIFORM_BUFFER, 16, 32, 16);
        p_glUseProgram(prog); glDrawArrays(GL_TRIANGLES, 0, 3); read_px(32, 32, q[2]);
        p_glBufferSubData(GL_UNIFORM_BUFFER, 16, 16, redd);
        p_glCopyBufferSubData(GL_UNIFORM_BUFFER, GL_UNIFORM_BUFFER, 16, 0, 16);
        glDrawArrays(GL_TRIANGLES, 0, 3); read_px(32, 32, q[3]);
        p_glBindBuffer(COPY_WRITE, b[3]); p_glBufferData(COPY_WRITE, 64, NULL, GL_STATIC_DRAW);
        p_glCopyBufferSubData(GL_UNIFORM_BUFFER, COPY_WRITE, 16, 32, 32);
        float r[8] = {0}, *m = (float *)p_glMapBufferRange(COPY_WRITE, 32, 32, GL_MAP_READ_BIT);
        if (m) { memcpy(r, m, sizeof r); p_glUnmapBuffer(COPY_WRITE); }
        GLenum e = glGetError();
        report(g_cur_test, near_rgb(q[0], 0, 0, 0, 3) && near_rgb(q[1], 0, 255, 0, 3) && near_rgb(q[2], 0, 255, 255, 3) &&
               near_rgb(q[3], 255, 0, 255, 3) && r[0] == 1 && r[1] == 0 && r[6] == 1 && !e,
               "start %u,%u,%u memory %u,%u,%u GPU %u,%u,%u inside %u,%u,%u out %g,%g,%g; glGetError=0x%x", q[0][0], q[0][1], q[0][2],
               q[1][0], q[1][1], q[1][2], q[2][0], q[2][1], q[2][2], q[3][0], q[3][1], q[3][2], r[0], r[1], r[6], e);
        p_glDeleteBuffers(4, b); p_glDeleteProgram(prog); p_glDeleteProgram(xf);
    }

    /* 2.15 Occlusion query, Timer query, Sync objects */
    g_cur_test = "core_queries_sync";
    core_reset();
    {
        GLuint prog = make_prog(FSQ_VS, NULL, "#version 330 core\nout vec4 o; void main(){ o=vec4(1); }\n");
        GLuint q[2]; p_glGenQueries(2, q);
        p_glUseProgram(prog);
        p_glBeginQuery(GL_SAMPLES_PASSED, q[0]);
        p_glBeginQuery(GL_TIME_ELAPSED, q[1]);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        p_glEndQuery(GL_TIME_ELAPSED);
        p_glEndQuery(GL_SAMPLES_PASSED);
        GLsync sy = p_glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        GLenum wres = p_glClientWaitSync(sy, GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull);
        p_glDeleteSync(sy);
        GLuint samples = 0; GLuint64 ns = 0;
        p_glGetQueryObjectuiv(q[0], GL_QUERY_RESULT, &samples);
        p_glGetQueryObjectui64v(q[1], GL_QUERY_RESULT, &ns);
        int ok = (samples >= 64 * 64) && (wres == GL_ALREADY_SIGNALED || wres == GL_CONDITION_SATISFIED);
        report(g_cur_test, ok, "samples=%u ns=%llu sync=0x%x", samples, (unsigned long long)ns, (unsigned)wres);
        p_glDeleteQueries(2, q); p_glDeleteProgram(prog);
    }

    /* 2.16 PBO upload and readback */
    g_cur_test = "core_pbo_upload_readback";
    core_reset();
    {
        GLuint pbo_up, pbo_dn, t;
        p_glGenBuffers(1, &pbo_up); p_glGenBuffers(1, &pbo_dn); glGenTextures(1, &t);
        unsigned char px[4] = {12, 180, 240, 255};
        p_glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo_up);
        p_glBufferData(GL_PIXEL_UNPACK_BUFFER, 4, px, GL_STREAM_DRAW);
        glBindTexture(GL_TEXTURE_2D, t);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, (void *)0);
        p_glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);

        GLuint prog = make_prog(FSQ_VS, NULL,
            "#version 330 core\nin vec2 uv; uniform sampler2D s; out vec4 o; void main(){ o=texture(s,uv); }\n");
        p_glUseProgram(prog); glDrawArrays(GL_TRIANGLES, 0, 3);

        p_glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo_dn);
        p_glBufferData(GL_PIXEL_PACK_BUFFER, 4, NULL, GL_STREAM_READ);
        glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, (void *)0);
        unsigned char *m = (unsigned char *)p_glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, 4, GL_MAP_READ_BIT);
        if (m) { memcpy(p, m, 4); p_glUnmapBuffer(GL_PIXEL_PACK_BUFFER); } else memset(p, 0, 4);
        p_glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        report(g_cur_test, near_rgb(p, 12, 180, 240, 5), "read %u,%u,%u exp 12,180,240", p[0], p[1], p[2]);
        glDeleteTextures(1, &t); p_glDeleteBuffers(1, &pbo_up); p_glDeleteBuffers(1, &pbo_dn); p_glDeleteProgram(prog);
    }

    /* 2.17 Color mask, blend equation, dual-source blending */
    g_cur_test = "core_colormask_blendeq_dual";
    core_reset();
    {
        GLuint prog = make_prog(FSQ_VS, NULL,
            "#version 330 core\nout vec4 o; void main(){ o=vec4(0.5, 0.5, 0.5, 1.0); }\n");
        glClearColor(1, 1, 1, 1); glClear(GL_COLOR_BUFFER_BIT);
        glColorMask(1, 0, 1, 1);
        glEnable(GL_BLEND); p_glBlendEquation(GL_FUNC_SUBTRACT); glBlendFunc(GL_ONE, GL_ONE);
        /* SRC - DST = (0.5 - 1.0) -> clamped 0 on R,B; G masked -> stays 1 */
        p_glUseProgram(prog); glDrawArrays(GL_TRIANGLES, 0, 3);
        read_px(32, 32, p);
        int ok1 = near_rgb(p, 0, 255, 0, 5);
        p_glDeleteProgram(prog);

        /* Dual-source blending */
        glColorMask(1, 1, 1, 1); p_glBlendEquation(GL_FUNC_ADD);
        glClearColor(0.5f, 0.5f, 0.5f, 1.0f); glClear(GL_COLOR_BUFFER_BIT);
        GLuint dp = p_glCreateProgram();
        GLuint sv = compile_sh(GL_VERTEX_SHADER, FSQ_VS);
        GLuint sf = compile_sh(GL_FRAGMENT_SHADER,
            "#version 330 core\nout vec4 c0; out vec4 c1;\n"
            "void main(){ c0=vec4(0.25,0,0,1); c1=vec4(0.5,0.5,0.5,1); }\n");
        p_glAttachShader(dp, sv); p_glAttachShader(dp, sf);
        p_glDeleteShader(sv); p_glDeleteShader(sf);
        p_glBindFragDataLocationIndexed(dp, 0, 0, "c0");
        p_glBindFragDataLocationIndexed(dp, 0, 1, "c1");
        p_glLinkProgram(dp);
        glBlendFunc(GL_ONE, GL_SRC1_COLOR); /* c0 + c1 * dst = (0.25 + 0.25, 0.25, 0.25) */
        p_glUseProgram(dp); glDrawArrays(GL_TRIANGLES, 0, 3);
        read_px(32, 32, p2);
        int ok2 = near_rgb(p2, 128, 64, 64, 8);
        report(g_cur_test, ok1 && ok2, "mask_sub=%u,%u,%u dual=%u,%u,%u", p[0],p[1],p[2], p2[0],p2[1],p2[2]);
        p_glDeleteProgram(dp);
    }

    /* 2.18 Loop + uniform array, signed idiv/imod, derivatives */
    g_cur_test = "core_loop_idiv_deriv";
    core_reset();
    {
        GLuint prog = make_prog(FSQ_VS, NULL,
            "#version 330 core\nin vec2 uv; uniform vec4 arr[4]; out vec4 o;\n"
            "void main(){\n"
            "  vec4 sum = vec4(0);\n"
            "  for (int i = 0; i < 4; i++) sum += arr[i];\n"
            "  int a = -7, b = 2, c = 7;\n"
            "  int q = a / b; /* -3 */\n"
            "  int r = c % b; /* 1 */\n"
            "  float dx = dFdx(uv.x) * 64.0; /* ~1.0 */\n"
            "  o = vec4(sum.r, (q == -3 && r == 1) ? 1.0 : 0.0, clamp(dx, 0.0, 1.0), 1.0);\n"
            "}\n");
        float arr[16] = {0.25f,0,0,0, 0.25f,0,0,0, 0.25f,0,0,0, 0.25f,0,0,0};
        p_glUseProgram(prog);
        p_glUniform4fv(p_glGetUniformLocation(prog, "arr"), 4, arr);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        read_px(32, 32, p);
        report(g_cur_test, near_rgb(p, 255, 255, 255, 10), "read %u,%u,%u exp 255,255,255", p[0], p[1], p[2]);
        p_glDeleteProgram(prog);
    }

    /* 2.19 Integer varyings with flat (signed & unsigned, scalar & vector) */
    g_cur_test = "core_flat_int_varyings";
    core_reset();
    {
        GLuint prog = make_prog(
            "#version 330 core\n"
            "layout(location=0) in vec2 pos;\n"
            "layout(location=1) in ivec2 si;\n"
            "layout(location=2) in uvec2 ui;\n"
            "flat out ivec2 v_si;\n"
            "flat out uvec2 v_ui;\n"
            "flat out int v_tag;\n"
            "void main(){\n"
            "  v_si = si + ivec2(10, -5);\n"
            "  v_ui = ui ^ uvec2(0xFFu, 0x0Fu);\n"
            "  v_tag = si.x - int(ui.y);\n"
            "  gl_Position = vec4(pos, 0.0, 1.0);\n"
            "}\n", NULL,
            "#version 330 core\n"
            "flat in ivec2 v_si;\n"
            "flat in uvec2 v_ui;\n"
            "flat in int v_tag;\n"
            "out vec4 o;\n"
            "void main(){\n"
            "  float r = (v_si.x == -32 && v_si.y == 95) ? 1.0 : 0.0;\n"
            "  float g = (v_ui.x == 0xAAu && v_ui.y == 0xF5u) ? 1.0 : 0.0;\n"
            "  float b = (v_tag == -292) ? 1.0 : 0.0;\n"
            "  if (v_si.x == 210) { r = 0.0; g = (v_ui.x == 0x55u) ? 1.0 : 0.0; b = (v_tag == 190) ? 1.0 : 0.0; }\n"
            "  o = vec4(r, g, b, 1.0);\n"
            "}\n");
        GLuint vao, vb_pos, vb_si, vb_ui;
        p_glGenVertexArrays(1, &vao);
        p_glGenBuffers(1, &vb_pos); p_glGenBuffers(1, &vb_si); p_glGenBuffers(1, &vb_ui);
        p_glBindVertexArray(vao);
        float pos[6 * 2] = {
            -1,-1,  0,-1, -1, 1,   /* left tri (provoking vtx 2) */
             0,-1,  1,-1,  1, 1    /* right tri (provoking vtx 5) */
        };
        /* vtx 2: si=(-42, 100) -> (-32, 95); ui=(0x55, 250) -> (0xAA, 0xF5); tag=-42-250=-292 -> (255,255,255)
         * vtx 5: si=(200, 10) -> (210, 5); ui=(0xAA, 10) -> (0x55, 5); tag=200-10=190 -> (0,255,255) */
        int32_t si[6 * 2] = {
            1,1,  2,2, -42,100,
            3,3,  4,4, 200, 10
        };
        uint32_t ui[6 * 2] = {
            0,0,  0,0, 0x55u,250u,
            0,0,  0,0, 0xAAu, 10u
        };
        p_glBindBuffer(GL_ARRAY_BUFFER, vb_pos); p_glBufferData(GL_ARRAY_BUFFER, sizeof(pos), pos, GL_STATIC_DRAW);
        p_glEnableVertexAttribArray(0); p_glVertexAttribPointer(0, 2, GL_FLOAT, 0, 0, 0);
        p_glBindBuffer(GL_ARRAY_BUFFER, vb_si); p_glBufferData(GL_ARRAY_BUFFER, sizeof(si), si, GL_STATIC_DRAW);
        p_glEnableVertexAttribArray(1); p_glVertexAttribIPointer(1, 2, GL_INT, 0, 0);
        p_glBindBuffer(GL_ARRAY_BUFFER, vb_ui); p_glBufferData(GL_ARRAY_BUFFER, sizeof(ui), ui, GL_STATIC_DRAW);
        p_glEnableVertexAttribArray(2); p_glVertexAttribIPointer(2, 2, GL_UNSIGNED_INT, 0, 0);
        p_glUseProgram(prog);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        read_px(10, 20, p); read_px(54, 20, p2);
        report(g_cur_test, near_rgb(p, 255, 255, 255, 5) && near_rgb(p2, 0, 255, 255, 5),
               "L=%u,%u,%u R=%u,%u,%u exp 255,255,255 / 0,255,255", p[0],p[1],p[2], p2[0],p2[1],p2[2]);
        p_glBindVertexArray(empty_vao);
        p_glDeleteBuffers(1, &vb_pos); p_glDeleteBuffers(1, &vb_si); p_glDeleteBuffers(1, &vb_ui);
        p_glDeleteVertexArrays(1, &vao); p_glDeleteProgram(prog);
    }

    /* 2.20 Buffer deleted right after a draw that uses it (before flush) */
    g_cur_test = "core_delete_buf_after_draw";
    core_reset();
    {
        GLuint prog = make_prog(
            "#version 330 core\nlayout(location=0) in vec2 pos; layout(location=1) in vec3 col; out vec3 c;\n"
            "void main(){ c=col; gl_Position=vec4(pos,0,1); }\n", NULL,
            "#version 330 core\nin vec3 c; out vec4 o; void main(){ o=vec4(c,1); }\n");
        p_glUseProgram(prog);
        uint16_t idx[6] = {0,1,2, 0,2,3};
        for (int i = 0; i < 16; i++) {
            float x0 = (i < 8) ? -1.0f : 0.0f;
            float x1 = (i < 8) ?  0.0f : 1.0f;
            float r = (i < 8) ? 1.0f : 0.0f;
            float g = (i < 8) ? 0.0f : 1.0f;
            float b = (i == 7 || i == 15) ? 0.5f : 0.0f;
            float verts[4 * 5] = {
                x0,-1, r,g,b,  x1,-1, r,g,b,  x1,1, r,g,b,  x0,1, r,g,b
            };
            GLuint vao, vbo, ibo;
            p_glGenVertexArrays(1, &vao); p_glGenBuffers(1, &vbo); p_glGenBuffers(1, &ibo);
            p_glBindVertexArray(vao);
            p_glBindBuffer(GL_ARRAY_BUFFER, vbo);
            p_glBufferData(GL_ARRAY_BUFFER, sizeof(verts), verts, GL_STREAM_DRAW);
            p_glEnableVertexAttribArray(0); p_glVertexAttribPointer(0, 2, GL_FLOAT, 0, 20, (void *)0);
            p_glEnableVertexAttribArray(1); p_glVertexAttribPointer(1, 3, GL_FLOAT, 0, 20, (void *)8);
            p_glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
            p_glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(idx), idx, GL_STREAM_DRAW);
            glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, 0);
            /* Delete VBO/IBO/VAO immediately without flushing! */
            p_glBindVertexArray(empty_vao);
            p_glDeleteBuffers(1, &ibo);
            p_glDeleteBuffers(1, &vbo);
            p_glDeleteVertexArrays(1, &vao);
        }
        read_px(16, 32, p); read_px(48, 32, p2);
        report(g_cur_test, near_rgb(p, 255, 0, 128, 6) && near_rgb(p2, 0, 255, 128, 6),
               "L=%u,%u,%u R=%u,%u,%u exp 255,0,128 / 0,255,128", p[0],p[1],p[2], p2[0],p2[1],p2[2]);
        p_glDeleteProgram(prog);
    }

    p_glDeleteVertexArrays(1, &empty_vao);
    SwapBuffers(dc); pump();
}

/* ---- Section 3: Multi-window, multi-context, resize, threads, stress ---- */

struct thread_args {
    HDC dc;
    HGLRC share_rc;
    GLuint tex_id;
    int ok;
};

static DWORD WINAPI tex_thread_proc(LPVOID param) {
    struct thread_args *a = (struct thread_args *)param;
    if (!wglMakeCurrent(a->dc, a->share_rc)) { a->ok = 0; return 1; }
    unsigned char px[4] = {0, 200, 255, 255};
    glGenTextures(1, &a->tex_id);
    glBindTexture(GL_TEXTURE_2D, a->tex_id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glFinish();
    wglMakeCurrent(NULL, NULL);
    a->ok = (a->tex_id != 0);
    return 0;
}

struct concurrent_draw_args {
    HDC dc;
    HGLRC rc;
    GLuint tex_id;
    HANDLE start_ev;
    int iters;
    int ok;
    unsigned char last_px[4];
};

static DWORD WINAPI concurrent_draw_thread_proc(LPVOID param) {
    struct concurrent_draw_args *a = (struct concurrent_draw_args *)param;
    if (!wglMakeCurrent(a->dc, a->rc)) { a->ok = 0; return 1; }
    WaitForSingleObject(a->start_ev, 5000);
    int all_ok = 1;
    for (int i = 0; i < a->iters; i++) {
        ff_reset();
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, a->tex_id);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
        glBegin(GL_QUADS);
        glTexCoord2f(0,0); glVertex2f(-1,-1); glTexCoord2f(1,0); glVertex2f(1,-1);
        glTexCoord2f(1,1); glVertex2f(1,1); glTexCoord2f(0,1); glVertex2f(-1,1);
        glEnd();
        glFlush();
        if ((i & 7) == 7) {
            read_px(32, 32, a->last_px);
            int is_red = near_rgb(a->last_px, 255, 0, 0, 10);
            int is_grn = near_rgb(a->last_px, 0, 255, 0, 10);
            if (!is_red && !is_grn)
                all_ok = 0;
        }
    }
    glFinish();
    wglMakeCurrent(NULL, NULL);
    a->ok = all_ok;
    return 0;
}

static void run_section3_multictx(HWND w1, HDC dc1, HGLRC rc1) {
    unsigned char p[4], p2[4];

    /* 3.1 Two windows with their own contexts drawn in turns */
    g_cur_test = "mc_two_windows";
    {
        HDC dc2; HWND w2 = make_win("glsuite-2", 64, 64, &dc2);
        HGLRC rc2 = wglCreateContext(dc2);
        wglMakeCurrent(dc1, rc1); glViewport(0,0,64,64); glClearColor(1,0,0,1); glClear(GL_COLOR_BUFFER_BIT);
        wglMakeCurrent(dc2, rc2); glViewport(0,0,64,64); glClearColor(0,1,0,1); glClear(GL_COLOR_BUFFER_BIT);
        wglMakeCurrent(dc1, rc1); read_px(32, 32, p); SwapBuffers(dc1);
        wglMakeCurrent(dc2, rc2); read_px(32, 32, p2); SwapBuffers(dc2);
        wglMakeCurrent(dc1, rc1);
        report(g_cur_test, near_rgb(p,255,0,0,5) && near_rgb(p2,0,255,0,5),
               "w1=%u,%u,%u w2=%u,%u,%u", p[0],p[1],p[2], p2[0],p2[1],p2[2]);
        wglDeleteContext(rc2); ReleaseDC(w2, dc2); DestroyWindow(w2); pump();
    }

    /* 3.2 Two contexts on one window sharing textures */
    g_cur_test = "mc_two_ctx_shared_tex";
    {
        HGLRC rc2 = wglCreateContext(dc1);
        wglShareLists(rc1, rc2);
        wglMakeCurrent(dc1, rc2);
        GLuint stex = 0; unsigned char px[4] = {255, 128, 0, 255};
        glGenTextures(1, &stex); glBindTexture(GL_TEXTURE_2D, stex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
        glFinish();

        wglMakeCurrent(dc1, rc1);
        ff_reset(); glEnable(GL_TEXTURE_2D); glBindTexture(GL_TEXTURE_2D, stex);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
        glBegin(GL_QUADS);
        glTexCoord2f(0,0); glVertex2f(-1,-1); glTexCoord2f(1,0); glVertex2f(1,-1);
        glTexCoord2f(1,1); glVertex2f(1,1); glTexCoord2f(0,1); glVertex2f(-1,1);
        glEnd();
        read_px(32, 32, p);
        report(g_cur_test, near_rgb(p, 255, 128, 0, 5), "read %u,%u,%u exp 255,128,0", p[0], p[1], p[2]);
        glDeleteTextures(1, &stex); wglDeleteContext(rc2);
    }

    /* 3.3 Resize of window between frames */
    g_cur_test = "mc_window_resize";
    {
        RECT r = {0, 0, 128, 96}; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, 0);
        SetWindowPos(w1, 0, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
        pump();
        glViewport(0, 0, 128, 96); glClearColor(0, 0.5f, 1, 1); glClear(GL_COLOR_BUFFER_BIT);
        SwapBuffers(dc1);
        glClearColor(0, 1, 0.5f, 1); glClear(GL_COLOR_BUFFER_BIT);
        read_px(100, 80, p);
        report(g_cur_test, near_rgb(p, 0, 255, 128, 5), "read(100,80)=%u,%u,%u exp 0,255,128", p[0], p[1], p[2]);
        SwapBuffers(dc1);
    }

    /* 3.4 Second thread creating texture in shared context */
    g_cur_test = "mc_thread_shared_tex";
    {
        HGLRC rc_th = wglCreateContext(dc1);
        wglShareLists(rc1, rc_th);
        struct thread_args ta = {dc1, rc_th, 0, 0};
        HANDLE th = CreateThread(NULL, 0, tex_thread_proc, &ta, 0, NULL);
        WaitForSingleObject(th, 10000);
        CloseHandle(th);
        wglMakeCurrent(dc1, rc1);
        ff_reset();
        if (ta.ok && ta.tex_id) {
            glEnable(GL_TEXTURE_2D); glBindTexture(GL_TEXTURE_2D, ta.tex_id);
            glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
            glBegin(GL_QUADS);
            glTexCoord2f(0,0); glVertex2f(-1,-1); glTexCoord2f(1,0); glVertex2f(1,-1);
            glTexCoord2f(1,1); glVertex2f(1,1); glTexCoord2f(0,1); glVertex2f(-1,1);
            glEnd();
            read_px(32, 32, p);
            glDeleteTextures(1, &ta.tex_id);
        } else {
            memset(p, 0, 4);
        }
        wglDeleteContext(rc_th);
        report(g_cur_test, ta.ok && near_rgb(p, 0, 200, 255, 5), "th_ok=%d read=%u,%u,%u", ta.ok, p[0], p[1], p[2]);
    }

    /* 3.5 2000 textures and buffers created and deleted */
    g_cur_test = "mc_stress_2000_objs";
    {
        unsigned char px[4] = {1, 2, 3, 255};
        for (int i = 0; i < 2000; i++) {
            GLuint t = 0, b = 0;
            glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
            glDeleteTextures(1, &t);
            if (p_glGenBuffers) {
                p_glGenBuffers(1, &b); p_glBindBuffer(GL_ARRAY_BUFFER, b);
                p_glBufferData(GL_ARRAY_BUFFER, 16, px, GL_STATIC_DRAW);
                p_glDeleteBuffers(1, &b);
            }
        }
        ff_reset(); glClearColor(0.5f, 0.25f, 0.75f, 1); glClear(GL_COLOR_BUFFER_BIT);
        read_px(32, 32, p);
        report(g_cur_test, near_rgb(p, 128, 64, 191, 6), "read %u,%u,%u", p[0], p[1], p[2]);
    }

    /* 3.6 Destroy and recreate context 20 times */
    g_cur_test = "mc_stress_20_contexts";
    {
        int ok = 1;
        for (int i = 0; i < 20; i++) {
            HGLRC c = wglCreateContext(dc1);
            if (!c || !wglMakeCurrent(dc1, c)) { ok = 0; break; }
            glViewport(0, 0, 64, 64); glClearColor(0, 1, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
            wglMakeCurrent(NULL, NULL);
            wglDeleteContext(c);
        }
        wglMakeCurrent(dc1, rc1);
        ff_reset(); glClearColor(0, 1, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
        read_px(32, 32, p);
        report(g_cur_test, ok && near_rgb(p, 0, 255, 0, 5), "ok=%d read=%u,%u,%u", ok, p[0], p[1], p[2]);
    }

    /* 3.7 Two threads drawing in their own contexts at once, sharing a texture that one updates */
    g_cur_test = "mc_two_threads_draw_shared_tex";
    {
        HDC dc2; HWND w2 = make_win("glsuite-mt", 64, 64, &dc2);
        HGLRC rc2 = wglCreateContext(dc2);
        wglShareLists(rc1, rc2);
        wglMakeCurrent(dc1, rc1);

        unsigned char red_img[16 * 16 * 4], grn_img[16 * 16 * 4];
        for (int i = 0; i < 16 * 16; i++) {
            red_img[i*4+0] = 255; red_img[i*4+1] = 0;   red_img[i*4+2] = 0; red_img[i*4+3] = 255;
            grn_img[i*4+0] = 0;   grn_img[i*4+1] = 255; grn_img[i*4+2] = 0; grn_img[i*4+3] = 255;
        }
        GLuint stex = 0;
        glGenTextures(1, &stex);
        glBindTexture(GL_TEXTURE_2D, stex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, red_img);
        glFinish();

        HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL);
        struct concurrent_draw_args cda;
        memset(&cda, 0, sizeof(cda));
        cda.dc = dc2; cda.rc = rc2; cda.tex_id = stex; cda.start_ev = ev; cda.iters = 40;
        HANDLE th = CreateThread(NULL, 0, concurrent_draw_thread_proc, &cda, 0, NULL);
        SetEvent(ev);

        for (int i = 0; i < 40; i++) {
            glBindTexture(GL_TEXTURE_2D, stex);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE,
                            (i & 1) ? grn_img : red_img);
            ff_reset();
            glEnable(GL_TEXTURE_2D);
            glBindTexture(GL_TEXTURE_2D, stex);
            glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
            glBegin(GL_QUADS);
            glTexCoord2f(0,0); glVertex2f(-1,-1); glTexCoord2f(1,0); glVertex2f(1,-1);
            glTexCoord2f(1,1); glVertex2f(1,1); glTexCoord2f(0,1); glVertex2f(-1,1);
            glEnd();
            glFlush();
        }
        read_px(32, 32, p); /* last iteration i=39 (odd) -> green */
        WaitForSingleObject(th, 15000);
        CloseHandle(th);
        CloseHandle(ev);

        glDeleteTextures(1, &stex);
        wglDeleteContext(rc2); ReleaseDC(w2, dc2); DestroyWindow(w2); pump();
        report(g_cur_test, cda.ok && near_rgb(p, 0, 255, 0, 8),
               "th_ok=%d th_px=%u,%u,%u main=%u,%u,%u",
               cda.ok, cda.last_px[0], cda.last_px[1], cda.last_px[2], p[0], p[1], p[2]);
    }

    /* 3.8 Window destroyed while its context is current */
    g_cur_test = "mc_destroy_win_while_current";
    {
        HDC dc2; HWND w2 = make_win("glsuite-dead", 64, 64, &dc2);
        HGLRC rc2 = wglCreateContext(dc2);
        int ok = (rc2 != NULL && wglMakeCurrent(dc2, rc2));
        if (ok) {
            ff_reset();
            glClearColor(1, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
            SwapBuffers(dc2);
            /* Destroy the window while rc2 is still current on dc2. */
            DestroyWindow(w2);
            pump();
            /* Draw, flush, and swap on the dead window's current context: must not crash. */
            glClearColor(0, 0, 1, 1); glClear(GL_COLOR_BUFFER_BIT);
            glColor3f(1, 1, 0);
            glBegin(GL_QUADS); glVertex2f(-1,-1); glVertex2f(1,-1); glVertex2f(1,1); glVertex2f(-1,1); glEnd();
            glFlush();
            SwapBuffers(dc2);
            wglMakeCurrent(NULL, NULL);
        }
        if (rc2) wglDeleteContext(rc2);
        ReleaseDC(w2, dc2);

        wglMakeCurrent(dc1, rc1);
        ff_reset(); glClearColor(0, 1, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
        read_px(32, 32, p);
        report(g_cur_test, ok && near_rgb(p, 0, 255, 0, 5), "ok=%d main=%u,%u,%u", ok, p[0], p[1], p[2]);
    }
}

int main(void) {
    SetUnhandledExceptionFilter(crash_handler);
    g_com = fopen("\\\\.\\COM1", "w");

    WNDCLASSA wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = GetModuleHandleA(0);
    wc.lpszClassName = "glsuite";
    wc.style = CS_OWNDC;
    RegisterClassA(&wc);

    HDC dc;
    HWND w = make_win("glsuite", 64, 64, &dc);
    HGLRC compat = wglCreateContext(dc);
    if (!compat || !wglMakeCurrent(dc, compat)) {
        say("init: FAIL (no compat context, err=%lu)", (unsigned long)GetLastError());
        return 1;
    }
    load_procs();
    say("glsuite: version=%s renderer=%s", glGetString(GL_VERSION), glGetString(GL_RENDERER));

    /* Section 1: Compatibility context */
    run_section1_compat(dc);

    /* Section 2: 3.3 Core context */
    HGLRC core = NULL;
    if (p_wglCreateContextAttribsARB) {
        int attribs[] = {
            WGL_CONTEXT_MAJOR_VERSION_ARB, 3,
            WGL_CONTEXT_MINOR_VERSION_ARB, 3,
            WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB,
            0
        };
        core = p_wglCreateContextAttribsARB(dc, 0, attribs);
    }
    if (core && wglMakeCurrent(dc, core)) {
        load_procs();
        run_section2_core(dc);
        wglMakeCurrent(dc, compat);
        wglDeleteContext(core);
    } else {
        say("core_context: FAIL (could not create 3.3 core context)");
        g_fail++;
    }

    /* Section 3: Multi-window, multi-context, resize, threads, stress */
    run_section3_multictx(w, dc, compat);

    wglMakeCurrent(NULL, NULL);
    wglDeleteContext(compat);
    ReleaseDC(w, dc);
    DestroyWindow(w);

    say("summary: %d PASS, %d FAIL", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
