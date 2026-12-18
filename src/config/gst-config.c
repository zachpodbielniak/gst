/*
 * gst-config.c - YAML configuration handling
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Loads terminal configuration from YAML files using yaml-glib.
 * Each top-level YAML section (terminal, window, font, colors,
 * cursor, selection, draw, modules) is parsed by a dedicated
 * static helper. Missing sections or keys silently use defaults.
 */

#include "gst-config.h"
#include "../gst-types.h"

#include <X11/Xlib.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

/**
 * SECTION:gst-config
 * @title: GstConfig
 * @short_description: Terminal configuration management
 *
 * #GstConfig handles loading and saving of terminal configuration
 * from YAML files. It provides access to all configurable options
 * including terminal, window, font, color, cursor, selection,
 * draw latency, and per-module settings.
 */

/* ===== Error domain ===== */

G_DEFINE_QUARK(gst-config-error-quark, gst_config_error)

/* struct _GstConfig is defined in gst-config.h */

G_DEFINE_TYPE(GstConfig, gst_config, G_TYPE_OBJECT)

/* Singleton instance */
static GstConfig *default_config = NULL;

/* ===== Dispose / finalize ===== */

static void
gst_config_dispose(GObject *object)
{
	GstConfig *self;

	self = GST_CONFIG(object);

	g_clear_pointer(&self->shell, g_free);
	g_clear_pointer(&self->editor, g_free);
	g_clear_pointer(&self->control_name, g_free);
	g_clear_pointer(&self->term_name, g_free);
	g_clear_pointer(&self->title, g_free);
	g_clear_pointer(&self->font_primary, g_free);
	g_clear_pointer(&self->font_fallbacks, g_strfreev);
	g_clear_pointer(&self->fg_hex, g_free);
	g_clear_pointer(&self->bg_hex, g_free);
	g_clear_pointer(&self->cursor_fg_hex, g_free);
	g_clear_pointer(&self->cursor_bg_hex, g_free);
	g_clear_pointer(&self->palette_hex, g_strfreev);
	g_clear_pointer(&self->word_delimiters, g_free);

	/* Free module config string/strv fields */
	g_clear_pointer(&self->modules.urlclick.opener, g_free);
	g_clear_pointer(&self->modules.urlclick.regex, g_free);
	g_clear_pointer(&self->modules.urlclick.modifiers, g_free);
	g_clear_pointer(&self->modules.externalpipe.command, g_free);
	g_clear_pointer(&self->modules.externalpipe.key, g_free);
	g_clear_pointer(&self->modules.font2.fonts, g_strfreev);
	g_clear_pointer(&self->modules.keyboard_select.key, g_free);
	g_clear_pointer(&self->modules.keyboard_select.highlight_color, g_free);
	g_clear_pointer(&self->modules.keyboard_select.search_color, g_free);
	g_clear_pointer(&self->modules.webview.host, g_free);
	g_clear_pointer(&self->modules.webview.auth, g_free);
	g_clear_pointer(&self->modules.webview.token, g_free);
	g_clear_pointer(&self->modules.webview.password, g_free);
	g_clear_pointer(&self->modules.mcp.transport, g_free);
	g_clear_pointer(&self->modules.mcp.socket_name, g_free);
	g_clear_pointer(&self->modules.mcp.host, g_free);
	g_clear_pointer(&self->modules.notify.urgency, g_free);
	g_clear_pointer(&self->modules.shell_integration.error_color, g_free);
	g_clear_pointer(&self->modules.hyperlinks.opener, g_free);
	g_clear_pointer(&self->modules.hyperlinks.modifier, g_free);
	g_clear_pointer(&self->modules.search.highlight_color, g_free);
	g_clear_pointer(&self->modules.search.current_color, g_free);
	g_clear_pointer(&self->modules.ligatures.features, g_strfreev);
	g_clear_pointer(&self->modules.wallpaper.image_path, g_free);
	g_clear_pointer(&self->modules.wallpaper.scale_mode, g_free);
	g_clear_pointer(&self->modules.program_resume.policy, g_free);
	g_clear_pointer(&self->modules.program_resume.allow, g_strfreev);

	g_clear_pointer(&self->keybinds, g_array_unref);
	g_clear_pointer(&self->mousebinds, g_array_unref);

	G_OBJECT_CLASS(gst_config_parent_class)->dispose(object);
}

static void
gst_config_finalize(GObject *object)
{
	G_OBJECT_CLASS(gst_config_parent_class)->finalize(object);
}

/* ===== Class / instance init ===== */

static void
gst_config_class_init(GstConfigClass *klass)
{
	GObjectClass *object_class;

	object_class = G_OBJECT_CLASS(klass);
	object_class->dispose = gst_config_dispose;
	object_class->finalize = gst_config_finalize;
}

static void
gst_config_init(GstConfig *self)
{
	const gchar *env_shell;

	/* Terminal defaults */
	env_shell = g_getenv("SHELL");
	self->shell = g_strdup((env_shell != NULL) ? env_shell : "/bin/bash");
	self->editor = g_strdup("emacsclient");
	self->control_enabled = TRUE;
	self->control_name = NULL;
	self->term_name = g_strdup("st-256color");
	self->tabspaces = 8;

	/* Window defaults */
	self->title = g_strdup("gst");
	self->default_cols = 80;
	self->default_rows = 24;
	self->border_px = 2;

	/* Font defaults */
	self->font_primary = g_strdup(
		"Liberation Mono:pixelsize=14:antialias=true:autohint=true");
	self->font_fallbacks = NULL;

	/* Color defaults — indices into the palette */
	self->fg_index = 7;
	self->bg_index = 0;
	self->cursor_fg_index = 0;
	self->cursor_bg_index = 7;
	self->fg_hex = NULL;
	self->bg_hex = NULL;
	self->cursor_fg_hex = NULL;
	self->cursor_bg_hex = NULL;
	self->palette_hex = NULL;
	self->n_palette = 0;

	/* Cursor defaults */
	self->cursor_shape = GST_CURSOR_SHAPE_BLOCK;
	self->cursor_blink = FALSE;
	self->blink_rate = 500;

	/* Selection defaults */
	self->word_delimiters = g_strdup(" `'\"()[]{}|");

	/* Draw latency defaults */
	self->min_latency = 8;
	self->max_latency = 33;

	/* Module config defaults (match data/default-config.yaml) */
	memset(&self->modules, 0, sizeof(GstModuleConfigs));

	/* scrollback */
	self->modules.scrollback.enabled = TRUE;
	self->modules.scrollback.lines = 10000;
	self->modules.scrollback.mouse_scroll_lines = 3;

	/* transparency */
	self->modules.transparency.enabled = FALSE;
	self->modules.transparency.opacity = 0.9;
	self->modules.transparency.focus_opacity = 1.0;
	self->modules.transparency.unfocus_opacity = 0.85;

	/* urlclick */
	self->modules.urlclick.enabled = TRUE;
	self->modules.urlclick.opener = g_strdup("xdg-open");
	self->modules.urlclick.regex = g_strdup(
		"(https?|ftp|file)://[\\w\\-_.~:/?#\\[\\]@!$&'()*+,;=%]+");
	self->modules.urlclick.modifiers = g_strdup("Ctrl");

	/* externalpipe */
	self->modules.externalpipe.enabled = FALSE;
	self->modules.externalpipe.command = g_strdup("");
	self->modules.externalpipe.key = g_strdup("Ctrl+Shift+e");

	/* boxdraw */
	self->modules.boxdraw.enabled = TRUE;
	self->modules.boxdraw.bold_offset = 1;

	/* visualbell */
	self->modules.visualbell.enabled = FALSE;
	self->modules.visualbell.duration = 100;

	/* undercurl */
	self->modules.undercurl.enabled = TRUE;

	/* clipboard */
	self->modules.clipboard.enabled = TRUE;

	/* font2 */
	self->modules.font2.enabled = FALSE;
	self->modules.font2.fonts = NULL;

	/* keyboard_select */
	self->modules.keyboard_select.enabled = FALSE;
	self->modules.keyboard_select.key = g_strdup("Ctrl+Shift+Escape");
	self->modules.keyboard_select.show_crosshair = TRUE;
	self->modules.keyboard_select.highlight_color = g_strdup("#ff8800");
	self->modules.keyboard_select.highlight_alpha = 100;
	self->modules.keyboard_select.search_color = g_strdup("#ffff00");
	self->modules.keyboard_select.search_alpha = 150;

	/* kittygfx */
	self->modules.kittygfx.enabled = FALSE;
	self->modules.kittygfx.max_total_ram_mb = 256;
	self->modules.kittygfx.max_single_image_mb = 64;
	self->modules.kittygfx.max_placements = 4096;
	self->modules.kittygfx.allow_file_transfer = FALSE;
	self->modules.kittygfx.allow_shm_transfer = FALSE;

	/* webview */
	self->modules.webview.enabled = FALSE;
	self->modules.webview.host = g_strdup("127.0.0.1");
	self->modules.webview.port = 7681;
	self->modules.webview.read_only = TRUE;
	self->modules.webview.auth = g_strdup("none");
	self->modules.webview.token = g_strdup("");
	self->modules.webview.password = g_strdup("");
	self->modules.webview.update_interval = 50;
	self->modules.webview.max_clients = 10;

	/* mcp */
	self->modules.mcp.enabled = FALSE;
	self->modules.mcp.transport = g_strdup("unix-socket");
	self->modules.mcp.socket_name = NULL;
	self->modules.mcp.port = 8808;
	self->modules.mcp.host = g_strdup("127.0.0.1");
	/* mcp tools: all FALSE by default (memset above) */

	/* notify */
	self->modules.notify.enabled = FALSE;
	self->modules.notify.show_title = TRUE;
	self->modules.notify.urgency = g_strdup("normal");
	self->modules.notify.timeout = -1;
	self->modules.notify.suppress_focused = TRUE;

	/* dynamic_colors */
	self->modules.dynamic_colors.enabled = TRUE;
	self->modules.dynamic_colors.allow_query = TRUE;
	self->modules.dynamic_colors.allow_set = TRUE;

	/* osc52 */
	self->modules.osc52.enabled = FALSE;
	self->modules.osc52.allow_read = FALSE;
	self->modules.osc52.allow_write = TRUE;
	self->modules.osc52.max_bytes = 786432;

	/* sync_update */
	self->modules.sync_update.enabled = TRUE;
	self->modules.sync_update.timeout = 150;

	/* shell_integration */
	self->modules.shell_integration.enabled = FALSE;
	self->modules.shell_integration.mark_prompts = TRUE;
	self->modules.shell_integration.show_exit_code = TRUE;
	self->modules.shell_integration.error_color = g_strdup("#ef2929");

	/* hyperlinks */
	self->modules.hyperlinks.enabled = FALSE;
	self->modules.hyperlinks.opener = g_strdup("xdg-open");
	self->modules.hyperlinks.modifier = g_strdup("Ctrl");
	self->modules.hyperlinks.underline_hover = TRUE;

	/* search */
	self->modules.search.enabled = FALSE;
	self->modules.search.highlight_color = g_strdup("#ffff00");
	self->modules.search.highlight_alpha = 100;
	self->modules.search.current_color = g_strdup("#ff8800");
	self->modules.search.current_alpha = 150;
	self->modules.search.match_case = FALSE;
	self->modules.search.regex = FALSE;

	/* sixel */
	self->modules.sixel.enabled = FALSE;
	self->modules.sixel.max_width = 4096;
	self->modules.sixel.max_height = 4096;
	self->modules.sixel.max_colors = 1024;
	self->modules.sixel.max_total_ram_mb = 128;
	self->modules.sixel.max_placements = 256;

	/* ligatures */
	self->modules.ligatures.enabled = FALSE;
	self->modules.ligatures.features = NULL;
	self->modules.ligatures.cache_size = 4096;

	/* wallpaper */
	self->modules.wallpaper.enabled = FALSE;
	self->modules.wallpaper.image_path = g_strdup("");
	self->modules.wallpaper.scale_mode = g_strdup("fill");
	self->modules.wallpaper.bg_alpha = 0.3;

	/* program_resume (OSC 7577) */
	self->modules.program_resume.enabled = FALSE;
	self->modules.program_resume.policy = g_strdup("confirm");
	self->modules.program_resume.allow = NULL;
	self->modules.program_resume.allow_root = FALSE;

	/* progress (OSC 9;4) and osc7 (OSC 7) */
	self->modules.progress.enabled = FALSE;
	self->modules.osc7.enabled = FALSE;

	/* Default key bindings (match data/default-config.yaml) */
	self->keybinds = g_array_new(FALSE, TRUE, sizeof(GstKeybind));
	{
		GstKeybind kb;

		gst_keybind_parse("Ctrl+Shift+c", "clipboard_copy", &kb);
		g_array_append_val(self->keybinds, kb);

		gst_keybind_parse("Ctrl+Shift+v", "clipboard_paste", &kb);
		g_array_append_val(self->keybinds, kb);

		gst_keybind_parse("Shift+Insert", "paste_primary", &kb);
		g_array_append_val(self->keybinds, kb);

		gst_keybind_parse("Shift+Page_Up", "scroll_up", &kb);
		g_array_append_val(self->keybinds, kb);

		gst_keybind_parse("Shift+Page_Down", "scroll_down", &kb);
		g_array_append_val(self->keybinds, kb);

		gst_keybind_parse("Ctrl+Shift+Page_Up", "scroll_top", &kb);
		g_array_append_val(self->keybinds, kb);

		gst_keybind_parse("Ctrl+Shift+Page_Down", "scroll_bottom", &kb);
		g_array_append_val(self->keybinds, kb);

		gst_keybind_parse("Ctrl+Shift+Home", "scroll_top", &kb);
		g_array_append_val(self->keybinds, kb);

		gst_keybind_parse("Ctrl+Shift+End", "scroll_bottom", &kb);
		g_array_append_val(self->keybinds, kb);

		/* Preserve the scrollback module's historical navigation aliases. */
		gst_keybind_parse("Shift+Home", "scroll_top", &kb);
		g_array_append_val(self->keybinds, kb);
		gst_keybind_parse("Shift+End", "scroll_bottom", &kb);
		g_array_append_val(self->keybinds, kb);

		gst_keybind_parse("Ctrl+Shift+plus", "zoom_in", &kb);
		g_array_append_val(self->keybinds, kb);

		gst_keybind_parse("Ctrl+Shift+minus", "zoom_out", &kb);
		g_array_append_val(self->keybinds, kb);

		gst_keybind_parse("Ctrl+Shift+0", "zoom_reset", &kb);
		g_array_append_val(self->keybinds, kb);

		gst_keybind_parse("Ctrl+Shift+y", "copy-command-output", &kb);
		g_array_append_val(self->keybinds, kb);
		gst_keybind_parse("Ctrl+Shift+o", "export-command-output", &kb);
		g_array_append_val(self->keybinds, kb);
	}

	/* Default mouse bindings */
	self->mousebinds = g_array_new(FALSE, TRUE, sizeof(GstMousebind));
	{
		GstMousebind mb;

		gst_mousebind_parse("Button4", "scroll_up", &mb);
		g_array_append_val(self->mousebinds, mb);

		gst_mousebind_parse("Button5", "scroll_down", &mb);
		g_array_append_val(self->mousebinds, mb);

		gst_mousebind_parse("Shift+Button4", "scroll_up_fast", &mb);
		g_array_append_val(self->mousebinds, mb);

		gst_mousebind_parse("Shift+Button5", "scroll_down_fast", &mb);
		g_array_append_val(self->mousebinds, mb);
	}
}

