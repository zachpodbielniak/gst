# Makefile - GST (GObject Simple Terminal)
# A GObject-based terminal emulator with modular extensibility
#
# Usage:
#   make           - Build all (lib, gst, modules)
#   make lib       - Build static and shared libraries
#   make gst       - Build the gst executable
#   make gir       - Generate GIR/typelib for introspection
#   make modules   - Build all modules
#   make test      - Run the test suite
#   make install   - Install to PREFIX
#   make clean     - Clean build artifacts
#   make DEBUG=1   - Build with debug symbols
#   make ASAN=1    - Build with AddressSanitizer

.DEFAULT_GOAL := all
.PHONY: all lib gst gstctl gir modules test tests deps check-deps

# Include configuration
include config.mk

# Check dependencies before anything else (skip for targets that don't need them)
SKIP_DEP_CHECK_TARGETS := install-deps help check-deps show-config clean clean-all
ifeq ($(filter $(SKIP_DEP_CHECK_TARGETS),$(MAKECMDGOALS)),)
$(foreach dep,$(DEPS_REQUIRED),$(call check_dep,$(dep)))
endif

# Source files - Library
LIB_SRCS := \
	src/gst-enums.c \
	src/boxed/gst-glyph.c \
	src/boxed/gst-cursor.c \
	src/core/gst-line.c \
	src/core/gst-terminal.c \
	src/core/gst-pty.c \
	src/core/gst-osc7577.c \
	src/core/gst-escape-parser.c \
	src/core/gst-mouse.c \
	src/rendering/gst-renderer.c \
	src/rendering/gst-render-context.c \
	src/rendering/gst-x11-renderer.c \
	src/rendering/gst-x11-render-context.c \
	src/rendering/gst-font-cache.c \
	src/window/gst-window.c \
	src/window/gst-x11-window.c \
	src/config/gst-config.c \
	src/config/gst-config-compiler.c \
	src/config/gst-color-scheme.c \
	src/config/gst-keybind.c \
	src/module/gst-module.c \
	src/module/gst-module-manager.c \
	src/module/gst-module-info.c \
	src/selection/gst-selection.c \
	src/selection/gst-clipboard.c \
	src/interfaces/gst-color-provider.c \
	src/interfaces/gst-input-handler.c \
	src/interfaces/gst-output-filter.c \
	src/interfaces/gst-render-overlay.c \
	src/interfaces/gst-background-provider.c \
	src/interfaces/gst-font-provider.c \
	src/interfaces/gst-url-handler.c \
	src/interfaces/gst-glyph-transformer.c \
	src/interfaces/gst-bell-handler.c \
	src/interfaces/gst-external-pipe.c \
	src/interfaces/gst-escape-handler.c \
	src/interfaces/gst-selection-handler.c \
	src/util/gst-utf8.c \
	src/util/gst-base64.c \
	src/util/gst-runtime-dir.c \
	src/util/gst-introspect.c \
	src/control/gst-control-server.c \
	src/control/gst-control-methods.c \
	src/control/gst-control-provider.c \
	src/control/gst-control-client.c

# The cairo-ft font cache is shared by the Wayland and LRG backends.
GST_NEED_CAIRO_FONT := 0
ifeq ($(WAYLAND_AVAILABLE),1)
GST_NEED_CAIRO_FONT := 1
endif
ifeq ($(LRG_AVAILABLE),1)
GST_NEED_CAIRO_FONT := 1
endif
ifeq ($(GST_NEED_CAIRO_FONT),1)
LIB_SRCS += src/rendering/gst-cairo-font-cache.c
endif

# Wayland/Cairo sources (conditional)
ifeq ($(WAYLAND_AVAILABLE),1)
LIB_SRCS += \
	src/rendering/gst-wayland-renderer.c \
	src/rendering/gst-wayland-render-context.c \
	src/window/gst-wayland-window.c
endif

