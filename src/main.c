/*
 * main.c - GST (GObject Simple Terminal) Entry Point
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Full windowed terminal emulator entry point.
 * Creates a terminal, window, renderer, and PTY,
 * wires all signals together, and runs the GLib main loop.
 *
 * Draw timing uses an adaptive latency model ported from st:
 * coalesce rapid PTY writes into single frames, bounded by
 * minlatency and maxlatency thresholds.
 *
 * Configuration is loaded from YAML files via GstConfig.
 * CLI options override config values where applicable.
 *
 * Supports both X11 and Wayland backends. The backend is
 * auto-detected at runtime (WAYLAND_DISPLAY check), or
 * forced via --x11 / --wayland CLI flags.
 */

#include <glib.h>
#include <glib-object.h>
#include <glib-unix.h>
#include <locale.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <fontconfig/fontconfig.h>
#include <X11/keysym.h>
#include <X11/Xlib.h>

#include "gst.h"
#include "gst-default-config.h"
#include "gst-enums.h"
#include "core/gst-terminal.h"
#include "core/gst-pty.h"
#include "rendering/gst-renderer.h"
#include "rendering/gst-font-cache.h"
#include "rendering/gst-x11-renderer.h"
#include "window/gst-window.h"
#include "window/gst-x11-window.h"
#include "selection/gst-selection.h"
#include "config/gst-config.h"
#include "config/gst-config-compiler.h"
#include "config/gst-keybind.h"
#include "module/gst-module-manager.h"
#include "control/gst-control-server.h"

#ifdef GST_HAVE_WAYLAND
#include "rendering/gst-cairo-font-cache.h"
#include "rendering/gst-wayland-renderer.h"
#include "window/gst-wayland-window.h"
#endif

#ifdef GST_HAVE_LRG_BACKEND
#include "rendering/gst-grl-font-cache.h"
#include "rendering/gst-lrg-renderer.h"
#include "window/gst-lrg-window.h"
#endif

/* ===== Constants ===== */

/* Keyboard modifier mask for forced mouse reporting */
#define GST_FORCE_MOUSE_MOD (ShiftMask)

/* Mouse reporting mode check */
#define IS_MOUSE_MODE(m) \
	(gst_terminal_has_mode(terminal, GST_MODE_MOUSE_X10) || \
	 gst_terminal_has_mode(terminal, GST_MODE_MOUSE_BTN) || \
	 gst_terminal_has_mode(terminal, GST_MODE_MOUSE_MOTION) || \
	 gst_terminal_has_mode(terminal, GST_MODE_MOUSE_MANY))

/* ===== Command line options ===== */

static gchar *opt_config = NULL;
static gchar *opt_title = NULL;
static gchar *opt_geometry = NULL;
static gchar *opt_font = NULL;
static gchar *opt_name = NULL;
static gchar *opt_windowid = NULL;
static gchar *opt_execute = NULL;
static gboolean opt_line = FALSE;
static gboolean opt_version = FALSE;
static gboolean opt_license = FALSE;
static gchar *opt_mcp_socket = NULL;
static gchar *opt_control_name = NULL;
static gboolean opt_no_control = FALSE;
static gboolean opt_generate_yaml = FALSE;
static gboolean opt_list_modules = FALSE;
static gchar *opt_modules_csv = NULL;
static gchar *opt_c_config = NULL;
static gboolean opt_generate_c_config = FALSE;
static gboolean opt_recompile = FALSE;
static gboolean opt_no_c_config = FALSE;
static gboolean opt_no_yaml_config = FALSE;
static gboolean opt_x11 = FALSE;
static gboolean opt_wayland = FALSE;

#ifdef GST_HAVE_LRG_BACKEND
/* --lrg[=MODE]: use the libregnum/raylib backend. Bare --lrg means 2D
 * (the only implemented mode); 3d/3dvr are reserved. Parsed via a callback
 * so the value is optional. */
static gboolean          opt_lrg_given = FALSE;
static GstLrgRenderMode  opt_lrg_mode = GST_LRG_RENDER_MODE_2D;

static gboolean
opt_lrg_cb(
	const gchar     *name,
	const gchar     *value,
	gpointer         data,
	GError         **error
){
	(void)name;
	(void)data;
	opt_lrg_given = TRUE;
	if (!gst_lrg_render_mode_from_string(value, &opt_lrg_mode)) {
		g_set_error(error, G_OPTION_ERROR, G_OPTION_ERROR_BAD_VALUE,
			"unknown --lrg mode '%s' (use 2d, 3d, or 3dvr)", value);
		return FALSE;
	}
	return TRUE;
}
#endif

static GOptionEntry entries[] = {
	{ "config", 'c', 0, G_OPTION_ARG_FILENAME, &opt_config,
	  "Use specified config file", "PATH" },
	{ "title", 't', 0, G_OPTION_ARG_STRING, &opt_title,
	  "Window title", "TITLE" },
	{ "geometry", 'g', 0, G_OPTION_ARG_STRING, &opt_geometry,
	  "Window geometry (COLSxROWS)", "GEOMETRY" },
	{ "font", 'f', 0, G_OPTION_ARG_STRING, &opt_font,
	  "Font specification", "FONT" },
	{ "name", 'n', 0, G_OPTION_ARG_STRING, &opt_name,
	  "Window name", "NAME" },
	{ "windid", 'w', 0, G_OPTION_ARG_STRING, &opt_windowid,
	  "Embed in window ID", "ID" },
	{ "exec", 'e', 0, G_OPTION_ARG_STRING, &opt_execute,
	  "Execute command instead of shell", "CMD" },
	{ "line", 'l', 0, G_OPTION_ARG_NONE, &opt_line,
	  "Read from stdin", NULL },
	{ "version", 'v', 0, G_OPTION_ARG_NONE, &opt_version,
	  "Show version", NULL },
	{ "license", 0, 0, G_OPTION_ARG_NONE, &opt_license,
	  "Show license (AGPLv3)", NULL },
	{ "x11", 0, 0, G_OPTION_ARG_NONE, &opt_x11,
	  "Force X11 backend", NULL },
	{ "wayland", 0, 0, G_OPTION_ARG_NONE, &opt_wayland,
	  "Force Wayland backend", NULL },
#ifdef GST_HAVE_LRG_BACKEND
	{ "lrg", 0, G_OPTION_FLAG_OPTIONAL_ARG, G_OPTION_ARG_CALLBACK,
	  (gpointer)opt_lrg_cb,
	  "Use the libregnum/raylib backend (MODE: 2d [default]; 3d/3dvr reserved)",
	  "MODE" },
#endif
	{ "mcp-socket", 0, 0, G_OPTION_ARG_STRING, &opt_mcp_socket,
	  "MCP socket name (creates gst-mcp-NAME.sock)", "NAME" },
	{ "control-name", 0, 0, G_OPTION_ARG_STRING, &opt_control_name,
	  "Instance name for gstctl -i NAME (overrides control.name)", "NAME" },
	{ "no-control", 0, 0, G_OPTION_ARG_NONE, &opt_no_control,
	  "Do not open the control socket (overrides control.enabled)", NULL },
	{ "generate-yaml-config", 0, 0, G_OPTION_ARG_NONE, &opt_generate_yaml,
	  "Print default YAML config to stdout", NULL },
	{ "list-modules", 0, 0, G_OPTION_ARG_NONE, &opt_list_modules,
	  "List available modules with descriptions", NULL },
	{ "modules", 0, 0, G_OPTION_ARG_STRING, &opt_modules_csv,
	  "Comma/colon-separated modules for config generation", "MOD1,MOD2" },
	{ "generate-c-config", 0, 0, G_OPTION_ARG_NONE, &opt_generate_c_config,
	  "Print default C config to stdout", NULL },
	{ "c-config", 0, 0, G_OPTION_ARG_FILENAME, &opt_c_config,
	  "Use specified C config file", "PATH" },
	{ "recompile", 0, 0, G_OPTION_ARG_NONE, &opt_recompile,
	  "Compile C config only (do not start terminal)", NULL },
	{ "no-c-config", 0, 0, G_OPTION_ARG_NONE, &opt_no_c_config,
	  "Skip C config compilation and loading", NULL },
	{ "no-yaml-config", 0, 0, G_OPTION_ARG_NONE, &opt_no_yaml_config,
	  "Skip YAML config file loading (use built-in defaults)", NULL },
	{ NULL }
};

static const gchar *license_text =
	"GST - GObject Simple Terminal\n"
	"Copyright (C) 2026 Zach Podbielniak\n"
	"\n"
	"This program is free software: you can redistribute it and/or modify\n"
	"it under the terms of the GNU Affero General Public License as published by\n"
	"the Free Software Foundation, either version 3 of the License, or\n"
	"(at your option) any later version.\n"
	"\n"
	"This program is distributed in the hope that it will be useful,\n"
	"but WITHOUT ANY WARRANTY; without even the implied warranty of\n"
	"MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the\n"
	"GNU Affero General Public License for more details.\n"
	"\n"
	"You should have received a copy of the GNU Affero General Public License\n"
	"along with this program.  If not, see <https://www.gnu.org/licenses/>.\n";

/* ===== Built-in module registry ===== */

/*
 * GstBuiltinModule:
 *
 * Static registry of all built-in modules with their name,
 * description, and YAML config snippet (used for --list-modules
 * and --generate-yaml-config --modules).
 */
typedef struct {
	const gchar *name;
	const gchar *description;
	const gchar *yaml_snippet;
	const gchar *c_snippet;
} GstBuiltinModule;

