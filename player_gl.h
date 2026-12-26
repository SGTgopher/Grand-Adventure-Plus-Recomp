/* X11 and OpenGL declarations for gpu.c, written out because WSL has the libraries but not the headers. */
#include <stdint.h>
#include <stddef.h>
#if defined _WIN32 || defined PLAT
#include "plat.h"
void (*glXGetProcAddress(const unsigned char*))(void);
void glFlush(void);
void glFinish(void);
#else
typedef struct _XDisplay Display;
typedef unsigned long XID;
typedef struct { void* visual; unsigned long visualid; int screen, depth, class_; unsigned long rm, gm, bm; int cmap, bits; } XVisualInfo;
typedef struct {
    unsigned long background_pixmap, background_pixel, border_pixmap, border_pixel;
    int bit_gravity, win_gravity, backing_store;
    unsigned long backing_planes, backing_pixel;
    int save_under;
    long event_mask, do_not_propagate_mask;
    int override_redirect;
    XID colormap, cursor;
} XSetWindowAttributes;
typedef union {
    int type;
    struct { int type; unsigned long serial; int send_event; Display* display; XID event, window; int x, y, width, height; } configure;
    long pad[24];
} XEvent;
Display* XOpenDisplay(const char*);
int XInitThreads(void);
void glFlush(void);
int XDefaultScreen(Display*);
XID XRootWindow(Display*, int);
XID XCreateColormap(Display*, XID, void*, int);
XID XCreateWindow(Display*, XID, int, int, unsigned, unsigned, unsigned, int, unsigned, void*, unsigned long, XSetWindowAttributes*);
int XMapWindow(Display*, XID);
int XChangeProperty(Display*, XID, unsigned long, unsigned long, int, int, const unsigned char*, int);
int XStoreName(Display*, XID, const char*);
int XPending(Display*);
int XNextEvent(Display*, XEvent*);
unsigned long XLookupKeysym(void*, int);
unsigned long XInternAtom(Display*, const char*, int);
int XSetWMProtocols(Display*, XID, unsigned long*, int);
int XkbSetDetectableAutoRepeat(Display*, int, int*);
XVisualInfo* glXChooseVisual(Display*, int, int*);
void* glXCreateContext(Display*, XVisualInfo*, void*, int);
int glXMakeCurrent(Display*, XID, void*);
void glXSwapBuffers(Display*, XID);
void (*glXGetProcAddress(const unsigned char*))(void);
#endif

typedef unsigned GLenum, GLuint, GLbitfield;
typedef int GLint, GLsizei;
typedef float GLfloat;
typedef unsigned char GLboolean;
typedef void* GLsync;
#ifdef PLAT                                      /* core profile, all a Mac has beyond OpenGL 2.1: vertex arrays are objects, no glBegin */
#define GL_CORE 1
#define GLSL "#version 150\n"
#define GLSL_BLEND "#version 150\n"
#else
#define GLSL "#version 130\n"
#define GLSL_BLEND "#version 140\n"
#endif
enum { GL_TRIANGLES = 4, GL_DEPTH_BUFFER_BIT = 0x100, GL_COLOR_BUFFER_BIT = 0x4000, GL_FRONT = 0x404, GL_BACK = 0x405,
    GL_FRONT_AND_BACK = 0x408, GL_CCW = 0x901, GL_CULL_FACE = 0xB44, GL_DEPTH_TEST = 0xB71, GL_BLEND = 0xBE2, GL_SCISSOR_TEST = 0xC11,
    GL_PACK_ALIGNMENT = 0xD05, GL_TEXTURE_2D = 0xDE1, GL_UNSIGNED_BYTE = 0x1401, GL_FLOAT = 0x1406, GL_RGB = 0x1907, GL_RGBA = 0x1908,
    GL_NEAREST = 0x2600, GL_LINEAR = 0x2601, GL_TEXTURE_MAG_FILTER = 0x2800, GL_TEXTURE_MIN_FILTER = 0x2801, GL_TEXTURE_WRAP_S = 0x2802,
    GL_TEXTURE_WRAP_T = 0x2803, GL_RGBA8 = 0x8058, GL_TEXTURE0 = 0x84C0, GL_DEPTH_COMPONENT24 = 0x81A6, GL_ARRAY_BUFFER = 0x8892,
    GL_STREAM_DRAW = 0x88E0, GL_FRAGMENT_SHADER = 0x8B30, GL_VERTEX_SHADER = 0x8B31, GL_COMPILE_STATUS = 0x8B81,
    GL_READ_FRAMEBUFFER = 0x8CA8, GL_DRAW_FRAMEBUFFER = 0x8CA9, GL_COLOR_ATTACHMENT0 = 0x8CE0, GL_DEPTH_ATTACHMENT = 0x8D00,
    GL_FRAMEBUFFER = 0x8D40, GL_RENDERBUFFER = 0x8D41 };

