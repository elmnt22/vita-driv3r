/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* gl_api.h - the OpenGL subset d3d9gl uses: GL 2.1 plus framebuffer objects
 * and S3TC, all of which vitaGL also provides. On Windows the entry points
 * past GL 1.1 are loaded through wglGetProcAddress (gl_win.c). */
#pragma once

#ifdef _WIN32
#include <windows.h>
#include <GL/gl.h>

typedef char GLchar;
typedef ptrdiff_t GLsizeiptr;
typedef ptrdiff_t GLintptr;

#define GL_FRAGMENT_SHADER                0x8B30
#define GL_VERTEX_SHADER                  0x8B31
#define GL_COMPILE_STATUS                 0x8B81
#define GL_LINK_STATUS                    0x8B82
#define GL_INFO_LOG_LENGTH                0x8B84
#define GL_ARRAY_BUFFER                   0x8892
#define GL_ELEMENT_ARRAY_BUFFER           0x8893
#define GL_STREAM_DRAW                    0x88E0
#define GL_STATIC_DRAW                    0x88E4
#define GL_DYNAMIC_DRAW                   0x88E8
#define GL_TEXTURE0                       0x84C0
#define GL_TEXTURE_CUBE_MAP               0x8513
#define GL_TEXTURE_CUBE_MAP_POSITIVE_X    0x8515
#define GL_CLAMP_TO_EDGE                  0x812F
#define GL_CLAMP_TO_BORDER                0x812D
#define GL_MIRRORED_REPEAT                0x8370
#define GL_TEXTURE_BASE_LEVEL             0x813C
#define GL_TEXTURE_MAX_LEVEL              0x813D
#define GL_TEXTURE_LOD_BIAS               0x8501
#define GL_TEXTURE_MAX_ANISOTROPY_EXT     0x84FE
#define GL_BGRA                           0x80E1
#define GL_UNSIGNED_SHORT_5_6_5           0x8363
#define GL_UNSIGNED_SHORT_4_4_4_4_REV     0x8365
#define GL_UNSIGNED_SHORT_1_5_5_5_REV     0x8366
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT  0x83F1
#define GL_COMPRESSED_RGBA_S3TC_DXT3_EXT  0x83F2
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT  0x83F3
#define GL_FRAMEBUFFER                    0x8D40
#define GL_RENDERBUFFER                   0x8D41
#define GL_COLOR_ATTACHMENT0              0x8CE0
#define GL_DEPTH_ATTACHMENT               0x8D00
#define GL_STENCIL_ATTACHMENT             0x8D20
#define GL_DEPTH24_STENCIL8               0x88F0
#define GL_FRAMEBUFFER_COMPLETE           0x8CD5
#define GL_FUNC_ADD                       0x8006
#define GL_MIN                            0x8007
#define GL_MAX                            0x8008
#define GL_FUNC_SUBTRACT                  0x800A
#define GL_FUNC_REVERSE_SUBTRACT          0x800B
#define GL_CONSTANT_COLOR                 0x8001
#define GL_ONE_MINUS_CONSTANT_COLOR       0x8002
#define GL_INCR_WRAP                      0x8507
#define GL_DECR_WRAP                      0x8508
#define GL_RGBA8                          0x8058
#define GL_RGB8                           0x8051