static const GstBuiltinModule builtin_modules[] = {
	{
		"scrollback",
		"Scrollback history buffer with keyboard navigation",
		"  scrollback:\n"
		"    enabled: true\n"
		"    lines: 10000\n"
		"    mouse_scroll_lines: 3\n"
		"\n",
		"\t/*\n"
		"\t * scrollback: history buffer with keyboard navigation\n"
		"\t * YAML keys: lines (capacity), mouse_scroll_lines\n"
		"\t */\n"
	},
	{
		"transparency",
		"Window transparency via compositor opacity",
		"  transparency:\n"
		"    enabled: true\n"
		"    opacity: 0.9\n"
		"\n",
		"\t/*\n"
		"\t * transparency: window opacity via compositor\n"
		"\t * YAML keys: opacity (0.0-1.0)\n"
		"\t */\n"
	},
	{
		"urlclick",
		"Click URLs to open in browser",
		"  urlclick:\n"
		"    enabled: true\n"
		"    opener: xdg-open\n"
		"    regex: \"(https?|ftp|file)://[\\\\w\\\\-_.~:/?#\\\\[\\\\]@!$&'()*+,;=%]+\"\n"
		"    modifiers: Ctrl\n"
		"\n",
		"\t/*\n"
		"\t * urlclick: Ctrl+click URLs to open in browser\n"
		"\t * YAML keys: opener, regex, modifiers\n"
		"\t */\n"
	},
	{
		"externalpipe",
		"Pipe terminal content to external commands",
		"  externalpipe:\n"
		"    enabled: true\n"
		"    command: \"\"\n"
		"    key: \"Ctrl+Shift+e\"\n"
		"\n",
		"\t/*\n"
		"\t * externalpipe: pipe terminal content to shell commands\n"
		"\t * YAML keys: command, key\n"
		"\t */\n"
	},
	{
		"boxdraw",
		"Pixel-perfect box-drawing character rendering",
		"  boxdraw:\n"
		"    enabled: true\n"
		"    bold_offset: 1\n"
		"\n",
		"\t/*\n"
		"\t * boxdraw: pixel-perfect box-drawing characters\n"
		"\t * YAML keys: bold_offset\n"
		"\t */\n"
	},
	{
		"visualbell",
		"Visual flash notification on terminal bell",
		"  visualbell:\n"
		"    enabled: true\n"
		"    duration: 100\n"
		"\n",
		"\t/*\n"
		"\t * visualbell: flash notification on bell event\n"
		"\t * YAML keys: duration (ms)\n"
		"\t */\n"
	},
	{
		"undercurl",
		"Undercurl/curly underline rendering",
		"  undercurl:\n"
		"    enabled: true\n"
		"\n",
		"\t/*\n"
		"\t * undercurl: curly underline rendering\n"
		"\t */\n"
	},
	{
		"clipboard",
		"System clipboard integration",
		"  clipboard:\n"
		"    enabled: true\n"
		"\n",
		"\t/*\n"
		"\t * clipboard: system clipboard integration\n"
		"\t */\n"
	},
	{
		"font2",
		"Secondary font support for fallback glyphs",
		"  font2:\n"
		"    enabled: true\n"
		"    fonts: []\n"
		"\n",
		"\t/*\n"
		"\t * font2: secondary font for fallback glyphs\n"
		"\t * YAML keys: fonts (list of font specs)\n"
		"\t */\n"
	},
	{
		"keyboard_select",
		"Keyboard-driven text selection mode",
		"  keyboard_select:\n"
		"    enabled: true\n"
		"    key: Ctrl+Shift+Escape\n"
		"    show_crosshair: true\n"
		"    highlight_color: \"#ff8800\"\n"
		"    highlight_alpha: 100\n"
		"    search_color: \"#ffff00\"\n"
		"    search_alpha: 150\n"
		"\n",
		"\t/*\n"
		"\t * keyboard_select: keyboard-driven text selection\n"
		"\t * YAML keys: key, show_crosshair, highlight_color,\n"
		"\t *            highlight_alpha, search_color, search_alpha\n"
		"\t */\n"
	},
	{
		"kittygfx",
		"Kitty graphics protocol for inline images",
		"  kittygfx:\n"
		"    enabled: true\n"
		"    max_total_ram_mb: 256\n"
		"    max_single_image_mb: 64\n"
		"    max_placements: 4096\n"
		"    allow_file_transfer: false\n"
		"    allow_shm_transfer: false\n"
		"\n",
		"\t/*\n"
		"\t * kittygfx: Kitty graphics protocol for inline images\n"
		"\t * YAML keys: max_total_ram_mb, max_single_image_mb,\n"
		"\t *            max_placements, allow_file_transfer,\n"
		"\t *            allow_shm_transfer\n"
		"\t */\n"
	},
	{
		"mcp",
		"MCP server for AI assistant integration",
		"  mcp:\n"
		"    enabled: true\n"
		"    transport: unix-socket\n"
		"    # socket_name: myproject\n"
		"    # port: 8808\n"
		"    # host: \"127.0.0.1\"\n"
		"\n"
		"    tools:\n"
		"      read_screen: true\n"
		"      read_scrollback: true\n"
		"      search_scrollback: true\n"
		"      get_cursor_position: true\n"
		"      get_cell_attributes: true\n"
		"      get_foreground_process: true\n"
		"      get_working_directory: true\n"
		"      is_shell_idle: true\n"
		"      get_pty_info: true\n"
		"      list_detected_urls: true\n"
		"      get_config: true\n"
		"      list_modules: true\n"
		"      set_config: true\n"
		"      toggle_module: true\n"
		"      get_window_info: true\n"
		"      set_window_title: true\n"
		"      send_text: true\n"
		"      send_keys: true\n"
		"      screenshot: true\n"
		"\n",
		"\t/*\n"
		"\t * mcp: MCP server for AI assistant integration\n"
		"\t * YAML keys: transport, socket_name, port, host,\n"
		"\t *            tools (map of tool_name: true/false)\n"
		"\t */\n"
	},
	{
		"notify",
		"Desktop notifications via OSC 9/777/99 escape sequences",
		"  notify:\n"
		"    enabled: true\n"
		"    show_title: true\n"
		"    urgency: normal\n"
		"    timeout: -1\n"
		"    suppress_focused: true\n"
		"\n",
		"\t/*\n"
		"\t * notify: desktop notifications via OSC 9/777/99\n"
		"\t * YAML keys: show_title, urgency, timeout,\n"
		"\t *            suppress_focused\n"
		"\t */\n"
	},
	{
		"dynamic_colors",
		"Runtime color changes via OSC 10/11/12/4/104/110/111/112",
		"  dynamic_colors:\n"
		"    enabled: true\n"
		"    allow_query: true\n"
		"    allow_set: true\n"
		"\n",
		"\t/*\n"
		"\t * dynamic_colors: runtime color changes via OSC 10/11/12/110/111/112\n"
		"\t * YAML keys: allow_query, allow_set\n"
		"\t */\n"
	},
	{
		"osc52",
		"Remote clipboard access via OSC 52",
		"  osc52:\n"
		"    enabled: true\n"
		"    allow_read: false\n"
		"    allow_write: true\n"
		"    max_bytes: 100000\n"
		"\n",
		"\t/*\n"
		"\t * osc52: remote clipboard access via OSC 52\n"
		"\t * YAML keys: allow_read, allow_write, max_bytes\n"
		"\t */\n"
	},
	{
		"sync_update",
		"Synchronized updates (mode 2026) to eliminate flicker",
		"  sync_update:\n"
		"    enabled: true\n"
		"    timeout: 150\n"
		"\n",
		"\t/*\n"
		"\t * sync_update: synchronized updates (mode 2026)\n"
		"\t * YAML keys: timeout (ms)\n"
		"\t */\n"
	},
	{
		"shell_integration",
		"Semantic zones (OSC 133) for prompt navigation and exit codes",
		"  shell_integration:\n"
		"    enabled: true\n"
		"    mark_prompts: true\n"
		"    show_exit_code: true\n"
		"    error_color: \"#ef2929\"\n"
		"\n",
		"\t/*\n"
		"\t * shell_integration: OSC 133 semantic zones\n"
		"\t * YAML keys: mark_prompts, show_exit_code, error_color\n"
		"\t */\n"
	},
	{
		"hyperlinks",
		"OSC 8 explicit hyperlinks with click-to-open",
		"  hyperlinks:\n"
		"    enabled: true\n"
		"    opener: xdg-open\n"
		"    modifier: Ctrl\n"
		"    underline_hover: true\n"
		"\n",
		"\t/*\n"
		"\t * hyperlinks: OSC 8 explicit hyperlinks\n"
		"\t * YAML keys: opener, modifier, underline_hover\n"
		"\t */\n"
	},
	{
		"search",
		"Interactive scrollback text search with highlighting",
		"  search:\n"
		"    enabled: true\n"
		"    highlight_color: \"#ffff00\"\n"
		"    highlight_alpha: 100\n"
		"    current_color: \"#ff8800\"\n"
		"    current_alpha: 150\n"
		"    match_case: false\n"
		"    regex: false\n"
		"\n",
		"\t/*\n"
		"\t * search: interactive scrollback text search\n"
		"\t * YAML keys: highlight_color, highlight_alpha,\n"
		"\t *            current_color, current_alpha,\n"
		"\t *            match_case, regex\n"
		"\t */\n"
	},
	{
		"sixel",
		"DEC Sixel graphics protocol for inline images",
		"  sixel:\n"
		"    enabled: true\n"
		"    max_width: 4096\n"
		"    max_height: 4096\n"
		"    max_colors: 1024\n"
		"    max_total_ram_mb: 128\n"
		"    max_placements: 256\n"
		"\n",
		"\t/*\n"
		"\t * sixel: DEC Sixel graphics protocol\n"
		"\t * YAML keys: max_width, max_height, max_colors,\n"
		"\t *            max_total_ram_mb, max_placements\n"
		"\t */\n"
	},
	{
		"ligatures",
		"HarfBuzz font ligature rendering for programming fonts",
		"  ligatures:\n"
		"    enabled: true\n"
		"    features:\n"
		"      - \"calt\"\n"
		"      - \"liga\"\n"
		"    cache_size: 4096\n"
		"\n",
		"\t/*\n"
		"\t * ligatures: HarfBuzz font ligature rendering\n"
		"\t * YAML keys: features (list), cache_size\n"
		"\t */\n"
	},
	{
		"program_resume",
		"Resume reported programs after a restart (OSC 7577)",
		"  program_resume:\n"
		"    enabled: false\n"
		"    policy: confirm\n"
		"    allow: []\n"
		"    allow_root: false\n"
		"\n",
		"\t/*\n"
		"\t * program_resume: OSC 7577 program resume\n"
		"\t * YAML keys: policy (confirm, allow, auto), allow,\n"
		"\t *            allow_root\n"
		"\t */\n"
	},
	{
		"progress",
		"Window-title progress via OSC 9;4",
		"  progress:\n"
		"    enabled: false\n"
		"\n",
		"\t/*\n"
		"\t * progress: ConEmu OSC 9;4 progress in the window title\n"
		"\t * YAML keys: enabled\n"
		"\t */\n"
	},
	{
		"osc7",
		"Shell working directory via OSC 7",
		"  osc7:\n"
		"    enabled: false\n"
		"\n",
		"\t/*\n"
		"\t * osc7: shell file:// directory (OSC 7)\n"
		"\t * YAML keys: enabled\n"
		"\t */\n"
	},
	{ NULL, NULL, NULL, NULL }
};

/* ===== Application state ===== */

static GMainLoop *main_loop = NULL;
static GstTerminal *terminal = NULL;
static GstSelection *selection = NULL;
static GstPty *pty = NULL;
static GstWindow *window = NULL;
static GstControlServer *control_server = NULL;
static GstRenderer *renderer = NULL;
static GstBackendType backend = GST_BACKEND_X11;

/* Physical presses forwarded to the child, used to filter shortcut releases. */
static GHashTable *forwarded_keys = NULL;
static gboolean input_stopped = FALSE;

/* X11-specific state (only valid when backend == GST_BACKEND_X11) */
static GstFontCache *font_cache = NULL;

#ifdef GST_HAVE_WAYLAND
/* Wayland-specific state (only valid when backend == GST_BACKEND_WAYLAND) */
static GstCairoFontCache *cairo_font_cache = NULL;

/* Modules may change terminal modes during activation, before IME wiring. */
static gboolean text_input_ready = FALSE;
#endif

#ifdef GST_HAVE_LRG_BACKEND
/* LRG-specific state (only valid when backend == GST_BACKEND_LRG) */
static GstGrlFontCache *grl_font_cache = NULL;
#endif

/* Window mode flags (shared between backends) */
static GstWinMode win_mode = GST_WIN_MODE_NUMLOCK;

/* Draw timing state */
static guint draw_timeout_id = 0;
static gint64 draw_trigger_time = 0;
static gboolean drawing = FALSE;

/* Runtime config values (populated from GstConfig on startup) */
static guint cfg_border_px = 2;
static guint cfg_min_latency = 8;
static guint cfg_max_latency = 33;

/* Character cell dimensions (set during font loading) */
static gint cell_w = 0;
static gint cell_h = 0;

/* Mouse reporting deduplication: last reported cell coordinates */
static gint last_mouse_col = -1;
static gint last_mouse_row = -1;

/* ===== Helper functions ===== */

static gboolean
parse_geometry(
	const gchar *geometry,
	gint        *cols,
	gint        *rows
){
	gint c;
	gint r;
	gchar x;

	if (geometry == NULL) {
		return FALSE;
	}

	if (sscanf(geometry, "%d%c%d", &c, &x, &r) != 3) {
		return FALSE;
	}

	if (x != 'x' && x != 'X') {
		return FALSE;
	}

	if (c < 1 || c > GST_MAX_COLS || r < 1 || r > GST_MAX_ROWS) {
		return FALSE;
	}

	*cols = c;
	*rows = r;
	return TRUE;
}

/*
 * find_default_config:
 *
 * Search the XDG config path and system paths for config.yaml.
 * Returns the first path that exists, or NULL if none found.
 *
 * Search order:
 *  1. $XDG_CONFIG_HOME/gst/config.yaml (~/.config/gst/config.yaml)
 *  2. /etc/gst/config.yaml
 *  3. /usr/share/gst/config.yaml
 */
static gchar *
find_default_config(void)
{
	const gchar *xdg_config;
	g_autofree gchar *user_path = NULL;
	g_autofree gchar *sysconfdir_path = NULL;
	g_autofree gchar *datadir_path = NULL;

	/* XDG user config (~/.config/gst/config.yaml) */
	xdg_config = g_get_user_config_dir();
	if (xdg_config != NULL) {
		user_path = g_build_filename(xdg_config, "gst",
			"config.yaml", NULL);
		if (g_file_test(user_path, G_FILE_TEST_IS_REGULAR)) {
			return g_steal_pointer(&user_path);
		}
	}

	/* System config (compile-time SYSCONFDIR, e.g. /etc) */
	sysconfdir_path = g_build_filename(
		GST_SYSCONFDIR, "gst", "config.yaml", NULL);
	if (g_file_test(sysconfdir_path, G_FILE_TEST_IS_REGULAR)) {
		return g_steal_pointer(&sysconfdir_path);
	}

	/* Data directory (compile-time DATADIR, e.g. /usr/local/share) */
	datadir_path = g_build_filename(
		GST_DATADIR, "gst", "config.yaml", NULL);
	if (g_file_test(datadir_path, G_FILE_TEST_IS_REGULAR)) {
		return g_steal_pointer(&datadir_path);
	}

	/* Development fallback: data/ in source tree (cwd) */
	if (g_file_test("data/config.yaml", G_FILE_TEST_IS_REGULAR)) {
		return g_strdup("data/config.yaml");
	}

	return NULL;
}

/* ===== Config generation helpers ===== */

/**
 * find_builtin_module:
 * @name: module name to look up
 *
 * Searches the builtin_modules registry for a module by name.
 *
 * Returns: pointer to the entry, or %NULL if not found
 */
