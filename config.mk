# config.mk - GST Configuration
# GObject Simple Terminal
#
# This file contains all configurable build options.
# Override any variable on the command line:
#   make DEBUG=1
#   make PREFIX=/usr/local

# Version
VERSION_MAJOR := 0
VERSION_MINOR := 4
VERSION_MICRO := 12
VERSION := $(VERSION_MAJOR).$(VERSION_MINOR).$(VERSION_MICRO)

# Installation directories
PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin

# Auto-detect lib vs lib64 for 64-bit systems (Fedora, RHEL, SUSE, etc.)
# Override with: make LIBDIR=/usr/local/lib
LIBDIR_SUFFIX := $(shell if [ -d /usr/lib64 ]; then echo lib64; else echo lib; fi)
LIBDIR ?= $(PREFIX)/$(LIBDIR_SUFFIX)
INCLUDEDIR ?= $(PREFIX)/include
DATADIR ?= $(PREFIX)/share
MANDIR ?= $(DATADIR)/man
PKGCONFIGDIR ?= $(LIBDIR)/pkgconfig
GIRDIR ?= $(DATADIR)/gir-1.0
TYPELIBDIR ?= $(LIBDIR)/girepository-1.0
MODULEDIR ?= $(LIBDIR)/gst/modules
SYSCONFDIR ?= /etc

# Build directories
BUILDDIR := build
OBJDIR_DEBUG := $(BUILDDIR)/debug/obj
OBJDIR_RELEASE := $(BUILDDIR)/release/obj
BINDIR_DEBUG := $(BUILDDIR)/debug
BINDIR_RELEASE := $(BUILDDIR)/release

# Build options (0 or 1)
DEBUG ?= 0
ASAN ?= 0
BUILD_GIR ?= 0
BUILD_TESTS ?= 1
BUILD_MODULES ?= 1
BUILD_WAYLAND ?= 1
MCP ?= 0
LRG_BACKEND ?= 0

# Select build directories based on DEBUG
ifeq ($(DEBUG),1)
    OBJDIR := $(OBJDIR_DEBUG)
    OUTDIR := $(BINDIR_DEBUG)
    BUILD_TYPE := debug
else
    OBJDIR := $(OBJDIR_RELEASE)
    OUTDIR := $(BINDIR_RELEASE)
    BUILD_TYPE := release
endif

# Compiler and tools
CC := gcc
AR := ar
PKG_CONFIG ?= pkg-config
GIR_SCANNER ?= g-ir-scanner
GIR_COMPILER ?= g-ir-compiler
INSTALL := install
INSTALL_PROGRAM := $(INSTALL) -m 755
INSTALL_DATA := $(INSTALL) -m 644
MKDIR_P := mkdir -p

# AppImage tool (override: make APPIMAGETOOL=/path/to/appimagetool appimage)
APPIMAGETOOL ?= appimagetool-x86_64.AppImage
APPDIR := $(BUILDDIR)/AppDir

# C standard and dialect
CSTD := -std=gnu89

# Base compiler flags
CFLAGS_BASE := $(CSTD) -Wall -Wextra -Wno-unused-parameter
CFLAGS_BASE += -fPIC
CFLAGS_BASE += -DGST_VERSION=\"$(VERSION)\"
CFLAGS_BASE += -DGST_VERSION_MAJOR=$(VERSION_MAJOR)
CFLAGS_BASE += -DGST_VERSION_MINOR=$(VERSION_MINOR)
CFLAGS_BASE += -DGST_VERSION_MICRO=$(VERSION_MICRO)
CFLAGS_BASE += -DGST_MODULEDIR=\"$(MODULEDIR)\"
CFLAGS_BASE += -DGST_SYSCONFDIR=\"$(SYSCONFDIR)\"
CFLAGS_BASE += -DGST_DATADIR=\"$(DATADIR)\"
CFLAGS_BASE += -DGST_DEV_INCLUDE_DIR=\"$(CURDIR)/$(BUILDDIR)/include\"

