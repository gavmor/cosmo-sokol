# cosmo-sokol

Sample sokol+dearimgui application compiled with [cosmopolitan toolchain](https://github.com/jart/cosmopolitan/).

**This fork adds a real macOS backend (Cocoa/OpenGL via the Objective-C runtime) and BSD dispatch to the X11 backend.**

## Build instruction

Run `./build`. It uses cosmocc 5.0.0 from `.cosmocc/5.0.0`, which it fetches with
`scripts/download-cosmocc.sh` and checks against the sha256 in [`cosmocc.mk`](cosmocc.mk).
To use another copy of cosmocc 5.0.0, set `COSMOCC` to its directory.

Then run `bin/cosmo-sokol`.

Clone with `--recursive`, or run `git submodule update --init --recursive`: Dear ImGui is a nested submodule.
No X11 or OpenGL `-dev` packages are needed, because the headers are in [`shims/linux`](shims/linux).
To run on Linux you need `libX11.so.6`, `libXi.so.6`, `libXcursor.so.1` and `libGL.so.1`.

## Testing

CI builds the demo and smoke-tests it for 60 frames on Linux (Xvfb), macOS and Windows runners. Before merging, also on a real machine:

1. Build both demos: `./build` (Dear ImGui) and `./build-nk` (Nuklear).
2. Run the Objective-C runtime wrapper test:

   ```sh
   .cosmocc/5.0.0/bin/cosmocc -mcosmo -Wall -Werror -I shims/macos -o bin/test_objc_runtime.com \
     shims/macos/test_objc_runtime.c shims/macos/objc_runtime.c
   sh bin/test_objc_runtime.com
   ```
3. Start `bin/cosmo-sokol` and `bin/cosmo-sokol-nk`, click a widget, and close the window.
   Both must exit with status 0. A successful build does not show that the window opens.

## Platform Support

| Platform | Status | Graphics Backend |
|----------|--------|------------------|
| Linux | ✅ Full | OpenGL via dlopen(libGL.so) |
| Windows | ✅ Full | OpenGL via WGL |
| macOS | ✅ Full | OpenGL via NSOpenGLContext + objc_msgSend |
| FreeBSD/OpenBSD/NetBSD | 🚧 X11 backend | OpenGL via dlopen(libGL.so) |

## How it works

### Multi-platform runtime dispatch

sokol makes use of platform ifdef to selectively compile platform-dependent code.
In cosmopolitan, we want to compile all platform-dependent code paths and select the right implementation at runtime instead.

In order to do that with the same library, we can use the following preprocessor trick:

1. For each platform, prefix every sokol public function with its platform name.
   e.g: `sapp_show_keyboard` becomes `linux_sapp_show_keyboard`, `windows_sapp_show_keyboard`, and `macos_sapp_show_keyboard`.

   This can simply be done by `#define sapp_show_keyboard linux_sapp_show_keyboard` right before including `sokol_app.h`.
2. Create a multi-platform shim ([`sokol_cosmo.c`](shims/sokol/sokol_cosmo.c)) that selects the right implementation at runtime using `IsLinux()`, `IsWindows()`, and `IsXnu()`.

[gen-sokol](shims/sokol/gen-sokol) takes in a list of sokol public functions and generate the required `#define`-s and the cosmo shim.

### Linux

Platform header directories are symlinked into the `shims/linux`.
This is done instead of adding `-I/usr/include` so that we can restrict what is exposed to the compiler.

Using dlopen, all required dynamic libraries can be dynamically loaded.
Instead of linking directly to those libraries (e.g: libgl, libx11...), we can link to a stub implementation.
When called, it will load the actual library and forward the call to the actual implementation.
e.g: the stub `XPending` dynamically loads `libX11.so` and then forward the call to the actual `XPending` retrieved through dlsym.

[gen-x11](shims/linux/gen-x11) is a Python script that generates [x11.c](shims/linux/x11.c).
All undefined references have to be manually added to the list of generated functions.
Take note that a nullary function such as [XInitThreads](https://www.x.org/archive/X11R7.5/doc/man/man3/XInitThreads.3.html) have to be declared as: `Status XInitThreads()`.

For OpenGL, the exhaustive list of functions can be found at: https://github.com/KhronosGroup/OpenGL-Registry/blob/main/xml/gl.xml.
[gen-gl](shims/linux/gen-gl) simply requires a minimum version number to generate [gl.c](shims/linux/gl.c).

### Windows

cosmopolitan's own headers lack a lot of Windows function prototype so we have to ignore `implicit-function-declaration`.
However, it has a simple way to import required win32 functions: https://github.com/jart/cosmopolitan/blob/master/libc/nt/master.sh.
Simply list the name, dll and arity in that file.
This requires making upstream changes to cosmopolitan.
As of this writing, the required changes are merged and `sokol_app` + `sokol_gfx` can run on Windows.

`windows.h` (and its transitive headers) includes a lot of struct definitions and macros.
Unfortunately, including the official `windows.h` directly or its MinGW counterpart often results in a lot of duplicated and conflicting definitions when compiling using cosmocc.
Therefore, all relevant definitions are instead replicated inside [`sokol_windows.c`](shims/sokol/sokol_windows.c).

### macOS (Work in Progress)

The macOS backend is currently a **stub implementation**. It compiles but displays an error message at runtime.

**The Challenge:**
Sokol's macOS backend uses Objective-C extensively (NSApplication, NSWindow, NSOpenGLView, Metal, etc.).
Cosmopolitan's cosmocc cannot directly compile Objective-C.

**The Solution Path:**
Use the Objective-C runtime from C via `objc_msgSend`:

```c
#include <objc/objc.h>
#include <objc/message.h>

// Load Objective-C runtime
void* libobjc = cosmo_dlopen("/usr/lib/libobjc.dylib", RTLD_NOW);

// Call [NSApplication sharedApplication]
id app = objc_msgSend(objc_getClass("NSApplication"), sel_registerName("sharedApplication"));
```

The first piece of that path exists: [`shims/macos/objc_runtime.c`](shims/macos/objc_runtime.c) loads
`libobjc` with `cosmo_dlopen` and sends messages from C. Its smoke test,
[`shims/macos/test_objc_runtime.c`](shims/macos/test_objc_runtime.c), passes on Apple Silicon (string
round trip, integer and floating-point returns, a class made at run time). The sokol backend does
not use it yet.

See [`shims/macos/README.md`](shims/macos/README.md) and [`shims/sokol/sokol_macos.c`](shims/sokol/sokol_macos.c) for implementation details.

## Fork Notes

This is a fork of [bullno1/cosmo-sokol](https://github.com/bullno1/cosmo-sokol) with added macOS support structure.

Changes from upstream:
- Updated `gen-sokol` to generate tri-platform shims (Linux, Windows, macOS)
- Added `sokol_macos.h` and `sokol_macos.c` (stub implementation)
- Added `shims/macos/` directory with documentation
- Updated `sokol_cosmo.c` with `IsXnu()` dispatch for macOS
- Updated build script to compile macOS backend
- Added a pure-C Nuklear build (`main_nk.c`, `./build-nk`) next to the Dear ImGui build
- The Linux loaders try the versioned runtime library first (`libX11.so.6`, `libXcursor.so.1`,
  `libXi.so.6`, `libGL.so.1`), then the unversioned name, so a machine without the `-dev` packages
  can run the binary. `gen-x11` and `gen-gl` generate this.
- The X11, GL and KHR headers are vendored in `shims/linux/` (upstream links to `/usr/include`)
- The build works without GNU parallel
- Added `shims/macos/objc_runtime.c` with a smoke test (see the macOS section)