static const GstBuiltinModule *
find_builtin_module(const gchar *name)
{
	gint i;

	for (i = 0; builtin_modules[i].name != NULL; i++) {
		if (strcmp(builtin_modules[i].name, name) == 0)
			return &builtin_modules[i];
	}

	return NULL;
}

/**
 * parse_modules_list:
 * @input: comma or colon-separated module names
 * @out_count: (out) (nullable): number of non-empty entries
 *
 * Splits a module list string on both ',' and ':' separators,
 * trims whitespace from each entry.
 * Caller must free the returned array with g_strfreev().
 *
 * Returns: %NULL-terminated array of module name strings
 */
static gchar **
parse_modules_list(const gchar *input, gint *out_count)
{
	g_autofree gchar *normalized = NULL;
	gchar **parts;
	gint i;
	gint count;

	/* Normalize: replace colons with commas so we can split once */
	normalized = g_strdup(input);
	for (i = 0; normalized[i] != '\0'; i++) {
		if (normalized[i] == ':')
			normalized[i] = ',';
	}

	parts = g_strsplit(normalized, ",", -1);
	count = 0;

	/* Trim whitespace from each entry */
	for (i = 0; parts[i] != NULL; i++) {
		g_strstrip(parts[i]);
		if (parts[i][0] != '\0')
			count++;
	}

	if (out_count != NULL)
		*out_count = count;

	return parts;
}

/**
 * print_module_list:
 *
 * Prints all known built-in modules with a short description.
 * Used by the --list-modules CLI option.
 */
static void
print_module_list(void)
{
	gint i;

	g_print("Available gst modules:\n\n");
	g_print("  %-20s %s\n", "MODULE", "DESCRIPTION");
	g_print("  %-20s %s\n", "------", "-----------");

	for (i = 0; builtin_modules[i].name != NULL; i++) {
		g_print("  %-20s %s\n",
			builtin_modules[i].name,
			builtin_modules[i].description);
	}

	g_print("\nUse --modules MODULE1,MODULE2 with --generate-yaml-config\n"
		"or --generate-c-config to include specific modules.\n");
}

/**
 * generate_yaml_with_modules:
 * @modules_input: comma or colon-separated module names
 *
 * Prints the default YAML config with the modules: section
 * replaced by entries for only the specified modules (all enabled
 * with all options).
 */
static void
generate_yaml_with_modules(const gchar *modules_input)
{
	g_autofree gchar *base = NULL;
	gchar **mod_names;
	gchar *modules_pos;
	gint i;

	mod_names = parse_modules_list(modules_input, NULL);

	/* Print the base config up to the modules: section */
	base = g_strdup(default_yaml_config);
	modules_pos = strstr(base, "modules:\n");
	if (modules_pos != NULL)
		*modules_pos = '\0';

	g_print("%s", base);
	g_print("modules:\n");

	/* Emit each requested module's YAML snippet */
	for (i = 0; mod_names[i] != NULL; i++) {
		const GstBuiltinModule *bmod;

		if (mod_names[i][0] == '\0')
			continue;

		bmod = find_builtin_module(mod_names[i]);
		if (bmod != NULL) {
			g_print("%s", bmod->yaml_snippet);
		} else {
			g_printerr("warning: unknown module '%s'\n",
				mod_names[i]);
		}
	}

	g_strfreev(mod_names);
}

/**
 * generate_c_config_with_modules:
 * @modules_input: comma or colon-separated module names
 *
 * Prints the default C config with a modules section appended
 * that documents each requested module's config keys as comments.
 * Since module configuration is YAML-driven, the C config shows
 * the available keys as reference and notes that module options
 * should be set in the YAML config.
 */
static void
generate_c_config_with_modules(const gchar *modules_input)
{
	g_autofree gchar *base = NULL;
	gchar **mod_names;
	gchar *return_pos;
	gint i;

	mod_names = parse_modules_list(modules_input, NULL);

	/*
	 * Print the base config up to the final "return TRUE;"
	 * so we can insert module documentation before it.
	 */
	base = g_strdup(default_c_config);
	return_pos = strstr(base, "\t(void)config;\n\treturn TRUE;");
	if (return_pos != NULL)
		*return_pos = '\0';

	g_print("%s", base);

	/* Insert module documentation */
	g_print("\t/* --- Modules ---\n");
	g_print("\t *\n");
	g_print("\t * Module-specific options are configured via YAML.\n");
	g_print("\t * Use --generate-yaml-config --modules to generate\n");
	g_print("\t * the YAML config with module sections.\n");
	g_print("\t *\n");
	g_print("\t * From C, you can access the module manager:\n");
	g_print("\t *   GstModuleManager *mgr = "
		"gst_module_manager_get_default();\n");
	g_print("\t */\n");

	for (i = 0; mod_names[i] != NULL; i++) {
		const GstBuiltinModule *bmod;

		if (mod_names[i][0] == '\0')
			continue;

		bmod = find_builtin_module(mod_names[i]);
		if (bmod != NULL) {
			g_print("%s", bmod->c_snippet);
		} else {
			g_printerr("warning: unknown module '%s'\n",
				mod_names[i]);
		}
	}

	g_print("\n\t(void)config;\n\treturn TRUE;\n}\n");
	g_strfreev(mod_names);
}

/* ===== Coordinate conversion ===== */

/*
 * Convert pixel coordinates to terminal column/row,
 * accounting for border padding.
 */
static gint
pixel_to_col(gint px)
{
	gint cols;
	gint x;

	cols = gst_terminal_get_cols(terminal);
	x = (px - (gint)cfg_border_px) / cell_w;
	if (x < 0) x = 0;
	if (x >= cols) x = cols - 1;
	return x;
}

static gint
pixel_to_row(gint py)
{
	gint rows;
	gint y;

	rows = gst_terminal_get_rows(terminal);
	y = (py - (gint)cfg_border_px) / cell_h;
	if (y < 0) y = 0;
	if (y >= rows) y = rows - 1;
	return y;
}

/*
 * mouse_report:
 * @button: button code (0=left, 1=mid, 2=right, 3=release, 64=scrollup, 65=scrolldown)
 * @col: terminal column (0-based)
 * @row: terminal row (0-based)
 * @release: TRUE if this is a button release event
 * @motion: TRUE if this is a motion event
 * @state: keyboard modifier mask
 *
 * Encodes a mouse event as an escape sequence and writes
 * it to the PTY. Supports X10 classic encoding and SGR
 * extended encoding formats.
 */
static void
mouse_report(
	gint        button,
	gint        col,
	gint        row,
	gboolean    release,
	gboolean    motion,
	guint       state
){
	gchar buf[64];
	gssize len;

	len = gst_mouse_encode_report(buf, sizeof(buf),
		button, col, row, release, motion, state,
		gst_terminal_has_mode(terminal, GST_MODE_MOUSE_SGR));

	gst_pty_write(pty, buf, len);
}

/*
 * set_win_mode:
 * @mode: new window mode flags
 *
 * Sets the window mode flags on both the local state and
 * the backend-specific renderer.
 */
static void
set_win_mode(GstWinMode mode)
{
	win_mode = mode;

	if (backend == GST_BACKEND_X11) {
		gst_x11_renderer_set_win_mode(
			GST_X11_RENDERER(renderer), mode);
	}
#ifdef GST_HAVE_WAYLAND
	else if (backend == GST_BACKEND_WAYLAND) {
		gst_wayland_renderer_set_win_mode(
			GST_WAYLAND_RENDERER(renderer), mode);
	}
#endif
#ifdef GST_HAVE_LRG_BACKEND
	else if (backend == GST_BACKEND_LRG) {
		gst_lrg_renderer_set_win_mode(
			GST_LRG_RENDERER(renderer), mode);
	}
#endif
}

/*
 * detect_backend:
 *
 * Auto-detect the display backend based on environment.
 * CLI flags --x11 / --wayland override auto-detection.
 *
 * Returns: the detected GstBackendType
 */
static GstBackendType
detect_backend(void)
{
#ifdef GST_HAVE_LRG_BACKEND
	/* --lrg selects the libregnum backend with highest precedence. */
	if (opt_lrg_given) {
		return GST_BACKEND_LRG;
	}
#endif
#ifdef GST_HAVE_WAYLAND
	if (opt_wayland) {
		return GST_BACKEND_WAYLAND;
	}
#endif
	if (opt_x11) {
		return GST_BACKEND_X11;
	}
#ifdef GST_HAVE_WAYLAND
	if (g_getenv("WAYLAND_DISPLAY") != NULL) {
		return GST_BACKEND_WAYLAND;
	}
#endif
	return GST_BACKEND_X11;
}

/**
 * sync_text_input:
 *
 * Applies the terminal/local-input policy before enabling Wayland IME.
 * All cursor geometry remains in logical surface coordinates.
 */
static void
sync_text_input(void)
{
#ifdef GST_HAVE_WAYLAND
	if (backend == GST_BACKEND_WAYLAND && window != NULL && pty != NULL) {
		const GstCursor *cursor = gst_terminal_get_cursor(terminal);
		gst_wayland_window_set_text_cursor(GST_WAYLAND_WINDOW(window),
			(gint)cfg_border_px + cursor->x * cell_w,
			(gint)cfg_border_px + cursor->y * cell_h, cell_w, cell_h);
		gst_wayland_window_set_text_input_enabled(GST_WAYLAND_WINDOW(window),
			text_input_ready && !input_stopped && !gst_terminal_has_mode(terminal, GST_MODE_KBDLOCK) &&
			!gst_module_manager_has_local_input(gst_module_manager_get_default()));
	}
#endif
}

/* ===== Draw scheduling ===== */

/*
 * schedule_draw:
 *
 * Called when there is new content to render.
 * Implements adaptive latency: waits up to minlatency
 * for more data, draws immediately after maxlatency.
 */
static gboolean
do_draw(gpointer user_data)
{
	draw_timeout_id = 0;
	drawing = FALSE;

	if (!(win_mode & GST_WIN_MODE_VISIBLE)) {
		return G_SOURCE_REMOVE;
	}

#ifdef GST_HAVE_LRG_BACKEND
	/* The LRG backend redraws every frame from its own 16ms render-loop
	 * tick (raylib is immediate-mode and must poll+present continuously),
	 * so event-driven draws here would double-bracket the frame. */
	if (backend == GST_BACKEND_LRG) {
		return G_SOURCE_REMOVE;
	}
#endif

	if (!gst_renderer_start_draw(renderer)) {
		return G_SOURCE_REMOVE;
	}

	gst_renderer_render(renderer);
	gst_renderer_finish_draw(renderer);

	return G_SOURCE_REMOVE;
}

static void
schedule_draw(void)
{
	gint64 now;
	gint64 elapsed;
	guint delay;

	now = g_get_monotonic_time();

	if (!drawing) {
		draw_trigger_time = now;
		drawing = TRUE;
	}

	elapsed = (now - draw_trigger_time) / 1000; /* to ms */

	if (elapsed >= (gint64)cfg_max_latency) {
		/* Max latency exceeded: draw immediately */
		if (draw_timeout_id != 0) {
			g_source_remove(draw_timeout_id);
			draw_timeout_id = 0;
		}
		do_draw(NULL);
		return;
	}

	/* Schedule draw at minlatency, adapting to remaining budget */
	delay = (guint)((gint64)cfg_max_latency - elapsed);
	if (delay > cfg_min_latency) {
		delay = cfg_min_latency;
	}

	if (draw_timeout_id == 0) {
		draw_timeout_id = g_timeout_add(delay, do_draw, NULL);
	}
}

/**
 * apply_geometry:
 * @width: current content width in logical pixels
 * @height: current content height in logical pixels
 *
 * Refresh the terminal, renderer metrics, and PTY together, even when
 * only the font size changed. Always schedule a repaint of the new grid.
 */
static void
apply_geometry(
	guint width,
	guint height
){
	gint cols;
	gint rows;

	cols = ((gint)width - 2 * (gint)cfg_border_px) / cell_w;
	rows = ((gint)height - 2 * (gint)cfg_border_px) / cell_h;

	if (cols < 1) cols = 1;
	if (rows < 1) rows = 1;

	gst_terminal_resize(terminal, cols, rows);
	gst_renderer_resize(renderer, width, height);
	gst_pty_resize(pty, cols, rows);

	schedule_draw();
}

/*
 * zoom:
 * @action: GST_ACTION_ZOOM_IN, GST_ACTION_ZOOM_OUT, or GST_ACTION_ZOOM_RESET
 *
 * Adjusts the font size by +/- 1px (or resets to default),
 * reloads the font cache, updates cell dimensions, and
 * reapplies the grid within the current Wayland content size. Other
 * backends request a window resize to preserve columns and rows.
 */
