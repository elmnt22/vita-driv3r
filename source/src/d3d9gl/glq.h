/* SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md */
/* glq.h - vitaGL on a core of its own (glq.c). The device's GL calls go into
 * a ring that a worker thread on core 1 runs, so vitaGL's share of a frame
 * (~17 ms of 1100 draws, run 93) overlaps the game's next draws instead of
 * adding to them. Calls that change state or draw are queued, their arrays
 * copied; calls that answer something (names, logs, pixels, a mapping) first
 * wait for the worker to finish what is queued, then run on the caller's
 * thread as before. D3D9GL_GLTHREAD=0 turns the worker off (every call is
 * direct again).
 *
 * Included at the end of gl_api.h on the Vita (and the sim, which builds the
 * Vita's code): the gl* names below become the queue's. glq.c itself, which
 * calls vitaGL, defines GLQ_IMPL first. */
#pragma once
#include <stdint.h>

extern int glq_on;                  /* the worker is running */
void glq_start(void);               /* gl_vita.c, after vitaGL is up */
void glq_sync(void);                /* the worker idle and the queue empty: GL may be called directly */
void glq_kick(void);                /* wake the worker for what is queued */
void glq_release(void);             /* after a sync: GL back to the worker now, not at the next queued call */
/* a vertex or index buffer's new bytes (d3d9gl_obj.c b_Unlock): bind, a new
 * store of size if discard, and n bytes at lo through an unsynchronized
 * mapping, the bytes copied now */
void glq_buffer_write(GLenum target, GLuint buf, uint32_t size, int discard, uint32_t lo, uint32_t n, const void* src);
void glq_swap(int interval);
/* the worker's thread pointer: on it, the calls run directly (the device's
 * draws replayed there, D3D9GL_DEFER, d3d9gl_dev.c) */
extern uint32_t glq_worker_tp;
#if defined(__arm__)
static inline uint32_t glq_tp(void) { uint32_t v; __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(v)); return v; }
#else   /* the sim */
int sceKernelGetThreadId(void);
static inline uint32_t glq_tp(void) { return (uint32_t)sceKernelGetThreadId(); }
#endif
#define glq_direct() (!glq_on || glq_tp() == glq_worker_tp)
/* fn(args) on the worker, in order with the queued calls: fill the nw words
 * glq_call returns, then glq_call_end(nw) */
typedef void (*glq_fn)(const uint32_t* a);
uint32_t* glq_call(glq_fn fn, uint32_t nw);
void glq_call_end(uint32_t nw);        /* gl_vita.c glwin_swap: queue the swap, at most one frame ahead */
/* the sim's: make GL current on the calling thread (1) or let it go (0);
 * and the window's events, which only the main thread may take */
extern void (*glq_attach_hook)(int on);
extern void (*glq_frame_hook)(void);

