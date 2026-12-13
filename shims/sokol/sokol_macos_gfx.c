/*
 * sokol_macos_gfx.c - sokol_gfx GLCORE implementation under macos_ prefix.
 *
 * The GL backend of sokol_gfx is platform-independent OpenGL calls; only
 * context creation is platform work (done in sokol_macos.c via
 * NSOpenGLContext). Compiling it exactly like the Linux TU (GL headers from
 * shims/linux, gl* symbols forwarded by shims/linux/gl.c, which loads the
 * OpenGL framework on macOS) gives a real macos_sg_* implementation.
 */
#define SOKOL_GLCORE
#define SOKOL_IMPL
#define dlopen cosmo_dlopen
#define dlsym cosmo_dlsym
#define SOKOL_NO_ENTRY
#define sokol_main macos_sokol_main

#ifndef __linux__
#define __linux__
#endif

#include "sokol_macos.h"
#include "sokol_gfx.h"