# libregnum (LRG) backend sources (conditional)
ifeq ($(LRG_AVAILABLE),1)
LIB_SRCS += \
	src/rendering/gst-grl-font-cache.c \
	src/rendering/gst-lrg-render-context.c \
	src/rendering/gst-lrg-renderer.c \
	src/window/gst-lrg-window.c
endif

# Header files (for GIR scanner and installation)
LIB_HDRS := \
	src/gst.h \
	src/gst-types.h \
	src/gst-enums.h \
	src/gst-version.h \
	src/boxed/gst-glyph.h \
	src/boxed/gst-cursor.h \
	src/core/gst-line.h \
	src/core/gst-terminal.h \
	src/core/gst-pty.h \
	src/core/gst-osc7577.h \
	src/core/gst-escape-parser.h \
	src/rendering/gst-renderer.h \
	src/rendering/gst-render-context.h \
	src/rendering/gst-x11-renderer.h \
	src/rendering/gst-x11-render-context.h \
	src/rendering/gst-font-cache.h \
	src/window/gst-window.h \
	src/window/gst-x11-window.h \
	src/config/gst-config.h \
	src/config/gst-config-compiler.h \
	src/config/gst-color-scheme.h \
	src/config/gst-keybind.h \
	src/module/gst-module.h \
	src/module/gst-module-manager.h \
	src/module/gst-module-info.h \
	src/selection/gst-selection.h \
	src/selection/gst-clipboard.h \
	src/interfaces/gst-color-provider.h \
	src/interfaces/gst-input-handler.h \
	src/interfaces/gst-output-filter.h \
	src/interfaces/gst-render-overlay.h \
	src/interfaces/gst-font-provider.h \
	src/interfaces/gst-url-handler.h \
	src/interfaces/gst-glyph-transformer.h \
	src/interfaces/gst-bell-handler.h \
	src/interfaces/gst-external-pipe.h \
	src/interfaces/gst-escape-handler.h \
	src/interfaces/gst-selection-handler.h \
	src/util/gst-utf8.h \
	src/util/gst-base64.h \
	src/util/gst-runtime-dir.h \
	src/util/gst-introspect.h \
	src/control/gst-control-server.h \
	src/control/gst-control-provider.h \
	src/control/gst-control-client.h

# cairo-ft font cache header (shared by Wayland and LRG)
ifeq ($(GST_NEED_CAIRO_FONT),1)
LIB_HDRS += src/rendering/gst-cairo-font-cache.h
endif

# Wayland/Cairo headers (conditional)
ifeq ($(WAYLAND_AVAILABLE),1)
LIB_HDRS += \
	src/rendering/gst-wayland-renderer.h \
	src/rendering/gst-wayland-render-context.h \
	src/window/gst-wayland-window.h
endif

# libregnum (LRG) backend headers (conditional)
ifeq ($(LRG_AVAILABLE),1)
LIB_HDRS += \
	src/rendering/gst-grl-font-cache.h \
	src/rendering/gst-lrg-render-context.h \
	src/rendering/gst-lrg-renderer.h \
	src/window/gst-lrg-window.h

# Build the vendored graylib + raylib static archives on demand (the recipe
# has no prerequisites, so it runs only when an archive is MISSING, never to
# "update" a prebuilt copy). The shared library links them, so make it depend
# on their presence; the gst binary links the shared library in turn.
$(LRG_GRAYLIB_LIB) $(LRG_RAYLIB_LIB):
	$(MAKE) -C $(GRAYLIB_DIR) lib
$(OUTDIR)/$(LIB_SHARED_FULL): $(LRG_GRAYLIB_LIB) $(LRG_RAYLIB_LIB)

# The objects' order-only dependency on the archive (graylib generates
# grl-version.h) follows the object lists below.
endif