# Debug/Release flags
ifeq ($(DEBUG),1)
    CFLAGS_BUILD := -g -O0 -DDEBUG
    ifeq ($(ASAN),1)
        CFLAGS_BUILD += -fsanitize=address -fsanitize=undefined
        LDFLAGS_ASAN := -fsanitize=address -fsanitize=undefined
    endif
else
    CFLAGS_BUILD := -O2 -DNDEBUG
endif

# Required dependencies
DEPS_REQUIRED := glib-2.0 gobject-2.0 gio-2.0 gmodule-2.0
DEPS_REQUIRED += x11 xft xrender fontconfig
DEPS_REQUIRED += yaml-0.1 json-glib-1.0 pango harfbuzz

# Optional Wayland dependencies
ifeq ($(BUILD_WAYLAND),1)
DEPS_WAYLAND := wayland-client wayland-cursor xkbcommon cairo cairo-ft libdecor-0
WAYLAND_AVAILABLE := $(shell $(PKG_CONFIG) --exists $(DEPS_WAYLAND) 2>/dev/null && echo 1 || echo 0)
else
WAYLAND_AVAILABLE := 0
endif

# Optional MCP dependencies (requires mcp-glib submodule at deps/mcp-glib)
ifeq ($(MCP),1)
DEPS_MCP := libsoup-3.0 libdex-1 libpng
MCP_AVAILABLE := $(shell $(PKG_CONFIG) --exists $(DEPS_MCP) 2>/dev/null && echo 1 || echo 0)
else
MCP_AVAILABLE := 0
endif

# Optional Webview dependencies (HTTP/WebSocket terminal viewer)
ifeq ($(WEBVIEW),1)
DEPS_WEBVIEW := libsoup-3.0 json-glib-1.0
WEBVIEW_AVAILABLE := $(shell $(PKG_CONFIG) --exists $(DEPS_WEBVIEW) 2>/dev/null && echo 1 || echo 0)
else
WEBVIEW_AVAILABLE := 0
endif

# Optional libregnum (LRG) backend: render the terminal in a raylib/OpenGL
# window via graylib (the raylib GObject wrapper vendored under deps/libregnum).
# Selected at runtime with --lrg (defaults to 2D); 3D/3D-VR are reserved.
# graylib + raylib are vendored static archives, so only GL/X11 dev libs are
# needed (X11 is already required above). Build with: make LRG_BACKEND=1
LIBREGNUM_DIR     := $(CURDIR)/deps/libregnum
GRAYLIB_DIR       := $(LIBREGNUM_DIR)/deps/graylib
LRG_GRAYLIB_INC   := $(GRAYLIB_DIR)/src
LRG_LIBREGNUM_INC := $(LIBREGNUM_DIR)/src
LRG_GRAYLIB_LIB   := $(GRAYLIB_DIR)/build/lib/libgraylib.a
LRG_RAYLIB_LIB    := $(GRAYLIB_DIR)/deps/raylib/src/libraylib.a
LRG_PLATFORM_LIBS := -lGL -lm -lpthread -ldl -lrt -lX11

ifeq ($(LRG_BACKEND),1)
LRG_AVAILABLE := $(shell test -f $(LRG_GRAYLIB_INC)/graylib.h && echo 1 || echo 0)
else
LRG_AVAILABLE := 0
endif

# Check for required dependencies
define check_dep
$(if $(shell $(PKG_CONFIG) --exists $(1) && echo yes),,$(error Missing dependency: $(1)))
endef

# Get flags from pkg-config
CFLAGS_DEPS := $(shell $(PKG_CONFIG) --cflags $(DEPS_REQUIRED) 2>/dev/null)
LDFLAGS_DEPS := $(shell $(PKG_CONFIG) --libs $(DEPS_REQUIRED) 2>/dev/null)

# Add Wayland flags if available
ifeq ($(WAYLAND_AVAILABLE),1)
    CFLAGS_BASE += -DGST_HAVE_WAYLAND=1
    CFLAGS_DEPS += $(shell $(PKG_CONFIG) --cflags wayland-client wayland-cursor xkbcommon cairo cairo-ft libdecor-0 2>/dev/null)
    LDFLAGS_DEPS += $(shell $(PKG_CONFIG) --libs wayland-client wayland-cursor xkbcommon cairo cairo-ft libdecor-0 2>/dev/null)
    LDFLAGS_DEPS += -lrt