static void
zoom(GstAction action)
{
	gdouble cur_size;
	gdouble def_size;
	gdouble new_size;
	const gchar *fontstr;
	gint cols;
	gint rows;
	gint new_w;
	gint new_h;

	/* Get current and default font sizes from the active font cache */
	if (backend == GST_BACKEND_X11) {
		cur_size = gst_font_cache_get_font_size(font_cache);
		def_size = gst_font_cache_get_default_font_size(font_cache);
		fontstr = gst_font_cache_get_used_font(font_cache);
	}
#ifdef GST_HAVE_WAYLAND
	else if (backend == GST_BACKEND_WAYLAND) {
		cur_size = gst_cairo_font_cache_get_font_size(cairo_font_cache);
		def_size = gst_cairo_font_cache_get_default_font_size(cairo_font_cache);
		fontstr = gst_cairo_font_cache_get_used_font(cairo_font_cache);
	}
#endif
#ifdef GST_HAVE_LRG_BACKEND
	else if (backend == GST_BACKEND_LRG) {
		cur_size = gst_grl_font_cache_get_font_size(grl_font_cache);
		def_size = gst_grl_font_cache_get_default_font_size(grl_font_cache);
		fontstr = gst_grl_font_cache_get_used_font(grl_font_cache);
	}
#endif
	else {
		return;
	}

	/* Calculate the new font size */
	switch (action) {
	case GST_ACTION_ZOOM_IN:
		new_size = cur_size + 1.0;
		break;
	case GST_ACTION_ZOOM_OUT:
		new_size = cur_size - 1.0;
		if (new_size < 1.0) new_size = 1.0;
		break;
	case GST_ACTION_ZOOM_RESET:
		new_size = def_size;
		break;
	default:
		return;
	}

	/* No change needed */
	if (new_size == cur_size) {
		return;
	}

	/* Reload fonts at the new size */
	if (backend == GST_BACKEND_X11) {
		GstX11Window *x11_win;
		Display *display;
		gint screen;

		x11_win = GST_X11_WINDOW(window);
		display = gst_x11_window_get_display(x11_win);
		screen = gst_x11_window_get_screen(x11_win);

		gst_font_cache_unload_fonts(font_cache);
		if (!gst_font_cache_load_fonts(font_cache, display, screen,
			fontstr, new_size))
		{
			/* Reload at old size as fallback */
			gst_font_cache_load_fonts(font_cache, display, screen,
				fontstr, cur_size);
			return;
		}

		cell_w = gst_font_cache_get_char_width(font_cache);
		cell_h = gst_font_cache_get_char_height(font_cache);
	}
#ifdef GST_HAVE_WAYLAND
	else if (backend == GST_BACKEND_WAYLAND) {
		gst_cairo_font_cache_unload_fonts(cairo_font_cache);
		if (!gst_cairo_font_cache_load_fonts(cairo_font_cache,
			fontstr, new_size))
		{
			/* Reload at old size as fallback */
			gst_cairo_font_cache_load_fonts(cairo_font_cache,
				fontstr, cur_size);
			return;
		}

		cell_w = gst_cairo_font_cache_get_char_width(cairo_font_cache);
		cell_h = gst_cairo_font_cache_get_char_height(cairo_font_cache);
	}
#endif
#ifdef GST_HAVE_LRG_BACKEND
	else if (backend == GST_BACKEND_LRG) {
		gst_grl_font_cache_unload_fonts(grl_font_cache);
		if (!gst_grl_font_cache_load_fonts(grl_font_cache,
			fontstr, new_size))
		{
			/* Reload at old size as fallback */
			gst_grl_font_cache_load_fonts(grl_font_cache,
				fontstr, cur_size);
			return;
		}

		cell_w = gst_grl_font_cache_get_char_width(grl_font_cache);
		cell_h = gst_grl_font_cache_get_char_height(grl_font_cache);
	}
#endif

	/*
	 * Reload spare fonts: zoom clears the ring cache when unloading
	 * fonts, so spare fonts from the font2 module need reloading.
	 */
	{
		GstConfig *zoom_cfg;
		const gchar *const *fallbacks;

		zoom_cfg = gst_config_get_default();
		fallbacks = gst_config_get_font_fallbacks(zoom_cfg);
		if (fallbacks != NULL && fallbacks[0] != NULL)
		{
			if (backend == GST_BACKEND_X11) {
				gst_font_cache_load_spare_fonts(font_cache,
					fallbacks);
			}
#ifdef GST_HAVE_WAYLAND
			else if (backend == GST_BACKEND_WAYLAND) {
				gst_cairo_font_cache_load_spare_fonts(
					cairo_font_cache, fallbacks);
			}
#endif
		}
	}

#ifdef GST_HAVE_WAYLAND
	if (backend == GST_BACKEND_WAYLAND) {
		/* The compositor owns the content size. A local resize request
		 * neither changes a tiled window nor produces a configure event.
		 * Use the backend's actual logical size, not base properties or
		 * a requested size, and propagate font metrics synchronously. */
		gst_wayland_window_get_logical_size(GST_WAYLAND_WINDOW(window),
			&new_w, &new_h);
		apply_geometry((guint)new_w, (guint)new_h);
		return;
	}
#endif

	/* Resize window to maintain same cols/rows */
	cols = gst_terminal_get_cols(terminal);
	rows = gst_terminal_get_rows(terminal);
	new_w = cols * cell_w + 2 * (gint)cfg_border_px;
	new_h = rows * cell_h + 2 * (gint)cfg_border_px;

	/* Update WM size hints and request resize */
	gst_window_set_wm_hints(window, cell_w, cell_h, (gint)cfg_border_px);
	gst_window_resize(window, (guint)new_w, (guint)new_h);
}

/* ===== Signal handlers ===== */

/*
 * PTY data-received: feed through terminal emulator and schedule redraw.
 */
static void
on_pty_data_received(
	GstPty      *pty_obj,
	gpointer    data,
	gulong      len,
	gpointer    user_data
){
	gst_terminal_write(terminal, (const gchar *)data, (gssize)len);
	sync_text_input();
	schedule_draw();
}

/*
 * Terminal response: forward DA/DSR/cursor report to child via PTY.
 */
static void
on_terminal_response(
	GstTerminal *term,
	const gchar *data,
	glong       len,
	gpointer    user_data
){
	gst_pty_write_no_echo(pty, data, (gssize)len);
}

/*
 * Terminal title-changed: update window title.
 */
static void
on_terminal_title_changed(
	GstTerminal *term,
	const gchar *title,
	gpointer    user_data
){
	gst_window_set_title(window, title);
}

/*
 * Terminal bell: dispatch to modules, then trigger bell.
 */
static void
on_terminal_bell(
	GstTerminal *term,
	gpointer    user_data
){
	GstModuleManager *mgr;

	mgr = gst_module_manager_get_default();
	gst_module_manager_dispatch_bell(mgr);

	/* Default bell behavior */
	gst_window_bell(window);
}

/*
 * Terminal escape string: dispatch to modules for APC/DCS/PM handling.
 * Modules like kittygfx intercept APC sequences here.
 */
static void
on_terminal_escape_string(
	GstTerminal *term,
	gchar        str_type,
	const gchar *buf,
	gulong       len,
	gpointer     user_data
){
	GstModuleManager *mgr;

	(void)user_data;

	g_debug("on_terminal_escape_string: type='%c' len=%lu",
		str_type, len);

	mgr = gst_module_manager_get_default();
	gst_module_manager_dispatch_escape_string(mgr, str_type, buf,
		(gsize)len, (gpointer)term);
}

/*
 * Child process exited: quit main loop.
 */
static void
on_child_exited(
	GstPty      *pty_obj,
	gint        status,
	gpointer    user_data
){
	input_stopped = TRUE;
	sync_text_input();
	if (main_loop != NULL) {
		g_main_loop_quit(main_loop);
	}
}

/*
 * run_action:
 * @action: a bound action
 * @user_data: unused
 *
 * Runs the core actions this binary owns: clipboard copy and paste,
 * primary paste, zoom and the shell-integration command output. Called
 * for key bindings and, as the module manager's action executor, for the
 * control socket's action.run. The scroll actions belong to the
 * scrollback module.
 *
 * Returns: %TRUE when @action was one of them
 */
static gboolean
run_action(
	GstAction action,
	gpointer  user_data
){
	GstModuleManager *mgr;
	GstConfig *config;

	(void)user_data;
	mgr = gst_module_manager_get_default();
	config = gst_config_get_default();

	switch (action) {
	case GST_ACTION_COPY_COMMAND_OUTPUT:
	case GST_ACTION_EXPORT_COMMAND_OUTPUT:
		{
			GstModule *module = gst_module_manager_get_module(mgr, "shell_integration");
			gboolean handled = FALSE;
			const gchar *signal_name = action == GST_ACTION_COPY_COMMAND_OUTPUT
				? "copy-command-output" : "export-command-output";

			if (module != NULL && gst_module_is_active(module) &&
			    g_signal_lookup(signal_name, G_OBJECT_TYPE(module)) != 0) {
				if (action == GST_ACTION_COPY_COMMAND_OUTPUT)
					g_signal_emit_by_name(module, signal_name, &handled);
				else
					g_signal_emit_by_name(module, signal_name,
						gst_config_get_editor(config), &handled);
			} else {
				g_printerr("gst: %s requires an active shell_integration module\n", signal_name);
			}
			if (!handled)
				g_printerr("gst: %s did not produce command output\n", signal_name);
			return handled;
		}
	case GST_ACTION_CLIPBOARD_COPY:
		{
			gchar *sel_text;

			sel_text = gst_selection_get_text(selection);
			if (sel_text != NULL) {
				gst_window_set_selection(window, sel_text, FALSE);
				gst_window_copy_to_clipboard(window);
				g_free(sel_text);
			}
		}
		return TRUE;
	case GST_ACTION_CLIPBOARD_PASTE:
		g_debug("keybind: clipboard paste requested");
		gst_window_paste_clipboard(window);
		return TRUE;
	case GST_ACTION_PASTE_PRIMARY:
		gst_window_paste_primary(window);
		return TRUE;
	case GST_ACTION_ZOOM_IN:
	case GST_ACTION_ZOOM_OUT:
	case GST_ACTION_ZOOM_RESET:
		zoom(action);
		return TRUE;
	default:
		return FALSE;
	}
}

/*
 * action_is_core:
 *
 * Whether run_action() owns @action; a key bound to one never reaches the
 * shell, whether or not the action produced anything.
 */
static gboolean
action_is_core(GstAction action)
{
	switch (action) {
	case GST_ACTION_COPY_COMMAND_OUTPUT:
	case GST_ACTION_EXPORT_COMMAND_OUTPUT:
	case GST_ACTION_CLIPBOARD_COPY:
	case GST_ACTION_CLIPBOARD_PASTE:
	case GST_ACTION_PASTE_PRIMARY:
	case GST_ACTION_ZOOM_IN:
	case GST_ACTION_ZOOM_OUT:
	case GST_ACTION_ZOOM_RESET:
		return TRUE;
	default:
		return FALSE;
	}
}

/*
 * Window key-press: let modules intercept, check shortcuts, then forward to PTY.
 */