# yaml-glib sources (built-in dependency)
YAMLGLIB_SRCS := \
	deps/yaml-glib/src/yaml-builder.c \
	deps/yaml-glib/src/yaml-comments.c \
	deps/yaml-glib/src/yaml-document.c \
	deps/yaml-glib/src/yaml-generator.c \
	deps/yaml-glib/src/yaml-gobject.c \
	deps/yaml-glib/src/yaml-mapping.c \
	deps/yaml-glib/src/yaml-node.c \
	deps/yaml-glib/src/yaml-parser.c \
	deps/yaml-glib/src/yaml-schema.c \
	deps/yaml-glib/src/yaml-sequence.c \
	deps/yaml-glib/src/yaml-serializable.c \
	deps/yaml-glib/src/yaml-writer.c

# crispy sources (built-in dependency)
CRISPY_SRCS := \
	deps/crispy/src/interfaces/crispy-compiler.c \
	deps/crispy/src/interfaces/crispy-cache-provider.c \
	deps/crispy/src/interfaces/crispy-dependency-resolver.c \
	deps/crispy/src/core/crispy-gcc-compiler.c \
	deps/crispy/src/core/crispy-file-cache.c \
	deps/crispy/src/core/crispy-plugin-engine.c \
	deps/crispy/src/core/crispy-script.c \
	deps/crispy/src/core/crispy-source-utils-private.c \
	deps/crispy/src/core/crispy-temp-registry-private.c \
	deps/crispy/src/core/crispy-dependency-info.c \
	deps/crispy/src/core/crispy-pkg-config-resolver.c \
	deps/crispy/src/core/crispy-use-parser-private.c \
	deps/crispy/src/core/crispy-header-tracker-private.c \
	deps/crispy/src/core/crispy-profiler-private.c \
	deps/crispy/src/core/crispy-config-context.c \
	deps/crispy/src/core/crispy-config-loader.c

# Test sources
TEST_SRCS := $(wildcard tests/test-*.c)
ifneq ($(MCP_AVAILABLE),1)
TEST_SRCS := $(filter-out tests/test-mcp-module.c,$(TEST_SRCS))
endif
ifneq ($(WEBVIEW_AVAILABLE),1)
TEST_SRCS := $(filter-out tests/test-webview.c,$(TEST_SRCS))
endif