#ifndef GLQ_IMPL
void glq_glActiveTexture(GLenum t);
void glq_glBindTexture(GLenum t, GLuint tex);
void glq_glTexParameteri(GLenum t, GLenum p, GLint v);
void glq_glTexParameterf(GLenum t, GLenum p, GLfloat v);
void glq_glEnable(GLenum c);
void glq_glDisable(GLenum c);
void glq_glViewport(GLint x, GLint y, GLsizei w, GLsizei h);
void glq_glScissor(GLint x, GLint y, GLsizei w, GLsizei h);
void glq_glDepthRange(GLdouble n, GLdouble f);
void glq_glDepthFunc(GLenum f);
void glq_glDepthMask(GLboolean m);
void glq_glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a);
void glq_glFrontFace(GLenum m);
void glq_glCullFace(GLenum m);
void glq_glBlendFuncSeparate(GLenum sc, GLenum dc, GLenum sa, GLenum da);
void glq_glBlendEquationSeparate(GLenum c, GLenum a);
void glq_glStencilFunc(GLenum f, GLint ref, GLuint mask);
void glq_glStencilOp(GLenum sf, GLenum zf, GLenum zp);
void glq_glStencilFuncSeparate(GLenum face, GLenum f, GLint ref, GLuint mask);
void glq_glStencilOpSeparate(GLenum face, GLenum sf, GLenum zf, GLenum zp);
void glq_glStencilMask(GLuint m);
void glq_glPolygonOffset(GLfloat f, GLfloat u);
void glq_glUseProgram(GLuint p);
void glq_glUniform1i(GLint loc, GLint v);
void glq_glUniform4fv(GLint loc, GLsizei n, const GLfloat* v);
void glq_vglUniform4fvOffset(GLint loc, GLint first, GLsizei n, const GLfloat* v);
void glq_glUniformMatrix4fv(GLint loc, GLsizei n, GLboolean t, const GLfloat* v);
void glq_glBindBuffer(GLenum t, GLuint b);
void glq_glBufferData(GLenum t, GLsizeiptr n, const void* d, GLenum u);
void glq_glVertexAttribPointer(GLuint i, GLint n, GLenum t, GLboolean norm, GLsizei stride, const void* p);
void glq_glEnableVertexAttribArray(GLuint i);
void glq_glDisableVertexAttribArray(GLuint i);
void glq_glDrawArrays(GLenum m, GLint first, GLsizei n);
void glq_glDrawElements(GLenum m, GLsizei n, GLenum t, const void* off);
void glq_glDrawElementsBaseVertex(GLenum m, GLsizei n, GLenum t, const void* off, GLint base);
void glq_glBindFramebuffer(GLenum t, GLuint f);
void glq_glClear(GLbitfield bits);
void glq_glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
void glq_glClearDepth(GLdouble d);
void glq_glClearStencil(GLint s);
void glq_glPixelStorei(GLenum p, GLint v);

/* queued */
#define glActiveTexture glq_glActiveTexture
#define glBindTexture glq_glBindTexture
#define glTexParameteri glq_glTexParameteri
#define glTexParameterf glq_glTexParameterf
#define glEnable glq_glEnable
#define glDisable glq_glDisable
#define glViewport glq_glViewport
#define glScissor glq_glScissor
#define glDepthRange glq_glDepthRange
#define glDepthFunc glq_glDepthFunc
#define glDepthMask glq_glDepthMask
#define glColorMask glq_glColorMask
#define glFrontFace glq_glFrontFace
#define glCullFace glq_glCullFace
#define glBlendFuncSeparate glq_glBlendFuncSeparate
#define glBlendEquationSeparate glq_glBlendEquationSeparate
#define glStencilFunc glq_glStencilFunc
#define glStencilOp glq_glStencilOp
#define glStencilFuncSeparate glq_glStencilFuncSeparate
#define glStencilOpSeparate glq_glStencilOpSeparate
#define glStencilMask glq_glStencilMask
#define glPolygonOffset glq_glPolygonOffset
#define glUseProgram glq_glUseProgram
#define glUniform1i glq_glUniform1i
#define glUniform4fv glq_glUniform4fv
#define vglUniform4fvOffset glq_vglUniform4fvOffset
#define glUniformMatrix4fv glq_glUniformMatrix4fv
#define glBindBuffer glq_glBindBuffer
#define glBufferData glq_glBufferData
#define glVertexAttribPointer glq_glVertexAttribPointer
#define glEnableVertexAttribArray glq_glEnableVertexAttribArray
#define glDisableVertexAttribArray glq_glDisableVertexAttribArray
#define glDrawArrays glq_glDrawArrays
#define glDrawElements glq_glDrawElements
#define glDrawElementsBaseVertex glq_glDrawElementsBaseVertex
#define glBindFramebuffer glq_glBindFramebuffer
#define glClear glq_glClear
#define glClearColor glq_glClearColor
#define glClearDepth glq_glClearDepth
#define glClearStencil glq_glClearStencil
#define glPixelStorei glq_glPixelStorei