static void
handle_key_press(
	GstWindow   *win,
	guint       keysym,
	guint       base_keysym,
	guint       keycode,
	guint       state,
	guint       event_type,
	const gchar *text,
	gint        len,
	gpointer    user_data
){
	GstModuleManager *mgr;
	GstConfig *config;
	GstAction action;
	gchar buf[64];
	gint out_len;

	/* Let modules intercept key events before built-in shortcuts */
	mgr = gst_module_manager_get_default();
	/* Search's keysym-only interface still accepts composed Unicode text. */
	if (keysym == NoSymbol && text != NULL && len > 0 &&
	    gst_module_manager_has_local_input(mgr) && g_utf8_validate(text, len, NULL)) {
		const gchar *p;
		for (p = text; p < text + len; p = g_utf8_next_char(p)) {
			gunichar uc = g_utf8_get_char(p);
			gst_module_manager_dispatch_key_event(mgr,
				uc <= 0xff ? (guint)uc : (0x01000000u | (guint)uc), keycode, state);
		}
		sync_text_input();
		schedule_draw();
		return;
	}
	if (gst_module_manager_dispatch_key_event_full(mgr, keysym, base_keysym, keycode, state))
	{
		sync_text_input();
		schedule_draw();
		return;
	}
	sync_text_input();

	/* Look up configured keybind action */
	config = gst_config_get_default();
	action = gst_keybind_lookup_event(gst_config_get_keybinds(config),
		keysym, base_keysym, state);

	if (action_is_core(action)) {
		run_action(action, NULL);
		return;
	}

	if (input_stopped || gst_terminal_has_mode(terminal, GST_MODE_KBDLOCK))
		return;
	/* A held local shortcut must not turn into child input when its modifiers
	 * change. Local repeat handlers above still get their normal events. */
	if (event_type == 2 && forwarded_keys != NULL &&
	    !g_hash_table_contains(forwarded_keys,
		GUINT_TO_POINTER(keycode != 0 ? keycode : (keysym | 0x80000000u))))
		return;

	/* Remember the original keysym even if modifiers change before release. */
	if (forwarded_keys != NULL && !g_hash_table_contains(forwarded_keys,
	    GUINT_TO_POINTER(keycode != 0 ? keycode : (keysym | 0x80000000u))))
		g_hash_table_insert(forwarded_keys,
			GUINT_TO_POINTER(keycode != 0 ? keycode : (keysym | 0x80000000u)),
			GUINT_TO_POINTER(keysym == NoSymbol ? 1 : base_keysym + 1));
	/* NoSymbol Compose text must not be swallowed by protocol encoding. */
	if (keysym != NoSymbol && gst_terminal_key_event(terminal, base_keysym,
		keycode, state, event_type, text)) {
		schedule_draw();
		return;
	}

	/*
	 * Key mapping table takes priority over XLookupString text.
	 * Keys like Backspace, Return, Tab, arrows, F-keys all have
	 * canonical escape sequences that must be sent regardless of
	 * what XLookupString returns (e.g., BS vs DEL for backspace).
	 */
	{
		gint esc_len;

		esc_len = gst_terminal_key_to_escape(
			terminal, keysym, state, buf, sizeof(buf));
		if (esc_len > 0) {
			gst_pty_write(pty, buf, (gssize)esc_len);
			return;
		}
	}

	/* Forward text to PTY (printable characters not in key table) */
	if (len > 0 && text != NULL) {
		out_len = len;

		/* Alt+key: send ESC prefix */
		if (len == 1 && (state & Mod1Mask)) {
			buf[0] = '\033';
			buf[1] = text[0];
			gst_pty_write(pty, buf, 2);
			return;
		}

		gst_pty_write(pty, text, (gssize)out_len);
	}
}

/**
 * on_key_press:
 * @win: window
 * @keysym: X11 keysym
 * @state: modifiers
 * @text: input text
 * @len: byte length
 * @user_data: unused
 *
 * Preserves callers of the original window signal through the extended path.
 */
static void
on_key_press(GstWindow *win, guint keysym, guint state,
	const gchar *text, gint len, gpointer user_data)
{
	handle_key_press(win, keysym, keysym, 0, state, 1, text, len, user_data);
	schedule_draw();
}

/**
 * on_key_event:
 * @win: window
 * @keysym: X11 keysym
 * @base_keysym: unshifted keysym
 * @keycode: physical key identifier
 * @state: modifiers
 * @event_type: press, repeat or release
 * @text: input text
 * @len: byte length
 * @user_data: unused
 *
 * Returns: TRUE; legacy fallback must not duplicate this dispatch
 */
static gboolean
on_key_event(GstWindow *win, guint keysym, guint base_keysym, guint keycode, guint state,
	guint event_type, const gchar *text, gint len, gpointer user_data)
{
	gpointer identity;
	gpointer stored;

	/* Direct signal emitters must obey the same contract as the window helper. */
	if (event_type < 1 || event_type > 3)
		return TRUE;
	if (forwarded_keys == NULL)
		forwarded_keys = g_hash_table_new(g_direct_hash, g_direct_equal);
	identity = GUINT_TO_POINTER(keycode != 0 ? keycode : (keysym | 0x80000000u));
	if (event_type == 3) {
		stored = g_hash_table_lookup(forwarded_keys, identity);
		if (stored != NULL && !input_stopped &&
		    !gst_terminal_has_mode(terminal, GST_MODE_KBDLOCK) &&
		    GPOINTER_TO_UINT(stored) != 1)
			gst_terminal_key_event(terminal, GPOINTER_TO_UINT(stored) - 1,
				keycode, state, 3, NULL);
		g_hash_table_remove(forwarded_keys, identity);
	} else {
		if (event_type == 1)
			g_hash_table_remove(forwarded_keys, identity);
		handle_key_press(win, keysym, base_keysym, keycode, state, event_type, text, len, user_data);
		schedule_draw();
	}
	return TRUE;
}

#ifdef GST_HAVE_WAYLAND
/**
 * on_text_commit:
 * @win: Wayland window
 * @text: committed UTF-8, never logged
 * @user_data: unused
 *
 * IME commits are text, not key events or bracketed paste transactions.
 */
static void
on_text_commit(GstWaylandWindow *win, const gchar *text, gpointer user_data)
{
	GstModuleManager *mgr = gst_module_manager_get_default();
	(void)win;
	(void)user_data;
	sync_text_input();
	if (input_stopped || gst_terminal_has_mode(terminal, GST_MODE_KBDLOCK) ||
	    gst_module_manager_has_local_input(mgr) || text == NULL || *text == '\0')
		return;
	/* Ordinary typed input resets history selection/viewport through modules. */
	if (gst_module_manager_dispatch_key_event(mgr, NoSymbol, 0, 0)) {
		sync_text_input();
		schedule_draw();
		return;
	}
	gst_pty_write(pty, text, (gssize)strlen(text));
	schedule_draw();
}
#endif

/**
 * on_mode_changed:
 * @term: terminal
 * @mode: changed mode
 * @enabled: new value
 * @user_data: unused
 *
 * Keyboard lock immediately revokes terminal IME ownership.
 */
static void
on_mode_changed(GstTerminal *term, GstTermMode mode, gboolean enabled, gpointer user_data)
{
	(void)term;
	(void)mode;
	(void)enabled;
	(void)user_data;
	sync_text_input();
}

/* Module lifecycle changes outside key dispatch must also update IME policy. */
static void
on_local_input_changed(GstModuleManager *manager, gpointer user_data)
{
	(void)manager;
	(void)user_data;
	sync_text_input();
	schedule_draw();
}

/*
 * Diagnostic: when the GST_MOUSE_DEBUG env var is set, log every mouse
 * event, the pixel->cell mapping, and which path it takes (app reporting
 * vs. local selection). Cheap to leave in; the check is cached.
 */
static gboolean
mouse_debug_on(void)
{
	static gint cached = -1;

	if (cached < 0) {
		cached = (g_getenv("GST_MOUSE_DEBUG") != NULL) ? 1 : 0;
	}
	return cached != 0;
}

/*
 * Diagnostic: name of the active mouse tracking mode. MANY (1003) is the
 * "any-event" mode where hover motion is reported to the app.
 */
static const gchar *
mouse_track_mode_name(void)
{
	if (gst_terminal_has_mode(terminal, GST_MODE_MOUSE_MANY))   return "MANY";
	if (gst_terminal_has_mode(terminal, GST_MODE_MOUSE_MOTION)) return "MOTION";
	if (gst_terminal_has_mode(terminal, GST_MODE_MOUSE_BTN))    return "BTN";
	if (gst_terminal_has_mode(terminal, GST_MODE_MOUSE_X10))    return "X10";
	return "off";
}

/*
 * Window button-press: handle selection or mouse reporting.
 */
static void
on_button_press(
	GstWindow   *win,
	guint       button,
	guint       state,
	gint        px,
	gint        py,
	gulong      time,
	gpointer    user_data
){
	gint col;
	gint row;

	col = pixel_to_col(px);
	row = pixel_to_row(py);

	if (mouse_debug_on()) {
		g_printerr("[mouse] PRESS   btn=%u state=0x%x px=%d py=%d -> "
			"col=%d row=%d | mouse_mode=%d track=%s sgr=%d "
			"force_mod=%d cell=%dx%d\n",
			button, state, px, py, col, row,
			IS_MOUSE_MODE(terminal) ? 1 : 0,
			mouse_track_mode_name(),
			gst_terminal_has_mode(terminal, GST_MODE_MOUSE_SGR) ? 1 : 0,
			(state & GST_FORCE_MOUSE_MOD) ? 1 : 0,
			cell_w, cell_h);
	}

	/* If mouse reporting is enabled, send to app */
	if (IS_MOUSE_MODE(terminal) && !(state & GST_FORCE_MOUSE_MOD)) {
		gint btn;

		/* Map X11 button numbers to protocol button codes */
		switch (button) {
		case Button1: btn = 0;  break;
		case Button2: btn = 1;  break;
		case Button3: btn = 2;  break;
		case Button4: btn = 64; break; /* scroll up */
		case Button5: btn = 65; break; /* scroll down */
		default:      return;
		}

		/*
		 * Seed motion dedup with the press cell so sub-cell pointer
		 * jitter while the button is held is not reported as a drag.
		 * Without this, a plain click in a mouse-reporting app (e.g.
		 * tmux with mouse on) is seen as a drag and starts a selection
		 * instead of just clicking the cell.
		 */
		last_mouse_col = col;
		last_mouse_row = row;

		mouse_report(btn, col, row, FALSE, FALSE, state);
		return;
	}

	/* Dispatch to modules (scrollback handles Button4/5 here) */
	if (gst_module_manager_dispatch_mouse_event(
		gst_module_manager_get_default(), button, state, col, row))
	{
		schedule_draw();
		return;
	}

	/* Left button starts selection */
	if (button == Button1) {
		gst_selection_start(selection, col, row, GST_SELECTION_SNAP_NONE);
		gst_terminal_mark_dirty(terminal, -1);
		schedule_draw();
	}

	/* Middle button pastes primary */
	if (button == Button2) {
		gst_window_paste_primary(window);
	}
}

/*
 * Window button-release: finalize selection.
 */
static void
on_button_release(
	GstWindow   *win,
	guint       button,
	guint       state,
	gint        px,
	gint        py,
	gulong      time,
	gpointer    user_data
){
	gint col;
	gint row;
	gchar *sel_text;

	if (mouse_debug_on()) {
		g_printerr("[mouse] RELEASE btn=%u state=0x%x px=%d py=%d -> "
			"col=%d row=%d | mouse_mode=%d\n",
			button, state, px, py,
			pixel_to_col(px), pixel_to_row(py),
			IS_MOUSE_MODE(terminal) ? 1 : 0);
	}

	if (IS_MOUSE_MODE(terminal) && !(state & GST_FORCE_MOUSE_MOD)) {
		gint btn;

		col = pixel_to_col(px);
		row = pixel_to_row(py);

		/* X10 mode does not report release events */
		if (gst_terminal_has_mode(terminal, GST_MODE_MOUSE_X10)) {
			return;
		}

		/* Map X11 button numbers to protocol button codes */
		switch (button) {
		case Button1: btn = 0; break;
		case Button2: btn = 1; break;
		case Button3: btn = 2; break;
		default:      return;
		}

		/* Seed motion dedup with the release cell (see on_button_press) */
		last_mouse_col = col;
		last_mouse_row = row;

		/*
		 * SGR mode preserves the actual button in release.
		 * Classic mode sends button=3 (generic release).
		 */
		if (!gst_terminal_has_mode(terminal, GST_MODE_MOUSE_SGR)) {
			btn = 3;
		}

		mouse_report(btn, col, row, TRUE, FALSE, state);
		return;
	}

	col = pixel_to_col(px);
	row = pixel_to_row(py);

	if (button == Button1) {
		gst_selection_extend(selection, col, row,
			GST_SELECTION_TYPE_REGULAR, TRUE);

		/* Set primary selection and notify modules */
		sel_text = gst_selection_get_text(selection);
		if (sel_text != NULL) {
			gst_window_set_selection(window, sel_text, FALSE);
			gst_module_manager_dispatch_selection_done(
				gst_module_manager_get_default(),
				sel_text, (gint)strlen(sel_text));
			g_free(sel_text);
		}
		gst_terminal_mark_dirty(terminal, -1);
		schedule_draw();
	}
}

/*
 * Window motion-notify: extend selection.
 */