/* ===== YAML section loaders ===== */

/*
 * load_terminal_section:
 *
 * Parse the "terminal:" mapping for shell, term, tabspaces.
 */
static gboolean
load_terminal_section(
	GstConfig   *self,
	YamlMapping *root,
	GError     **error
){
	YamlMapping *section;
	const gchar *str_val;
	gint64 int_val;

	section = yaml_mapping_get_mapping_member(root, "terminal");
	if (section == NULL) {
		return TRUE;
	}

	if (yaml_mapping_has_member(section, "shell")) {
		str_val = yaml_mapping_get_string_member(section, "shell");
		if (str_val != NULL) {
			g_free(self->shell);
			self->shell = g_strdup(str_val);
		}
	}

	if (yaml_mapping_has_member(section, "editor")) {
		str_val = yaml_mapping_get_string_member(section, "editor");
		if (str_val != NULL)
			gst_config_set_editor(self, str_val);
	}

	if (yaml_mapping_has_member(section, "term")) {
		str_val = yaml_mapping_get_string_member(section, "term");
		if (str_val != NULL) {
			g_free(self->term_name);
			self->term_name = g_strdup(str_val);
		}
	}

	if (yaml_mapping_has_member(section, "tabspaces")) {
		int_val = yaml_mapping_get_int_member(section, "tabspaces");
		if (int_val < 1 || int_val > 64) {
			g_set_error(error, GST_CONFIG_ERROR,
				GST_CONFIG_ERROR_INVALID_VALUE,
				"tabspaces must be 1-64, got %" G_GINT64_FORMAT,
				int_val);
			return FALSE;
		}
		self->tabspaces = (guint)int_val;
	}

	return TRUE;
}

/*
 * load_window_section:
 *
 * Parse the "window:" mapping for title, geometry (COLSxROWS), border.
 */
static gboolean
load_window_section(
	GstConfig   *self,
	YamlMapping *root,
	GError     **error
){
	YamlMapping *section;
	const gchar *str_val;
	gint64 int_val;

	section = yaml_mapping_get_mapping_member(root, "window");
	if (section == NULL) {
		return TRUE;
	}

	if (yaml_mapping_has_member(section, "title")) {
		str_val = yaml_mapping_get_string_member(section, "title");
		if (str_val != NULL) {
			g_free(self->title);
			self->title = g_strdup(str_val);
		}
	}

	/* geometry: "COLSxROWS" */
	if (yaml_mapping_has_member(section, "geometry")) {
		str_val = yaml_mapping_get_string_member(section, "geometry");
		if (str_val != NULL) {
			gint c, r;
			gchar x;

			if (sscanf(str_val, "%d%c%d", &c, &x, &r) == 3 &&
				(x == 'x' || x == 'X') &&
				c >= 1 && c <= 32767 && r >= 1 && r <= 32767)
			{
				self->default_cols = (guint)c;
				self->default_rows = (guint)r;
			} else {
				g_set_error(error, GST_CONFIG_ERROR,
					GST_CONFIG_ERROR_INVALID_VALUE,
					"Invalid geometry: '%s' (expected COLSxROWS)",
					str_val);
				return FALSE;
			}
		}
	}

	if (yaml_mapping_has_member(section, "border")) {
		int_val = yaml_mapping_get_int_member(section, "border");
		if (int_val < 0 || int_val > 100) {
			g_set_error(error, GST_CONFIG_ERROR,
				GST_CONFIG_ERROR_INVALID_VALUE,
				"border must be 0-100, got %" G_GINT64_FORMAT,
				int_val);
			return FALSE;
		}
		self->border_px = (guint)int_val;
	}

	return TRUE;
}

/*
 * load_font_section:
 *
 * Parse the "font:" mapping for primary string and fallback sequence.
 */
static gboolean
load_font_section(
	GstConfig   *self,
	YamlMapping *root,
	GError     **error
){
	YamlMapping *section;
	YamlSequence *fallbacks;
	const gchar *str_val;
	guint i;
	guint len;

	(void)error;

	section = yaml_mapping_get_mapping_member(root, "font");
	if (section == NULL) {
		return TRUE;
	}

	if (yaml_mapping_has_member(section, "primary")) {
		str_val = yaml_mapping_get_string_member(section, "primary");
		if (str_val != NULL) {
			g_free(self->font_primary);
			self->font_primary = g_strdup(str_val);
		}
	}

	if (yaml_mapping_has_member(section, "fallback")) {
		fallbacks = yaml_mapping_get_sequence_member(section, "fallback");
		if (fallbacks != NULL) {
			len = yaml_sequence_get_length(fallbacks);

			g_strfreev(self->font_fallbacks);
			self->font_fallbacks = g_new0(gchar *, len + 1);

			for (i = 0; i < len; i++) {
				str_val = yaml_sequence_get_string_element(fallbacks, i);
				self->font_fallbacks[i] = g_strdup(
					(str_val != NULL) ? str_val : "");
			}
			self->font_fallbacks[len] = NULL;
		}
	}

	return TRUE;
}

/*
 * load_colors_section:
 *
 * Parse the "colors:" mapping for foreground, background, cursor
 * indices and the 16-color palette hex sequence.
 */
static gboolean
load_colors_section(
	GstConfig   *self,
	YamlMapping *root,
	GError     **error
){
	YamlMapping *section;
	YamlSequence *palette;
	gint64 int_val;
	guint i;
	guint len;

	section = yaml_mapping_get_mapping_member(root, "colors");
	if (section == NULL) {
		return TRUE;
	}

	/*
	 * foreground/background/cursor colors accept either:
	 *   - "#RRGGBB" hex string (direct color)
	 *   - integer 0-255 (palette index lookup)
	 */
	if (yaml_mapping_has_member(section, "foreground")) {
		const gchar *str_val;

		str_val = yaml_mapping_get_string_member(section, "foreground");
		if (str_val != NULL && str_val[0] == '#') {
			g_free(self->fg_hex);
			self->fg_hex = g_strdup(str_val);
		} else {
			int_val = yaml_mapping_get_int_member(section, "foreground");
			if (int_val < 0 || int_val > 255) {
				g_set_error(error, GST_CONFIG_ERROR,
					GST_CONFIG_ERROR_INVALID_VALUE,
					"foreground index must be 0-255, got %" G_GINT64_FORMAT,
					int_val);
				return FALSE;
			}
			gst_config_set_fg_index(self, (guint)int_val);
		}
	}

	if (yaml_mapping_has_member(section, "background")) {
		const gchar *str_val;

		str_val = yaml_mapping_get_string_member(section, "background");
		if (str_val != NULL && str_val[0] == '#') {
			g_free(self->bg_hex);
			self->bg_hex = g_strdup(str_val);
		} else {
			int_val = yaml_mapping_get_int_member(section, "background");
			if (int_val < 0 || int_val > 255) {
				g_set_error(error, GST_CONFIG_ERROR,
					GST_CONFIG_ERROR_INVALID_VALUE,
					"background index must be 0-255, got %" G_GINT64_FORMAT,
					int_val);
				return FALSE;
			}
			gst_config_set_bg_index(self, (guint)int_val);
		}
	}

	if (yaml_mapping_has_member(section, "cursor_fg")) {
		const gchar *str_val;

		str_val = yaml_mapping_get_string_member(section, "cursor_fg");
		if (str_val != NULL && str_val[0] == '#') {
			g_free(self->cursor_fg_hex);
			self->cursor_fg_hex = g_strdup(str_val);
		} else {
			int_val = yaml_mapping_get_int_member(section, "cursor_fg");
			if (int_val < 0 || int_val > 255) {
				g_set_error(error, GST_CONFIG_ERROR,
					GST_CONFIG_ERROR_INVALID_VALUE,
					"cursor_fg index must be 0-255, got %" G_GINT64_FORMAT,
					int_val);
				return FALSE;
			}
			gst_config_set_cursor_fg_index(self, (guint)int_val);
		}
	}

	if (yaml_mapping_has_member(section, "cursor_bg")) {
		const gchar *str_val;

		str_val = yaml_mapping_get_string_member(section, "cursor_bg");
		if (str_val != NULL && str_val[0] == '#') {
			g_free(self->cursor_bg_hex);
			self->cursor_bg_hex = g_strdup(str_val);
		} else {
			int_val = yaml_mapping_get_int_member(section, "cursor_bg");
			if (int_val < 0 || int_val > 255) {
				g_set_error(error, GST_CONFIG_ERROR,
					GST_CONFIG_ERROR_INVALID_VALUE,
					"cursor_bg index must be 0-255, got %" G_GINT64_FORMAT,
					int_val);
				return FALSE;
			}
			gst_config_set_cursor_bg_index(self, (guint)int_val);
		}
	}

	/* palette: sequence of "#RRGGBB" strings */
	if (yaml_mapping_has_member(section, "palette")) {
		palette = yaml_mapping_get_sequence_member(section, "palette");
		if (palette != NULL) {
			len = yaml_sequence_get_length(palette);
			if (len > 16) {
				len = 16;
			}

			g_strfreev(self->palette_hex);
			self->palette_hex = g_new0(gchar *, len + 1);
			self->n_palette = len;

			for (i = 0; i < len; i++) {
				const gchar *hex;

				hex = yaml_sequence_get_string_element(palette, i);
				self->palette_hex[i] = g_strdup(
					(hex != NULL) ? hex : "#000000");
			}
			self->palette_hex[len] = NULL;
		}
	}

	return TRUE;
}