/* OpenGL 1.0/1.1: exported by libGL directly */
const unsigned char* glGetString(GLenum);
void glGenTextures(GLsizei, GLuint*), glBindTexture(GLenum, GLuint), glDeleteTextures(GLsizei, const GLuint*);
void glTexImage2D(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*), glTexParameteri(GLenum, GLenum, GLint);
void glViewport(GLint, GLint, GLsizei, GLsizei);
void glEnable(GLenum), glDisable(GLenum), glDepthFunc(GLenum), glDepthMask(GLboolean), glColorMask(GLboolean, GLboolean, GLboolean, GLboolean);
void glBlendFunc(GLenum, GLenum), glFrontFace(GLenum), glCullFace(GLenum), glScissor(GLint, GLint, GLsizei, GLsizei);
void glClear(GLbitfield), glClearColor(GLfloat, GLfloat, GLfloat, GLfloat), glClearDepth(double), glDrawArrays(GLenum, GLint, GLsizei);
void glBegin(GLenum), glEnd(void), glTexCoord2f(GLfloat, GLfloat), glVertex2f(GLfloat, GLfloat), glTexEnvi(GLenum, GLenum, GLint);
void glGetIntegerv(GLenum, GLint*), glGetTexParameteriv(GLenum, GLenum, GLint*);
void glDrawElements(GLenum, GLsizei, GLenum, const void*);
void glPixelStorei(GLenum, GLint), glReadPixels(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*);

/* newer functions, fetched at run time */
#define GL_FUNCS(F) \
    F(void, glGenerateMipmap, (GLenum)) \
    F(GLuint, glCreateShader, (GLenum)) F(void, glShaderSource, (GLuint, GLsizei, const char**, const GLint*)) \
    F(void, glCompileShader, (GLuint)) F(void, glGetShaderiv, (GLuint, GLenum, GLint*)) \
    F(void, glGetShaderInfoLog, (GLuint, GLsizei, GLsizei*, char*)) F(GLuint, glCreateProgram, (void)) \
    F(void, glAttachShader, (GLuint, GLuint)) F(void, glBindAttribLocation, (GLuint, GLuint, const char*)) \
    F(void, glLinkProgram, (GLuint)) F(void, glUseProgram, (GLuint)) F(GLint, glGetUniformLocation, (GLuint, const char*)) \
    F(void, glUniform1i, (GLint, GLint)) F(void, glUniform1iv, (GLint, GLsizei, const GLint*)) \
    F(void, glUniform4i, (GLint, GLint, GLint, GLint, GLint)) F(void, glUniform4iv, (GLint, GLsizei, const GLint*)) \
    F(void, glUniform2f, (GLint, GLfloat, GLfloat)) \
    F(GLsync, glFenceSync, (GLenum, GLbitfield)) F(void, glDeleteSync, (GLsync)) \
    F(void, glWaitSync, (GLsync, GLbitfield, unsigned long long)) F(GLenum, glClientWaitSync, (GLsync, GLbitfield, unsigned long long)) \
    F(void*, glMapBufferRange, (GLenum, long, long, GLbitfield)) F(GLboolean, glUnmapBuffer, (GLenum)) \
    F(void, glUniform4fv, (GLint, GLsizei, const GLfloat*)) F(void, glGenBuffers, (GLsizei, GLuint*)) \
    F(void, glBindBuffer, (GLenum, GLuint)) F(void, glBufferData, (GLenum, long, const void*, GLenum)) \
    F(void, glEnableVertexAttribArray, (GLuint)) F(void, glVertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*)) \
    F(void, glActiveTexture, (GLenum)) F(void, glGenRenderbuffers, (GLsizei, GLuint*)) F(void, glBindRenderbuffer, (GLenum, GLuint)) \
    F(void, glRenderbufferStorageMultisample, (GLenum, GLsizei, GLenum, GLsizei, GLsizei)) \
    F(GLenum, glCheckFramebufferStatus, (GLenum)) \
    F(void, glRenderbufferStorage, (GLenum, GLenum, GLsizei, GLsizei)) F(void, glGenFramebuffers, (GLsizei, GLuint*)) \
    F(void, glBindFramebuffer, (GLenum, GLuint)) F(void, glFramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint)) \
    F(void, glFramebufferRenderbuffer, (GLenum, GLenum, GLenum, GLuint)) F(void, glBlendEquation, (GLenum)) \
    F(void, glTexBuffer, (GLenum, GLenum, GLuint)) F(void, glUniform1f, (GLint, GLfloat)) F(void, glUniform3iv, (GLint, GLsizei, const GLint*)) F(void, glUniform3fv, (GLint, GLsizei, const GLfloat*)) \
    F(void, glBufferSubData, (GLenum, long, long, const void*)) F(void, glGenVertexArrays, (GLsizei, GLuint*)) F(void, glBindVertexArray, (GLuint)) F(void, glDeleteFramebuffers, (GLsizei, const GLuint*)) \
    F(void, glBlitFramebuffer, (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum))
#define GL_DECL(r, n, a) static r (*n) a;
GL_FUNCS(GL_DECL)
static inline void gl_load(void) {
#define GL_LOAD(r, n, a) n = (r (*) a)glXGetProcAddress((const unsigned char*)#n);
    GL_FUNCS(GL_LOAD)
}
