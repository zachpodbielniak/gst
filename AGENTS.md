# GST - Claude Code Instructions

## Project Overview

GST (GObject Simple Terminal) is a GObject-based terminal emulator reimplementing st (suckless terminal) with a modular plugin architecture. The project replaces st's patch system with GModule-based extensibility.

## Hard Rules

- Behaviour changes come with tests and the matching `docs/*.org` update in the **same commit**. A change without both is not done and must not be merged.
- The `/gst` agent skill (`skills/gst/`, see `docs/skill.org`) is documentation too: a change to behaviour, config keys, modules, `gstctl` commands, control methods, build flags or packages updates the matching `skills/gst/references/*.md` (or `SKILL.md`, a template) in the **same commit**. `make test` checks its structure and its examples.
- Zero warnings on every target (`make clean all`, `make test`, `make BUILD_GIR=1 gir`, `make LRG_BACKEND=1`, `make MCP=1 WEBVIEW=1`). Fix the code, never the flags.
- New public symbols carry GIR annotations; new modules get a doc in `docs/modules/` and a config section in `data/default-config.yaml` and `data/all-modules.yaml`.
- Work in a worktree under `trees/`; Conventional Commits; versioning and tagging follow the Versioning section below.
- Fedora build packages: `make check-deps`. Never install host packages without asking.

## Build Commands

```bash
make              # Build everything (lib, gst, gstctl, modules)
make DEBUG=1      # Debug build with symbols
make LRG_BACKEND=1 # Build with the libregnum (LRG) 2D backend (--lrg)
make test         # Run GTest suite
make clean        # Clean build artifacts
```

## Control Socket and gstctl

`src/control/` is the scripting interface (`GstControlServer`, the core methods, `GstControlClient`, `GstControlProvider`), started by `main.c` when `control.enabled` (the default). `tools/gstctl/gstctl.c` is the client binary (built by `make`, tested by `tests/test-control.c` and `tests/test-gstctl.c`). A behaviour or config change that a user can reach through the socket updates `docs/control.org` (and `docs/gstctl.org` / `data/gstctl.1` for new commands) and `skills/gst/references/{control-protocol,gstctl}.md` in the same commit. Keep `gstctl help --names` exact: it lists the commands and is checked by tests. The control headers stay out of `gst.h` (json-glib, which a crispy-compiled C config does not have). The control socket is independent of `MCP=1`; the mcp module and the control methods share their screen/process/screenshot logic through `src/util/gst-introspect.{c,h}`.

## Versioning