/*
 * load_cursor_section:
 *
 * Parse the "cursor:" mapping for shape, blink, blink_rate.
 */
static gboolean
load_cursor_section(
	GstConfig   *self,
	YamlMapping *root,
	GError     **error
){
	YamlMapping *section;
	const gchar *str_val;
	gint64 int_val;

	section = yaml_mapping_get_mapping_member(root, "cursor");
	if (section == NULL) {
		return TRUE;
	}

	/* shape: "block", "underline", or "bar" */
	if (yaml_mapping_has_member(section, "shape")) {
		str_val = yaml_mapping_get_string_member(section, "shape");
		if (str_val != NULL) {
			if (g_ascii_strcasecmp(str_val, "block") == 0) {
				self->cursor_shape = GST_CURSOR_SHAPE_BLOCK;
			} else if (g_ascii_strcasecmp(str_val, "underline") == 0) {
				self->cursor_shape = GST_CURSOR_SHAPE_UNDERLINE;
			} else if (g_ascii_strcasecmp(str_val, "bar") == 0) {
				self->cursor_shape = GST_CURSOR_SHAPE_BAR;
			} else {
				g_set_error(error, GST_CONFIG_ERROR,
					GST_CONFIG_ERROR_INVALID_VALUE,
					"Invalid cursor shape: '%s' "
					"(expected block, underline, or bar)",
					str_val);
				return FALSE;
			}
		}
	}

	if (yaml_mapping_has_member(section, "blink")) {
		self->cursor_blink = yaml_mapping_get_boolean_member(
			section, "blink");
	}

	if (yaml_mapping_has_member(section, "blink_rate")) {
		int_val = yaml_mapping_get_int_member(section, "blink_rate");
		if (int_val < 50 || int_val > 5000) {
			g_set_error(error, GST_CONFIG_ERROR,
				GST_CONFIG_ERROR_INVALID_VALUE,
				"blink_rate must be 50-5000 ms, got %" G_GINT64_FORMAT,
				int_val);
			return FALSE;
		}
		self->blink_rate = (guint)int_val;
	}

	return TRUE;
}

/*
 * load_selection_section:
 *
 * Parse the "selection:" mapping for word_delimiters.
 */
static gboolean
load_selection_section(
	GstConfig   *self,
	YamlMapping *root,
	GError     **error
){
	YamlMapping *section;
	const gchar *str_val;

	(void)error;

	section = yaml_mapping_get_mapping_member(root, "selection");
	if (section == NULL) {
		return TRUE;
	}

	if (yaml_mapping_has_member(section, "word_delimiters")) {
		str_val = yaml_mapping_get_string_member(
			section, "word_delimiters");
		if (str_val != NULL) {
			g_free(self->word_delimiters);
			self->word_delimiters = g_strdup(str_val);
		}
	}

	return TRUE;
}

/*
 * load_control_section:
 *
 * Parse the "control:" mapping: enabled (bool) and name (string).
 */
static gboolean
load_control_section(
	GstConfig   *self,
	YamlMapping *root,
	GError     **error
){
	YamlMapping *section;
	const gchar *str_val;

	(void)error;

	section = yaml_mapping_get_mapping_member(root, "control");
	if (section == NULL) {
		return TRUE;
	}
	if (yaml_mapping_has_member(section, "enabled")) {
		self->control_enabled = yaml_mapping_get_boolean_member(
			section, "enabled");
	}
	if (yaml_mapping_has_member(section, "name")) {
		str_val = yaml_mapping_get_string_member(section, "name");
		gst_config_set_control_name(self,
			(str_val != NULL && *str_val != '\0') ? str_val : NULL);
	}
	return TRUE;
}

/*
 * load_draw_section:
 *
 * Parse the "draw:" mapping for min_latency and max_latency.
 */
static gboolean
load_draw_section(
	GstConfig   *self,
	YamlMapping *root,
	GError     **error
){
	YamlMapping *section;
	gint64 int_val;

	section = yaml_mapping_get_mapping_member(root, "draw");
	if (section == NULL) {
		return TRUE;
	}

	if (yaml_mapping_has_member(section, "min_latency")) {
		int_val = yaml_mapping_get_int_member(section, "min_latency");
		if (int_val < 1 || int_val > 1000) {
			g_set_error(error, GST_CONFIG_ERROR,
				GST_CONFIG_ERROR_INVALID_VALUE,
				"min_latency must be 1-1000 ms, got %" G_GINT64_FORMAT,
				int_val);
			return FALSE;
		}
		self->min_latency = (guint)int_val;
	}

	if (yaml_mapping_has_member(section, "max_latency")) {
		int_val = yaml_mapping_get_int_member(section, "max_latency");
		if (int_val < 1 || int_val > 1000) {
			g_set_error(error, GST_CONFIG_ERROR,
				GST_CONFIG_ERROR_INVALID_VALUE,
				"max_latency must be 1-1000 ms, got %" G_GINT64_FORMAT,
				int_val);
			return FALSE;
		}
		self->max_latency = (guint)int_val;
	}

	return TRUE;
}

/* ===== Per-module YAML loaders ===== */

/*
 * Helper macros to reduce repetition in module YAML loaders.
 * Each reads a typed value from a YamlMapping into a struct field.
 */
#define LOAD_MOD_BOOL(map, key, field) \
	do { \
		if (yaml_mapping_has_member((map), (key))) \
			(field) = yaml_mapping_get_boolean_member((map), (key)); \
	} while (0)

#define LOAD_MOD_INT(map, key, field) \
	do { \
		if (yaml_mapping_has_member((map), (key))) \
			(field) = (gint)yaml_mapping_get_int_member((map), (key)); \
	} while (0)

#define LOAD_MOD_DOUBLE(map, key, field) \
	do { \
		if (yaml_mapping_has_member((map), (key))) \
			(field) = yaml_mapping_get_double_member((map), (key)); \
	} while (0)

#define LOAD_MOD_STRING(map, key, field) \
	do { \
		if (yaml_mapping_has_member((map), (key))) { \
			const gchar *_v = yaml_mapping_get_string_member((map), (key)); \
			if (_v != NULL) { \
				g_free(field); \
				(field) = g_strdup(_v); \
			} \
		} \
	} while (0)

#define LOAD_MOD_STRV(map, key, field) \
	do { \
		if (yaml_mapping_has_member((map), (key))) { \
			YamlSequence *_seq; \
			_seq = yaml_mapping_get_sequence_member((map), (key)); \
			if (_seq != NULL) { \
				guint _i, _len; \
				_len = yaml_sequence_get_length(_seq); \
				g_strfreev(field); \
				(field) = g_new0(gchar *, _len + 1); \
				for (_i = 0; _i < _len; _i++) { \
					const gchar *_s; \
					_s = yaml_sequence_get_string_element(_seq, _i); \
					(field)[_i] = g_strdup((_s != NULL) ? _s : ""); \
				} \
				(field)[_len] = NULL; \
			} \
		} \
	} while (0)

static void
load_mod_scrollback(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.scrollback.enabled);
	LOAD_MOD_INT(mod, "lines", self->modules.scrollback.lines);
	LOAD_MOD_INT(mod, "mouse_scroll_lines",
		self->modules.scrollback.mouse_scroll_lines);
}

static void
load_mod_transparency(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.transparency.enabled);
	LOAD_MOD_DOUBLE(mod, "opacity", self->modules.transparency.opacity);
	LOAD_MOD_DOUBLE(mod, "focus_opacity",
		self->modules.transparency.focus_opacity);
	LOAD_MOD_DOUBLE(mod, "unfocus_opacity",
		self->modules.transparency.unfocus_opacity);
}

static void
load_mod_urlclick(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.urlclick.enabled);
	LOAD_MOD_STRING(mod, "opener", self->modules.urlclick.opener);
	LOAD_MOD_STRING(mod, "regex", self->modules.urlclick.regex);
	LOAD_MOD_STRING(mod, "modifiers", self->modules.urlclick.modifiers);
}

static void
load_mod_externalpipe(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.externalpipe.enabled);
	LOAD_MOD_STRING(mod, "command", self->modules.externalpipe.command);
	LOAD_MOD_STRING(mod, "key", self->modules.externalpipe.key);
}

static void
load_mod_boxdraw(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.boxdraw.enabled);
	LOAD_MOD_INT(mod, "bold_offset", self->modules.boxdraw.bold_offset);
}

static void
load_mod_visualbell(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.visualbell.enabled);
	LOAD_MOD_INT(mod, "duration", self->modules.visualbell.duration);
}

static void
load_mod_undercurl(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.undercurl.enabled);
}

static void
load_mod_clipboard(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.clipboard.enabled);
}

static void
load_mod_font2(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.font2.enabled);
	LOAD_MOD_STRV(mod, "fonts", self->modules.font2.fonts);
}

static void
load_mod_keyboard_select(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.keyboard_select.enabled);
	LOAD_MOD_STRING(mod, "key", self->modules.keyboard_select.key);
	LOAD_MOD_BOOL(mod, "show_crosshair",
		self->modules.keyboard_select.show_crosshair);
	LOAD_MOD_STRING(mod, "highlight_color",
		self->modules.keyboard_select.highlight_color);
	LOAD_MOD_INT(mod, "highlight_alpha",
		self->modules.keyboard_select.highlight_alpha);
	LOAD_MOD_STRING(mod, "search_color",
		self->modules.keyboard_select.search_color);
	LOAD_MOD_INT(mod, "search_alpha",
		self->modules.keyboard_select.search_alpha);
}

static void
load_mod_kittygfx(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.kittygfx.enabled);
	LOAD_MOD_INT(mod, "max_total_ram_mb",
		self->modules.kittygfx.max_total_ram_mb);
	LOAD_MOD_INT(mod, "max_single_image_mb",
		self->modules.kittygfx.max_single_image_mb);
	LOAD_MOD_INT(mod, "max_placements",
		self->modules.kittygfx.max_placements);
	LOAD_MOD_BOOL(mod, "allow_file_transfer",
		self->modules.kittygfx.allow_file_transfer);
	LOAD_MOD_BOOL(mod, "allow_shm_transfer",
		self->modules.kittygfx.allow_shm_transfer);
}

static void
load_mod_webview(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.webview.enabled);
	LOAD_MOD_STRING(mod, "host", self->modules.webview.host);
	LOAD_MOD_INT(mod, "port", self->modules.webview.port);
	LOAD_MOD_BOOL(mod, "read_only", self->modules.webview.read_only);
	LOAD_MOD_STRING(mod, "auth", self->modules.webview.auth);
	LOAD_MOD_STRING(mod, "token", self->modules.webview.token);
	LOAD_MOD_STRING(mod, "password", self->modules.webview.password);
	LOAD_MOD_INT(mod, "update_interval",
		self->modules.webview.update_interval);
	LOAD_MOD_INT(mod, "max_clients", self->modules.webview.max_clients);
}

