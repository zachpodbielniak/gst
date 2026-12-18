# Building and testing

GNU make with the three-file pattern (`config.mk`, `rules.mk`, `Makefile`) and gcc, `-std=gnu89`. Clone with submodules: `git clone --recursive`, or `git submodule update --init --recursive` (yaml-glib, crispy, mcp-glib, libregnum).

## Fedora packages

| Need | Packages |
|---|---|
| Always | `gcc make pkgconf-pkg-config glib2-devel libX11-devel libXft-devel libXrender-devel fontconfig-devel libyaml-devel json-glib-devel pango-devel harfbuzz-devel` |
| Wayland (default on) | `wayland-devel wayland-protocols-devel libxkbcommon-devel xkeyboard-config cairo-devel libdecor-devel` |
| `MCP=1` | `libsoup3-devel libdex-devel json-glib-devel libpng-devel` |
| `WEBVIEW=1` | `libsoup3-devel json-glib-devel` |
| `LRG_BACKEND=1` | `mesa-libGL-devel` (graylib/raylib are vendored) |
| `BUILD_GIR=1` | `gobject-introspection-devel` |
| Checks | `ShellCheck`, `man-db`, `bash-completion` |

`make check-deps` lists what is missing. On Immutablue/Hyacinth Macaw never `dnf install` on the host: add the packages to the image build (or ask before `bootc usr-overlay`).

## Targets and flags

```bash
make                     # lib, gst, gstctl, modules (release: build/release/)
make DEBUG=1             # build/debug/
make test                # GTest suite, headless (includes test-control, test-gstctl)
make BUILD_GIR=1 gir     # GstTerm-MAJOR.MINOR.gir/.typelib (Gst*/gst_* names; zero warnings)
make MCP=1 WEBVIEW=1     # mcp module, gst-mcp relay, webview module
make LRG_BACKEND=1       # the libregnum/raylib backend (--lrg)
make ASAN=1 DEBUG=1 test # sanitizers
make install PREFIX=~/.local   # gst, gstctl, completion, man pages, modules, headers, gst.pc
make install-skill       # this skill into ~/.agents/skills/gst (+ ~/.claude, ~/.grok)
make appimage            # AppImage; `gst-*.AppImage ctl ...` runs gstctl
make show-config         # resolved configuration
```

Release gate (every flag combination, zero warnings): `make clean all && make test && make BUILD_GIR=1 gir`, `make clean && make LRG_BACKEND=1 && make LRG_BACKEND=1 BUILD_GIR=1 gir`, `make clean && make MCP=1 WEBVIEW=1 && make MCP=1 WEBVIEW=1 test`.

## Layout

| Path | Contents |
|---|---|
| `src/core/` | terminal emulation, PTY, escape parser |
| `src/rendering/`, `src/window/` | renderers and windows per backend |
| `src/config/` | YAML and C configuration, key bindings |
| `src/module/`, `src/interfaces/` | module manager and hook interfaces |
| `src/control/` | the control socket: server, methods, provider, client |
| `src/util/` | runtime directory, introspection helpers, base64, utf8 |
| `tools/gstctl/`, `tools/gst-mcp/` | the clients |
| `modules/` | the modules |
| `tests/` | `test-*.c`, auto-discovered |
| `docs/` | org documentation |

## Tests

`tests/test-*.c` are discovered automatically and linked against libgst. Control tests run a real terminal fed escape sequences and a PTY with `cat`; `test-gstctl` runs the built `gstctl` against an in-process server. A single test: `LD_LIBRARY_PATH=build/release build/release/test-control -p /control/socket`.