The version lives in `config.mk` (`VERSION_MAJOR`, `VERSION_MINOR`, `VERSION_MICRO`); the generated `src/gst-version.h`, the shared library file name and the man page headers (`data/gst.1`, `data/gstctl.1`, update them in the same commit) follow it. Every release on master carries an annotated tag `v<MAJOR>.<MINOR>.<MICRO>` (e.g. `v0.4.11`) on a commit whose `config.mk` sets that version. (`latest` is CI's rolling AppImage tag; never use it for a release.)

- **Micro** (+1): every change landing on master that changes what is built: bug fixes, patches, small features, options, polish (`fix`, `perf`, small `feat`, `refactor`, `build`). Changes that touch only docs, tests or tooling (`docs`, `test`, `ci`, `chore`) do not bump; they ride with the next release.
- **Minor** (+1, micro back to 0): a major feature (a new backend, a new subsystem, a roadmap phase) or anything that breaks compatibility with earlier versions (config keys, keybind/action names, module API or hook points, control methods or `gstctl` commands, GIR API).
- **Major**: never bumped without asking the user first.
- `GIR_VERSION` is derived from `VERSION_MAJOR.VERSION_MINOR` and the `libgst.so` soname from `VERSION_MAJOR`, so a minor bump changes the `GstTerm` GIR version and a major bump changes the soname; keep that in mind when deciding the kind of bump.

One bump per landing, the highest kind it contains: an integration that merges several branches bumps once (minor if any of them is a major feature, else micro).

- **Every landing is released at once.** Each landing on master that changes the build bumps, is tagged and pushed immediately; nothing that changes the build waits on master untagged for a later release.
- **Merging a branch** (the usual case, worktrees live under `trees/<name>`): bump in the merge commit itself, so the tag marks the merge and the branch never carries a version:

  ```bash
  git merge --no-ff --no-commit feat/x     # resolve conflicts if any
  $EDITOR config.mk data/gst.1 data/gstctl.1  # bump VERSION_MINOR or VERSION_MICRO
  make clean all && make test              # the release gate below, zero warnings
  git commit                               # merge message names the new version
  git tag -a v0.5.0 -m 'v0.5.0'
  git push origin master v0.5.0
  ```

  Fast-forward merges have no commit to hold the bump; use `--no-ff`. A merge that lands only docs/tests may fast-forward and is not tagged.
- **Working directly on master**: bump `config.mk` in the change's own commit (or, for a run of commits, in the last one), then tag that commit and push it with the tag. Do not push unless asked, except that a version bump is always pushed with its tag.
- **Several branches released as one version** (e.g. a minor made of many features): use an integration branch `release/vX.Y.Z` in `trees/release-vX.Y.Z`. Each feature worktree branches from it and merges back with `--no-ff` and **no** version change. Only the final `--no-ff` merge of the integration branch into master bumps, tags and pushes (as above). Delete the integration branch and its worktrees after the tag is pushed.
- Tag only a commit whose `config.mk` matches the tag, after its build and tests pass with zero warnings; never move or delete a pushed tag; a broken release is fixed by the next micro.

### Release Gate

Before tagging, all of these pass with zero warnings:

```bash
make clean all && make test && make BUILD_GIR=1 gir
make clean && make LRG_BACKEND=1
make clean && make MCP=1 WEBVIEW=1 && make MCP=1 WEBVIEW=1 test
```

Known gap (since 0.4.12): `make BUILD_GIR=1 gir` builds again from 0.5.0, but the scan has no `--identifier-prefix`, so it expects `GstTerm*` names, skips nearly every symbol and prints hundreds of warnings from the older headers (fixing the prefix surfaces ~240 annotation problems). Until that cleanup lands, the GIR part of the gate is "it builds and no changed file adds a warning"; the control headers stay out of the scan (`GIR_SCAN_FILES` in `rules.mk`).

The long opt-in run, `make ASAN=1 DEBUG=1 test`, happens after the tag is pushed; every fix it needs lands as its own micro (`v0.5.1`, `v0.5.2`, ...), each tagged and pushed.

### Version Touch Points

A bump edits, in the same commit: `config.mk` (`VERSION_MAJOR`/`MINOR`/`MICRO`) and the `.TH` headers of `data/gst.1` and `data/gstctl.1`. Everything else follows automatically: `src/gst-version.h`, the `libgst.so.<VERSION>` file name and, on minor/major bumps, the `GstTerm-<MAJOR>.<MINOR>` GIR namespace. Name breaking changes in the merge commit message (`feat!:` or a `BREAKING CHANGE:` footer).

## Directory Structure

- `src/core/` - Terminal emulation (GstTerminal, GstPty, GstEscapeParser)
- `src/rendering/` - Rendering (abstract GstRenderer; X11, Wayland, and LRG/graylib renderers + render contexts + font caches)
- `src/window/` - Windowing (abstract GstWindow; X11, Wayland, and LRG/graylib windows)
- `src/config/` - YAML configuration (GstConfig, GstColorScheme)
- `src/module/` - Module system (GstModule, GstModuleManager)
- `src/control/` - Control socket (GstControlServer, core methods, GstControlClient, GstControlProvider)
- `src/util/` - Helpers (runtime directory, introspection shared by control + mcp, base64, utf8)
- `src/boxed/` - Boxed types (GstGlyph, GstCursor)
- `src/interfaces/` - Module hook interfaces
- `modules/` - Built-in modules (scrollback, transparency, etc.)
- `tools/gstctl/` - The gstctl control-socket client
- `tools/gst-mcp/` - The MCP stdio relay
- `skills/gst/` - The /gst agent skill
- `deps/yaml-glib/` - YAML parsing submodule

## Code Style

- **C Standard**: gnu89 (gcc -std=gnu89)
- **Indentation**: 4-space-width TAB characters (not spaces)
- **Comments**: `/* */` only, never `//`
- **Naming**:
  - Types: `GstPascalCase`
  - Functions: `gst_snake_case`
  - Macros/defines: `GST_UPPER_SNAKE_CASE`
  - Local variables: `snake_case`
- **Function declarations**: Return type on its own line

```c
GstTerminal *
gst_terminal_new(
    gint    cols,
    gint    rows
){
    /* implementation */
}
```

## GObject Patterns

- Use `G_DEFINE_TYPE_WITH_PRIVATE` for classes with private data
- Use `G_DEFINE_ABSTRACT_TYPE` for abstract base classes
- Use `G_DEFINE_INTERFACE` for interfaces
- Use `G_DEFINE_BOXED_TYPE` for boxed types
- Always provide GObject Introspection (gir) compatible documentation comments

## Key Files

- `src/gst.h` - Main umbrella header
- `src/gst-types.h` - Forward declarations and type aliases
- `src/gst-enums.h` - All enumerations with GType registration
- `src/core/gst-terminal.c` - Core terminal emulation
- `config.mk` - Build configuration
- `data/default-config.yaml` - Default configuration template
- `data/all-modules.yaml` - Config with every module enabled (for testing)

## Dependencies

- glib-2.0, gobject-2.0, gio-2.0, gmodule-2.0
- x11, xft, fontconfig
- libyaml
- deps/yaml-glib (submodule)
- Optional (Wayland backend): wayland-client, wayland-cursor, xkbcommon, cairo, cairo-ft

## Testing

Tests use GTest framework. Test files are in `tests/test-*.c`.

```bash
make test                    # Run all tests
./build/debug/test-glyph     # Run specific test
```

## Module Development

Modules implement interfaces from `src/interfaces/` and register via:

```c
G_MODULE_EXPORT GType gst_module_register(void);
```

Hook points are defined in `GstHookPoint` enum in `src/gst-enums.h`.

**When adding a new module**, you MUST also:
1. Add its config section (with `enabled: false`) to `data/default-config.yaml`
2. Add its config section (with `enabled: true` and test-safe defaults) to `data/all-modules.yaml`

`data/all-modules.yaml` enables every module and is used for full integration testing:
```bash
make MCP=1 WEBVIEW=1 DEBUG=1
./build/debug/gst --config data/all-modules.yaml
```

## Current Status

Phases 1-4 are complete (110 tests pass):

Phase 1 (Foundation):
- Build system, core headers and types
- Boxed types (GstGlyph, GstCursor, GstLine)
- GstTerminal skeleton with properties/signals

Phase 2 (Terminal Emulation):
- Escape sequence parser ported from st.c
- PTY management (GstPty)
- Selection system (GstSelection)

Phase 3 (X11 Rendering):
- Font cache (GstFontCache)
- X11 renderer (GstX11Renderer)
- X11 window (GstX11Window)
- main.c wiring via GObject signals

Phase 4 (YAML Configuration):
- GstConfig: full YAML loading from ~/.config/gst/config.yaml
- Config search path: --config > XDG_CONFIG_HOME > /etc > /usr/share
- Sections: terminal, window, font, colors, cursor, selection, draw, modules
- GstColorScheme: setters + load_from_config() for palette application
- main.c integrated: all hardcoded constants replaced with config getters
- CLI options (--font, --geometry, --title, --config) override config values
- Save/load round-trip via yaml-glib builder/generator

Phase 5 (Module System):
- GstModule: added configure vfunc, priority (get/set), is_active accessor
- GstModuleManager: hook table with priority-sorted dispatch per hook point
- Interface auto-detection: registers hooks based on implemented interfaces
- .so loading via GModule: gst_module_register() entry point convention
- Directory scanning: load_from_directory() for bulk module loading
- Typed dispatchers: dispatch_bell(), dispatch_key_event(), dispatch_render_overlay()
- Config integration: set_config(), activate_all(), deactivate_all()
- main.c wiring: module loading from $GST_MODULE_PATH/user/system dirs
- main.c: bell dispatch through modules, key event interception by modules
- Visual bell sample module (modules/visualbell/) validates architecture end-to-end
- 12 new module tests (122 total tests pass)

Phase 6 (Built-in Modules):
- Six built-in modules: scrollback, transparency, urlclick, externalpipe, boxdraw, visualbell
- Ring buffer scrollback with Shift+PgUp/PgDn keyboard navigation and overlay rendering
- Window transparency via _NET_WM_WINDOW_OPACITY with focus/unfocus tracking
- URL detection and opening via configurable regex and opener command
- External pipe: pipe visible terminal content to shell commands
- Box-drawing: pixel-perfect rendering of U+2500-U+259F using X11 primitives
- Visual bell: flash notification on bell event
- Render context (GstX11RenderContext) shared between renderer and modules
- Undercurl rendering support via GstRenderOverlay
- 5 new tests (127 total tests pass)

Phase 7 (Per-Module YAML Configuration):
- Module manager checks `enabled: false` in module config to skip activation
- All 6 built-in modules read config via gst_config_get_module_config()
- Scrollback: `lines` (capacity), `mouse_scroll_lines`
- Transparency: `opacity`, `focus_opacity`, `unfocus_opacity`
- URL click: `opener`, `regex` (recompiles GRegex on change)
- External pipe: `command`
- Boxdraw: `bold_offset`
- Visual bell: `duration` (flash_duration_ms)
- Fixed config key naming: `url_click` → `urlclick` to match module name
- 3 new tests (130 total tests pass)

Phase 8 (Configurable Key Bindings):
- GstAction enum for all bindable terminal actions
- Key string parser: "Ctrl+Shift+c" → keysym + modifier flags
- GstKeybind/GstMousebind structs with parsing and lookup
- GstConfig loads keybinds/mousebinds from YAML (replaces defaults when present)
- main.c refactored: clipboard/paste/zoom use configurable bindings
- Mouse bindings parsed and stored (dispatch wiring deferred)
- Shift+letter normalization and lock-bit stripping for reliable matching
- 13 new tests (143 total tests pass)

Phase 9 (Wayland Backend + Abstract Render Context):
- Abstract render context: GstRenderContext base struct with vtable (GstRenderContextOps)
- GstX11RenderContext: extends base with X11/Xft drawing resources + vtable impl
- GstWaylandRenderContext: extends base with Cairo drawing resources + vtable impl
- Inline dispatch helpers: gst_render_context_fill_rect(), draw_glyph(), etc.
- GstBackendType enum (GST_BACKEND_X11, GST_BACKEND_WAYLAND)
- GstCairoFontCache: fontconfig + cairo-ft font loading without X11 dependency
- GstWaylandWindow: xdg-shell, wl_keyboard + xkbcommon, wl_pointer, clipboard/primary selection
- GstWaylandRenderer: Cairo + wl_shm double-buffered rendering, 262-color palette
- Window abstraction: paste, selection, bell, opacity, pointer motion, WM hints, event watch as base vfuncs
- Module compatibility: scrollback, boxdraw, transparency use abstract render context API
- Runtime backend auto-detection ($WAYLAND_DISPLAY) with --x11/--wayland CLI flags
- main.c refactored: abstract GstWindow/GstRenderer types, backend-branched initialization
- Conditional compilation: BUILD_WAYLAND=0 produces X11-only binary
- Wayland protocols: xdg-shell (stable), zwp_primary_selection_v1 (unstable)
- 9 new render context tests (152 total tests pass)

Phase 10 (libregnum/LRG 2D backend):
- Optional third backend rendering the terminal via libregnum/graylib (raylib
  GObject wrapper) in a raylib/OpenGL window; gated by `make LRG_BACKEND=1`
- `--lrg[=MODE]` CLI flag (defaults to 2D; 3D/3DVR reserved and rejected),
  takes precedence over `--x11`/`--wayland`/`$WAYLAND_DISPLAY`
- GstLrgWindow: owns a GrlWindow + a 16ms render-loop GSource on the GLib main
  loop (raylib has no fd-based event source); polls input -> GstWindow signals,
  drives the renderer start_draw/render/finish_draw each tick
- GstLrgRenderer: full-grid immediate-mode redraw each frame (raylib clears the
  framebuffer); swap_buffers, never EndDrawing (its WaitTime would block GLib)
- GstLrgRenderContext: GstRenderContextOps over graylib draw calls -> module
  overlays (scrollback, boxdraw, transparency) work unchanged
- GstGrlFontCache: wraps GstCairoFontCache (cairo-ft) and caches each glyph as
  a graylib texture (rasterized white+alpha, tinted at blit) so text is
  pixel-identical to the X11/Wayland backends; mirrors cmacs lrgterm
- VERSION bumped to 0.4.0; full input/selection/clipboard/resize parity
- New test-lrg-backend (enum helpers + backend registration)

Phase 11 (Control socket and gstctl, 0.5.0):
- `src/control/`: GstControlServer (NDJSON JSON-RPC 2.0 on
  `$XDG_RUNTIME_DIR/gst/<pid>-XXXXXX/control.sock`, same-user, name links),
  core methods (term.*, process.*, command.*, window.*, action.run,
  config.*, modules.*), GstControlProvider, GstControlClient
- The server parses OSC 7 / 133 / 9 / 777 itself: cwd, command state and
  waits (`gstctl send --wait` exits with the command's status), events
- Providers: scrollback (read/search/scroll), shell_integration
  (prompts/last_output), progress (get)
- `src/util/gst-introspect.*` shared by the control methods and the mcp
  module; `src/util/gst-runtime-dir.*` (lock, sweep, cleanup)
- `tools/gstctl/`, `data/gst.1`, `data/gstctl.1`, the `/gst` skill
  (`skills/gst/`, checked by `tests/test-skill.sh`)
- Tests: test-runtime-dir, test-control, test-gstctl

Next phases:
- LRG 3D / 3D-VR render modes (libregnum engine + cameras)
- Mouse reporting protocol (SGR, X10, etc.)
- Zoom support (font cache resize)