static void
load_mod_mcp(GstConfig *self, YamlMapping *mod)
{
	YamlMapping *tools;

	LOAD_MOD_BOOL(mod, "enabled", self->modules.mcp.enabled);
	LOAD_MOD_STRING(mod, "transport", self->modules.mcp.transport);
	LOAD_MOD_STRING(mod, "socket_name", self->modules.mcp.socket_name);
	LOAD_MOD_INT(mod, "port", self->modules.mcp.port);
	LOAD_MOD_STRING(mod, "host", self->modules.mcp.host);

	tools = yaml_mapping_get_mapping_member(mod, "tools");
	if (tools != NULL) {
		LOAD_MOD_BOOL(tools, "read_screen",
			self->modules.mcp.tools.read_screen);
		LOAD_MOD_BOOL(tools, "read_scrollback",
			self->modules.mcp.tools.read_scrollback);
		LOAD_MOD_BOOL(tools, "search_scrollback",
			self->modules.mcp.tools.search_scrollback);
		LOAD_MOD_BOOL(tools, "get_cursor_position",
			self->modules.mcp.tools.get_cursor_position);
		LOAD_MOD_BOOL(tools, "get_cell_attributes",
			self->modules.mcp.tools.get_cell_attributes);
		LOAD_MOD_BOOL(tools, "get_foreground_process",
			self->modules.mcp.tools.get_foreground_process);
		LOAD_MOD_BOOL(tools, "get_working_directory",
			self->modules.mcp.tools.get_working_directory);
		LOAD_MOD_BOOL(tools, "is_shell_idle",
			self->modules.mcp.tools.is_shell_idle);
		LOAD_MOD_BOOL(tools, "get_pty_info",
			self->modules.mcp.tools.get_pty_info);
		LOAD_MOD_BOOL(tools, "list_detected_urls",
			self->modules.mcp.tools.list_detected_urls);
		LOAD_MOD_BOOL(tools, "get_config",
			self->modules.mcp.tools.get_config);
		LOAD_MOD_BOOL(tools, "list_modules",
			self->modules.mcp.tools.list_modules);
		LOAD_MOD_BOOL(tools, "set_config",
			self->modules.mcp.tools.set_config);
		LOAD_MOD_BOOL(tools, "toggle_module",
			self->modules.mcp.tools.toggle_module);
		LOAD_MOD_BOOL(tools, "get_window_info",
			self->modules.mcp.tools.get_window_info);
		LOAD_MOD_BOOL(tools, "set_window_title",
			self->modules.mcp.tools.set_window_title);
		LOAD_MOD_BOOL(tools, "send_text",
			self->modules.mcp.tools.send_text);
		LOAD_MOD_BOOL(tools, "send_keys",
			self->modules.mcp.tools.send_keys);
		LOAD_MOD_BOOL(tools, "screenshot",
			self->modules.mcp.tools.screenshot);
		LOAD_MOD_BOOL(tools, "save_screenshot",
			self->modules.mcp.tools.save_screenshot);
	}
}

static void
load_mod_notify(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.notify.enabled);
	LOAD_MOD_BOOL(mod, "show_title", self->modules.notify.show_title);
	LOAD_MOD_STRING(mod, "urgency", self->modules.notify.urgency);
	LOAD_MOD_INT(mod, "timeout", self->modules.notify.timeout);
	LOAD_MOD_BOOL(mod, "suppress_focused",
		self->modules.notify.suppress_focused);
}

static void
load_mod_dynamic_colors(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.dynamic_colors.enabled);
	LOAD_MOD_BOOL(mod, "allow_query",
		self->modules.dynamic_colors.allow_query);
	LOAD_MOD_BOOL(mod, "allow_set",
		self->modules.dynamic_colors.allow_set);
}

static void
load_mod_osc52(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.osc52.enabled);
	LOAD_MOD_BOOL(mod, "allow_read", self->modules.osc52.allow_read);
	LOAD_MOD_BOOL(mod, "allow_write", self->modules.osc52.allow_write);
	LOAD_MOD_INT(mod, "max_bytes", self->modules.osc52.max_bytes);
}

static void
load_mod_sync_update(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.sync_update.enabled);
	LOAD_MOD_INT(mod, "timeout", self->modules.sync_update.timeout);
}

static void
load_mod_shell_integration(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled",
		self->modules.shell_integration.enabled);
	LOAD_MOD_BOOL(mod, "mark_prompts",
		self->modules.shell_integration.mark_prompts);
	LOAD_MOD_BOOL(mod, "show_exit_code",
		self->modules.shell_integration.show_exit_code);
	LOAD_MOD_STRING(mod, "error_color",
		self->modules.shell_integration.error_color);
}

static void
load_mod_hyperlinks(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.hyperlinks.enabled);
	LOAD_MOD_STRING(mod, "opener", self->modules.hyperlinks.opener);
	LOAD_MOD_STRING(mod, "modifier", self->modules.hyperlinks.modifier);
	LOAD_MOD_BOOL(mod, "underline_hover",
		self->modules.hyperlinks.underline_hover);
}

static void
load_mod_search(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.search.enabled);
	LOAD_MOD_STRING(mod, "highlight_color",
		self->modules.search.highlight_color);
	LOAD_MOD_INT(mod, "highlight_alpha",
		self->modules.search.highlight_alpha);
	LOAD_MOD_STRING(mod, "current_color",
		self->modules.search.current_color);
	LOAD_MOD_INT(mod, "current_alpha",
		self->modules.search.current_alpha);
	LOAD_MOD_BOOL(mod, "match_case", self->modules.search.match_case);
	LOAD_MOD_BOOL(mod, "regex", self->modules.search.regex);
}

static void
load_mod_sixel(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.sixel.enabled);
	LOAD_MOD_INT(mod, "max_width", self->modules.sixel.max_width);
	LOAD_MOD_INT(mod, "max_height", self->modules.sixel.max_height);
	LOAD_MOD_INT(mod, "max_colors", self->modules.sixel.max_colors);
	LOAD_MOD_INT(mod, "max_total_ram_mb",
		self->modules.sixel.max_total_ram_mb);
	LOAD_MOD_INT(mod, "max_placements",
		self->modules.sixel.max_placements);
}

static void
load_mod_ligatures(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.ligatures.enabled);
	LOAD_MOD_STRV(mod, "features", self->modules.ligatures.features);
	LOAD_MOD_INT(mod, "cache_size", self->modules.ligatures.cache_size);
}

static void
load_mod_program_resume(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.program_resume.enabled);
	LOAD_MOD_STRING(mod, "policy", self->modules.program_resume.policy);
	LOAD_MOD_STRV(mod, "allow", self->modules.program_resume.allow);
	LOAD_MOD_BOOL(mod, "allow_root", self->modules.program_resume.allow_root);
}

static void
load_mod_progress(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.progress.enabled);
}

static void
load_mod_osc7(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.osc7.enabled);
}

static void
load_mod_wallpaper(GstConfig *self, YamlMapping *mod)
{
	LOAD_MOD_BOOL(mod, "enabled", self->modules.wallpaper.enabled);
	LOAD_MOD_STRING(mod, "image_path", self->modules.wallpaper.image_path);
	LOAD_MOD_STRING(mod, "scale_mode", self->modules.wallpaper.scale_mode);
	LOAD_MOD_DOUBLE(mod, "bg_alpha", self->modules.wallpaper.bg_alpha);
}

/*
 * load_modules_section:
 *
 * Parse the "modules:" mapping into typed config structs.
 */
static gboolean
load_modules_section(
	GstConfig   *self,
	YamlMapping *root,
	GError     **error
){
	YamlMapping *modules;
	YamlMapping *mod;

	(void)error;

	modules = yaml_mapping_get_mapping_member(root, "modules");
	if (modules == NULL) {
		return TRUE;
	}

	mod = yaml_mapping_get_mapping_member(modules, "scrollback");
	if (mod != NULL) load_mod_scrollback(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "transparency");
	if (mod != NULL) load_mod_transparency(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "urlclick");
	if (mod != NULL) load_mod_urlclick(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "externalpipe");
	if (mod != NULL) load_mod_externalpipe(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "boxdraw");
	if (mod != NULL) load_mod_boxdraw(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "visualbell");
	if (mod != NULL) load_mod_visualbell(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "undercurl");
	if (mod != NULL) load_mod_undercurl(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "clipboard");
	if (mod != NULL) load_mod_clipboard(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "font2");
	if (mod != NULL) load_mod_font2(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "keyboard_select");
	if (mod != NULL) load_mod_keyboard_select(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "kittygfx");
	if (mod != NULL) load_mod_kittygfx(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "webview");
	if (mod != NULL) load_mod_webview(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "mcp");
	if (mod != NULL) load_mod_mcp(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "notify");
	if (mod != NULL) load_mod_notify(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "dynamic_colors");
	if (mod != NULL) load_mod_dynamic_colors(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "osc52");
	if (mod != NULL) load_mod_osc52(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "sync_update");
	if (mod != NULL) load_mod_sync_update(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "shell_integration");
	if (mod != NULL) load_mod_shell_integration(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "hyperlinks");
	if (mod != NULL) load_mod_hyperlinks(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "search");
	if (mod != NULL) load_mod_search(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "sixel");
	if (mod != NULL) load_mod_sixel(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "ligatures");
	if (mod != NULL) load_mod_ligatures(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "wallpaper");
	if (mod != NULL) load_mod_wallpaper(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "program_resume");
	if (mod != NULL) load_mod_program_resume(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "progress");
	if (mod != NULL) load_mod_progress(self, mod);

	mod = yaml_mapping_get_mapping_member(modules, "osc7");
	if (mod != NULL) load_mod_osc7(self, mod);

	return TRUE;
}

/*
 * load_keybinds_section:
 *
 * Parse the "keybinds:" mapping. Each key is a binding string
 * (e.g. "Ctrl+Shift+c"), each value is an action string
 * (e.g. "clipboard_copy"). If the section is present, it fully
 * replaces the built-in default keybinds.
 */
static gboolean
load_keybinds_section(
	GstConfig   *self,
	YamlMapping *root,
	GError     **error
){
	YamlMapping *section;
	guint i;
	guint size;

	(void)error;

	section = yaml_mapping_get_mapping_member(root, "keybinds");
	if (section == NULL) {
		return TRUE;
	}

	/* Replace defaults: clear existing bindings */
	g_array_set_size(self->keybinds, 0);

	size = yaml_mapping_get_size(section);
	for (i = 0; i < size; i++) {
		const gchar *key_str;
		YamlNode *val_node;
		const gchar *action_str;
		GstKeybind kb;

		key_str = yaml_mapping_get_key(section, i);
		val_node = yaml_mapping_get_value(section, i);
		action_str = yaml_node_get_string(val_node);

		if (key_str == NULL || action_str == NULL) {
			continue;
		}

		if (!gst_keybind_parse(key_str, action_str, &kb)) {
			g_warning("Ignoring invalid keybind: '%s' -> '%s'",
				key_str, action_str);
			continue;
		}

		g_array_append_val(self->keybinds, kb);
	}

	return TRUE;
}

/*
 * load_mousebinds_section:
 *
 * Parse the "mousebinds:" mapping. Same pattern as keybinds:
 * if present, fully replaces defaults.
 */
static gboolean
load_mousebinds_section(
	GstConfig   *self,
	YamlMapping *root,
	GError     **error
){
	YamlMapping *section;
	guint i;
	guint size;

	(void)error;

	section = yaml_mapping_get_mapping_member(root, "mousebinds");
	if (section == NULL) {
		return TRUE;
	}

	/* Replace defaults: clear existing bindings */
	g_array_set_size(self->mousebinds, 0);

	size = yaml_mapping_get_size(section);
	for (i = 0; i < size; i++) {
		const gchar *key_str;
		YamlNode *val_node;
		const gchar *action_str;
		GstMousebind mb;

		key_str = yaml_mapping_get_key(section, i);
		val_node = yaml_mapping_get_value(section, i);
		action_str = yaml_node_get_string(val_node);

		if (key_str == NULL || action_str == NULL) {
			continue;
		}

		if (!gst_mousebind_parse(key_str, action_str, &mb)) {
			g_warning("Ignoring invalid mousebind: '%s' -> '%s'",
				key_str, action_str);
			continue;
		}

		g_array_append_val(self->mousebinds, mb);
	}

	return TRUE;
}