static void
on_motion_notify(
	GstWindow   *win,
	guint       state,
	gint        px,
	gint        py,
	gpointer    user_data
){
	gint col;
	gint row;

	if (mouse_debug_on()) {
		g_printerr("[mouse] MOTION  state=0x%x px=%d py=%d -> "
			"col=%d row=%d | mouse_mode=%d last=(%d,%d)\n",
			state, px, py,
			pixel_to_col(px), pixel_to_row(py),
			IS_MOUSE_MODE(terminal) ? 1 : 0,
			last_mouse_col, last_mouse_row);
	}

	if (IS_MOUSE_MODE(terminal) && !(state & GST_FORCE_MOUSE_MOD)) {
		gint btn;

		col = pixel_to_col(px);
		row = pixel_to_row(py);

		/* Deduplicate: skip if same cell as last report */
		if (col == last_mouse_col && row == last_mouse_row) {
			return;
		}
		last_mouse_col = col;
		last_mouse_row = row;

		/*
		 * GST_MODE_MOUSE_MANY (1003): report all motion.
		 * GST_MODE_MOUSE_BTN (1002) / GST_MODE_MOUSE_MOTION:
		 *   only report motion while a button is held.
		 */
		if (!gst_terminal_has_mode(terminal, GST_MODE_MOUSE_MANY)) {
			if (!(state & (Button1Mask | Button2Mask | Button3Mask))) {
				return;
			}
		}

		/*
		 * Determine held button for the motion report. With no button
		 * held (hover, only reported in any-event mode), use code 3
		 * ("no button") so it encodes as motion 35, not a left drag (32).
		 */
		if (state & Button1Mask)      btn = 0;
		else if (state & Button2Mask) btn = 1;
		else if (state & Button3Mask) btn = 2;
		else                          btn = 3;

		if (mouse_debug_on()) {
			g_printerr("[mouse]  -> REPORT DRAG to app: btn=%d col=%d "
				"row=%d\n", btn, col, row);
		}

		mouse_report(btn, col, row, FALSE, TRUE, state);
		return;
	}

	col = pixel_to_col(px);
	row = pixel_to_row(py);

	if (mouse_debug_on()) {
		g_printerr("[mouse]  -> LOCAL selection extend: col=%d row=%d\n",
			col, row);
	}

	gst_selection_extend(selection, col, row,
		GST_SELECTION_TYPE_REGULAR, FALSE);
	gst_terminal_mark_dirty(terminal, -1);
	schedule_draw();
}

/*
 * Window focus-change: update renderer mode, send focus escapes.
 */
static void
on_focus_change(
	GstWindow   *win,
	gboolean    focused,
	gpointer    user_data
){
	GstWinMode wm;

	wm = win_mode;
	if (focused) {
		wm |= GST_WIN_MODE_FOCUSED;
	} else {
		wm &= ~GST_WIN_MODE_FOCUSED;
		if (forwarded_keys != NULL)
			g_hash_table_remove_all(forwarded_keys);
	}
	set_win_mode(wm);

	/* Send focus escape sequences if enabled */
	if (gst_terminal_has_mode(terminal, GST_MODE_FOCUS)) {
		if (focused) {
			gst_pty_write(pty, "\033[I", 3);
		} else {
			gst_pty_write(pty, "\033[O", 3);
		}
	}

	schedule_draw();
}

/*
 * Window configure: resize terminal, renderer, and PTY.
 */
static void
on_configure(
	GstWindow   *win,
	guint       width,
	guint       height,
	gpointer    user_data
){
	apply_geometry(width, height);
}

/*
 * Window expose: mark all lines dirty and redraw.
 */
static void
on_expose(
	GstWindow   *win,
	gpointer    user_data
){
	gint rows;
	gint y;

	rows = gst_terminal_get_rows(terminal);
	for (y = 0; y < rows; y++) {
		gst_terminal_mark_dirty(terminal, y);
	}

	schedule_draw();
}

/*
 * Window visibility: update renderer win_mode.
 */
static void
on_visibility(
	GstWindow   *win,
	gboolean    visible,
	gpointer    user_data
){
	GstWinMode wm;

	wm = win_mode;
	if (visible) {
		wm |= GST_WIN_MODE_VISIBLE;
	} else {
		wm &= ~GST_WIN_MODE_VISIBLE;
	}
	set_win_mode(wm);
}

/*
 * Window close-request: quit main loop.
 */
static void
on_close_request(
	GstWindow   *win,
	gpointer    user_data
){
	input_stopped = TRUE;
	sync_text_input();
	if (main_loop != NULL) {
		g_main_loop_quit(main_loop);
	}
}

/*
 * Window selection-notify: paste data to PTY.
 */
static void
on_selection_notify(
	GstWindow   *win,
	const gchar *data,
	gint        len,
	gpointer    user_data
){
	if (input_stopped || gst_terminal_has_mode(terminal, GST_MODE_KBDLOCK) ||
	    gst_module_manager_has_local_input(gst_module_manager_get_default()))
		return;
	if (data == NULL || len <= 0) {
		g_debug("on_selection_notify: no data (data=%p len=%d)",
			(void *)data, len);
		return;
	}

	g_debug("on_selection_notify: pasting %d bytes, bracketed=%d",
		len, gst_terminal_has_mode(terminal, GST_MODE_BRCKTPASTE));

	if (gst_terminal_has_mode(terminal, GST_MODE_BRCKTPASTE)) {
		/*
		 * Combine bracketed paste markers and data into a single
		 * write. Three separate writes can fragment through SSH,
		 * causing remote tmux to misparse the bracketed paste
		 * (the end marker arrives in a separate TCP segment).
		 */
		gchar *buf;
		gssize total;

		total = 6 + (gssize)len + 6;
		buf = g_malloc(total);
		memcpy(buf, "\033[200~", 6);
		memcpy(buf + 6, data, len);
		memcpy(buf + 6 + len, "\033[201~", 6);
		gst_pty_write(pty, buf, total);
		g_free(buf);
	} else {
		gst_pty_write(pty, data, (gssize)len);
	}
}

/*
 * SIGTERM/SIGINT handler: clean shutdown.
 */
static gboolean
on_sigterm(gpointer user_data)
{
	input_stopped = TRUE;
	sync_text_input();
	if (main_loop != NULL) {
		g_main_loop_quit(main_loop);
	}

	return G_SOURCE_REMOVE;
}

/* ===== Backend initialization ===== */

/*
 * init_x11_backend:
 * @cols: terminal columns
 * @rows: terminal rows
 * @fontstr: font specification
 * @config: configuration object
 *
 * Initializes X11 backend: loads fonts, creates window and renderer.
 *
 * Returns: TRUE on success
 */
static gboolean
init_x11_backend(
	gint            cols,
	gint            rows,
	const gchar     *fontstr,
	GstConfig       *config
){
	gulong embed_id;
	Display *display;
	Display *tmp_dpy;
	Window xid;
	Visual *visual;
	Colormap colormap;
	gint screen;
	GstX11Window *x11_win;
	GstX11Renderer *x11_renderer;

	/* Initialize fontconfig */
	if (!FcInit()) {
		g_printerr("Could not initialize fontconfig\n");
		return FALSE;
	}

	font_cache = gst_font_cache_new();

	/*
	 * Bootstrap: open temp display for font metrics.
	 *
	 * It stays open until the window has opened its own display. Closed
	 * first, the allocator can hand the window's Display the very same
	 * address (FreeBSD's jemalloc does), and per-display state Xft and
	 * Xrender look up by that pointer is then found stale: the first
	 * request on the new display went out with extension opcode 0
	 * (BadRequest, major opcode 0).
	 */
	{
		gint tmp_screen;

		tmp_dpy = XOpenDisplay(NULL);
		if (tmp_dpy == NULL) {
			g_printerr("Cannot open X11 display\n");
			g_object_unref(font_cache);
			font_cache = NULL;
			return FALSE;
		}
		tmp_screen = XDefaultScreen(tmp_dpy);

		if (!gst_font_cache_load_fonts(font_cache, tmp_dpy,
			tmp_screen, fontstr, 0))
		{
			g_printerr("Cannot load font: %s\n", fontstr);
			XCloseDisplay(tmp_dpy);
			g_object_unref(font_cache);
			font_cache = NULL;
			return FALSE;
		}

		cell_w = gst_font_cache_get_char_width(font_cache);
		cell_h = gst_font_cache_get_char_height(font_cache);

		gst_font_cache_unload_fonts(font_cache);
	}

	/* Create X11 window */
	embed_id = 0;
	if (opt_windowid != NULL) {
		embed_id = strtoul(opt_windowid, NULL, 0);
	}

	x11_win = gst_x11_window_new(cols, rows, cell_w, cell_h,
		(gint)cfg_border_px, embed_id);
	XCloseDisplay(tmp_dpy);
	tmp_dpy = NULL;
	if (x11_win == NULL) {
		g_printerr("Cannot create X11 window\n");
		g_object_unref(font_cache);
		font_cache = NULL;
		return FALSE;
	}
	window = GST_WINDOW(x11_win);

	/* Reload fonts on window's display */
	display = gst_x11_window_get_display(x11_win);
	screen = gst_x11_window_get_screen(x11_win);

	if (!gst_font_cache_load_fonts(font_cache, display, screen, fontstr, 0)) {
		g_printerr("Cannot load font on window display: %s\n", fontstr);
		g_object_unref(window);
		window = NULL;
		g_object_unref(font_cache);
		font_cache = NULL;
		return FALSE;
	}

	cell_w = gst_font_cache_get_char_width(font_cache);
	cell_h = gst_font_cache_get_char_height(font_cache);

	/* Show window and set WM hints */
	gst_window_set_wm_hints(window, cell_w, cell_h, (gint)cfg_border_px);
	gst_window_show(window);

	/* Create X11 renderer */
	xid = gst_x11_window_get_xid(x11_win);
	visual = gst_x11_window_get_visual(x11_win);
	colormap = gst_x11_window_get_colormap(x11_win);

	x11_renderer = gst_x11_renderer_new(
		terminal, display, xid, visual, colormap,
		screen, gst_x11_window_get_depth(x11_win),
		x11_win, font_cache, (gint)cfg_border_px);
	renderer = GST_RENDERER(x11_renderer);

	/* Load colors from config */
	if (!gst_x11_renderer_load_colors(x11_renderer, config)) {
		g_printerr("Cannot load colors\n");
	}

	/* Set initial win_mode */
	set_win_mode(GST_WIN_MODE_VISIBLE | GST_WIN_MODE_FOCUSED
		| GST_WIN_MODE_NUMLOCK);

	return TRUE;
}

#ifdef GST_HAVE_WAYLAND
/*
 * init_wayland_backend:
 * @cols: terminal columns
 * @rows: terminal rows
 * @fontstr: font specification
 * @config: configuration object
 *
 * Initializes Wayland backend: loads fonts via Cairo,
 * creates Wayland window and renderer.
 *
 * Returns: TRUE on success
 */
static gboolean
init_wayland_backend(
	gint            cols,
	gint            rows,
	const gchar     *fontstr,
	GstConfig       *config
){
	GstWaylandWindow *wl_win;
	GstWaylandRenderer *wl_renderer;

	/* Initialize fontconfig */
	if (!FcInit()) {
		g_printerr("Could not initialize fontconfig\n");
		return FALSE;
	}

	/* Load fonts via Cairo font cache (no Display needed) */
	cairo_font_cache = gst_cairo_font_cache_new();

	if (!gst_cairo_font_cache_load_fonts(cairo_font_cache, fontstr, 0)) {
		g_printerr("Cannot load font: %s\n", fontstr);
		g_object_unref(cairo_font_cache);
		cairo_font_cache = NULL;
		return FALSE;
	}

	cell_w = gst_cairo_font_cache_get_char_width(cairo_font_cache);
	cell_h = gst_cairo_font_cache_get_char_height(cairo_font_cache);

	/* Create Wayland window */
	wl_win = gst_wayland_window_new(cols, rows, cell_w, cell_h,
		(gint)cfg_border_px);
	if (wl_win == NULL) {
		g_printerr("Cannot create Wayland window\n");
		g_object_unref(cairo_font_cache);
		cairo_font_cache = NULL;
		return FALSE;
	}
	window = GST_WINDOW(wl_win);

	/* Show window and set WM hints */
	gst_window_set_wm_hints(window, cell_w, cell_h, (gint)cfg_border_px);
	gst_window_show(window);

	/* Create Wayland renderer (extracts display/surface/shm internally) */
	wl_renderer = gst_wayland_renderer_new(
		terminal, wl_win,
		cairo_font_cache, (gint)cfg_border_px);
	renderer = GST_RENDERER(wl_renderer);

	/* Load colors from config */
	if (!gst_wayland_renderer_load_colors(wl_renderer, config)) {
		g_printerr("Cannot load colors\n");
	}

	/* Set initial win_mode */
	set_win_mode(GST_WIN_MODE_VISIBLE | GST_WIN_MODE_FOCUSED
		| GST_WIN_MODE_NUMLOCK);

	return TRUE;
}
#endif /* GST_HAVE_WAYLAND */

#ifdef GST_HAVE_LRG_BACKEND
/*
 * init_lrg_backend:
 * @cols: terminal columns
 * @rows: terminal rows
 * @fontstr: font specification
 * @config: configuration object
 *
 * Initializes the libregnum/LRG backend. Unlike X11/Wayland (which measure
 * the font before creating the window), raylib fonts need an active GL
 * context, so the window is created first, then fonts are loaded and the
 * window is resized precisely to the grid.
 *
 * Returns: TRUE on success
 */