#define GL_FUNCS(X) \
    X(GLuint, glCreateShader, (GLenum type)) \
    X(void, glShaderSource, (GLuint sh, GLsizei n, const GLchar* const* src, const GLint* len)) \
    X(void, glCompileShader, (GLuint sh)) \
    X(void, glGetShaderiv, (GLuint sh, GLenum p, GLint* v)) \
    X(void, glGetShaderInfoLog, (GLuint sh, GLsizei n, GLsizei* len, GLchar* log)) \
    X(void, glDeleteShader, (GLuint sh)) \
    X(GLuint, glCreateProgram, (void)) \
    X(void, glAttachShader, (GLuint p, GLuint sh)) \
    X(void, glBindAttribLocation, (GLuint p, GLuint i, const GLchar* name)) \
    X(void, glLinkProgram, (GLuint p)) \
    X(void, glGetProgramiv, (GLuint p, GLenum q, GLint* v)) \
    X(void, glGetProgramInfoLog, (GLuint p, GLsizei n, GLsizei* len, GLchar* log)) \
    X(void, glUseProgram, (GLuint p)) \
    X(void, glDeleteProgram, (GLuint p)) \
    X(GLint, glGetUniformLocation, (GLuint p, const GLchar* name)) \
    X(void, glUniform1i, (GLint loc, GLint v)) \
    X(void, glUniform4fv, (GLint loc, GLsizei n, const GLfloat* v)) \
    X(void, glUniformMatrix4fv, (GLint loc, GLsizei n, GLboolean t, const GLfloat* v)) \
    X(void, glGenBuffers, (GLsizei n, GLuint* b)) \
    X(void, glDeleteBuffers, (GLsizei n, const GLuint* b)) \
    X(void, glBindBuffer, (GLenum t, GLuint b)) \
    X(void, glBufferData, (GLenum t, GLsizeiptr n, const void* d, GLenum u)) \
    X(void, glBufferSubData, (GLenum t, GLintptr o, GLsizeiptr n, const void* d)) \
    X(void, glVertexAttribPointer, (GLuint i, GLint n, GLenum t, GLboolean norm, GLsizei stride, const void* p)) \
    X(void, glEnableVertexAttribArray, (GLuint i)) \
    X(void, glDisableVertexAttribArray, (GLuint i)) \
    X(void, glActiveTexture, (GLenum t)) \
    X(void, glCompressedTexImage2D, (GLenum t, GLint lv, GLenum f, GLsizei w, GLsizei h, GLint b, GLsizei n, const void* d)) \
    X(void, glCompressedTexSubImage2D, (GLenum t, GLint lv, GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLsizei n, const void* d)) \
    X(void, glGenFramebuffers, (GLsizei n, GLuint* f)) \
    X(void, glDeleteFramebuffers, (GLsizei n, const GLuint* f)) \
    X(void, glBindFramebuffer, (GLenum t, GLuint f)) \
    X(void, glFramebufferTexture2D, (GLenum t, GLenum a, GLenum tt, GLuint tex, GLint lv)) \
    X(void, glFramebufferRenderbuffer, (GLenum t, GLenum a, GLenum rt, GLuint rb)) \
    X(GLenum, glCheckFramebufferStatus, (GLenum t)) \
    X(void, glGenRenderbuffers, (GLsizei n, GLuint* r)) \
    X(void, glDeleteRenderbuffers, (GLsizei n, const GLuint* r)) \
    X(void, glBindRenderbuffer, (GLenum t, GLuint r)) \
    X(void, glRenderbufferStorage, (GLenum t, GLenum f, GLsizei w, GLsizei h)) \
    X(void, glBlendFuncSeparate, (GLenum sc, GLenum dc, GLenum sa, GLenum da)) \
    X(void, glBlendEquationSeparate, (GLenum c, GLenum a)) \
    X(void, glBlendColor, (GLfloat r, GLfloat g, GLfloat b, GLfloat a)) \
    X(void, glStencilFuncSeparate, (GLenum face, GLenum f, GLint ref, GLuint mask)) \
    X(void, glStencilOpSeparate, (GLenum face, GLenum sf, GLenum zf, GLenum zp))