/* ===== YAML save helpers ===== */

/* Typed writer counterparts to the module loader macros above. */
#define SAVE_MOD_BOOL(builder, key, field) \
	do { \
		yaml_builder_set_member_name((builder), (key)); \
		yaml_builder_add_boolean_value((builder), (field)); \
	} while (0)
#define SAVE_MOD_INT(builder, key, field) \
	do { \
		yaml_builder_set_member_name((builder), (key)); \
		yaml_builder_add_int_value((builder), (gint64)(field)); \
	} while (0)
#define SAVE_MOD_DOUBLE(builder, key, field) \
	do { \
		yaml_builder_set_member_name((builder), (key)); \
		yaml_builder_add_double_value((builder), (field)); \
	} while (0)
#define SAVE_MOD_STRING(builder, key, field) \
	do { \
		if ((field) != NULL) { \
			yaml_builder_set_member_name((builder), (key)); \
			yaml_builder_add_string_value((builder), (field)); \
		} \
	} while (0)
#define SAVE_MOD_STRV(builder, key, field) \
	do { \
		guint item; \
		yaml_builder_set_member_name((builder), (key)); \
		yaml_builder_begin_sequence(builder); \
		for (item = 0; (field) != NULL && (field)[item] != NULL; item++) { \
			yaml_builder_add_string_value((builder), (field)[item]); \
		} \
		yaml_builder_end_sequence(builder); \
	} while (0)

/*
 * build_bindings_section:
 *
 * Persist modifier masks and symbolic key names accepted by the loader.
 * Always emit both maps: an empty map explicitly disables default bindings.
 */
static void
build_bindings_section(GstConfig *self, YamlBuilder *builder, gboolean mouse)
{
	GArray *bindings;
	guint i;

	bindings = mouse ? self->mousebinds : self->keybinds;
	yaml_builder_set_member_name(builder, mouse ? "mousebinds" : "keybinds");
	yaml_builder_begin_mapping(builder);
	for (i = 0; bindings != NULL && i < bindings->len; i++) {
		g_autoptr(GString) name = NULL;
		GstKeyMod mods;
		GstAction action;
		guint key;

		if (mouse) {
			const GstMousebind *binding;

			binding = &g_array_index(bindings, GstMousebind, i);
			mods = binding->mods;
			action = binding->action;
			key = binding->button;
		} else {
			const GstKeybind *binding;

			binding = &g_array_index(bindings, GstKeybind, i);
			mods = binding->mods;
			action = binding->action;
			key = binding->keyval;
		}
		name = g_string_new(NULL);
		if (mods & GST_KEY_MOD_CTRL) g_string_append(name, "Ctrl+");
		if (mods & GST_KEY_MOD_SHIFT) g_string_append(name, "Shift+");
		if (mods & GST_KEY_MOD_ALT) g_string_append(name, "Alt+");
		if (mods & GST_KEY_MOD_SUPER) g_string_append(name, "Super+");
		if (mouse) {
			g_string_append_printf(name, "Button%u", key);
		} else {
			const gchar *symbol;

			symbol = XKeysymToString((KeySym)key);
			if (symbol == NULL) continue;
			g_string_append(name, symbol);
		}
		yaml_builder_set_member_name(builder, name->str);
		yaml_builder_add_string_value(builder, gst_action_to_string(action));
	}
	yaml_builder_end_mapping(builder);
}

/*
 * build_modules_section:
 *
 * Serialize every typed module field, including disabled modules so enabling
 * them after a reload does not silently replace their customized settings.
 */
static void
build_modules_section(GstConfig *self, YamlBuilder *builder)
{
	yaml_builder_set_member_name(builder, "modules");
	yaml_builder_begin_mapping(builder);

	yaml_builder_set_member_name(builder, "scrollback");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.scrollback.enabled);
	SAVE_MOD_INT(builder, "lines", self->modules.scrollback.lines);
	SAVE_MOD_INT(builder, "mouse_scroll_lines", self->modules.scrollback.mouse_scroll_lines);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "transparency");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.transparency.enabled);
	SAVE_MOD_DOUBLE(builder, "opacity", self->modules.transparency.opacity);
	SAVE_MOD_DOUBLE(builder, "focus_opacity", self->modules.transparency.focus_opacity);
	SAVE_MOD_DOUBLE(builder, "unfocus_opacity", self->modules.transparency.unfocus_opacity);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "urlclick");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.urlclick.enabled);
	SAVE_MOD_STRING(builder, "opener", self->modules.urlclick.opener);
	SAVE_MOD_STRING(builder, "regex", self->modules.urlclick.regex);
	SAVE_MOD_STRING(builder, "modifiers", self->modules.urlclick.modifiers);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "externalpipe");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.externalpipe.enabled);
	SAVE_MOD_STRING(builder, "command", self->modules.externalpipe.command);
	SAVE_MOD_STRING(builder, "key", self->modules.externalpipe.key);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "boxdraw");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.boxdraw.enabled);
	SAVE_MOD_INT(builder, "bold_offset", self->modules.boxdraw.bold_offset);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "visualbell");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.visualbell.enabled);
	SAVE_MOD_INT(builder, "duration", self->modules.visualbell.duration);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "undercurl");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.undercurl.enabled);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "clipboard");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.clipboard.enabled);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "font2");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.font2.enabled);
	SAVE_MOD_STRV(builder, "fonts", self->modules.font2.fonts);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "keyboard_select");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.keyboard_select.enabled);
	SAVE_MOD_STRING(builder, "key", self->modules.keyboard_select.key);
	SAVE_MOD_BOOL(builder, "show_crosshair", self->modules.keyboard_select.show_crosshair);
	SAVE_MOD_STRING(builder, "highlight_color", self->modules.keyboard_select.highlight_color);
	SAVE_MOD_INT(builder, "highlight_alpha", self->modules.keyboard_select.highlight_alpha);
	SAVE_MOD_STRING(builder, "search_color", self->modules.keyboard_select.search_color);
	SAVE_MOD_INT(builder, "search_alpha", self->modules.keyboard_select.search_alpha);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "kittygfx");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.kittygfx.enabled);
	SAVE_MOD_INT(builder, "max_total_ram_mb", self->modules.kittygfx.max_total_ram_mb);
	SAVE_MOD_INT(builder, "max_single_image_mb", self->modules.kittygfx.max_single_image_mb);
	SAVE_MOD_INT(builder, "max_placements", self->modules.kittygfx.max_placements);
	SAVE_MOD_BOOL(builder, "allow_file_transfer", self->modules.kittygfx.allow_file_transfer);
	SAVE_MOD_BOOL(builder, "allow_shm_transfer", self->modules.kittygfx.allow_shm_transfer);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "webview");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.webview.enabled);
	SAVE_MOD_STRING(builder, "host", self->modules.webview.host);
	SAVE_MOD_INT(builder, "port", self->modules.webview.port);
	SAVE_MOD_BOOL(builder, "read_only", self->modules.webview.read_only);
	SAVE_MOD_STRING(builder, "auth", self->modules.webview.auth);
	SAVE_MOD_STRING(builder, "token", self->modules.webview.token);
	SAVE_MOD_STRING(builder, "password", self->modules.webview.password);
	SAVE_MOD_INT(builder, "update_interval", self->modules.webview.update_interval);
	SAVE_MOD_INT(builder, "max_clients", self->modules.webview.max_clients);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "mcp");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.mcp.enabled);
	SAVE_MOD_STRING(builder, "transport", self->modules.mcp.transport);
	SAVE_MOD_STRING(builder, "socket_name", self->modules.mcp.socket_name);
	SAVE_MOD_INT(builder, "port", self->modules.mcp.port);
	SAVE_MOD_STRING(builder, "host", self->modules.mcp.host);
	yaml_builder_set_member_name(builder, "tools");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "read_screen", self->modules.mcp.tools.read_screen);
	SAVE_MOD_BOOL(builder, "read_scrollback", self->modules.mcp.tools.read_scrollback);
	SAVE_MOD_BOOL(builder, "search_scrollback", self->modules.mcp.tools.search_scrollback);
	SAVE_MOD_BOOL(builder, "get_cursor_position", self->modules.mcp.tools.get_cursor_position);
	SAVE_MOD_BOOL(builder, "get_cell_attributes", self->modules.mcp.tools.get_cell_attributes);
	SAVE_MOD_BOOL(builder, "get_foreground_process", self->modules.mcp.tools.get_foreground_process);
	SAVE_MOD_BOOL(builder, "get_working_directory", self->modules.mcp.tools.get_working_directory);
	SAVE_MOD_BOOL(builder, "is_shell_idle", self->modules.mcp.tools.is_shell_idle);
	SAVE_MOD_BOOL(builder, "get_pty_info", self->modules.mcp.tools.get_pty_info);
	SAVE_MOD_BOOL(builder, "list_detected_urls", self->modules.mcp.tools.list_detected_urls);
	SAVE_MOD_BOOL(builder, "get_config", self->modules.mcp.tools.get_config);
	SAVE_MOD_BOOL(builder, "list_modules", self->modules.mcp.tools.list_modules);
	SAVE_MOD_BOOL(builder, "set_config", self->modules.mcp.tools.set_config);
	SAVE_MOD_BOOL(builder, "toggle_module", self->modules.mcp.tools.toggle_module);
	SAVE_MOD_BOOL(builder, "get_window_info", self->modules.mcp.tools.get_window_info);
	SAVE_MOD_BOOL(builder, "set_window_title", self->modules.mcp.tools.set_window_title);
	SAVE_MOD_BOOL(builder, "send_text", self->modules.mcp.tools.send_text);
	SAVE_MOD_BOOL(builder, "send_keys", self->modules.mcp.tools.send_keys);
	SAVE_MOD_BOOL(builder, "screenshot", self->modules.mcp.tools.screenshot);
	SAVE_MOD_BOOL(builder, "save_screenshot", self->modules.mcp.tools.save_screenshot);
	yaml_builder_end_mapping(builder);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "notify");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.notify.enabled);
	SAVE_MOD_BOOL(builder, "show_title", self->modules.notify.show_title);
	SAVE_MOD_STRING(builder, "urgency", self->modules.notify.urgency);
	SAVE_MOD_INT(builder, "timeout", self->modules.notify.timeout);
	SAVE_MOD_BOOL(builder, "suppress_focused", self->modules.notify.suppress_focused);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "dynamic_colors");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.dynamic_colors.enabled);
	SAVE_MOD_BOOL(builder, "allow_query", self->modules.dynamic_colors.allow_query);
	SAVE_MOD_BOOL(builder, "allow_set", self->modules.dynamic_colors.allow_set);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "osc52");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.osc52.enabled);
	SAVE_MOD_BOOL(builder, "allow_read", self->modules.osc52.allow_read);
	SAVE_MOD_BOOL(builder, "allow_write", self->modules.osc52.allow_write);
	SAVE_MOD_INT(builder, "max_bytes", self->modules.osc52.max_bytes);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "sync_update");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.sync_update.enabled);
	SAVE_MOD_INT(builder, "timeout", self->modules.sync_update.timeout);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "shell_integration");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.shell_integration.enabled);
	SAVE_MOD_BOOL(builder, "mark_prompts", self->modules.shell_integration.mark_prompts);
	SAVE_MOD_BOOL(builder, "show_exit_code", self->modules.shell_integration.show_exit_code);
	SAVE_MOD_STRING(builder, "error_color", self->modules.shell_integration.error_color);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "hyperlinks");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.hyperlinks.enabled);
	SAVE_MOD_STRING(builder, "opener", self->modules.hyperlinks.opener);
	SAVE_MOD_STRING(builder, "modifier", self->modules.hyperlinks.modifier);
	SAVE_MOD_BOOL(builder, "underline_hover", self->modules.hyperlinks.underline_hover);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "search");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.search.enabled);
	SAVE_MOD_STRING(builder, "highlight_color", self->modules.search.highlight_color);
	SAVE_MOD_INT(builder, "highlight_alpha", self->modules.search.highlight_alpha);
	SAVE_MOD_STRING(builder, "current_color", self->modules.search.current_color);
	SAVE_MOD_INT(builder, "current_alpha", self->modules.search.current_alpha);
	SAVE_MOD_BOOL(builder, "match_case", self->modules.search.match_case);
	SAVE_MOD_BOOL(builder, "regex", self->modules.search.regex);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "sixel");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.sixel.enabled);
	SAVE_MOD_INT(builder, "max_width", self->modules.sixel.max_width);
	SAVE_MOD_INT(builder, "max_height", self->modules.sixel.max_height);
	SAVE_MOD_INT(builder, "max_colors", self->modules.sixel.max_colors);
	SAVE_MOD_INT(builder, "max_total_ram_mb", self->modules.sixel.max_total_ram_mb);
	SAVE_MOD_INT(builder, "max_placements", self->modules.sixel.max_placements);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "ligatures");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.ligatures.enabled);
	SAVE_MOD_STRV(builder, "features", self->modules.ligatures.features);
	SAVE_MOD_INT(builder, "cache_size", self->modules.ligatures.cache_size);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "wallpaper");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.wallpaper.enabled);
	SAVE_MOD_STRING(builder, "image_path", self->modules.wallpaper.image_path);
	SAVE_MOD_STRING(builder, "scale_mode", self->modules.wallpaper.scale_mode);
	SAVE_MOD_DOUBLE(builder, "bg_alpha", self->modules.wallpaper.bg_alpha);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "program_resume");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.program_resume.enabled);
	SAVE_MOD_STRING(builder, "policy", self->modules.program_resume.policy);
	SAVE_MOD_STRV(builder, "allow", self->modules.program_resume.allow);
	SAVE_MOD_BOOL(builder, "allow_root", self->modules.program_resume.allow_root);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "progress");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.progress.enabled);
	yaml_builder_end_mapping(builder);

	yaml_builder_set_member_name(builder, "osc7");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_BOOL(builder, "enabled", self->modules.osc7.enabled);
	yaml_builder_end_mapping(builder);
	yaml_builder_end_mapping(builder);
}