static gboolean
init_lrg_backend(
	gint            cols,
	gint            rows,
	const gchar     *fontstr,
	GstConfig       *config
){
	GstLrgWindow *lrg_win;
	GstLrgRenderer *lrg_renderer;
	gint win_w;
	gint win_h;

	/* Initialize fontconfig (resolves the font spec to a TTF path) */
	if (!FcInit()) {
		g_printerr("Could not initialize fontconfig\n");
		return FALSE;
	}

	/* Create the raylib window first (provisional cell size); this opens
	 * the GL context the font atlas needs. */
	lrg_win = gst_lrg_window_new(cols, rows, 10, 20, (gint)cfg_border_px);
	if (lrg_win == NULL) {
		g_printerr("Cannot create libregnum window (no display?)\n");
		return FALSE;
	}
	window = GST_WINDOW(lrg_win);

	/* Load fonts now the GL context exists, then size the window exactly. */
	grl_font_cache = gst_grl_font_cache_new();
	if (!gst_grl_font_cache_load_fonts(grl_font_cache, fontstr, 0)) {
		g_printerr("Cannot load font: %s\n", fontstr);
		g_object_unref(grl_font_cache);
		grl_font_cache = NULL;
		return FALSE;
	}

	cell_w = gst_grl_font_cache_get_char_width(grl_font_cache);
	cell_h = gst_grl_font_cache_get_char_height(grl_font_cache);

	win_w = cols * cell_w + 2 * (gint)cfg_border_px;
	win_h = rows * cell_h + 2 * (gint)cfg_border_px;

	gst_window_set_wm_hints(window, cell_w, cell_h, (gint)cfg_border_px);
	gst_window_resize(window, (guint)win_w, (guint)win_h);
	gst_window_show(window);

	/* Create the renderer and wire it into the window's frame pump. */
	lrg_renderer = gst_lrg_renderer_new(terminal, lrg_win,
		grl_font_cache, (gint)cfg_border_px);
	renderer = GST_RENDERER(lrg_renderer);
	gst_lrg_window_set_renderer(lrg_win, renderer);

	/* Load colors from config */
	if (!gst_lrg_renderer_load_colors(lrg_renderer, config)) {
		g_printerr("Cannot load colors\n");
	}

	/* Apply the requested render mode (2D only today). */
	gst_lrg_window_set_render_mode(lrg_win, opt_lrg_mode);

	/* Set initial win_mode */
	set_win_mode(GST_WIN_MODE_VISIBLE | GST_WIN_MODE_FOCUSED
		| GST_WIN_MODE_NUMLOCK);

	return TRUE;
}
#endif /* GST_HAVE_LRG_BACKEND */

/* ===== Main ===== */

