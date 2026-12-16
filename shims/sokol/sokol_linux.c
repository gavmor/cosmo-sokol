#include <dlfcn.h>
#include <string.h>

// Host functions must be called through cosmo_dltramp(): since Cosmopolitan 5.0.0 our thread
// pointer is in %fs on x86-64 Linux, where the host C library keeps its own. sokol_app calls the
// results of dlsym() and glXGetProcAddress() directly, so wrap both here.
static void *host_symbol(void *lib, const char *name) {
    void *func = cosmo_dlsym(lib, name);
    return func ? cosmo_dltramp(func) : NULL;
}

static void *(*host_glXGetProcAddress)(const char *name);

static void *wrapped_glXGetProcAddress(const char *name) {
    void *func = host_glXGetProcAddress(name);
    return func ? cosmo_dltramp(func) : NULL;
}

static void *linux_dlsym(void *lib, const char *name) {
    void *func = host_symbol(lib, name);
    if (func && (!strcmp(name, "glXGetProcAddress") || !strcmp(name, "glXGetProcAddressARB"))) {
        host_glXGetProcAddress = func;
        return wrapped_glXGetProcAddress;
    }
    return func;
}

#define SOKOL_GLCORE
#define SOKOL_IMPL
#define dlopen cosmo_dlopen
#define dlsym linux_dlsym
#define SOKOL_NO_ENTRY
#define sokol_main linux_sokol_main

#ifndef __linux__
#define __linux__
#endif

#include "sokol_linux.h"
#include "sokol_app.h"
#include "sokol_gfx.h"