/*
 * build_terminal_section:
 *
 * Add the "terminal:" section to a YAML builder.
 */
static void
build_terminal_section(
	GstConfig   *self,
	YamlBuilder *builder
){
	yaml_builder_set_member_name(builder, "terminal");
	yaml_builder_begin_mapping(builder);

	yaml_builder_set_member_name(builder, "shell");
	yaml_builder_add_string_value(builder, self->shell);
	yaml_builder_set_member_name(builder, "editor");
	yaml_builder_add_string_value(builder, self->editor);

	yaml_builder_set_member_name(builder, "term");
	yaml_builder_add_string_value(builder, self->term_name);

	yaml_builder_set_member_name(builder, "tabspaces");
	yaml_builder_add_int_value(builder, (gint64)self->tabspaces);

	yaml_builder_end_mapping(builder);
}

/*
 * build_window_section:
 *
 * Add the "window:" section to a YAML builder.
 */
static void
build_window_section(
	GstConfig   *self,
	YamlBuilder *builder
){
	g_autofree gchar *geometry = NULL;

	geometry = g_strdup_printf("%ux%u",
		self->default_cols, self->default_rows);

	yaml_builder_set_member_name(builder, "window");
	yaml_builder_begin_mapping(builder);

	yaml_builder_set_member_name(builder, "title");
	yaml_builder_add_string_value(builder, self->title);

	yaml_builder_set_member_name(builder, "geometry");
	yaml_builder_add_string_value(builder, geometry);

	yaml_builder_set_member_name(builder, "border");
	yaml_builder_add_int_value(builder, (gint64)self->border_px);

	yaml_builder_end_mapping(builder);
}

/*
 * build_font_section:
 *
 * Add the "font:" section to a YAML builder.
 */
static void
build_font_section(
	GstConfig   *self,
	YamlBuilder *builder
){
	yaml_builder_set_member_name(builder, "font");
	yaml_builder_begin_mapping(builder);

	yaml_builder_set_member_name(builder, "primary");
	yaml_builder_add_string_value(builder, self->font_primary);

	if (self->font_fallbacks != NULL) {
		guint i;

		yaml_builder_set_member_name(builder, "fallback");
		yaml_builder_begin_sequence(builder);

		for (i = 0; self->font_fallbacks[i] != NULL; i++) {
			yaml_builder_add_string_value(builder,
				self->font_fallbacks[i]);
		}

		yaml_builder_end_sequence(builder);
	}

	yaml_builder_end_mapping(builder);
}

/*
 * build_colors_section:
 *
 * Add the "colors:" section to a YAML builder.
 */
static void
build_colors_section(
	GstConfig   *self,
	YamlBuilder *builder
){
	yaml_builder_set_member_name(builder, "colors");
	yaml_builder_begin_mapping(builder);

	yaml_builder_set_member_name(builder, "foreground");
	if (self->fg_hex != NULL) {
		yaml_builder_add_string_value(builder, self->fg_hex);
	} else {
		yaml_builder_add_int_value(builder, (gint64)self->fg_index);
	}

	yaml_builder_set_member_name(builder, "background");
	if (self->bg_hex != NULL) {
		yaml_builder_add_string_value(builder, self->bg_hex);
	} else {
		yaml_builder_add_int_value(builder, (gint64)self->bg_index);
	}

	yaml_builder_set_member_name(builder, "cursor_fg");
	if (self->cursor_fg_hex != NULL) {
		yaml_builder_add_string_value(builder, self->cursor_fg_hex);
	} else {
		yaml_builder_add_int_value(builder, (gint64)self->cursor_fg_index);
	}

	yaml_builder_set_member_name(builder, "cursor_bg");
	if (self->cursor_bg_hex != NULL) {
		yaml_builder_add_string_value(builder, self->cursor_bg_hex);
	} else {
		yaml_builder_add_int_value(builder, (gint64)self->cursor_bg_index);
	}

	if (self->palette_hex != NULL) {
		guint i;

		yaml_builder_set_member_name(builder, "palette");
		yaml_builder_begin_sequence(builder);

		for (i = 0; self->palette_hex[i] != NULL; i++) {
			yaml_builder_add_string_value(builder,
				self->palette_hex[i]);
		}

		yaml_builder_end_sequence(builder);
	}

	yaml_builder_end_mapping(builder);
}

/*
 * build_cursor_section:
 *
 * Add the "cursor:" section to a YAML builder.
 */
static void
build_cursor_section(
	GstConfig   *self,
	YamlBuilder *builder
){
	const gchar *shape_str;

	switch (self->cursor_shape) {
	case GST_CURSOR_SHAPE_UNDERLINE:
		shape_str = "underline";
		break;
	case GST_CURSOR_SHAPE_BAR:
		shape_str = "bar";
		break;
	default:
		shape_str = "block";
		break;
	}

	yaml_builder_set_member_name(builder, "cursor");
	yaml_builder_begin_mapping(builder);

	yaml_builder_set_member_name(builder, "shape");
	yaml_builder_add_string_value(builder, shape_str);

	yaml_builder_set_member_name(builder, "blink");
	yaml_builder_add_boolean_value(builder, self->cursor_blink);

	yaml_builder_set_member_name(builder, "blink_rate");
	yaml_builder_add_int_value(builder, (gint64)self->blink_rate);

	yaml_builder_end_mapping(builder);
}

/*
 * build_selection_section:
 *
 * Add the "selection:" section to a YAML builder.
 */
static void
build_selection_section(
	GstConfig   *self,
	YamlBuilder *builder
){
	yaml_builder_set_member_name(builder, "selection");
	yaml_builder_begin_mapping(builder);

	yaml_builder_set_member_name(builder, "word_delimiters");
	yaml_builder_add_string_value(builder, self->word_delimiters);

	yaml_builder_end_mapping(builder);
}

/* ===== Public API ===== */

/**
 * gst_config_new:
 *
 * Creates a new configuration instance with default values.
 *
 * Returns: (transfer full): A new #GstConfig
 */
GstConfig *
gst_config_new(void)
{
	return (GstConfig *)g_object_new(GST_TYPE_CONFIG, NULL);
}

/**
 * gst_config_load_from_file:
 * @self: A #GstConfig
 * @file: The configuration file to load
 * @error: (nullable): Return location for a #GError
 *
 * Loads configuration from a YAML file. Parses each top-level
 * section and updates the corresponding fields. Missing sections
 * or keys are left at their defaults.
 *
 * Returns: %TRUE on success, %FALSE on error
 */
gboolean
gst_config_load_from_file(
	GstConfig  *self,
	GFile      *file,
	GError    **error
){
	g_autoptr(YamlParser) parser = NULL;
	YamlNode *root;
	YamlMapping *root_map;

	g_return_val_if_fail(GST_IS_CONFIG(self), FALSE);
	g_return_val_if_fail(G_IS_FILE(file), FALSE);

	/* Parse the YAML file */
	parser = yaml_parser_new();

	if (!yaml_parser_load_from_gfile(parser, file, NULL, error)) {
		/* Wrap parse errors in our domain */
		if (error != NULL && *error != NULL) {
			GError *wrapped;

			wrapped = g_error_new(GST_CONFIG_ERROR,
				GST_CONFIG_ERROR_PARSE,
				"Failed to parse config: %s",
				(*error)->message);
			g_error_free(*error);
			*error = wrapped;
		}
		return FALSE;
	}

	/* Get the root mapping */
	root = yaml_parser_get_root(parser);
	if (root == NULL) {
		g_set_error(error, GST_CONFIG_ERROR,
			GST_CONFIG_ERROR_PARSE,
			"Config file is empty");
		return FALSE;
	}

	root_map = yaml_node_get_mapping(root);
	if (root_map == NULL) {
		g_set_error(error, GST_CONFIG_ERROR,
			GST_CONFIG_ERROR_PARSE,
			"Config root is not a mapping");
		return FALSE;
	}

	/* Check ignore_yaml: if true, discard everything and use defaults */
	if (yaml_mapping_has_member(root_map, "ignore_yaml")) {
		if (yaml_mapping_get_boolean_member(root_map, "ignore_yaml")) {
			return TRUE;
		}
	}

	/* Load each section — short-circuit on first error */
	if (!load_terminal_section(self, root_map, error)) {
		return FALSE;
	}
	if (!load_window_section(self, root_map, error)) {
		return FALSE;
	}
	if (!load_font_section(self, root_map, error)) {
		return FALSE;
	}
	if (!load_colors_section(self, root_map, error)) {
		return FALSE;
	}
	if (!load_cursor_section(self, root_map, error)) {
		return FALSE;
	}
	if (!load_selection_section(self, root_map, error)) {
		return FALSE;
	}
	if (!load_draw_section(self, root_map, error)) {
		return FALSE;
	}
	if (!load_control_section(self, root_map, error)) {
		return FALSE;
	}
	if (!load_modules_section(self, root_map, error)) {
		return FALSE;
	}
	if (!load_keybinds_section(self, root_map, error)) {
		return FALSE;
	}
	if (!load_mousebinds_section(self, root_map, error)) {
		return FALSE;
	}

	return TRUE;
}

/**
 * gst_config_load_from_path:
 * @self: A #GstConfig
 * @path: Filesystem path to the YAML configuration file
 * @error: (nullable): Return location for a #GError
 *
 * Convenience wrapper that creates a #GFile from @path and
 * delegates to gst_config_load_from_file().
 *
 * Returns: %TRUE on success, %FALSE on error
 */
