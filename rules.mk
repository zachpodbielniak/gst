# rules.mk - GST Build Rules
# Pattern rules and common build recipes

# All source objects depend on the generated version headers
# ldconfig after a live install. Linux rebuilds its cache from ld.so.conf;
# FreeBSD's ldconfig run bare (or with a directory) *replaces* the loader
# hints with that list, dropping every directory ports registered (FFmpeg,
# gcc's runtime, ...) until the next boot -- -m merges LIBDIR in instead.
LDCONFIG = $(if $(filter FreeBSD,$(shell uname -s)),ldconfig -m $(LIBDIR),ldconfig)

$(LIB_OBJS) $(MAIN_OBJ): src/gst-version.h deps/crispy/src/crispy-version.h
$(LIB_OBJS:.o=.d) $(MAIN_OBJ:.o=.d): src/gst-version.h deps/crispy/src/crispy-version.h

# main.o (and its .d file) depends on the generated default config header
$(OBJDIR)/main.o $(OBJDIR)/main.d: $(OUTDIR)/gst-default-config.h

# Object file compilation
$(OBJDIR)/%.o: src/%.c | $(OBJDIR)
	@$(MKDIR_P) $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJDIR)/core/%.o: src/core/%.c | $(OBJDIR)
	@$(MKDIR_P) $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJDIR)/rendering/%.o: src/rendering/%.c | $(OBJDIR)
	@$(MKDIR_P) $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJDIR)/window/%.o: src/window/%.c | $(OBJDIR)
	@$(MKDIR_P) $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJDIR)/config/%.o: src/config/%.c | $(OBJDIR)
	@$(MKDIR_P) $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJDIR)/module/%.o: src/module/%.c | $(OBJDIR)
	@$(MKDIR_P) $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJDIR)/selection/%.o: src/selection/%.c | $(OBJDIR)
	@$(MKDIR_P) $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJDIR)/boxed/%.o: src/boxed/%.c | $(OBJDIR)
	@$(MKDIR_P) $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJDIR)/interfaces/%.o: src/interfaces/%.c | $(OBJDIR)
	@$(MKDIR_P) $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJDIR)/util/%.o: src/util/%.c | $(OBJDIR)
	@$(MKDIR_P) $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# Test compilation
.SECONDARY: $(TEST_OBJS)
$(OBJDIR)/tests/%.o: tests/%.c | $(OBJDIR)
	@$(MKDIR_P) $(dir $@)
	$(CC) $(TEST_CFLAGS) -MMD -MP -c $< -o $@