endif

# Add libregnum (LRG) backend flags if available. graylib calls raylib, so
# libgraylib.a must precede libraylib.a on the link line. Headers come in via
# -isystem so graylib's own headers don't trip -Wall -Wextra.
ifeq ($(LRG_AVAILABLE),1)
    CFLAGS_BASE += -DGST_HAVE_LRG_BACKEND=1
    CFLAGS_DEPS += -isystem $(LRG_GRAYLIB_INC) -isystem $(LRG_LIBREGNUM_INC)
    # The LRG backend rasterizes glyphs with cairo-ft (shared with the Wayland
    # backend's GstCairoFontCache) so text matches the other backends exactly.
    CFLAGS_DEPS += $(shell $(PKG_CONFIG) --cflags cairo cairo-ft 2>/dev/null)
    LDFLAGS_DEPS += $(LRG_GRAYLIB_LIB) $(LRG_RAYLIB_LIB) $(LRG_PLATFORM_LIBS)
    LDFLAGS_DEPS += $(shell $(PKG_CONFIG) --libs cairo cairo-ft 2>/dev/null)
endif

# forkpty(3) lives in libutil on the BSDs (glibc folded it into libc in 2.34).
HOST_OS := $(shell uname -s)
ifneq ($(filter FreeBSD DragonFly NetBSD OpenBSD,$(HOST_OS)),)
    LDFLAGS_DEPS += -lutil
endif

# Include paths
CFLAGS_INC := -I. -Isrc -Ideps/yaml-glib/src -Ideps/crispy/src -I$(OUTDIR)

# Combine all CFLAGS
CFLAGS := $(CFLAGS_BASE) $(CFLAGS_BUILD) $(CFLAGS_INC) $(CFLAGS_DEPS)

# Linker flags
LDFLAGS := $(LDFLAGS_DEPS) $(LDFLAGS_ASAN)
LDFLAGS_SHARED := -shared -Wl,-soname,libgst.so.$(VERSION_MAJOR)

# Library names
LIB_NAME := gst
LIB_STATIC := lib$(LIB_NAME).a
LIB_SHARED := lib$(LIB_NAME).so
LIB_SHARED_FULL := lib$(LIB_NAME).so.$(VERSION)
LIB_SHARED_MAJOR := lib$(LIB_NAME).so.$(VERSION_MAJOR)

# GIR settings
GIR_NAMESPACE := GstTerm
GIR_VERSION := $(VERSION_MAJOR).$(VERSION_MINOR)
GIR_FILE := $(GIR_NAMESPACE)-$(GIR_VERSION).gir
TYPELIB_FILE := $(GIR_NAMESPACE)-$(GIR_VERSION).typelib

# Test framework
TEST_CFLAGS := $(CFLAGS) $(shell $(PKG_CONFIG) --cflags glib-2.0)
TEST_LDFLAGS := $(LDFLAGS) -L$(OUTDIR) -lgst -Wl,-rpath,$(OUTDIR)

# Module flags (absolute include paths for out-of-tree compilation)
MODULE_CFLAGS_INC := -I$(CURDIR) -I$(CURDIR)/src -I$(CURDIR)/deps/yaml-glib/src -I$(CURDIR)/deps/crispy/src
MODULE_CFLAGS := $(CFLAGS_BASE) $(CFLAGS_BUILD) $(MODULE_CFLAGS_INC) $(CFLAGS_DEPS)
MODULE_LDFLAGS := -shared -fPIC

# MCP module flags (extra includes/libs for mcp-glib)
ifeq ($(MCP_AVAILABLE),1)
MCP_CFLAGS := -I$(CURDIR)/deps/mcp-glib/src $(shell $(PKG_CONFIG) --cflags $(DEPS_MCP) json-glib-1.0 2>/dev/null)
MCP_LDFLAGS := -L$(CURDIR)/deps/mcp-glib/build -lmcp-glib-1.0 $(shell $(PKG_CONFIG) --libs $(DEPS_MCP) json-glib-1.0 2>/dev/null)
endif