gboolean
gst_config_load_from_path(
	GstConfig   *self,
	const gchar *path,
	GError     **error
){
	g_autoptr(GFile) file = NULL;

	g_return_val_if_fail(GST_IS_CONFIG(self), FALSE);
	g_return_val_if_fail(path != NULL, FALSE);

	file = g_file_new_for_path(path);
	return gst_config_load_from_file(self, file, error);
}

/**
 * gst_config_save_to_file:
 * @self: A #GstConfig
 * @file: The file to save to
 * @error: (nullable): Return location for a #GError
 *
 * Saves the current configuration to a YAML file.
 * Builds the full document tree and writes it out.
 *
 * Returns: %TRUE on success, %FALSE on error
 */
gboolean
gst_config_save_to_file(
	GstConfig  *self,
	GFile      *file,
	GError    **error
){
	g_autoptr(YamlGenerator) generator = NULL;
	g_autoptr(YamlNode) root = NULL;

	g_return_val_if_fail(GST_IS_CONFIG(self), FALSE);
	g_return_val_if_fail(G_IS_FILE(file), FALSE);

	/* Build the YAML document */
	root = (YamlNode *)gst_config_to_yaml_node(self);
	if (root == NULL) {
		g_set_error(error, GST_CONFIG_ERROR,
			GST_CONFIG_ERROR_IO,
			"Failed to build YAML document");
		return FALSE;
	}

	/* Generate output */
	generator = yaml_generator_new();
	yaml_generator_set_root(generator, root);
	yaml_generator_set_indent(generator, 2);

	return yaml_generator_to_gfile(generator, file, NULL, error);
}

/*
 * gst_config_to_yaml_node:
 * @self: A #GstConfig
 *
 * Builds the configuration as a YAML node tree (the document
 * gst_config_save_to_file() writes).
 *
 * Returns: (transfer full) (nullable): the root mapping node
 */
gpointer
gst_config_to_yaml_node(GstConfig *self)
{
	g_autoptr(YamlBuilder) builder = NULL;
	YamlNode *root;

	g_return_val_if_fail(GST_IS_CONFIG(self), NULL);

	builder = yaml_builder_new();

	yaml_builder_begin_mapping(builder);

	build_terminal_section(self, builder);
	build_window_section(self, builder);
	build_font_section(self, builder);
	build_colors_section(self, builder);
	build_cursor_section(self, builder);
	build_selection_section(self, builder);

	yaml_builder_set_member_name(builder, "draw");
	yaml_builder_begin_mapping(builder);
	SAVE_MOD_INT(builder, "min_latency", self->min_latency);
	SAVE_MOD_INT(builder, "max_latency", self->max_latency);
	yaml_builder_end_mapping(builder);

	/* The control socket (since 0.5.0). */
	yaml_builder_set_member_name(builder, "control");
	yaml_builder_begin_mapping(builder);
	yaml_builder_set_member_name(builder, "enabled");
	yaml_builder_add_boolean_value(builder, self->control_enabled);
	yaml_builder_set_member_name(builder, "name");
	if (self->control_name != NULL)
		yaml_builder_add_string_value(builder, self->control_name);
	else
		yaml_builder_add_null_value(builder);
	yaml_builder_end_mapping(builder);

	build_modules_section(self, builder);
	build_bindings_section(self, builder, FALSE);
	build_bindings_section(self, builder, TRUE);

	yaml_builder_end_mapping(builder);

	/* The builder owns its root: take our own reference. */
	root = yaml_builder_get_root(builder);
	return (root != NULL) ? (gpointer)yaml_node_ref(root) : NULL;
}

/**
 * gst_config_get_default:
 *
 * Gets the default shared configuration instance.
 * The singleton is created on first call with built-in defaults.
 *
 * Returns: (transfer none): The default #GstConfig
 */
GstConfig *
gst_config_get_default(void)
{
	if (default_config == NULL) {
		default_config = gst_config_new();
	}

	return default_config;
}

/* ===== Getters ===== */

/**
 * gst_config_get_shell:
 * @self: A #GstConfig
 *
 * Gets the shell command to spawn.
 *
 * Returns: (transfer none): The shell path
 */
const gchar *
gst_config_get_shell(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), "/bin/bash");

	return self->shell;
}

const gchar *
gst_config_get_editor(GstConfig *self)
{
	/* Borrowed configuration storage, matching the other string getters. */
	g_return_val_if_fail(GST_IS_CONFIG(self), NULL);
	return self->editor;
}

void
gst_config_set_editor(GstConfig *self, const gchar *editor)
{
	gchar *copy;

	/* Duplicate first so passing the current borrowed value remains safe. */
	g_return_if_fail(GST_IS_CONFIG(self));
	g_return_if_fail(editor != NULL);
	copy = g_strdup(editor);
	g_free(self->editor);
	self->editor = copy;
}

/**
 * gst_config_get_term_name:
 * @self: A #GstConfig
 *
 * Gets the TERM environment variable value.
 *
 * Returns: (transfer none): The TERM name
 */
const gchar *
gst_config_get_term_name(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), "st-256color");

	return self->term_name;
}

/**
 * gst_config_get_tabspaces:
 * @self: A #GstConfig
 *
 * Gets the number of spaces per tab stop.
 *
 * Returns: Tab stop width
 */
guint
gst_config_get_tabspaces(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), 8);

	return self->tabspaces;
}

/**
 * gst_config_get_title:
 * @self: A #GstConfig
 *
 * Gets the default window title.
 *
 * Returns: (transfer none): The window title
 */
const gchar *
gst_config_get_title(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), "gst");

	return self->title;
}

/**
 * gst_config_get_cols:
 * @self: A #GstConfig
 *
 * Gets the default number of terminal columns.
 *
 * Returns: Column count
 */
guint
gst_config_get_cols(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), 80);

	return self->default_cols;
}

/**
 * gst_config_get_rows:
 * @self: A #GstConfig
 *
 * Gets the default number of terminal rows.
 *
 * Returns: Row count
 */
guint
gst_config_get_rows(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), 24);

	return self->default_rows;
}

/**
 * gst_config_get_border_px:
 * @self: A #GstConfig
 *
 * Gets the border padding in pixels.
 *
 * Returns: Border padding in pixels
 */
guint
gst_config_get_border_px(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), 2);

	return self->border_px;
}

/**
 * gst_config_get_font_primary:
 * @self: A #GstConfig
 *
 * Gets the primary font specification string.
 *
 * Returns: (transfer none): The primary font string
 */
const gchar *
gst_config_get_font_primary(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), "monospace");

	return self->font_primary;
}

/**
 * gst_config_get_font_fallbacks:
 * @self: A #GstConfig
 *
 * Gets the list of fallback font specification strings.
 *
 * Returns: (transfer none) (array zero-terminated=1) (nullable):
 *          NULL-terminated array of font strings, or %NULL
 */
const gchar *const *
gst_config_get_font_fallbacks(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), NULL);

	return (const gchar *const *)self->font_fallbacks;
}

/**
 * gst_config_get_fg_index:
 * @self: A #GstConfig
 *
 * Gets the palette index for the default foreground color.
 *
 * Returns: Foreground color palette index
 */
guint
gst_config_get_fg_index(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), 7);

	return self->fg_index;
}

/**
 * gst_config_get_bg_index:
 * @self: A #GstConfig
 *
 * Gets the palette index for the default background color.
 *
 * Returns: Background color palette index
 */
guint
gst_config_get_bg_index(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), 0);

	return self->bg_index;
}

/**
 * gst_config_get_cursor_fg_index:
 * @self: A #GstConfig
 *
 * Gets the palette index for the cursor foreground.
 *
 * Returns: Cursor foreground palette index
 */
guint
gst_config_get_cursor_fg_index(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), 0);

	return self->cursor_fg_index;
}

/**
 * gst_config_get_cursor_bg_index:
 * @self: A #GstConfig
 *
 * Gets the palette index for the cursor background.
 *
 * Returns: Cursor background palette index
 */
guint
gst_config_get_cursor_bg_index(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), 7);

	return self->cursor_bg_index;
}

/**
 * gst_config_get_fg_hex:
 * @self: A #GstConfig
 *
 * Gets the direct hex color for the foreground, if specified.
 *
 * Returns: (transfer none) (nullable): "#RRGGBB" string, or %NULL
 *          if foreground uses a palette index instead
 */
const gchar *
gst_config_get_fg_hex(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), NULL);

	return self->fg_hex;
}

/**
 * gst_config_get_bg_hex:
 * @self: A #GstConfig
 *
 * Gets the direct hex color for the background, if specified.
 *
 * Returns: (transfer none) (nullable): "#RRGGBB" string, or %NULL
 *          if background uses a palette index instead
 */
const gchar *
gst_config_get_bg_hex(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), NULL);

	return self->bg_hex;
}

/**
 * gst_config_get_cursor_fg_hex:
 * @self: A #GstConfig
 *
 * Gets the direct hex color for the cursor foreground, if specified.
 *
 * Returns: (transfer none) (nullable): "#RRGGBB" string, or %NULL
 *          if cursor foreground uses a palette index instead
 */
const gchar *
gst_config_get_cursor_fg_hex(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), NULL);

	return self->cursor_fg_hex;
}

/**
 * gst_config_get_cursor_bg_hex:
 * @self: A #GstConfig
 *
 * Gets the direct hex color for the cursor background, if specified.
 *
 * Returns: (transfer none) (nullable): "#RRGGBB" string, or %NULL
 *          if cursor background uses a palette index instead
 */
const gchar *
gst_config_get_cursor_bg_hex(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), NULL);

	return self->cursor_bg_hex;
}

/**
 * gst_config_get_palette_hex:
 * @self: A #GstConfig
 *
 * Gets the hex color strings for the 16-color palette.
 *
 * Returns: (transfer none) (array zero-terminated=1) (nullable):
 *          NULL-terminated array of hex strings, or %NULL
 */
const gchar *const *
gst_config_get_palette_hex(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), NULL);

	return (const gchar *const *)self->palette_hex;
}

/**
 * gst_config_get_n_palette:
 * @self: A #GstConfig
 *
 * Gets the number of palette entries loaded from config.
 *
 * Returns: Number of palette hex entries
 */
guint
gst_config_get_n_palette(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), 0);

	return self->n_palette;
}

/**
 * gst_config_get_cursor_shape:
 * @self: A #GstConfig
 *
 * Gets the cursor shape.
 *
 * Returns: The #GstCursorShape
 */
GstCursorShape
gst_config_get_cursor_shape(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), GST_CURSOR_SHAPE_BLOCK);

	return self->cursor_shape;
}

/**
 * gst_config_get_cursor_blink:
 * @self: A #GstConfig
 *
 * Gets whether the cursor should blink.
 *
 * Returns: %TRUE if blinking is enabled
 */
gboolean
gst_config_get_cursor_blink(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), FALSE);

	return self->cursor_blink;
}

/**
 * gst_config_get_blink_rate:
 * @self: A #GstConfig
 *
 * Gets the cursor blink rate in milliseconds.
 *
 * Returns: Blink rate in ms
 */
guint
gst_config_get_blink_rate(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), 500);

	return self->blink_rate;
}

/**
 * gst_config_get_word_delimiters:
 * @self: A #GstConfig
 *
 * Gets the word delimiter characters for selection.
 *
 * Returns: (transfer none): The word delimiter string
 */
const gchar *
gst_config_get_word_delimiters(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), " ");

	return self->word_delimiters;
}

/**
 * gst_config_get_min_latency:
 * @self: A #GstConfig
 *
 * Gets the minimum draw latency in milliseconds.
 *
 * Returns: Minimum latency in ms
 */
guint
gst_config_get_min_latency(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), 8);

	return self->min_latency;
}

/**
 * gst_config_get_max_latency:
 * @self: A #GstConfig
 *
 * Gets the maximum draw latency in milliseconds.
 *
 * Returns: Maximum latency in ms
 */
guint
gst_config_get_max_latency(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), 33);

	return self->max_latency;
}