# Module compilation (generic rule)
$(OUTDIR)/modules/%.so: modules/%/*.c | $(OUTDIR)/modules
	@$(MKDIR_P) $(dir $@)
	$(CC) $(MODULE_CFLAGS) $(MODULE_LDFLAGS) -o $@ $^ $(LDFLAGS) -L$(OUTDIR) -lgst

# yaml-glib dependency compilation
$(OBJDIR)/deps/yaml-glib/src/%.o: deps/yaml-glib/src/%.c | $(OBJDIR)
	@$(MKDIR_P) $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# crispy dependency compilation
$(OBJDIR)/deps/crispy/src/interfaces/%.o: deps/crispy/src/interfaces/%.c deps/crispy/src/crispy-version.h | $(OBJDIR)
	@$(MKDIR_P) $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJDIR)/deps/crispy/src/core/%.o: deps/crispy/src/core/%.c deps/crispy/src/crispy-version.h | $(OBJDIR)
	@$(MKDIR_P) $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# Static library creation
$(OUTDIR)/$(LIB_STATIC): $(LIB_OBJS) $(YAMLGLIB_OBJS) $(CRISPY_OBJS)
	@$(MKDIR_P) $(dir $@)
	$(AR) rcs $@ $^

# Shared library creation
$(OUTDIR)/$(LIB_SHARED_FULL): $(LIB_OBJS) $(YAMLGLIB_OBJS) $(CRISPY_OBJS)
	@$(MKDIR_P) $(dir $@)
	$(CC) $(LDFLAGS_SHARED) -o $@ $^ $(LDFLAGS)
	cd $(OUTDIR) && ln -sf $(LIB_SHARED_FULL) $(LIB_SHARED_MAJOR)
	cd $(OUTDIR) && ln -sf $(LIB_SHARED_MAJOR) $(LIB_SHARED)

# Executable linking
$(OUTDIR)/gst: $(OBJDIR)/main.o $(OUTDIR)/$(LIB_SHARED_FULL)
	$(CC) -o $@ $(OBJDIR)/main.o -L$(OUTDIR) -lgst $(LDFLAGS) -Wl,-rpath,'$$ORIGIN'

# gstctl: the control-socket client (tools/gstctl), linked with libgst.
$(OBJDIR)/tools/gstctl/gstctl.o: tools/gstctl/gstctl.c src/gst-version.h | $(OBJDIR)
	@$(MKDIR_P) $(dir $@)
	$(CC) $(CFLAGS) -Isrc -MMD -MP -c $< -o $@

$(OUTDIR)/gstctl: $(OBJDIR)/tools/gstctl/gstctl.o $(OUTDIR)/$(LIB_SHARED_FULL)
	$(CC) -o $@ $(OBJDIR)/tools/gstctl/gstctl.o -L$(OUTDIR) -lgst $(LDFLAGS) -Wl,-rpath,'$$ORIGIN'

# GIR generation: namespace GstTerm, C names Gst* / gst_*. Docs live in
# the headers (a .c keeps plain comments), so each symbol has one block.
$(OUTDIR)/$(GIR_FILE): $(LIB_SRCS) $(LIB_HDRS) | $(OUTDIR)/$(LIB_SHARED_FULL)
	$(GIR_SCANNER) \
		--namespace=$(GIR_NAMESPACE) \
		--identifier-prefix=Gst \
		--symbol-prefix=gst \
		--nsversion=$(GIR_VERSION) \
		--library=gst \
		--library-path=$(OUTDIR) \
		--include=GLib-2.0 \
		--include=GObject-2.0 \
		--include=Gio-2.0 \
		--include=Json-1.0 \
		--include=xlib-2.0 \
		--include=xft-2.0 \
		--include=cairo-1.0 \
		--pkg=glib-2.0 \
		--pkg=gobject-2.0 \
		--pkg=gio-2.0 \
		--pkg=json-glib-1.0 \
		--output=$@ \
		--warn-all \
		-Isrc -Ideps/yaml-glib/src -I$(OUTDIR) $(filter -I% -D%,$(subst -isystem ,-I,$(CFLAGS_DEPS)) $(CFLAGS_BASE)) \
		$(LIB_HDRS) $(LIB_SRCS)

# Typelib compilation
$(OUTDIR)/$(TYPELIB_FILE): $(OUTDIR)/$(GIR_FILE)
	$(GIR_COMPILER) --output=$@ $<

# Development include symlink for C config compilation
# Creates $(BUILDDIR)/include/gst -> src/ so that
# #include <gst/gst.h> resolves during development
$(BUILDDIR):
	@$(MKDIR_P) $(BUILDDIR)

$(BUILDDIR)/include/gst: | $(BUILDDIR)
	@$(MKDIR_P) $(BUILDDIR)/include
	@ln -sfn $(CURDIR)/src $(BUILDDIR)/include/gst

# Directory creation
$(OBJDIR): | $(BUILDDIR)/include/gst
	@$(MKDIR_P) $(OBJDIR)
	@$(MKDIR_P) $(OBJDIR)/core
	@$(MKDIR_P) $(OBJDIR)/rendering
	@$(MKDIR_P) $(OBJDIR)/window
	@$(MKDIR_P) $(OBJDIR)/config
	@$(MKDIR_P) $(OBJDIR)/module
	@$(MKDIR_P) $(OBJDIR)/selection
	@$(MKDIR_P) $(OBJDIR)/boxed
	@$(MKDIR_P) $(OBJDIR)/interfaces
	@$(MKDIR_P) $(OBJDIR)/util
	@$(MKDIR_P) $(OBJDIR)/tests
	@$(MKDIR_P) $(OBJDIR)/deps/yaml-glib/src
	@$(MKDIR_P) $(OBJDIR)/deps/crispy/src/core
	@$(MKDIR_P) $(OBJDIR)/deps/crispy/src/interfaces

$(OUTDIR):
	@$(MKDIR_P) $(OUTDIR)

$(OUTDIR)/modules:
	@$(MKDIR_P) $(OUTDIR)/modules

# pkg-config file generation
$(OUTDIR)/gst.pc: gst.pc.in | $(OUTDIR)
	sed \
		-e 's|@PREFIX@|$(PREFIX)|g' \
		-e 's|@LIBDIR@|$(LIBDIR)|g' \
		-e 's|@INCLUDEDIR@|$(INCLUDEDIR)|g' \
		-e 's|@VERSION@|$(VERSION)|g' \
		$< > $@

# Version header generation (regenerate when the version in config.mk changes)
src/gst-version.h: src/gst-version.h.in config.mk
	sed \
		-e 's|@GST_VERSION_MAJOR@|$(VERSION_MAJOR)|g' \
		-e 's|@GST_VERSION_MINOR@|$(VERSION_MINOR)|g' \
		-e 's|@GST_VERSION_MICRO@|$(VERSION_MICRO)|g' \
		-e 's|@GST_VERSION@|$(VERSION)|g' \
		$< > $@

# Crispy version header generation
deps/crispy/src/crispy-version.h: deps/crispy/src/crispy-version.h.in
	sed \
		-e 's|@CRISPY_VERSION_MAJOR@|0|g' \
		-e 's|@CRISPY_VERSION_MINOR@|1|g' \
		-e 's|@CRISPY_VERSION_MICRO@|0|g' \
		-e 's|@CRISPY_VERSION@|0.1.0|g' \
		$< > $@

# Default config header generation (embeds YAML as C string constant)
$(OUTDIR)/gst-default-config.h: data/default-config.yaml data/default-config.c
	@$(MKDIR_P) $(dir $@)
	@echo "  GEN     $@"
	@echo "static const gchar *default_yaml_config =" > $@
	@sed 's/\\/\\\\/g; s/"/\\"/g; s/^/"/; s/$$/\\n"/' data/default-config.yaml >> $@
	@echo ";" >> $@
	@echo "" >> $@
	@echo "static const gchar *default_c_config =" >> $@
	@sed 's/\\/\\\\/g; s/"/\\"/g; s/^/"/; s/$$/\\n"/' data/default-config.c >> $@
	@echo ";" >> $@

# Header dependency generation
$(OBJDIR)/%.d: src/%.c | $(OBJDIR)
	@$(MKDIR_P) $(dir $@)
	@$(CC) $(CFLAGS) -MM -MT '$(@:.d=.o)' $< > $@

# Clean rules
.PHONY: clean clean-all
clean:
	rm -rf $(BUILDDIR)/$(BUILD_TYPE)
	rm -f src/gst-version.h
	rm -f deps/crispy/src/crispy-version.h

clean-all:
	rm -rf $(BUILDDIR)
	rm -f src/gst-version.h
	rm -f deps/crispy/src/crispy-version.h

# Installation rules
.PHONY: install install-lib install-bin install-headers install-pc install-gir install-modules install-desktop install-gst-mcp install-terminfo install-gstctl install-man install-skill uninstall-skill

install: install-lib install-bin install-gstctl install-headers install-pc install-desktop install-terminfo install-man
ifeq ($(BUILD_GIR),1)
install: install-gir
endif
ifeq ($(BUILD_MODULES),1)
install: install-modules
endif
ifeq ($(MCP_AVAILABLE),1)
install: install-gst-mcp
endif

install-bin: $(OBJDIR)/main.o $(OUTDIR)/$(LIB_SHARED_FULL)
	$(MKDIR_P) $(DESTDIR)$(BINDIR)
	$(CC) -o $(DESTDIR)$(BINDIR)/gst $(OBJDIR)/main.o \
		-L$(OUTDIR) -lgst $(LDFLAGS) -Wl,-rpath,$(LIBDIR)
	chmod 755 $(DESTDIR)$(BINDIR)/gst

# gstctl (relinked with the install rpath) and its bash completion,
# generated by the binary itself so it never drifts from the commands.
install-gstctl: $(OBJDIR)/tools/gstctl/gstctl.o $(OUTDIR)/$(LIB_SHARED_FULL) $(OUTDIR)/gstctl
	$(MKDIR_P) $(DESTDIR)$(BINDIR)
	$(CC) -o $(DESTDIR)$(BINDIR)/gstctl $(OBJDIR)/tools/gstctl/gstctl.o \
		-L$(OUTDIR) -lgst $(LDFLAGS) -Wl,-rpath,$(LIBDIR)
	chmod 755 $(DESTDIR)$(BINDIR)/gstctl
	$(MKDIR_P) $(DESTDIR)$(DATADIR)/bash-completion/completions
	LD_LIBRARY_PATH=$(OUTDIR) $(OUTDIR)/gstctl --completion bash \
		> $(DESTDIR)$(DATADIR)/bash-completion/completions/gstctl

# The man pages (their .TH lines carry the version: a version touch point).
install-man:
	$(MKDIR_P) $(DESTDIR)$(MANDIR)/man1
	$(INSTALL_DATA) data/gst.1 $(DESTDIR)$(MANDIR)/man1/gst.1
	$(INSTALL_DATA) data/gstctl.1 $(DESTDIR)$(MANDIR)/man1/gstctl.1

# The /gst agent skill: copied to ~/.agents/skills/gst (or linked to this
# checkout with SKILLS_LINK=1), then linked into ~/.claude and ~/.grok.
SKILLS_DIR ?= $(HOME)/.agents/skills
SKILLS_LINK ?= 0
install-skill:
	$(MKDIR_P) $(SKILLS_DIR)
	rm -rf $(SKILLS_DIR)/gst
	@if [ "$(SKILLS_LINK)" = "1" ]; then \
		ln -s $(CURDIR)/skills/gst $(SKILLS_DIR)/gst; \
	else \
		cp -r skills/gst $(SKILLS_DIR)/gst; \
	fi
	@for agent in $(HOME)/.claude $(HOME)/.grok; do \
		$(MKDIR_P) $$agent/skills; \
		rm -f $$agent/skills/gst; \
		ln -s $(SKILLS_DIR)/gst $$agent/skills/gst; \
	done
	@echo "Installed the /gst skill in $(SKILLS_DIR)/gst"

uninstall-skill:
	rm -rf $(SKILLS_DIR)/gst
	rm -f $(HOME)/.claude/skills/gst $(HOME)/.grok/skills/gst

install-lib: $(OUTDIR)/$(LIB_STATIC) $(OUTDIR)/$(LIB_SHARED_FULL)
	$(MKDIR_P) $(DESTDIR)$(LIBDIR)
	$(INSTALL_DATA) $(OUTDIR)/$(LIB_STATIC) $(DESTDIR)$(LIBDIR)/
	$(INSTALL_PROGRAM) $(OUTDIR)/$(LIB_SHARED_FULL) $(DESTDIR)$(LIBDIR)/
	cd $(DESTDIR)$(LIBDIR) && ln -sf $(LIB_SHARED_FULL) $(LIB_SHARED_MAJOR)
	cd $(DESTDIR)$(LIBDIR) && ln -sf $(LIB_SHARED_MAJOR) $(LIB_SHARED)
	@if [ -z "$(DESTDIR)" ] && command -v ldconfig >/dev/null 2>&1; then \
		echo "Updating shared library cache..."; \
		$(LDCONFIG); \
	fi

install-headers:
	$(MKDIR_P) $(DESTDIR)$(INCLUDEDIR)/gst
	$(INSTALL_DATA) src/gst.h $(DESTDIR)$(INCLUDEDIR)/gst/
	$(INSTALL_DATA) src/gst-types.h $(DESTDIR)$(INCLUDEDIR)/gst/
	$(INSTALL_DATA) src/gst-enums.h $(DESTDIR)$(INCLUDEDIR)/gst/
	$(INSTALL_DATA) src/gst-version.h $(DESTDIR)$(INCLUDEDIR)/gst/
	$(MKDIR_P) $(DESTDIR)$(INCLUDEDIR)/gst/core
	$(INSTALL_DATA) src/core/*.h $(DESTDIR)$(INCLUDEDIR)/gst/core/
	$(MKDIR_P) $(DESTDIR)$(INCLUDEDIR)/gst/boxed
	$(INSTALL_DATA) src/boxed/*.h $(DESTDIR)$(INCLUDEDIR)/gst/boxed/
	$(MKDIR_P) $(DESTDIR)$(INCLUDEDIR)/gst/config
	$(INSTALL_DATA) src/config/*.h $(DESTDIR)$(INCLUDEDIR)/gst/config/
	$(MKDIR_P) $(DESTDIR)$(INCLUDEDIR)/gst/module
	$(INSTALL_DATA) src/module/*.h $(DESTDIR)$(INCLUDEDIR)/gst/module/
	$(MKDIR_P) $(DESTDIR)$(INCLUDEDIR)/gst/rendering
	$(INSTALL_DATA) src/rendering/*.h $(DESTDIR)$(INCLUDEDIR)/gst/rendering/
	$(MKDIR_P) $(DESTDIR)$(INCLUDEDIR)/gst/window
	$(INSTALL_DATA) src/window/*.h $(DESTDIR)$(INCLUDEDIR)/gst/window/
	$(MKDIR_P) $(DESTDIR)$(INCLUDEDIR)/gst/selection
	$(INSTALL_DATA) src/selection/*.h $(DESTDIR)$(INCLUDEDIR)/gst/selection/
	$(MKDIR_P) $(DESTDIR)$(INCLUDEDIR)/gst/interfaces
	$(INSTALL_DATA) src/interfaces/*.h $(DESTDIR)$(INCLUDEDIR)/gst/interfaces/
	$(MKDIR_P) $(DESTDIR)$(INCLUDEDIR)/gst/util
	$(INSTALL_DATA) src/util/*.h $(DESTDIR)$(INCLUDEDIR)/gst/util/
	$(MKDIR_P) $(DESTDIR)$(INCLUDEDIR)/gst/control
	$(INSTALL_DATA) src/control/gst-control.h src/control/gst-control-server.h \
		src/control/gst-control-provider.h src/control/gst-control-client.h \
		$(DESTDIR)$(INCLUDEDIR)/gst/control/

install-pc: $(OUTDIR)/gst.pc
	$(MKDIR_P) $(DESTDIR)$(PKGCONFIGDIR)
	$(INSTALL_DATA) $(OUTDIR)/gst.pc $(DESTDIR)$(PKGCONFIGDIR)/

install-gir: $(OUTDIR)/$(GIR_FILE) $(OUTDIR)/$(TYPELIB_FILE)
	$(MKDIR_P) $(DESTDIR)$(GIRDIR)
	$(MKDIR_P) $(DESTDIR)$(TYPELIBDIR)
	$(INSTALL_DATA) $(OUTDIR)/$(GIR_FILE) $(DESTDIR)$(GIRDIR)/
	$(INSTALL_DATA) $(OUTDIR)/$(TYPELIB_FILE) $(DESTDIR)$(TYPELIBDIR)/

install-modules:
	$(MKDIR_P) $(DESTDIR)$(MODULEDIR)
	@for mod in $(OUTDIR)/modules/*.so; do \
		if [ -f "$$mod" ]; then \
			$(INSTALL_DATA) "$$mod" $(DESTDIR)$(MODULEDIR)/; \
		fi \
	done

install-gst-mcp: $(OUTDIR)/gst-mcp
	$(MKDIR_P) $(DESTDIR)$(BINDIR)
	$(INSTALL_PROGRAM) $(OUTDIR)/gst-mcp $(DESTDIR)$(BINDIR)/

install-desktop:
	$(MKDIR_P) $(DESTDIR)$(DATADIR)/applications
	$(INSTALL_DATA) data/gst.desktop $(DESTDIR)$(DATADIR)/applications/
	$(INSTALL_DATA) data/gst-lrg.desktop $(DESTDIR)$(DATADIR)/applications/
	$(MKDIR_P) $(DESTDIR)$(DATADIR)/icons/hicolor/256x256/apps
	$(INSTALL_DATA) data/logo-256.png $(DESTDIR)$(DATADIR)/icons/hicolor/256x256/apps/gst.png

install-terminfo:
	@echo "Compiling gst-256color terminfo..."
	$(MKDIR_P) $(DESTDIR)/usr/share/terminfo
	tic -sx -o $(DESTDIR)/usr/share/terminfo data/gst-256color.terminfo

# Uninstall
.PHONY: uninstall
uninstall:
	rm -f $(DESTDIR)$(BINDIR)/gst
	rm -f $(DESTDIR)$(BINDIR)/gst-mcp
	rm -f $(DESTDIR)$(BINDIR)/gstctl
	rm -f $(DESTDIR)$(DATADIR)/bash-completion/completions/gstctl
	rm -f $(DESTDIR)$(MANDIR)/man1/gst.1 $(DESTDIR)$(MANDIR)/man1/gstctl.1
	rm -f $(DESTDIR)$(LIBDIR)/$(LIB_STATIC)
	rm -f $(DESTDIR)$(LIBDIR)/$(LIB_SHARED_FULL)
	rm -f $(DESTDIR)$(LIBDIR)/$(LIB_SHARED_MAJOR)
	rm -f $(DESTDIR)$(LIBDIR)/$(LIB_SHARED)
	rm -rf $(DESTDIR)$(INCLUDEDIR)/gst
	rm -f $(DESTDIR)$(PKGCONFIGDIR)/gst.pc
	rm -f $(DESTDIR)$(GIRDIR)/$(GIR_FILE)
	rm -f $(DESTDIR)$(TYPELIBDIR)/$(TYPELIB_FILE)
	rm -rf $(DESTDIR)$(MODULEDIR)
	rm -f $(DESTDIR)$(DATADIR)/applications/gst.desktop
	rm -f $(DESTDIR)$(DATADIR)/applications/gst-lrg.desktop
	rm -f $(DESTDIR)$(DATADIR)/icons/hicolor/256x256/apps/gst.png
	rm -f $(DESTDIR)/usr/share/terminfo/g/gst-256color

# AppImage packaging
# Bundles shared libraries manually (linuxdeploy's patchelf is too old for
# modern ELF .relr.dyn sections), then packages with appimagetool.
.PHONY: appimage clean-appimage

appimage:
	@echo "=== Building GST AppImage $(VERSION) ==="
	rm -rf $(APPDIR)
	$(MAKE) DEBUG=0 BUILD_MODULES=1 MCP=$(MCP) WEBVIEW=$(WEBVIEW) all install \
		DESTDIR=$(abspath $(APPDIR)) PREFIX=/usr SYSCONFDIR=/etc \
		MODULEDIR=/usr/lib/gst-appimage/modules
	@echo "  BUNDLE  shared libraries"
	@$(MKDIR_P) $(APPDIR)/usr/lib
	@for bin in $(APPDIR)/usr/bin/gst $(APPDIR)/usr/bin/gstctl $(APPDIR)/usr/$(LIBDIR_SUFFIX)/libgst.so.* \
		$(APPDIR)/usr/$(LIBDIR_SUFFIX)/gst/modules/*.so; do \
		[ -f "$$bin" ] || continue; \
		ldd "$$bin" 2>/dev/null | grep '=> /' | awk '{print $$3}' | \
		while read lib; do \
			base=$$(basename "$$lib"); \
			case "$$base" in \
				ld-linux*|libc.so*|libm.so*|libdl.so*|librt.so*|libpthread.so*) \
					continue ;; \
			esac; \
			[ -f "$(APPDIR)/usr/lib/$$base" ] && continue; \
			cp -L "$$lib" "$(APPDIR)/usr/lib/$$base"; \
		done; \
	done
	@echo "  GEN     $(APPDIR)/AppRun"
	@printf '#!/bin/sh\n\
APPDIR="$$(dirname "$$(readlink -f "$$0")")"\n\
export GST_MODULE_PATH="$$APPDIR/usr/$(LIBDIR_SUFFIX)/gst/modules"\n\
export TERMINFO_DIRS="$$APPDIR/usr/share/terminfo$${TERMINFO_DIRS:+:$$TERMINFO_DIRS}"\n\
export LD_LIBRARY_PATH="$$APPDIR/usr/lib:$$APPDIR/usr/$(LIBDIR_SUFFIX)$${LD_LIBRARY_PATH:+:$$LD_LIBRARY_PATH}"\n\
case "$$(basename "$${ARGV0:-$$0}")" in gstctl*) exec "$$APPDIR/usr/bin/gstctl" "$$@" ;; esac\n\
if [ "$$1" = ctl ]; then shift; exec "$$APPDIR/usr/bin/gstctl" "$$@"; fi\n\
exec "$$APPDIR/usr/bin/gst" "$$@"\n' > $(APPDIR)/AppRun
	chmod 755 $(APPDIR)/AppRun
	ln -sf usr/share/applications/gst.desktop $(APPDIR)/gst.desktop
	ln -sf usr/share/icons/hicolor/256x256/apps/gst.png $(APPDIR)/gst.png
	VERSION=$(VERSION) $(APPIMAGETOOL) $(APPDIR) $(BUILDDIR)/gst-$(VERSION)-x86_64.AppImage
	@echo "=== Built: $(BUILDDIR)/gst-$(VERSION)-x86_64.AppImage ==="

clean-appimage:
	rm -rf $(APPDIR)
	rm -f $(BUILDDIR)/gst-*-x86_64.AppImage