/* answered: the queue drained first, then the call itself */
#define glGenTextures(...) (glq_sync(), glGenTextures(__VA_ARGS__))
#define glDeleteTextures(...) (glq_sync(), glDeleteTextures(__VA_ARGS__))
#define glTexImage2D(...) (glq_sync(), glTexImage2D(__VA_ARGS__))
#define glTexSubImage2D(...) (glq_sync(), glTexSubImage2D(__VA_ARGS__))
#define glCompressedTexImage2D(...) (glq_sync(), glCompressedTexImage2D(__VA_ARGS__))
#define glCompressedTexSubImage2D(...) (glq_sync(), glCompressedTexSubImage2D(__VA_ARGS__))
#define glGetTexImage(...) (glq_sync(), glGetTexImage(__VA_ARGS__))
#define glGetTexLevelParameteriv(...) (glq_sync(), glGetTexLevelParameteriv(__VA_ARGS__))
#define glGenBuffers(...) (glq_sync(), glGenBuffers(__VA_ARGS__))
#define glDeleteBuffers(...) (glq_sync(), glDeleteBuffers(__VA_ARGS__))
#define glBufferSubData(...) (glq_sync(), glBufferSubData(__VA_ARGS__))
#define glMapBufferRange(...) (glq_sync(), glMapBufferRange(__VA_ARGS__))
#define glUnmapBuffer(...) (glq_sync(), glUnmapBuffer(__VA_ARGS__))
#define glGenFramebuffers(...) (glq_sync(), glGenFramebuffers(__VA_ARGS__))
#define glDeleteFramebuffers(...) (glq_sync(), glDeleteFramebuffers(__VA_ARGS__))
#define glFramebufferTexture2D(...) (glq_sync(), glFramebufferTexture2D(__VA_ARGS__))
#define glFramebufferRenderbuffer(...) (glq_sync(), glFramebufferRenderbuffer(__VA_ARGS__))
#define glCheckFramebufferStatus(...) (glq_sync(), glCheckFramebufferStatus(__VA_ARGS__))
#define glGenRenderbuffers(...) (glq_sync(), glGenRenderbuffers(__VA_ARGS__))
#define glDeleteRenderbuffers(...) (glq_sync(), glDeleteRenderbuffers(__VA_ARGS__))
#define glBindRenderbuffer(...) (glq_sync(), glBindRenderbuffer(__VA_ARGS__))
#define glRenderbufferStorage(...) (glq_sync(), glRenderbufferStorage(__VA_ARGS__))
#define glCreateShader(...) (glq_sync(), glCreateShader(__VA_ARGS__))
#define glShaderSource(...) (glq_sync(), glShaderSource(__VA_ARGS__))
#define glCompileShader(...) (glq_sync(), glCompileShader(__VA_ARGS__))
#define glGetShaderiv(...) (glq_sync(), glGetShaderiv(__VA_ARGS__))
#define glGetShaderInfoLog(...) (glq_sync(), glGetShaderInfoLog(__VA_ARGS__))
#define glDeleteShader(...) (glq_sync(), glDeleteShader(__VA_ARGS__))
#define glCreateProgram(...) (glq_sync(), glCreateProgram(__VA_ARGS__))
#define glAttachShader(...) (glq_sync(), glAttachShader(__VA_ARGS__))
#define glBindAttribLocation(...) (glq_sync(), glBindAttribLocation(__VA_ARGS__))
#define glLinkProgram(...) (glq_sync(), glLinkProgram(__VA_ARGS__))
#define glGetProgramiv(...) (glq_sync(), glGetProgramiv(__VA_ARGS__))
#define glGetProgramInfoLog(...) (glq_sync(), glGetProgramInfoLog(__VA_ARGS__))
#define glDeleteProgram(...) (glq_sync(), glDeleteProgram(__VA_ARGS__))
#define glGetUniformLocation(...) (glq_sync(), glGetUniformLocation(__VA_ARGS__))
#define glGetIntegerv(...) (glq_sync(), glGetIntegerv(__VA_ARGS__))
#define glGetError(...) (glq_sync(), glGetError(__VA_ARGS__))
#define glGetString(...) (glq_sync(), glGetString(__VA_ARGS__))
#define glReadPixels(...) (glq_sync(), glReadPixels(__VA_ARGS__))
#define vglGetTexDataPointer(...) (glq_sync(), vglGetTexDataPointer(__VA_ARGS__))
#define vglSwapBuffers(...) (glq_sync(), vglSwapBuffers(__VA_ARGS__))
#define vglWaitVblankStart(...) (glq_sync(), vglWaitVblankStart(__VA_ARGS__))
#endif