# Module directories
MODULE_DIRS := $(wildcard modules/*)
ifneq ($(MCP_AVAILABLE),1)
MODULE_DIRS := $(filter-out modules/mcp,$(MODULE_DIRS))
endif
ifneq ($(WEBVIEW_AVAILABLE),1)
MODULE_DIRS := $(filter-out modules/webview,$(MODULE_DIRS))
endif

# Object files
LIB_OBJS := $(patsubst src/%.c,$(OBJDIR)/%.o,$(LIB_SRCS))
YAMLGLIB_OBJS := $(patsubst deps/%.c,$(OBJDIR)/deps/%.o,$(YAMLGLIB_SRCS))
CRISPY_OBJS := $(patsubst deps/%.c,$(OBJDIR)/deps/%.o,$(CRISPY_SRCS))
MAIN_OBJ := $(OBJDIR)/main.o
TEST_OBJS := $(patsubst tests/%.c,$(OBJDIR)/tests/%.o,$(TEST_SRCS))

# LRG builds: graylib's archive build generates grl-version.h, which every
# file including the LRG headers needs. Not only the LRG sources include
# them (gst-render-context.c, main.c and the tests that compile main.c do,
# under GST_HAVE_LRG_BACKEND), so every library object, main.o and the
# test objects wait for the archive (order-only: no needless rebuilds).
ifeq ($(LRG_AVAILABLE),1)
$(LIB_OBJS) $(OBJDIR)/main.o $(TEST_OBJS): | $(LRG_GRAYLIB_LIB)
endif
TEST_BINS := $(patsubst tests/%.c,$(OUTDIR)/%,$(TEST_SRCS))

# Include build rules
include rules.mk

# Default target
all: deps lib gst gstctl
ifeq ($(BUILD_MODULES),1)
all: modules
endif
ifeq ($(BUILD_GIR),1)
all: gir
endif
ifeq ($(MCP_AVAILABLE),1)
all: gst-mcp
endif

# Build dependencies (yaml-glib, crispy)
deps: $(YAMLGLIB_OBJS) $(CRISPY_OBJS)

# Build the library
lib: src/gst-version.h $(OUTDIR)/$(LIB_STATIC) $(OUTDIR)/$(LIB_SHARED_FULL) $(OUTDIR)/gst.pc

# Build the executable
gst: lib $(OUTDIR)/gst

# gstctl: the control-socket client, a thin binary over libgst.
gstctl: lib $(OUTDIR)/gstctl

# Build GIR/typelib
gir: $(OUTDIR)/$(GIR_FILE) $(OUTDIR)/$(TYPELIB_FILE)

# Build mcp-glib dependency (only if MCP=1 and deps available)
ifeq ($(MCP_AVAILABLE),1)
.PHONY: mcp-glib
mcp-glib:
	$(MAKE) -C deps/mcp-glib BUILDDIR=build
endif

# Build gst-mcp relay binary (only if MCP=1)
ifeq ($(MCP_AVAILABLE),1)
.PHONY: gst-mcp
gst-mcp:
	$(MAKE) -C tools/gst-mcp OUTDIR=$(abspath $(OUTDIR))
endif

# Build all modules
ifeq ($(MCP_AVAILABLE),1)
modules: mcp-glib
endif
modules: lib $(OUTDIR)/modules
	@for dir in $(MODULE_DIRS); do \
		if [ -d "$$dir" ] && [ -f "$$dir/Makefile" ]; then \
			echo "Building module: $$(basename $$dir)"; \
			$(MAKE) -C "$$dir" \
				CC="$(CC)" \
				OUTDIR=$(abspath $(OUTDIR)/modules) \
				LIBDIR=$(abspath $(OUTDIR)) \
				CFLAGS="$(MODULE_CFLAGS)" \
				LDFLAGS="$(MODULE_LDFLAGS)" \
				MCP_CFLAGS="$(MCP_CFLAGS)" \
				MCP_LDFLAGS="$(MCP_LDFLAGS)" \
				WEBVIEW_CFLAGS="$(WEBVIEW_CFLAGS)" \
				WEBVIEW_LDFLAGS="$(WEBVIEW_LDFLAGS)" || exit $$?; \
		fi \
	done

# Build and run tests
tests: test

test: lib gstctl $(TEST_BINS)
ifeq ($(MCP_AVAILABLE),1)
test: modules
endif
	@echo "Running tests..."
	@failed=0; \
	for test in $(TEST_BINS); do \
		echo "  Running $$(basename $$test)..."; \
		if LD_LIBRARY_PATH=$(OUTDIR):$(CURDIR)/deps/mcp-glib/build $$test; then \
			echo "    PASS"; \
		else \
			echo "    FAIL"; \
			failed=$$((failed + 1)); \
		fi \
	done; \
	echo "  Running test-skill.sh..."; \
	if bash tests/test-skill.sh $(OUTDIR) >/dev/null; then \
		echo "    PASS"; \
	else \
		bash tests/test-skill.sh $(OUTDIR) | grep '^FAIL'; \
		echo "    FAIL"; \
		failed=$$((failed + 1)); \
	fi; \
	if [ $$failed -gt 0 ]; then \
		echo "$$failed test(s) failed"; \
		exit 1; \
	else \
		echo "All tests passed"; \
	fi

# Build individual test binaries
# Tests that include private module implementations must track those inputs.
$(OBJDIR)/tests/test-sixel.o: modules/sixel/gst-sixel-module.c modules/sixel/gst-sixel-module.h
$(OBJDIR)/tests/test-dyncolors.o: modules/dynamic_colors/gst-dyncolors-module.c modules/dynamic_colors/gst-dyncolors-module.h
$(OBJDIR)/tests/test-progress.o: modules/progress/gst-progress-module.c modules/progress/gst-progress-module.h
$(OBJDIR)/tests/test-osc7.o: modules/osc7/gst-osc7-module.c modules/osc7/gst-osc7-module.h
$(OBJDIR)/tests/test-notify-osc9.o: modules/notify/gst-notify-module.c modules/notify/gst-notify-module.h
$(OBJDIR)/tests/test-externalpipe.o: modules/externalpipe/gst-externalpipe-module.c modules/externalpipe/gst-externalpipe-module.h
$(OBJDIR)/tests/test-kitty-cache.o: $(wildcard modules/kittygfx/*.[ch])
$(OBJDIR)/tests/test-history.o: $(wildcard modules/search/*.[ch] modules/scrollback/*.[ch] modules/shell_integration/*.[ch])
$(OBJDIR)/tests/test-wayland-input.o: src/window/gst-wayland-window.c src/window/gst-wayland-window.h $(wildcard src/wayland-protocols/*.[ch])
$(OBJDIR)/tests/test-graphics-consumers.o: $(wildcard modules/ligatures/*.[ch] modules/urlclick/*.[ch])
$(OBJDIR)/tests/test-input-integration.o: src/main.c modules/search/gst-search-module.c modules/search/gst-search-module.h modules/scrollback/gst-history.h $(OUTDIR)/gst-default-config.h
$(OBJDIR)/tests/test-zoom.o: src/main.c $(OUTDIR)/gst-default-config.h
$(OBJDIR)/tests/test-module-shortcuts.o: $(wildcard modules/scrollback/*.[ch] modules/keyboard_select/*.[ch] modules/externalpipe/*.[ch])
$(OBJDIR)/tests/test-lrg-backend.o: src/window/gst-lrg-window.c src/window/gst-lrg-keymap.h

# Exercise optional exporters in the same configurations that ship them.
$(OBJDIR)/tests/test-graphics-consumers.o: tests/test-graphics-consumers.c $(wildcard modules/mcp/*.[ch] modules/webview/*.[ch]) | $(OBJDIR)
	@$(MKDIR_P) $(dir $@)
	$(CC) $(TEST_CFLAGS) $(if $(filter 1,$(MCP_AVAILABLE)),-DGST_TEST_MCP $(MCP_CFLAGS)) $(if $(filter 1,$(WEBVIEW_AVAILABLE)),-DGST_TEST_WEBVIEW $(WEBVIEW_CFLAGS)) -MMD -MP -c $< -o $@

$(OUTDIR)/test-graphics-consumers: $(OBJDIR)/tests/test-graphics-consumers.o $(OUTDIR)/$(LIB_SHARED_FULL)
	$(CC) -o $@ $< $(TEST_LDFLAGS) $(MCP_LDFLAGS) $(WEBVIEW_LDFLAGS)

.PHONY: test-skill
test-skill: gstctl
	bash tests/test-skill.sh $(OUTDIR)

.PHONY: test-backends
test-backends: lib $(OUTDIR)/test-backend-visual
	bash tests/run-backend-tests.sh --binary "$(OUTDIR)/test-backend-visual" $(BACKEND_TEST_ARGS)

ifeq ($(WEBVIEW_AVAILABLE),1)
$(OBJDIR)/tests/test-webview.o: tests/test-webview.c $(wildcard modules/webview/*.[ch]) | $(OBJDIR)
	$(CC) $(TEST_CFLAGS) $(WEBVIEW_CFLAGS) -MMD -MP -c $< -o $@

$(OUTDIR)/test-webview: $(OBJDIR)/tests/test-webview.o $(OUTDIR)/$(LIB_SHARED_FULL)
	$(CC) -o $@ $< $(TEST_LDFLAGS) $(WEBVIEW_LDFLAGS)
endif

# MCP test needs extra flags for mcp-glib linkage and MCP module sources
ifeq ($(MCP_AVAILABLE),1)
# The module's own Makefile supplies MCP-specific compiler and linker flags.
# Order this prerequisite after modules instead of using the generic .so rule.
$(OUTDIR)/test-graphics-consumers: | mcp-glib
$(OUTDIR)/modules/mcp.so: | modules
	@test -f $@

$(OBJDIR)/tests/test-mcp-module.o: tests/test-mcp-module.c | $(OBJDIR)
	@$(MKDIR_P) $(dir $@)
	$(CC) $(TEST_CFLAGS) $(MCP_CFLAGS) -MMD -MP -c $< -o $@

$(OUTDIR)/test-mcp-module: $(OBJDIR)/tests/test-mcp-module.o $(OUTDIR)/modules/mcp.so $(OUTDIR)/$(LIB_SHARED_FULL)
	$(CC) -o $@ $(OBJDIR)/tests/test-mcp-module.o \
		$(OUTDIR)/modules/mcp.so \
		$(TEST_LDFLAGS) $(MCP_LDFLAGS) \
		-Wl,--unresolved-symbols=ignore-in-shared-libs \
		-Wl,-rpath,$(CURDIR)/$(OUTDIR)/modules \
		-Wl,-rpath,$(CURDIR)/deps/mcp-glib/build
endif

$(OUTDIR)/test-%: $(OBJDIR)/tests/test-%.o $(OUTDIR)/$(LIB_SHARED_FULL)
	$(CC) -o $@ $< $(TEST_LDFLAGS)

# Check dependencies
check-deps:
	@echo "Checking dependencies..."
	@for dep in $(DEPS_REQUIRED); do \
		if $(PKG_CONFIG) --exists $$dep; then \
			echo "  $$dep: OK ($(shell $(PKG_CONFIG) --modversion $$dep 2>/dev/null))"; \
		else \
			echo "  $$dep: MISSING"; \
		fi \
	done

# Help target
.PHONY: help
help:
	@echo "GST - GObject Simple Terminal"
	@echo ""
	@echo "Build targets:"
	@echo "  all        - Build library, executable, and modules (default)"
	@echo "  lib        - Build static and shared libraries"
	@echo "  gst        - Build the gst executable"
	@echo "  gstctl     - Build the gstctl control-socket client"
	@echo "  gir        - Generate GObject Introspection data"
	@echo "  modules    - Build all modules"
	@echo "  test/tests - Build and run the test suite"
	@echo "  test-backends - Run isolated graphical tests (BACKEND_TEST_ARGS=--require for CI)"
	@echo "  install    - Install to PREFIX ($(PREFIX)): gst, gstctl, completion, man pages"
	@echo "  install-skill - Install the /gst agent skill (~/.agents, ~/.claude, ~/.grok; SKILLS_LINK=1 links)"
	@echo "  test-skill - Check the /gst agent skill against the built tree"
	@echo "  uninstall  - Remove installed files"
	@echo "  clean      - Remove build artifacts"
	@echo "  clean-all  - Remove all build directories"
	@echo "  appimage   - Build AppImage (requires linuxdeploy)"
	@echo ""
	@echo "Build options (set on command line):"
	@echo "  DEBUG=1       - Enable debug build"
	@echo "  ASAN=1        - Enable AddressSanitizer"
	@echo "  PREFIX=path   - Set installation prefix"
	@echo "  BUILD_GIR=0   - Disable GIR generation"
	@echo "  BUILD_TESTS=0 - Disable test building"
	@echo ""
	@echo "Utility targets:"
	@echo "  install-deps     - Install build dependencies (auto-detects distro)"
	@echo "  install-terminfo - Compile gst-256color terminfo entry"
	@echo "  check-deps       - Check for required dependencies"
	@echo "  show-config      - Show current build configuration"
	@echo "  clean-appimage   - Remove AppImage build artifacts"
	@echo "  help             - Show this help message"

# Dependency tracking (optional, for incremental builds)
# Skip when cleaning to avoid regenerating headers that clean will delete
ifeq ($(filter clean clean-all,$(MAKECMDGOALS)),)
-include $(LIB_OBJS:.o=.d)
-include $(MAIN_OBJ:.o=.d)
-include $(TEST_OBJS:.o=.d)
endif