int
main(
	int     argc,
	char    **argv
){
	GOptionContext *context;
	GError *error = NULL;
	GstConfig *config;
	gint cols;
	gint rows;
	const gchar *fontstr;
	const gchar *shell_cmd;

	/*
	 * Resume helper. The shell runs this after its startup files, and the
	 * process is replaced by the recorded command. Keep it ahead of option
	 * parsing so the helper arguments are not treated as gst options.
	 */
	if (argc >= 3 && strcmp(argv[1], "--osc7577-launch") == 0) {
		return gst_osc7577_launch(argv[2], (argc >= 4) ? argv[3] : NULL);
	}

	/* Ignore SIGPIPE: Wayland clipboard pipes may close unexpectedly */
	signal(SIGPIPE, SIG_IGN);

	/* Set locale for proper UTF-8 handling */
	setlocale(LC_ALL, "");

	/* Parse command line options */
	context = g_option_context_new("[-e command [args]]");
	g_option_context_add_main_entries(context, entries, NULL);
	g_option_context_set_summary(context,
		"GST - GObject Simple Terminal\n"
		"A GObject-based terminal emulator with modular extensibility.");
	g_option_context_set_description(context,
		"GST is a lightweight terminal emulator based on st (suckless terminal)\n"
		"reimplemented using GObject for clean architecture and modular plugins.\n"
		"\n"
		"YAML configuration files are searched in this order:\n"
		"  1. --config PATH (command line override)\n"
		"  2. ~/.config/gst/config.yaml\n"
		"  3. /etc/gst/config.yaml\n"
		"  4. /usr/share/gst/config.yaml\n"
		"\n"
		"C configuration files are searched in this order:\n"
		"  1. --c-config PATH (command line override)\n"
		"  2. ~/.config/gst/config.c\n"
		"  3. /etc/gst/config.c\n"
		"  4. /usr/share/gst/config.c\n"
		"\n"
		"Modules are loaded from:\n"
		"  1. $GST_MODULE_PATH (colon-separated)\n"
		"  2. ~/.config/gst/modules/\n"
		"  3. /etc/gst/modules/\n"
		"  4. /usr/share/gst/modules/\n"
		"\n"
		"Backend selection:\n"
		"  Auto-detected (Wayland if $WAYLAND_DISPLAY is set, X11 otherwise).\n"
		"  Use --x11 or --wayland to force a specific backend.");

	if (!g_option_context_parse(context, &argc, &argv, &error)) {
		g_printerr("Error parsing options: %s\n", error->message);
		g_error_free(error);
		g_option_context_free(context);
		return EXIT_FAILURE;
	}
	g_option_context_free(context);

	/* Handle --version */
	if (opt_version) {
		g_print("gst %s\n", GST_VERSION_STRING);
		return EXIT_SUCCESS;
	}

	/* Handle --license */
	if (opt_license) {
		g_print("%s", license_text);
		return EXIT_SUCCESS;
	}

	/* Handle --list-modules */
	if (opt_list_modules) {
		print_module_list();
		return EXIT_SUCCESS;
	}

	/* Handle --generate-yaml-config */
	if (opt_generate_yaml) {
		if (opt_modules_csv != NULL)
			generate_yaml_with_modules(opt_modules_csv);
		else
			g_print("%s", default_yaml_config);
		return EXIT_SUCCESS;
	}

	/* Handle --generate-c-config */
	if (opt_generate_c_config) {
		if (opt_modules_csv != NULL)
			generate_c_config_with_modules(opt_modules_csv);
		else
			g_print("%s", default_c_config);
		return EXIT_SUCCESS;
	}

	/* Validate mutually exclusive flags */
	if (opt_x11 && opt_wayland) {
		g_printerr("Cannot specify both --x11 and --wayland\n");
		return EXIT_FAILURE;
	}

	/* Detect backend */
	backend = detect_backend();

#ifndef GST_HAVE_WAYLAND
	if (backend == GST_BACKEND_WAYLAND) {
		g_printerr("Wayland support not compiled in. "
			"Rebuild with BUILD_WAYLAND=1\n");
		return EXIT_FAILURE;
	}
#endif

#ifdef GST_HAVE_LRG_BACKEND
	/* Only the 2D render mode is implemented; reject 3d/3dvr cleanly. */
	if (backend == GST_BACKEND_LRG
	    && !gst_lrg_render_mode_is_implemented(opt_lrg_mode)) {
		g_printerr("gst: --lrg=%s is not yet implemented; "
			"only 2d is supported\n",
			gst_lrg_render_mode_to_string(opt_lrg_mode));
		return EXIT_FAILURE;
	}
#endif

	/* Step 0: Load configuration */
	config = gst_config_get_default();

	if (opt_no_yaml_config) {
		/* --no-yaml-config: skip YAML entirely, use built-in defaults */
	} else if (opt_config != NULL) {
		/* Explicit config path from --config */
		if (!gst_config_load_from_path(config, opt_config, &error)) {
			g_printerr("Failed to load config '%s': %s\n",
				opt_config, error->message);
			g_error_free(error);
			return EXIT_FAILURE;
		}
	} else {
		/* Search default paths, silently ignore missing */
		g_autofree gchar *default_path = NULL;

		default_path = find_default_config();
		if (default_path != NULL) {
			if (!gst_config_load_from_path(config, default_path, &error)) {
				g_printerr("Warning: failed to load config '%s': %s\n",
					default_path, error->message);
				g_clear_error(&error);
				/* Continue with defaults */
			}
		}
	}

	/* Cache runtime config values for hot paths */
	cfg_border_px = gst_config_get_border_px(config);
	cfg_min_latency = gst_config_get_min_latency(config);
	cfg_max_latency = gst_config_get_max_latency(config);

	/* Step 0.25: Compile and load C config (after YAML, before modules) */
	if (!opt_no_c_config) {
		g_autoptr(GstConfigCompiler) compiler = NULL;
		g_autofree gchar *c_config_path = NULL;
		g_autofree gchar *so_path = NULL;

		compiler = gst_config_compiler_new(&error);
		if (compiler == NULL) {
			g_printerr("Warning: C config compiler init failed: %s\n",
				error->message);
			g_clear_error(&error);
			/* Continue without C config */
			goto skip_c_config;
		}

		/* Find C config source */
		if (opt_c_config != NULL) {
			if (!g_file_test(opt_c_config, G_FILE_TEST_IS_REGULAR)) {
				g_printerr("C config file not found: %s\n",
					opt_c_config);
				return EXIT_FAILURE;
			}
			c_config_path = g_strdup(opt_c_config);
		} else {
			c_config_path = gst_config_compiler_find_config(compiler);
		}

		if (c_config_path != NULL) {
			/* Compile (with content-hash caching) */
			so_path = gst_config_compiler_compile(compiler,
				c_config_path, opt_recompile, &error);
			if (so_path == NULL) {
				g_printerr("Warning: C config compile failed: %s\n",
					error->message);
				g_clear_error(&error);
				/* Continue with YAML-only config */
			} else if (opt_recompile) {
				/* --recompile: compile only, do not start */
				g_print("C config compiled: %s -> %s\n",
					c_config_path, so_path);
				g_free(opt_c_config);
				return EXIT_SUCCESS;
			} else {
				/* Load and apply */
				if (!gst_config_compiler_load_and_apply(compiler,
					so_path, &error))
				{
					g_printerr(
						"Warning: C config load failed: %s\n",
						error->message);
					g_clear_error(&error);
				}

				/* Re-cache runtime values (C config may change them) */
				cfg_border_px = gst_config_get_border_px(config);
				cfg_min_latency = gst_config_get_min_latency(config);
				cfg_max_latency = gst_config_get_max_latency(config);
			}
		} else if (opt_recompile) {
			g_printerr("No C config file found to compile\n");
			g_free(opt_c_config);
			return EXIT_FAILURE;
		}
	} else if (opt_recompile) {
		g_printerr("Cannot use --recompile with --no-c-config\n");
		return EXIT_FAILURE;
	}
skip_c_config:
	/* Compile-only failures must not fall through to terminal startup. */
	if (opt_recompile) {
		g_free(opt_c_config);
		return EXIT_FAILURE;
	}

	/* Determine terminal dimensions (CLI overrides config) */
	cols = (gint)gst_config_get_cols(config);
	rows = (gint)gst_config_get_rows(config);

	if (opt_geometry != NULL) {
		if (!parse_geometry(opt_geometry, &cols, &rows)) {
			g_printerr("Invalid geometry: %s\n", opt_geometry);
			g_printerr("Expected format: COLSxROWS (e.g., 80x24)\n");
			return EXIT_FAILURE;
		}
	}

	/* Determine font (CLI overrides config) */
	fontstr = (opt_font != NULL) ? opt_font
		: gst_config_get_font_primary(config);

	/* Determine shell (CLI --exec overrides config) */
	shell_cmd = (opt_execute != NULL) ? opt_execute
		: gst_config_get_shell(config);

	/* Pass --mcp-socket to the MCP module via environment variable */
	if (opt_mcp_socket != NULL)
		g_setenv("GST_MCP_SOCKET_NAME", opt_mcp_socket, TRUE);

	/* Step 0.5: Load modules */
	{
		GstModuleManager *mod_mgr;
		const gchar *mod_env;

		mod_mgr = gst_module_manager_get_default();
		gst_module_manager_set_config(mod_mgr, config);

		/* $GST_MODULE_PATH: colon-separated list of directories */
		mod_env = g_getenv("GST_MODULE_PATH");
		if (mod_env != NULL)
		{
			gchar **paths;
			guint pi;

			paths = g_strsplit(mod_env, ":", -1);
			for (pi = 0; paths[pi] != NULL; pi++)
			{
				gst_module_manager_load_from_directory(mod_mgr, paths[pi]);
			}
			g_strfreev(paths);
		}

		/* User module directory: ~/.config/gst/modules/ */
		{
			g_autofree gchar *user_mod_dir = NULL;

			user_mod_dir = g_build_filename(
				g_get_user_config_dir(), "gst", "modules", NULL);
			gst_module_manager_load_from_directory(mod_mgr, user_mod_dir);
		}

		/* System module directory */
		gst_module_manager_load_from_directory(mod_mgr, GST_MODULEDIR);

		/*
		 * Exe-relative module directory: <exe_dir>/modules/
		 * Allows running from the build tree without installation.
		 */
		{
			g_autofree gchar *exe_path = NULL;
			g_autofree gchar *exe_dir = NULL;
			g_autofree gchar *exe_mod_dir = NULL;

			exe_path = g_file_read_link("/proc/self/exe", NULL);
			if (exe_path != NULL) {
				exe_dir = g_path_get_dirname(exe_path);
				exe_mod_dir = g_build_filename(exe_dir, "modules", NULL);
				gst_module_manager_load_from_directory(mod_mgr, exe_mod_dir);
			}
		}

		/* NOTE: activate_all is deferred to after terminal/window creation
		 * so modules have access to core objects during activation. */
	}

	/* Step 1: Create terminal */
	terminal = gst_terminal_new(cols, rows);

	/* Step 2: Create selection */
	selection = gst_selection_new(terminal);

	/* Step 3: Initialize backend (fonts, window, renderer) */
	{
		gboolean ok;

		ok = FALSE;

		switch (backend) {
		case GST_BACKEND_X11:
			ok = init_x11_backend(cols, rows, fontstr, config);
			break;
#ifdef GST_HAVE_WAYLAND
		case GST_BACKEND_WAYLAND:
			ok = init_wayland_backend(cols, rows, fontstr, config);
			break;
#endif
#ifdef GST_HAVE_LRG_BACKEND
		case GST_BACKEND_LRG:
			ok = init_lrg_backend(cols, rows, fontstr, config);
			break;
#endif
		default:
			g_printerr("Unknown backend type\n");
			break;
		}

		if (!ok) {
			g_object_unref(selection);
			g_object_unref(terminal);
			return EXIT_FAILURE;
		}
	}

	/* Connect selection to renderer for highlight rendering */
	switch (backend) {
	case GST_BACKEND_X11:
		gst_x11_renderer_set_selection(
			GST_X11_RENDERER(renderer), selection);
		break;
#ifdef GST_HAVE_WAYLAND
	case GST_BACKEND_WAYLAND:
		gst_wayland_renderer_set_selection(
			GST_WAYLAND_RENDERER(renderer), selection);
		break;
#endif
#ifdef GST_HAVE_LRG_BACKEND
	case GST_BACKEND_LRG:
		gst_lrg_renderer_set_selection(
			GST_LRG_RENDERER(renderer), selection);
		break;
#endif
	default:
		break;
	}

	/* Apply title: CLI --title overrides config */
	if (opt_title != NULL) {
		gst_window_set_title(window, opt_title);
	} else {
		gst_window_set_title(window,
			gst_config_get_title(config));
	}

	/* Step 4: Create PTY and spawn shell */
	pty = gst_pty_new();
	{
		GstOsc7577Spawn plan;
		gchar **env;
		gchar *osc_cleanup;
		guint n;
		guint i;

		gst_osc7577_prepare(config, shell_cmd, opt_execute == NULL, &plan);
		n = (plan.env_extra != NULL) ? g_strv_length(plan.env_extra) : 0;
		env = g_new0(gchar *, n + 2);
		for (i = 0; i < n; i++) {
			env[i] = g_strdup(plan.env_extra[i]);
		}
		if (plan.token != NULL) {
			env[n] = g_strdup_printf("OSC7577_TOKEN=%s", plan.token);
		}
		if (env[0] != NULL) {
			gst_pty_set_child_env(pty, (const gchar * const *)env);
		}
		g_strfreev(env);
		if (plan.child_cwd != NULL) {
			gst_pty_set_child_cwd(pty, plan.child_cwd);
		}
		if (plan.resume && plan.argv != NULL) {
			gst_pty_set_child_argv(pty, (const gchar * const *)plan.argv);
		}
		/*
		 * The helper is only useful if the shell actually starts. A
		 * failed spawn deletes the bash rc file or the zsh ZDOTDIR.
		 */
		osc_cleanup = g_strdup(plan.cleanup);
		gst_osc7577_spawn_clear(&plan);
		if (!gst_pty_spawn(pty, shell_cmd, NULL, &error)) {
			gchar *base;

			base = g_path_get_basename(osc_cleanup != NULL ?
				osc_cleanup : "");
			if (g_str_has_prefix(base, "bash-rc-")) {
				unlink(osc_cleanup);
			} else if (g_str_has_prefix(base, "zdot-")) {
				gchar *env_path;
				gchar *rc_path;

				env_path = g_build_filename(osc_cleanup, ".zshenv", NULL);
				rc_path = g_build_filename(osc_cleanup, ".zshrc", NULL);
				unlink(env_path);
				unlink(rc_path);
				rmdir(osc_cleanup);
				g_free(env_path);
				g_free(rc_path);
			}
			g_free(base);
			g_free(osc_cleanup);
		} else {
			g_free(osc_cleanup);
		}
	}

	if (error != NULL) {
		g_printerr("Failed to spawn shell: %s\n", error->message);
		g_error_free(error);
		g_object_unref(renderer);
		g_object_unref(window);
		if (font_cache != NULL) {
			g_object_unref(font_cache);
		}
#ifdef GST_HAVE_WAYLAND
		if (cairo_font_cache != NULL) {
			g_object_unref(cairo_font_cache);
		}
#endif
#ifdef GST_HAVE_LRG_BACKEND
		if (grl_font_cache != NULL) {
			g_object_unref(grl_font_cache);
		}
#endif
		g_object_unref(pty);
		g_object_unref(selection);
		g_object_unref(terminal);
		return EXIT_FAILURE;
	}

	/* Step 5: Connect all signals */
	gst_osc7577_set_pts(gst_pty_get_slave_name(pty));

	/* PTY signals */
	g_signal_connect(pty, "data-received",
		G_CALLBACK(on_pty_data_received), NULL);
	g_signal_connect(pty, "child-exited",
		G_CALLBACK(on_child_exited), NULL);

	/* Terminal signals */
	g_signal_connect(terminal, "response",
		G_CALLBACK(on_terminal_response), NULL);
	g_signal_connect(terminal, "title-changed",
		G_CALLBACK(on_terminal_title_changed), NULL);
	g_signal_connect(terminal, "bell",
		G_CALLBACK(on_terminal_bell), NULL);
	g_signal_connect(terminal, "escape-string",
		G_CALLBACK(on_terminal_escape_string), NULL);
	g_signal_connect(terminal, "mode-changed",
		G_CALLBACK(on_mode_changed), NULL);

	/* Window signals */
	g_signal_connect(window, "key-press",
		G_CALLBACK(on_key_press), NULL);
	g_signal_connect(window, "key-event",
		G_CALLBACK(on_key_event), NULL);
	g_signal_connect(window, "button-press",
		G_CALLBACK(on_button_press), NULL);
	g_signal_connect(window, "button-release",
		G_CALLBACK(on_button_release), NULL);
	g_signal_connect(window, "motion-notify",
		G_CALLBACK(on_motion_notify), NULL);
	g_signal_connect(window, "focus-change",
		G_CALLBACK(on_focus_change), NULL);
	g_signal_connect(window, "configure",
		G_CALLBACK(on_configure), NULL);
	g_signal_connect(window, "expose",
		G_CALLBACK(on_expose), NULL);
	g_signal_connect(window, "visibility",
		G_CALLBACK(on_visibility), NULL);
	g_signal_connect(window, "close-request",
		G_CALLBACK(on_close_request), NULL);
	g_signal_connect(window, "selection-notify",
		G_CALLBACK(on_selection_notify), NULL);

	/* Step 6: Start event watch */
	gst_window_start_event_watch(window);

	/* Step 7: Provide core objects to module manager and activate */
	{
		GstModuleManager *mod_mgr;

		mod_mgr = gst_module_manager_get_default();
		gst_module_manager_set_terminal(mod_mgr, terminal);
		gst_module_manager_set_window(mod_mgr, window);
		gst_module_manager_set_pty(mod_mgr, pty);
		gst_module_manager_set_backend_type(mod_mgr, (gint)backend);
		gst_module_manager_set_renderer(mod_mgr, renderer);

		/* Provide the appropriate font cache for modules (e.g. font2) */
		if (backend == GST_BACKEND_X11) {
			gst_module_manager_set_font_cache(mod_mgr, font_cache);
		}
#ifdef GST_HAVE_WAYLAND
		else if (backend == GST_BACKEND_WAYLAND) {
			gst_module_manager_set_font_cache(mod_mgr, cairo_font_cache);
		}
#endif
#ifdef GST_HAVE_LRG_BACKEND
		else if (backend == GST_BACKEND_LRG) {
			/* The LRG backend rasterizes glyphs with a cairo-ft cache, so
			 * hand modules that (same type as the Wayland backend). */
			gst_module_manager_set_font_cache(mod_mgr,
				gst_grl_font_cache_get_cairo_cache(grl_font_cache));
		}
#endif

		g_signal_connect(mod_mgr, "local-input-changed",
			G_CALLBACK(on_local_input_changed), NULL);
		gst_module_manager_set_action_executor(mod_mgr, run_action, NULL, NULL);
		gst_module_manager_activate_all(mod_mgr);
	}

	/*
	 * Step 7b: The control socket (gstctl), after the modules so their
	 * methods register. A failure leaves gst running without one.
	 */
	{
		GstConfig *ctl_config;
		const gchar *ctl_name;

		ctl_config = gst_config_get_default();
		if (!opt_no_control && gst_config_get_control_enabled(ctl_config)) {
			g_autoptr(GError) ctl_error = NULL;

			control_server = gst_control_server_new();
			ctl_name = (opt_control_name != NULL) ? opt_control_name
				: gst_config_get_control_name(ctl_config);
			if (ctl_name != NULL && !gst_control_server_set_name(control_server, ctl_name))
				g_warning("gst: invalid control name '%s' (letters, digits, '-', '_', '.')",
					ctl_name);
			if (!gst_control_server_start(control_server, NULL, &ctl_error)) {
				g_warning("gst: no control socket: %s", ctl_error->message);
				g_clear_object(&control_server);
			}
		}
	}

#ifdef GST_HAVE_WAYLAND
	if (backend == GST_BACKEND_WAYLAND) {
		gint width;
		gint height;
		GstWaylandWindow *wl_win = GST_WAYLAND_WINDOW(window);

		g_signal_connect(window, "scale-changed", G_CALLBACK(on_expose), NULL);
		g_signal_connect(window, "preedit-changed", G_CALLBACK(on_expose), NULL);
		g_signal_connect(window, "text-commit", G_CALLBACK(on_text_commit), NULL);
		/* libdecor may configure before the driver connects window signals. */
		gst_wayland_window_get_logical_size(wl_win, &width, &height);
		on_configure(window, (guint)width, (guint)height, NULL);
		text_input_ready = TRUE;
	}
#endif
	sync_text_input();

	/* Set up SIGTERM/SIGINT for clean shutdown */
	g_unix_signal_add(SIGTERM, on_sigterm, NULL);
	g_unix_signal_add(SIGINT, on_sigterm, NULL);

	/* Step 8: Run main loop */
	main_loop = g_main_loop_new(NULL, FALSE);
	g_main_loop_run(main_loop);

	/* Cleanup: the control socket first, while every object is alive. */
	if (control_server != NULL) {
		gst_control_server_stop(control_server);
		g_clear_object(&control_server);
	}
	input_stopped = TRUE;
	sync_text_input();
	g_clear_pointer(&forwarded_keys, g_hash_table_unref);
	gst_module_manager_deactivate_all(gst_module_manager_get_default());

	if (draw_timeout_id != 0) {
		g_source_remove(draw_timeout_id);
	}

	g_main_loop_unref(main_loop);
	g_object_unref(renderer);
	g_object_unref(pty);

	/* Unload fonts before destroying the window/display —
	 * XftFontClose() needs a live Display connection */
	if (font_cache != NULL) {
		gst_font_cache_unload_fonts(font_cache);
		g_object_unref(font_cache);
	}
#ifdef GST_HAVE_WAYLAND
	if (cairo_font_cache != NULL) {
		gst_cairo_font_cache_unload_fonts(cairo_font_cache);
		g_object_unref(cairo_font_cache);
	}
#endif
#ifdef GST_HAVE_LRG_BACKEND
	/* graylib fonts need the GL context (owned by the window), so unload
	 * before the window is destroyed. */
	if (grl_font_cache != NULL) {
		gst_grl_font_cache_unload_fonts(grl_font_cache);
		g_object_unref(grl_font_cache);
	}
#endif

	g_object_unref(window);

	g_object_unref(selection);
	g_object_unref(terminal);

	g_free(opt_config);
	g_free(opt_c_config);
	g_free(opt_title);
	g_free(opt_geometry);
	g_free(opt_font);
	g_free(opt_name);
	g_free(opt_windowid);
	g_free(opt_execute);
	g_free(opt_modules_csv);
	g_free(opt_control_name);

	return EXIT_SUCCESS;
}