# Webview module flags (libsoup + json-glib for HTTP/WebSocket)
ifeq ($(WEBVIEW_AVAILABLE),1)
WEBVIEW_CFLAGS := $(shell $(PKG_CONFIG) --cflags $(DEPS_WEBVIEW) 2>/dev/null)
WEBVIEW_LDFLAGS := $(shell $(PKG_CONFIG) --libs $(DEPS_WEBVIEW) 2>/dev/null)
endif

# Print configuration (for debugging)
.PHONY: show-config
show-config:
	@echo "GST Build Configuration"
	@echo "========================"
	@echo "Version:      $(VERSION)"
	@echo "Build type:   $(BUILD_TYPE)"
	@echo "Compiler:     $(CC)"
	@echo "CFLAGS:       $(CFLAGS)"
	@echo "LDFLAGS:      $(LDFLAGS)"
	@echo "PREFIX:       $(PREFIX)"
	@echo "MODULEDIR:    $(MODULEDIR)"
	@echo "DEBUG:        $(DEBUG)"
	@echo "ASAN:         $(ASAN)"
	@echo "BUILD_GIR:    $(BUILD_GIR)"
	@echo "BUILD_TESTS:  $(BUILD_TESTS)"
	@echo "BUILD_MODULES:$(BUILD_MODULES)"
	@echo "BUILD_WAYLAND:$(BUILD_WAYLAND)"
	@echo "WAYLAND_AVAILABLE:$(WAYLAND_AVAILABLE)"
	@echo "MCP:    $(MCP)"
	@echo "MCP_AVAILABLE:$(MCP_AVAILABLE)"
	@echo "WEBVIEW:$(WEBVIEW)"
	@echo "WEBVIEW_AVAILABLE:$(WEBVIEW_AVAILABLE)"
	@echo "LRG_BACKEND:$(LRG_BACKEND)"
	@echo "LRG_AVAILABLE:$(LRG_AVAILABLE)"

# Distro auto-detection via /etc/os-release
# Override with: make DISTRO=fedora install-deps
DISTRO_ID := $(shell . /etc/os-release 2>/dev/null && echo $$ID)
DISTRO_ID_LIKE := $(shell . /etc/os-release 2>/dev/null && echo $$ID_LIKE)

# Map ID_LIKE fallbacks to a canonical distro family
ifeq ($(DISTRO),)
    ifneq ($(filter fedora,$(DISTRO_ID)),)
        DISTRO := fedora
    else ifneq ($(filter rhel centos,$(DISTRO_ID)),)
        DISTRO := fedora
    else ifneq ($(filter debian ubuntu,$(DISTRO_ID)),)
        DISTRO := debian
    else ifneq ($(filter arch,$(DISTRO_ID)),)
        DISTRO := arch
    else ifneq ($(filter fedora rhel centos,$(DISTRO_ID_LIKE)),)
        DISTRO := fedora
    else ifneq ($(filter debian ubuntu,$(DISTRO_ID_LIKE)),)
        DISTRO := debian
    else ifneq ($(filter arch,$(DISTRO_ID_LIKE)),)
        DISTRO := arch
    endif
endif

# Fedora / RHEL / CentOS (dnf)
FEDORA_DEPS_TOOLS := gcc make pkgconf-pkg-config
FEDORA_DEPS_REQUIRED := glib2-devel libX11-devel libXft-devel \
    libXrender-devel fontconfig-devel libyaml-devel json-glib-devel pango-devel harfbuzz-devel
FEDORA_DEPS_GIR := gobject-introspection-devel
FEDORA_DEPS_WAYLAND := wayland-devel wayland-protocols-devel libxkbcommon-devel xkeyboard-config cairo-devel libdecor-devel
FEDORA_DEPS_MCP := libsoup3-devel libdex-devel json-glib-devel libpng-devel
FEDORA_DEPS_WEBVIEW := libsoup3-devel json-glib-devel
# graylib/raylib are vendored; the LRG backend only needs OpenGL dev headers
# (libX11 is already in FEDORA_DEPS_REQUIRED).
FEDORA_DEPS_LRG := mesa-libGL-devel