#define GL_DECLARE(ret, name, args) extern ret (APIENTRY* p_##name) args;
GL_FUNCS(GL_DECLARE)
#undef GL_DECLARE
#define glCreateShader p_glCreateShader
#define glShaderSource p_glShaderSource
#define glCompileShader p_glCompileShader
#define glGetShaderiv p_glGetShaderiv
#define glGetShaderInfoLog p_glGetShaderInfoLog
#define glDeleteShader p_glDeleteShader
#define glCreateProgram p_glCreateProgram
#define glAttachShader p_glAttachShader
#define glBindAttribLocation p_glBindAttribLocation
#define glLinkProgram p_glLinkProgram
#define glGetProgramiv p_glGetProgramiv
#define glGetProgramInfoLog p_glGetProgramInfoLog
#define glUseProgram p_glUseProgram
#define glDeleteProgram p_glDeleteProgram
#define glGetUniformLocation p_glGetUniformLocation
#define glUniform1i p_glUniform1i
#define glUniform4fv p_glUniform4fv
#define glUniformMatrix4fv p_glUniformMatrix4fv
#define glGenBuffers p_glGenBuffers
#define glDeleteBuffers p_glDeleteBuffers
#define glBindBuffer p_glBindBuffer
#define glBufferData p_glBufferData
#define glBufferSubData p_glBufferSubData
#define glVertexAttribPointer p_glVertexAttribPointer
#define glEnableVertexAttribArray p_glEnableVertexAttribArray
#define glDisableVertexAttribArray p_glDisableVertexAttribArray
#define glActiveTexture p_glActiveTexture
#define glCompressedTexImage2D p_glCompressedTexImage2D
#define glCompressedTexSubImage2D p_glCompressedTexSubImage2D
#define glGenFramebuffers p_glGenFramebuffers
#define glDeleteFramebuffers p_glDeleteFramebuffers
#define glBindFramebuffer p_glBindFramebuffer
#define glFramebufferTexture2D p_glFramebufferTexture2D
#define glFramebufferRenderbuffer p_glFramebufferRenderbuffer
#define glCheckFramebufferStatus p_glCheckFramebufferStatus
#define glGenRenderbuffers p_glGenRenderbuffers
#define glDeleteRenderbuffers p_glDeleteRenderbuffers
#define glBindRenderbuffer p_glBindRenderbuffer
#define glRenderbufferStorage p_glRenderbufferStorage
#define glBlendFuncSeparate p_glBlendFuncSeparate
#define glBlendEquationSeparate p_glBlendEquationSeparate
#define glBlendColor p_glBlendColor
#define glStencilFuncSeparate p_glStencilFuncSeparate
#define glStencilOpSeparate p_glStencilOpSeparate

/* gl_win.c: a context on a window, its presentation, and the loader. */
int  glwin_create(HWND wnd);         /* make a context current on wnd; 0 on failure */
void glwin_swap(int interval);       /* interval: 0 immediate, 1 vsync */
void glwin_client_size(int* w, int* h);
void glwin_set_client_size(int w, int h);
#else
#include <stdint.h>
#include <vitaGL.h>   /* the linked copy's (VITAGL_INCLUDE): its enums moved */
#ifndef GL_NEVER
#define GL_NEVER 0x0200   /* the comparisons from GL_NEVER to GL_ALWAYS, which d3d9gl counts through */
#endif
int  glwin_create(uint32_t wnd);     /* gl_vita.c: vitaGL at the native 960x544 */
void glwin_swap(int interval);
int  glwin_pool_full(uint32_t bytes, int drawing); /* an upload of bytes wants a swap first (drawing: a frame of play is half drawn) */
void glwin_swap_now(void);           /* a swap with nothing new drawn, the display bound */
void glwin_client_size(int* w, int* h);
void glwin_set_client_size(int w, int h);
void gl9_prep_programs(void);        /* d3d9gl_dev.c: builds the listed programs the cache lacks, at boot */
int glwin_vs_precise(void);   /* gl_vita.c: vertex shaders compiled precisely (O2, no fast maths) */
void glwin_shader_half(int half);    /* gl_vita.c: pixel shaders compiled from here at half precision, or full */
extern volatile int gl9_ps_half_want; /* d3d9gl_dev.c: Select+Left's choice (D3D9GL_PS_HALF=2), -1 none */
extern int gl9_ps_half_ab;
void glwin_keep_depth(void);           /* gl_vita.c: the bound framebuffer keeps its depth between scenes */
void glwin_depth_texture(int w, int h); /* the active unit's texture reads the read framebuffer's depth */
#include "glq.h"   /* GL on its own thread: the calls below it become the queue's */
#endif