/* ===== Key binding getters ===== */

/**
 * gst_config_get_keybinds:
 * @self: A #GstConfig
 *
 * Gets the configured key bindings array.
 *
 * Returns: (transfer none) (element-type GstKeybind): The key bindings
 */
const GArray *
gst_config_get_keybinds(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), NULL);

	return self->keybinds;
}

/**
 * gst_config_get_mousebinds:
 * @self: A #GstConfig
 *
 * Gets the configured mouse bindings array.
 *
 * Returns: (transfer none) (element-type GstMousebind): The mouse bindings
 */
const GArray *
gst_config_get_mousebinds(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), NULL);

	return self->mousebinds;
}

/**
 * gst_config_lookup_key_action:
 * @self: A #GstConfig
 * @keyval: X11 keysym
 * @state: X11 modifier state
 *
 * Convenience wrapper: looks up a key action from the config's bindings.
 *
 * Returns: The matching #GstAction, or %GST_ACTION_NONE
 */
GstAction
gst_config_lookup_key_action(
	GstConfig *self,
	guint     keyval,
	guint     state
){
	g_return_val_if_fail(GST_IS_CONFIG(self), GST_ACTION_NONE);

	return gst_keybind_lookup(self->keybinds, keyval, state);
}

/**
 * gst_config_lookup_mouse_action:
 * @self: A #GstConfig
 * @button: Mouse button number
 * @state: X11 modifier state
 *
 * Convenience wrapper: looks up a mouse action from the config's bindings.
 *
 * Returns: The matching #GstAction, or %GST_ACTION_NONE
 */
GstAction
gst_config_lookup_mouse_action(
	GstConfig *self,
	guint     button,
	guint     state
){
	g_return_val_if_fail(GST_IS_CONFIG(self), GST_ACTION_NONE);

	return gst_mousebind_lookup(self->mousebinds, button, state);
}

/* ===== Setters (for C config API) ===== */

void
gst_config_set_shell(
	GstConfig   *self,
	const gchar *shell
){
	g_return_if_fail(GST_IS_CONFIG(self));
	g_return_if_fail(shell != NULL);

	g_free(self->shell);
	self->shell = g_strdup(shell);
}

void
gst_config_set_term_name(
	GstConfig   *self,
	const gchar *term_name
){
	g_return_if_fail(GST_IS_CONFIG(self));
	g_return_if_fail(term_name != NULL);

	g_free(self->term_name);
	self->term_name = g_strdup(term_name);
}

void
gst_config_set_tabspaces(
	GstConfig *self,
	guint      tabspaces
){
	g_return_if_fail(GST_IS_CONFIG(self));
	g_return_if_fail(tabspaces >= 1 && tabspaces <= 64);

	self->tabspaces = tabspaces;
}

void
gst_config_set_title(
	GstConfig   *self,
	const gchar *title
){
	g_return_if_fail(GST_IS_CONFIG(self));
	g_return_if_fail(title != NULL);

	g_free(self->title);
	self->title = g_strdup(title);
}

void
gst_config_set_cols(
	GstConfig *self,
	guint      cols
){
	g_return_if_fail(GST_IS_CONFIG(self));
	g_return_if_fail(cols >= 1 && cols <= GST_MAX_COLS);

	self->default_cols = cols;
}

void
gst_config_set_rows(
	GstConfig *self,
	guint      rows
){
	g_return_if_fail(GST_IS_CONFIG(self));
	g_return_if_fail(rows >= 1 && rows <= GST_MAX_ROWS);

	self->default_rows = rows;
}

void
gst_config_set_border_px(
	GstConfig *self,
	guint      border_px
){
	g_return_if_fail(GST_IS_CONFIG(self));
	g_return_if_fail(border_px <= 100);

	self->border_px = border_px;
}

void
gst_config_set_font_primary(
	GstConfig   *self,
	const gchar *font
){
	g_return_if_fail(GST_IS_CONFIG(self));
	g_return_if_fail(font != NULL);

	g_free(self->font_primary);
	self->font_primary = g_strdup(font);
}

void
gst_config_set_font_fallbacks(
	GstConfig          *self,
	const gchar *const *fallbacks
){
	g_return_if_fail(GST_IS_CONFIG(self));

	g_strfreev(self->font_fallbacks);

	if (fallbacks != NULL) {
		self->font_fallbacks = g_strdupv((gchar **)fallbacks);
	} else {
		self->font_fallbacks = NULL;
	}
}

void
gst_config_set_fg_index(
	GstConfig *self,
	guint      index
){
	g_return_if_fail(GST_IS_CONFIG(self));
	g_return_if_fail(index <= 255);

	self->fg_index = index;
	/* Palette indices supersede any previous direct color. */
	g_clear_pointer(&self->fg_hex, g_free);
}

void
gst_config_set_bg_index(
	GstConfig *self,
	guint      index
){
	g_return_if_fail(GST_IS_CONFIG(self));
	g_return_if_fail(index <= 255);

	self->bg_index = index;
	/* Palette indices supersede any previous direct color. */
	g_clear_pointer(&self->bg_hex, g_free);
}

void
gst_config_set_cursor_fg_index(
	GstConfig *self,
	guint      index
){
	g_return_if_fail(GST_IS_CONFIG(self));
	g_return_if_fail(index <= 255);

	self->cursor_fg_index = index;
	/* Palette indices supersede any previous direct color. */
	g_clear_pointer(&self->cursor_fg_hex, g_free);
}

void
gst_config_set_cursor_bg_index(
	GstConfig *self,
	guint      index
){
	g_return_if_fail(GST_IS_CONFIG(self));
	g_return_if_fail(index <= 255);

	self->cursor_bg_index = index;
	/* Palette indices supersede any previous direct color. */
	g_clear_pointer(&self->cursor_bg_hex, g_free);
}

void
gst_config_set_fg_hex(
	GstConfig   *self,
	const gchar *hex
){
	g_return_if_fail(GST_IS_CONFIG(self));

	g_free(self->fg_hex);
	self->fg_hex = (hex != NULL) ? g_strdup(hex) : NULL;
}

void
gst_config_set_bg_hex(
	GstConfig   *self,
	const gchar *hex
){
	g_return_if_fail(GST_IS_CONFIG(self));

	g_free(self->bg_hex);
	self->bg_hex = (hex != NULL) ? g_strdup(hex) : NULL;
}

void
gst_config_set_cursor_fg_hex(
	GstConfig   *self,
	const gchar *hex
){
	g_return_if_fail(GST_IS_CONFIG(self));

	g_free(self->cursor_fg_hex);
	self->cursor_fg_hex = (hex != NULL) ? g_strdup(hex) : NULL;
}

void
gst_config_set_cursor_bg_hex(
	GstConfig   *self,
	const gchar *hex
){
	g_return_if_fail(GST_IS_CONFIG(self));

	g_free(self->cursor_bg_hex);
	self->cursor_bg_hex = (hex != NULL) ? g_strdup(hex) : NULL;
}

void
gst_config_set_palette_hex(
	GstConfig          *self,
	const gchar *const *palette,
	guint               n_colors
){
	guint i;
	guint count;

	g_return_if_fail(GST_IS_CONFIG(self));
	g_return_if_fail(palette != NULL);
	g_return_if_fail(n_colors <= 16);

	g_strfreev(self->palette_hex);

	count = n_colors;
	self->palette_hex = g_new0(gchar *, count + 1);
	self->n_palette = count;

	for (i = 0; i < count; i++) {
		self->palette_hex[i] = g_strdup(
			(palette[i] != NULL) ? palette[i] : "#000000");
	}
	self->palette_hex[count] = NULL;
}

void
gst_config_set_cursor_shape(
	GstConfig      *self,
	GstCursorShape  shape
){
	g_return_if_fail(GST_IS_CONFIG(self));

	self->cursor_shape = shape;
}

void
gst_config_set_cursor_blink(
	GstConfig *self,
	gboolean   blink
){
	g_return_if_fail(GST_IS_CONFIG(self));

	self->cursor_blink = blink;
}

void
gst_config_set_blink_rate(
	GstConfig *self,
	guint      rate_ms
){
	g_return_if_fail(GST_IS_CONFIG(self));
	g_return_if_fail(rate_ms >= 50 && rate_ms <= 5000);

	self->blink_rate = rate_ms;
}

void
gst_config_set_word_delimiters(
	GstConfig   *self,
	const gchar *delimiters
){
	g_return_if_fail(GST_IS_CONFIG(self));
	g_return_if_fail(delimiters != NULL);

	g_free(self->word_delimiters);
	self->word_delimiters = g_strdup(delimiters);
}

void
gst_config_set_min_latency(
	GstConfig *self,
	guint      ms
){
	g_return_if_fail(GST_IS_CONFIG(self));
	g_return_if_fail(ms >= 1 && ms <= 1000);

	self->min_latency = ms;
}

void
gst_config_set_max_latency(
	GstConfig *self,
	guint      ms
){
	g_return_if_fail(GST_IS_CONFIG(self));
	g_return_if_fail(ms >= 1 && ms <= 1000);

	self->max_latency = ms;
}

/* ===== Keybind / mousebind management ===== */

gboolean
gst_config_add_keybind(
	GstConfig   *self,
	const gchar *key_str,
	const gchar *action_str
){
	GstKeybind kb;

	g_return_val_if_fail(GST_IS_CONFIG(self), FALSE);
	g_return_val_if_fail(key_str != NULL, FALSE);
	g_return_val_if_fail(action_str != NULL, FALSE);

	if (!gst_keybind_parse(key_str, action_str, &kb)) {
		g_warning("Invalid keybind: '%s' -> '%s'", key_str, action_str);
		return FALSE;
	}

	g_array_append_val(self->keybinds, kb);
	return TRUE;
}

gboolean
gst_config_add_mousebind(
	GstConfig   *self,
	const gchar *key_str,
	const gchar *action_str
){
	GstMousebind mb;

	g_return_val_if_fail(GST_IS_CONFIG(self), FALSE);
	g_return_val_if_fail(key_str != NULL, FALSE);
	g_return_val_if_fail(action_str != NULL, FALSE);

	if (!gst_mousebind_parse(key_str, action_str, &mb)) {
		g_warning("Invalid mousebind: '%s' -> '%s'", key_str, action_str);
		return FALSE;
	}

	g_array_append_val(self->mousebinds, mb);
	return TRUE;
}

void
gst_config_clear_keybinds(GstConfig *self)
{
	g_return_if_fail(GST_IS_CONFIG(self));

	g_array_set_size(self->keybinds, 0);
}

void
gst_config_clear_mousebinds(GstConfig *self)
{
	g_return_if_fail(GST_IS_CONFIG(self));

	g_array_set_size(self->mousebinds, 0);
}

/*
 * gst_config_get_control_enabled:
 * @self: A #GstConfig
 *
 * Returns: whether the control socket is enabled
 */
gboolean
gst_config_get_control_enabled(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), TRUE);
	return self->control_enabled;
}

/*
 * gst_config_set_control_enabled:
 * @self: A #GstConfig
 * @enabled: whether to open a control socket
 */
void
gst_config_set_control_enabled(
	GstConfig *self,
	gboolean   enabled
){
	g_return_if_fail(GST_IS_CONFIG(self));
	self->control_enabled = enabled;
}

/*
 * gst_config_get_control_name:
 * @self: A #GstConfig
 *
 * Returns: (transfer none) (nullable): the instance name
 */
const gchar *
gst_config_get_control_name(GstConfig *self)
{
	g_return_val_if_fail(GST_IS_CONFIG(self), NULL);
	return self->control_name;
}

/*
 * gst_config_set_control_name:
 * @self: A #GstConfig
 * @name: (nullable): the instance name
 */
void
gst_config_set_control_name(
	GstConfig   *self,
	const gchar *name
){
	gchar *copy;

	g_return_if_fail(GST_IS_CONFIG(self));
	copy = g_strdup(name);
	g_free(self->control_name);
	self->control_name = copy;
}