# Debian / Ubuntu (apt)
DEBIAN_DEPS_TOOLS := gcc make pkg-config
DEBIAN_DEPS_REQUIRED := libglib2.0-dev libx11-dev libxft-dev \
    libfontconfig-dev libyaml-dev libjson-glib-dev libpango1.0-dev libharfbuzz-dev
DEBIAN_DEPS_GIR := gobject-introspection libgirepository1.0-dev
DEBIAN_DEPS_WAYLAND := libwayland-dev libxkbcommon-dev libcairo2-dev libdecor-0-dev
DEBIAN_DEPS_MCP := libsoup-3.0-dev libjson-glib-dev libpng-dev
DEBIAN_DEPS_WEBVIEW := libsoup-3.0-dev libjson-glib-dev
DEBIAN_DEPS_LRG := libgl1-mesa-dev

# Arch Linux (pacman)
ARCH_DEPS_TOOLS := gcc make pkgconf
ARCH_DEPS_REQUIRED := glib2 libx11 libxft fontconfig libyaml json-glib pango harfbuzz
ARCH_DEPS_GIR := gobject-introspection
ARCH_DEPS_WAYLAND := wayland libxkbcommon cairo libdecor
ARCH_DEPS_MCP := libsoup3 libdex json-glib libpng
ARCH_DEPS_WEBVIEW := libsoup3 json-glib
ARCH_DEPS_LRG := mesa

# Install build dependencies (auto-detects distro)
.PHONY: install-deps
install-deps:
ifeq ($(DISTRO),fedora)
	sudo dnf install -y $(FEDORA_DEPS_TOOLS) $(FEDORA_DEPS_REQUIRED) \
		$(if $(filter 1,$(BUILD_GIR)),$(FEDORA_DEPS_GIR)) \
		$(if $(filter 1,$(BUILD_WAYLAND)),$(FEDORA_DEPS_WAYLAND)) \
		$(if $(filter 1,$(MCP)),$(FEDORA_DEPS_MCP)) \
		$(if $(filter 1,$(WEBVIEW)),$(FEDORA_DEPS_WEBVIEW)) \
		$(if $(filter 1,$(LRG_BACKEND)),$(FEDORA_DEPS_LRG))
else ifeq ($(DISTRO),debian)
	sudo apt-get update
	sudo apt-get install -y $(DEBIAN_DEPS_TOOLS) $(DEBIAN_DEPS_REQUIRED) \
		$(if $(filter 1,$(BUILD_GIR)),$(DEBIAN_DEPS_GIR)) \
		$(if $(filter 1,$(BUILD_WAYLAND)),$(DEBIAN_DEPS_WAYLAND)) \
		$(if $(filter 1,$(MCP)),$(DEBIAN_DEPS_MCP)) \
		$(if $(filter 1,$(WEBVIEW)),$(DEBIAN_DEPS_WEBVIEW)) \
		$(if $(filter 1,$(LRG_BACKEND)),$(DEBIAN_DEPS_LRG))
else ifeq ($(DISTRO),arch)
	sudo pacman -S --needed --noconfirm $(ARCH_DEPS_TOOLS) $(ARCH_DEPS_REQUIRED) \
		$(if $(filter 1,$(BUILD_GIR)),$(ARCH_DEPS_GIR)) \
		$(if $(filter 1,$(BUILD_WAYLAND)),$(ARCH_DEPS_WAYLAND)) \
		$(if $(filter 1,$(MCP)),$(ARCH_DEPS_MCP)) \
		$(if $(filter 1,$(WEBVIEW)),$(ARCH_DEPS_WEBVIEW)) \
		$(if $(filter 1,$(LRG_BACKEND)),$(ARCH_DEPS_LRG))
else
	$(error Unsupported distro "$(DISTRO_ID)". Override with: make DISTRO=fedora|debian|arch install-deps)
endif
