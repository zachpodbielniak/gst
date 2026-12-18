/*
 * gst-control-methods.c - The core methods of the control socket
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The methods act on the objects the default #GstModuleManager knows (the
 * terminal, the PTY, the window, the renderer) and on the default config.
 * Areas:
 *   - instance.info;
 *   - term.*: input (send, keys), the screen, the cursor, cells, the
 *     title, the working directory, the size;
 *   - process.*, pty.info;
 *   - command.*: the OSC 133 command state, waiting for a command;
 *   - window.*: info, screenshot, URLs;
 *   - actions.list, action.run, zoom, clipboard.set;
 *   - config.get, config.set, modules.list, modules.toggle.
 * See docs/control.org for the table of every method.
 */

#include "gst-control-server.h"
#include "gst-control-private.h"

#include "../core/gst-terminal.h"
#include "../core/gst-pty.h"
#include "../window/gst-window.h"
#include "../config/gst-config.h"
#include "../config/gst-keybind.h"
#include "../module/gst-module.h"
#include "../module/gst-module-info.h"
#include "../module/gst-module-manager.h"
#include "../util/gst-introspect.h"
#include "../gst-enums.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <glib/gstdio.h>

#include "yaml-glib.h"

/* X11 modifier masks, as GstWindow reports state (ShiftMask, ...). */
#define GST_CONTROL_MASK_SHIFT (1u << 0)
#define GST_CONTROL_MASK_CTRL  (1u << 2)
#define GST_CONTROL_MASK_ALT   (1u << 3)
#define GST_CONTROL_MASK_SUPER (1u << 6)

/* ------------------------------------------------------------------ */
/* Parameters                                                          */
/* ------------------------------------------------------------------ */

/* The member @name of @params when present and not null. */
static JsonNode *
member(
	JsonObject  *params,
	const gchar *name
){
	JsonNode *node;

	if (params == NULL || !json_object_has_member(params, name))
		return NULL;
	node = json_object_get_member(params, name);
	return (node == NULL || JSON_NODE_HOLDS_NULL(node)) ? NULL : node;
}

/* A string member, or NULL; @error set when it has another type. */
static gboolean
arg_string(
	JsonObject    *params,
	const gchar   *name,
	const gchar  **out,
	GError       **error
){
	JsonNode *node;

	*out = NULL;
	node = member(params, name);
	if (node == NULL)
		return TRUE;
	if (!JSON_NODE_HOLDS_VALUE(node) || json_node_get_value_type(node) != G_TYPE_STRING) {
		g_set_error(error, GST_CONTROL_ERROR, GST_CONTROL_ERROR_INVALID_PARAMS,
			"'%s' must be a string", name);
		return FALSE;
	}
	*out = json_node_get_string(node);
	return TRUE;
}

/*
 * arg_int:
 *
 * An integer member: a JSON integer, an integral number or a string of
 * digits. @out keeps its value when absent.
 */
static gboolean
arg_int(
	JsonObject   *params,
	const gchar  *name,
	gint64       *out,
	GError      **error
){
	JsonNode *node;
	GType type;

	node = member(params, name);
	if (node == NULL)
		return TRUE;
	if (JSON_NODE_HOLDS_VALUE(node)) {
		type = json_node_get_value_type(node);
		if (type == G_TYPE_INT64) {
			*out = json_node_get_int(node);
			return TRUE;
		}
		if (type == G_TYPE_DOUBLE) {
			gdouble d;

			d = json_node_get_double(node);
			if (d == (gdouble)(gint64)d) {
				*out = (gint64)d;
				return TRUE;
			}
		}
		if (type == G_TYPE_STRING) {
			const gchar *text;
			gchar *end;
			gint64 v;

			text = json_node_get_string(node);
			end = NULL;
			if (text != NULL && *text != '\0') {
				v = g_ascii_strtoll(text, &end, 10);
				if (end != NULL && *end == '\0') {
					*out = v;
					return TRUE;
				}
			}
		}
	}
	g_set_error(error, GST_CONTROL_ERROR, GST_CONTROL_ERROR_INVALID_PARAMS,
		"'%s' must be an integer", name);
	return FALSE;
}

/*
 * arg_bool:
 *
 * A boolean member: a JSON boolean, an integer, or true/false, on/off,
 * yes/no, 1/0. @out keeps its value when absent.
 */
static gboolean
arg_bool(
	JsonObject   *params,
	const gchar  *name,
	gboolean     *out,
	GError      **error
){
	static const gchar * const yes[] = { "true", "1", "on", "yes", NULL };
	static const gchar * const no[] = { "false", "0", "off", "no", NULL };
	JsonNode *node;
	GType type;

	node = member(params, name);
	if (node == NULL)
		return TRUE;
	if (JSON_NODE_HOLDS_VALUE(node)) {
		type = json_node_get_value_type(node);
		if (type == G_TYPE_BOOLEAN) {
			*out = json_node_get_boolean(node);
			return TRUE;
		}
		if (type == G_TYPE_INT64) {
			*out = (json_node_get_int(node) != 0);
			return TRUE;
		}
		if (type == G_TYPE_STRING) {
			const gchar *text;

			text = json_node_get_string(node);
			if (g_strv_contains(yes, text)) {
				*out = TRUE;
				return TRUE;
			}
			if (g_strv_contains(no, text)) {
				*out = FALSE;
				return TRUE;
			}
		}
	}
	g_set_error(error, GST_CONTROL_ERROR, GST_CONTROL_ERROR_INVALID_PARAMS,
		"'%s' must be a boolean", name);
	return FALSE;
}

/* Answers @inv with @error and frees it. */
static void
fail(
	GstControlInvocation *inv,
	GError               *error
){
	gst_control_invocation_return_gerror(inv, error);
	g_error_free(error);
}

static JsonNode *
string_node(const gchar *text)
{
	JsonNode *node;

	node = json_node_new(JSON_NODE_VALUE);
	if (text != NULL)
		json_node_set_string(node, text);
	else
		json_node_init_null(node);
	return node;
}

static void
add_string_or_null(
	JsonBuilder *b,
	const gchar *name,
	const gchar *value
){
	json_builder_set_member_name(b, name);
	if (value != NULL)
		json_builder_add_string_value(b, value);
	else
		json_builder_add_null_value(b);
}

/* ------------------------------------------------------------------ */
/* Objects                                                             */
/* ------------------------------------------------------------------ */

/* The terminal, or NULL with NOT_FOUND. */
static GstTerminal *
get_terminal(GError **error)
{
	gpointer term;

	term = gst_module_manager_get_terminal(gst_module_manager_get_default());
	if (term == NULL || !GST_IS_TERMINAL(term)) {
		g_set_error_literal(error, GST_CONTROL_ERROR, GST_CONTROL_ERROR_NOT_FOUND,
			"no terminal");
		return NULL;
	}
	return GST_TERMINAL(term);
}

/* The running PTY, or NULL with NOT_FOUND. */
static GstPty *
get_pty(GError **error)
{
	gpointer pty;

	pty = gst_module_manager_get_pty(gst_module_manager_get_default());
	if (pty == NULL || !GST_IS_PTY(pty) || !gst_pty_is_running(GST_PTY(pty))) {
		g_set_error_literal(error, GST_CONTROL_ERROR, GST_CONTROL_ERROR_NOT_FOUND,
			"the shell is not running");
		return NULL;
	}
	return GST_PTY(pty);
}

/* The window, or NULL with UNSUPPORTED (a host without one). */
static GstWindow *
get_window(GError **error)
{
	gpointer window;

	window = gst_module_manager_get_window(gst_module_manager_get_default());
	if (window == NULL || !GST_IS_WINDOW(window)) {
		g_set_error_literal(error, GST_CONTROL_ERROR, GST_CONTROL_ERROR_UNSUPPORTED,
			"this gst has no window");
		return NULL;
	}
	return GST_WINDOW(window);
}

static const gchar *
backend_name(void)
{
	switch (gst_module_manager_get_backend_type(gst_module_manager_get_default())) {
	case GST_BACKEND_WAYLAND:
		return "wayland";
	case GST_BACKEND_LRG:
		return "lrg";
	case GST_BACKEND_X11:
	default:
		return "x11";
	}
}

/*
 * current_cwd:
 *
 * The shell's directory: what it last reported with OSC 7, else the
 * foreground process's /proc/PID/cwd. @source is "osc7" or "proc".
 */
static gchar *
current_cwd(
	GstControlServer  *server,
	const gchar      **source
){
	const gchar *osc7;
	gchar *cwd;

	osc7 = gst_control_server_get_osc7_cwd(server);
	if (osc7 != NULL) {
		*source = "osc7";
		return g_strdup(osc7);
	}
	*source = "proc";
	cwd = gst_introspect_foreground_cwd(
		gst_module_manager_get_pty(gst_module_manager_get_default()), NULL);
	if (cwd == NULL)
		*source = NULL;
	return cwd;
}

/* ------------------------------------------------------------------ */
/* instance.info                                                       */
/* ------------------------------------------------------------------ */

static void
m_instance_info(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	g_autoptr(JsonBuilder) b = NULL;
	g_autofree gchar *cwd = NULL;
	GstModuleManager *mgr;
	gpointer term;
	gpointer pty;
	const gchar *source;
	gint cols;
	gint rows;

	(void)data;
	mgr = gst_module_manager_get_default();
	term = gst_module_manager_get_terminal(mgr);
	pty = gst_module_manager_get_pty(mgr);
	cols = 0;
	rows = 0;
	if (term != NULL && GST_IS_TERMINAL(term))
		gst_terminal_get_size(GST_TERMINAL(term), &cols, &rows);
	source = NULL;
	cwd = current_cwd(server, &source);

	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "pid");
	json_builder_add_int_value(b, (gint64)getpid());
	json_builder_set_member_name(b, "version");
	json_builder_add_string_value(b, GST_VERSION);
	json_builder_set_member_name(b, "backend");
	json_builder_add_string_value(b, backend_name());
	add_string_or_null(b, "name", gst_control_server_get_name(server));
	add_string_or_null(b, "socket", gst_control_server_get_socket_path(server));
	json_builder_set_member_name(b, "cols");
	json_builder_add_int_value(b, cols);
	json_builder_set_member_name(b, "rows");
	json_builder_add_int_value(b, rows);
	add_string_or_null(b, "title", (term != NULL && GST_IS_TERMINAL(term))
		? gst_terminal_get_title(GST_TERMINAL(term)) : NULL);
	add_string_or_null(b, "cwd", cwd);
	json_builder_set_member_name(b, "shell_pid");
	if (pty != NULL && GST_IS_PTY(pty) && gst_pty_is_running(GST_PTY(pty)))
		json_builder_add_int_value(b, gst_pty_get_child_pid(GST_PTY(pty)));
	else
		json_builder_add_null_value(b);
	json_builder_set_member_name(b, "shell_integration");
	json_builder_add_boolean_value(b, gst_control_server_has_shell_integration(server));
	json_builder_set_member_name(b, "clients");
	json_builder_add_int_value(b, gst_control_server_get_n_clients(server));
	json_builder_set_member_name(b, "focused_at");
	json_builder_add_int_value(b, gst_control_server_get_focused_at(server));
	json_builder_set_member_name(b, "now");
	json_builder_add_int_value(b, g_get_monotonic_time());
	json_builder_end_object(b);
	gst_control_invocation_return_value(inv, json_builder_get_root(b));
}

/* ------------------------------------------------------------------ */
/* term.send, term.keys                                                */
/* ------------------------------------------------------------------ */

/*
 * m_term_send:
 *
 * Writes text to the shell as if typed (or pasted). With "wait" the
 * call answers only once the next command finishes (OSC 133;D), the
 * snapshot taken before the write so a fast command cannot be missed.
 */
static void
m_term_send(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	JsonObject *params;
	GstTerminal *term;
	GstPty *pty;
	GString *out;
	GError *error;
	const gchar *text;
	gboolean paste;
	gboolean enter;
	gboolean wait;
	gint64 timeout;
	guint64 since;

	(void)data;
	params = gst_control_invocation_get_params(inv);
	error = NULL;
	text = NULL;
	paste = FALSE;
	enter = FALSE;
	wait = FALSE;
	timeout = 0;
	if (!arg_string(params, "text", &text, &error) ||
	    !arg_bool(params, "paste", &paste, &error) ||
	    !arg_bool(params, "enter", &enter, &error) ||
	    !arg_bool(params, "wait", &wait, &error) ||
	    !arg_int(params, "timeout", &timeout, &error)) {
		fail(inv, error);
		return;
	}
	if (text == NULL && !enter) {
		gst_control_invocation_return_error_literal(inv, GST_CONTROL_ERROR_INVALID_PARAMS,
			"missing 'text'");
		return;
	}
	pty = get_pty(&error);
	term = (pty != NULL) ? get_terminal(&error) : NULL;
	if (term == NULL) {
		fail(inv, error);
		return;
	}
	if (wait && !gst_control_server_has_shell_integration(server)) {
		gst_control_invocation_return_error_literal(inv, GST_CONTROL_ERROR_UNSUPPORTED,
			"waiting needs shell integration (OSC 133); the shell sent none yet");
		return;
	}

	/* 1. The bytes: bracketed when pasting into a program that asked. */
	out = g_string_new(NULL);
	if (text != NULL) {
		if (paste && gst_terminal_has_mode(term, GST_MODE_BRCKTPASTE))
			g_string_append(out, "\033[200~");
		g_string_append(out, text);
		if (paste && gst_terminal_has_mode(term, GST_MODE_BRCKTPASTE))
			g_string_append(out, "\033[201~");
	}
	if (enter)
		g_string_append_c(out, '\r');

	/* 2. The wait starts before the write. */
	since = gst_control_server_get_n_finished(server);
	gst_pty_write(pty, out->str, (gssize)out->len);
	if (wait) {
		gst_control_server_add_command_waiter(server, inv, since,
			(guint)CLAMP(timeout, 0, G_MAXUINT));
	} else {
		g_autoptr(JsonBuilder) b = NULL;

		b = json_builder_new();
		json_builder_begin_object(b);
		json_builder_set_member_name(b, "bytes");
		json_builder_add_int_value(b, (gint64)out->len);
		json_builder_end_object(b);
		gst_control_invocation_return_value(inv, json_builder_get_root(b));
	}
	g_string_free(out, TRUE);
}

/*
 * key_alias:
 *
 * Friendly key names that are not X keysym names.
 */
static const gchar *
key_alias(const gchar *name)
{
	static const struct {
		const gchar *alias;
		const gchar *keysym;
	} aliases[] = {
		{ "enter", "Return" }, { "ret", "Return" }, { "cr", "Return" },
		{ "esc", "Escape" }, { "bs", "BackSpace" }, { "backspace", "BackSpace" },
		{ "del", "Delete" }, { "ins", "Insert" }, { "pageup", "Prior" },
		{ "pgup", "Prior" }, { "page_up", "Prior" }, { "pagedown", "Next" },
		{ "pgdn", "Next" }, { "page_down", "Next" }, { "spc", "space" },
		{ "space", "space" }, { "tab", "Tab" }, { "return", "Return" },
		{ "escape", "Escape" }, { "delete", "Delete" }, { "insert", "Insert" },
		{ "arrowup", "Up" }, { "arrowdown", "Down" }, { "arrowleft", "Left" },
		{ "arrowright", "Right" }, { "lt", "less" }, { "gt", "greater" },
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(aliases); i++) {
		if (g_ascii_strcasecmp(name, aliases[i].alias) == 0)
			return aliases[i].keysym;
	}
	return name;
}

/*
 * parse_key:
 *
 * One key: emacs style ("C-c", "M-x", "C-M-Left", "S-Tab", "s-a") or
 * '+' style ("Ctrl+c", "Alt+Shift+Tab"), the key itself a keysym name
 * (Return, Up, F5, ...), an alias (Enter, Esc, PageUp, ...) or one
 * character. Returns the keysym and the X11 modifier mask.
 */
static gboolean
parse_key(
	const gchar  *spec,
	guint        *keysym,
	guint        *state,
	GError      **error
){
	g_autofree gchar *copy = NULL;
	const gchar *name;
	gchar *p;
	KeySym sym;

	*state = 0;
	copy = g_strdup(spec);
	p = copy;

	/* 1. Modifiers: "C-" style first, then "Ctrl+" style. */
	for (;;) {
		gchar *plus;

		if (p[0] != '\0' && p[1] == '-' && p[2] != '\0') {
			switch (p[0]) {
			case 'C': *state |= GST_CONTROL_MASK_CTRL;  p += 2; continue;
			case 'M': *state |= GST_CONTROL_MASK_ALT;   p += 2; continue;
			case 'A': *state |= GST_CONTROL_MASK_ALT;   p += 2; continue;
			case 'S': *state |= GST_CONTROL_MASK_SHIFT; p += 2; continue;
			case 's': *state |= GST_CONTROL_MASK_SUPER; p += 2; continue;
			default: break;
			}
		}
		plus = strchr(p, '+');
		if (plus != NULL && plus != p && plus[1] != '\0') {
			*plus = '\0';
			if (g_ascii_strcasecmp(p, "ctrl") == 0 || g_ascii_strcasecmp(p, "control") == 0)
				*state |= GST_CONTROL_MASK_CTRL;
			else if (g_ascii_strcasecmp(p, "alt") == 0 || g_ascii_strcasecmp(p, "meta") == 0)
				*state |= GST_CONTROL_MASK_ALT;
			else if (g_ascii_strcasecmp(p, "shift") == 0)
				*state |= GST_CONTROL_MASK_SHIFT;
			else if (g_ascii_strcasecmp(p, "super") == 0)
				*state |= GST_CONTROL_MASK_SUPER;
			else {
				g_set_error(error, GST_CONTROL_ERROR, GST_CONTROL_ERROR_INVALID_PARAMS,
					"unknown modifier '%s' in '%s'", p, spec);
				return FALSE;
			}
			p = plus + 1;
			continue;
		}
		break;
	}

	/* 2. The key: one character, or a keysym name or alias. */
	name = key_alias(p);
	if (g_utf8_strlen(name, -1) == 1) {
		gunichar c;

		c = g_utf8_get_char(name);
		*keysym = (c < 0x100) ? (guint)c : (0x01000000u | (guint)c);
		return TRUE;
	}
	sym = XStringToKeysym(name);
	if (sym == NoSymbol) {
		g_autofree gchar *capital = NULL;

		/* "return", "up", "f5": try with a capital first letter. */
		capital = g_strdup(name);
		capital[0] = g_ascii_toupper(capital[0]);
		sym = XStringToKeysym(capital);
	}
	if (sym == NoSymbol) {
		g_set_error(error, GST_CONTROL_ERROR, GST_CONTROL_ERROR_INVALID_PARAMS,
			"unknown key '%s'", spec);
		return FALSE;
	}
	*keysym = (guint)sym;
	return TRUE;
}

/*
 * key_text:
 *
 * The text a key types, as a keyboard's lookup would give it: the
 * character, a control character with Ctrl, nothing for function keys.
 */
static gint
key_text(
	guint  keysym,
	guint  state,
	gchar *buf
){
	gunichar c;
	gint len;

	if (keysym >= 0x01000000u)
		c = (gunichar)(keysym & 0x00ffffffu);
	else if (keysym >= 0x20 && keysym < 0x100)
		c = (gunichar)keysym;
	else
		return 0;
	if (state & GST_CONTROL_MASK_SHIFT)
		c = g_unichar_toupper(c);
	if (state & GST_CONTROL_MASK_CTRL) {
		/* C-@ .. C-_ and C-a .. C-z, C-SPC is NUL, C-? is DEL. */
		if (c == ' ' || c == '@')
			c = 0;
		else if (c == '?')
			c = 0x7f;
		else if ((c >= 'a' && c <= 'z') || (c >= '[' && c <= '_') || (c >= 'A' && c <= 'Z'))
			c = c & 0x1f;
		else
			return 0;
		buf[0] = (gchar)c;
		buf[1] = '\0';
		return 1;
	}
	len = g_unichar_to_utf8(c, buf);
	buf[len] = '\0';
	return len;
}

/*
 * send_key:
 *
 * Encodes one key for the program in the terminal exactly as a key press
 * would: the terminal's keyboard protocol first (kitty, modifyOtherKeys),
 * then its key table (cursor/keypad modes), then the text (ESC-prefixed
 * with Alt). gst's own key bindings and modules do not see it: use
 * action.run for those.
 */
static void
send_key(
	GstTerminal *term,
	GstPty      *pty,
	guint        keysym,
	guint        state
){
	gchar text[8];
	gchar buf[64];
	gint text_len;
	gint esc_len;

	text_len = key_text(keysym, state, text);
	if (gst_terminal_key_event(term, keysym, 0, state, 1,
	    text_len > 0 ? text : NULL)) {
		gst_terminal_key_event(term, keysym, 0, state, 3, NULL);
		return;
	}
	esc_len = gst_terminal_key_to_escape(term, keysym, state, buf, sizeof(buf));
	if (esc_len > 0) {
		gst_pty_write(pty, buf, (gssize)esc_len);
		return;
	}
	if (text_len <= 0)
		return;
	if (state & GST_CONTROL_MASK_ALT)
		gst_pty_write(pty, "\033", 1);
	gst_pty_write(pty, text, (gssize)text_len);
}

static void
m_term_keys(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	g_autoptr(GPtrArray) specs = NULL;
	g_autoptr(GArray) syms = NULL;
	g_autoptr(GArray) states = NULL;
	g_autoptr(JsonBuilder) b = NULL;
	JsonObject *params;
	JsonNode *keys;
	GstTerminal *term;
	GstPty *pty;
	GError *error;
	guint i;

	(void)server;
	(void)data;
	params = gst_control_invocation_get_params(inv);
	error = NULL;
	keys = member(params, "keys");
	specs = g_ptr_array_new_with_free_func(g_free);

	/* 1. keys: "C-c Up Enter" or ["C-c", "Up", "Enter"]. */
	if (keys != NULL && JSON_NODE_HOLDS_VALUE(keys) &&
	    json_node_get_value_type(keys) == G_TYPE_STRING) {
		g_auto(GStrv) words = NULL;

		words = g_strsplit_set(json_node_get_string(keys), " \t", -1);
		for (i = 0; words[i] != NULL; i++) {
			if (words[i][0] != '\0')
				g_ptr_array_add(specs, g_strdup(words[i]));
		}
	} else if (keys != NULL && JSON_NODE_HOLDS_ARRAY(keys)) {
		JsonArray *array;

		array = json_node_get_array(keys);
		for (i = 0; i < json_array_get_length(array); i++) {
			JsonNode *e;

			e = json_array_get_element(array, i);
			if (!JSON_NODE_HOLDS_VALUE(e) || json_node_get_value_type(e) != G_TYPE_STRING) {
				gst_control_invocation_return_error_literal(inv,
					GST_CONTROL_ERROR_INVALID_PARAMS,
					"'keys' must be a string or an array of strings");
				return;
			}
			g_ptr_array_add(specs, g_strdup(json_node_get_string(e)));
		}
	}
	if (specs->len == 0) {
		gst_control_invocation_return_error_literal(inv, GST_CONTROL_ERROR_INVALID_PARAMS,
			"missing 'keys' (\"C-c\", \"Up Enter\", [\"M-x\", \"q\"])");
		return;
	}

	/* 2. Parse them all before sending any. */
	syms = g_array_new(FALSE, FALSE, sizeof(guint));
	states = g_array_new(FALSE, FALSE, sizeof(guint));
	for (i = 0; i < specs->len; i++) {
		guint sym;
		guint state;

		if (!parse_key((const gchar *)g_ptr_array_index(specs, i), &sym, &state, &error)) {
			fail(inv, error);
			return;
		}
		g_array_append_val(syms, sym);
		g_array_append_val(states, state);
	}
	pty = get_pty(&error);
	term = (pty != NULL) ? get_terminal(&error) : NULL;
	if (term == NULL) {
		fail(inv, error);
		return;
	}

	/* 3. Send. */
	for (i = 0; i < syms->len; i++)
		send_key(term, pty, g_array_index(syms, guint, i), g_array_index(states, guint, i));
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "keys");
	json_builder_add_int_value(b, (gint64)syms->len);
	json_builder_end_object(b);
	gst_control_invocation_return_value(inv, json_builder_get_root(b));
}

/* ------------------------------------------------------------------ */
/* term.screen, term.text, term.cursor, term.cell                      */
/* ------------------------------------------------------------------ */

static void
m_term_screen(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	GstTerminal *term;
	GError *error;
	gboolean attributes;

	(void)server;
	(void)data;
	error = NULL;
	attributes = FALSE;
	if (!arg_bool(gst_control_invocation_get_params(inv), "attributes", &attributes,
	    &error) || (term = get_terminal(&error)) == NULL) {
		fail(inv, error);
		return;
	}
	gst_control_invocation_return_value(inv, gst_introspect_screen(term, attributes));
}

static void
m_term_text(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	g_autofree gchar *text = NULL;
	GstTerminal *term;
	GError *error;
	gboolean trim;

	(void)server;
	(void)data;
	error = NULL;
	trim = TRUE;
	if (!arg_bool(gst_control_invocation_get_params(inv), "trim", &trim, &error) ||
	    (term = get_terminal(&error)) == NULL) {
		fail(inv, error);
		return;
	}
	text = gst_introspect_screen_text(term, trim);
	gst_control_invocation_return_value(inv, string_node(text));
}

static void
m_term_cursor(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	GstTerminal *term;
	GError *error;

	(void)server;
	(void)data;
	error = NULL;
	term = get_terminal(&error);
	if (term == NULL) {
		fail(inv, error);
		return;
	}
	gst_control_invocation_return_value(inv, gst_introspect_cursor(term));
}

static void
m_term_cell(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	JsonObject *params;
	JsonNode *cell;
	GstTerminal *term;
	GError *error;
	gint64 row;
	gint64 col;

	(void)server;
	(void)data;
	params = gst_control_invocation_get_params(inv);
	error = NULL;
	row = -1;
	col = -1;
	if (!arg_int(params, "row", &row, &error) || !arg_int(params, "col", &col, &error)) {
		fail(inv, error);
		return;
	}
	if (row < 0 || col < 0) {
		gst_control_invocation_return_error_literal(inv, GST_CONTROL_ERROR_INVALID_PARAMS,
			"'row' and 'col' are required (from 0)");
		return;
	}
	term = get_terminal(&error);
	cell = (term != NULL) ? gst_introspect_cell(term, (gint)row, (gint)col, &error) : NULL;
	if (cell == NULL) {
		fail(inv, error);
		return;
	}
	gst_control_invocation_return_value(inv, cell);
}

/* ------------------------------------------------------------------ */
/* term.title, term.cwd, term.resize                                   */
/* ------------------------------------------------------------------ */

static void
m_term_title(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	GstTerminal *term;
	GError *error;
	const gchar *title;

	(void)server;
	(void)data;
	error = NULL;
	if (!arg_string(gst_control_invocation_get_params(inv), "title", &title, &error) ||
	    (term = get_terminal(&error)) == NULL) {
		fail(inv, error);
		return;
	}
	/* Set through the terminal, as OSC 2 does: the window follows it. */
	if (title != NULL)
		gst_terminal_set_title(term, title);
	gst_control_invocation_return_value(inv, string_node(gst_terminal_get_title(term)));
}

static void
m_term_cwd(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	g_autoptr(JsonBuilder) b = NULL;
	g_autofree gchar *cwd = NULL;
	const gchar *source;

	(void)data;
	source = NULL;
	cwd = current_cwd(server, &source);
	if (cwd == NULL) {
		gst_control_invocation_return_error_literal(inv, GST_CONTROL_ERROR_NOT_FOUND,
			"the working directory is unknown (no OSC 7 from the shell, no /proc)");
		return;
	}
	b = json_builder_new();
	json_builder_begin_object(b);
	add_string_or_null(b, "cwd", cwd);
	add_string_or_null(b, "source", source);
	json_builder_end_object(b);
	gst_control_invocation_return_value(inv, json_builder_get_root(b));
}

/*
 * m_term_resize:
 *
 * Asks the window for room for cols x rows (cell size read off the
 * current window); the terminal follows the window's configure. Without
 * a window the terminal and the PTY are resized directly.
 */
static void
m_term_resize(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	g_autoptr(JsonBuilder) b = NULL;
	JsonObject *params;
	GstTerminal *term;
	GstWindow *window;
	GError *error;
	gint64 want_cols;
	gint64 want_rows;
	gint cols;
	gint rows;

	(void)server;
	(void)data;
	params = gst_control_invocation_get_params(inv);
	error = NULL;
	want_cols = 0;
	want_rows = 0;
	if (!arg_int(params, "cols", &want_cols, &error) ||
	    !arg_int(params, "rows", &want_rows, &error) ||
	    (term = get_terminal(&error)) == NULL) {
		fail(inv, error);
		return;
	}
	gst_terminal_get_size(term, &cols, &rows);
	if (want_cols <= 0)
		want_cols = cols;
	if (want_rows <= 0)
		want_rows = rows;
	if (want_cols > 1000 || want_rows > 1000) {
		gst_control_invocation_return_error_literal(inv, GST_CONTROL_ERROR_INVALID_PARAMS,
			"at most 1000 columns and 1000 rows");
		return;
	}

	window = get_window(NULL);
	if (window != NULL && cols > 0 && rows > 0) {
		GstConfig *config;
		guint border;
		gint cw;
		gint ch;

		config = gst_config_get_default();
		border = gst_config_get_border_px(config);
		cw = ((gint)gst_window_get_width(window) - 2 * (gint)border) / cols;
		ch = ((gint)gst_window_get_height(window) - 2 * (gint)border) / rows;
		if (cw > 0 && ch > 0) {
			gst_window_resize(window, (guint)(want_cols * cw + 2 * border),
				(guint)(want_rows * ch + 2 * border));
		}
	} else {
		GstPty *pty;

		gst_terminal_resize(term, (gint)want_cols, (gint)want_rows);
		pty = get_pty(NULL);
		if (pty != NULL)
			gst_pty_resize(pty, (gint)want_cols, (gint)want_rows);
	}
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "cols");
	json_builder_add_int_value(b, want_cols);
	json_builder_set_member_name(b, "rows");
	json_builder_add_int_value(b, want_rows);
	json_builder_set_member_name(b, "requested");
	json_builder_add_boolean_value(b, window != NULL);
	json_builder_end_object(b);
	gst_control_invocation_return_value(inv, json_builder_get_root(b));
}

/* ------------------------------------------------------------------ */
/* process.*, pty.info                                                 */
/* ------------------------------------------------------------------ */

static void
m_process_foreground(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	JsonNode *result;
	GError *error;

	(void)server;
	(void)data;
	error = NULL;
	result = gst_introspect_foreground(
		gst_module_manager_get_pty(gst_module_manager_get_default()), &error);
	if (result == NULL) {
		fail(inv, error);
		return;
	}
	gst_control_invocation_return_value(inv, result);
}

static void
m_process_idle(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	JsonNode *result;
	GError *error;

	(void)server;
	(void)data;
	error = NULL;
	result = gst_introspect_idle(
		gst_module_manager_get_pty(gst_module_manager_get_default()), &error);
	if (result == NULL) {
		fail(inv, error);
		return;
	}
	gst_control_invocation_return_value(inv, result);
}

static void
m_pty_info(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	GstModuleManager *mgr;

	(void)server;
	(void)data;
	mgr = gst_module_manager_get_default();
	gst_control_invocation_return_value(inv, gst_introspect_pty(
		gst_module_manager_get_terminal(mgr), gst_module_manager_get_pty(mgr)));
}

/* ------------------------------------------------------------------ */
/* command.state, command.wait                                         */
/* ------------------------------------------------------------------ */

static void
m_command_state(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	(void)data;
	gst_control_invocation_return_value(inv, gst_control_server_command_state(server));
}

/*
 * m_command_wait:
 *
 * Answers with the command state once the next command finishes. With
 * if_running, an idle shell answers at once.
 */
static void
m_command_wait(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	g_autoptr(JsonNode) state = NULL;
	JsonObject *params;
	GError *error;
	gboolean if_running;
	gint64 timeout;

	(void)data;
	params = gst_control_invocation_get_params(inv);
	error = NULL;
	if_running = FALSE;
	timeout = 0;
	if (!arg_bool(params, "if_running", &if_running, &error) ||
	    !arg_int(params, "timeout", &timeout, &error)) {
		fail(inv, error);
		return;
	}
	if (!gst_control_server_has_shell_integration(server)) {
		gst_control_invocation_return_error_literal(inv, GST_CONTROL_ERROR_UNSUPPORTED,
			"waiting needs shell integration (OSC 133); the shell sent none yet");
		return;
	}
	state = gst_control_server_command_state(server);
	if (if_running && !json_object_get_boolean_member(json_node_get_object(state), "running")) {
		gst_control_invocation_return_value(inv, g_steal_pointer(&state));
		return;
	}
	gst_control_server_add_command_waiter(server, inv,
		gst_control_server_get_n_finished(server), (guint)CLAMP(timeout, 0, G_MAXUINT));
}

/* ------------------------------------------------------------------ */
/* window.*                                                            */
/* ------------------------------------------------------------------ */

static void
m_window_info(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	g_autoptr(JsonBuilder) b = NULL;
	GstWindow *window;
	GError *error;

	(void)server;
	(void)data;
	error = NULL;
	window = get_window(&error);
	if (window == NULL) {
		fail(inv, error);
		return;
	}
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "backend");
	json_builder_add_string_value(b, backend_name());
	json_builder_set_member_name(b, "width");
	json_builder_add_int_value(b, gst_window_get_width(window));
	json_builder_set_member_name(b, "height");
	json_builder_add_int_value(b, gst_window_get_height(window));
	add_string_or_null(b, "title", gst_window_get_title(window));
	json_builder_set_member_name(b, "visible");
	json_builder_add_boolean_value(b, gst_window_is_visible(window));
	json_builder_end_object(b);
	gst_control_invocation_return_value(inv, json_builder_get_root(b));
}

/*
 * m_window_screenshot:
 *
 * A PNG of the window: written 0600 to "path" (relative paths resolve
 * against gst's working directory; gstctl sends absolute ones) and/or
 * returned base64 with "inline".
 */
static void
m_window_screenshot(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	g_autoptr(JsonBuilder) b = NULL;
	g_autoptr(GBytes) png = NULL;
	JsonObject *params;
	GError *error;
	const gchar *path;
	gboolean inline_png;
	gint width;
	gint height;

	(void)server;
	(void)data;
	params = gst_control_invocation_get_params(inv);
	error = NULL;
	path = NULL;
	inline_png = FALSE;
	if (!arg_string(params, "path", &path, &error) ||
	    !arg_bool(params, "inline", &inline_png, &error)) {
		fail(inv, error);
		return;
	}
	if (path == NULL && !inline_png) {
		gst_control_invocation_return_error_literal(inv, GST_CONTROL_ERROR_INVALID_PARAMS,
			"give 'path' or 'inline': true");
		return;
	}
	png = gst_introspect_screenshot_png(
		gst_module_manager_get_renderer(gst_module_manager_get_default()),
		&width, &height, &error);
	if (png == NULL) {
		fail(inv, error);
		return;
	}
	if (path != NULL) {
		gsize size;
		gconstpointer bytes;

		bytes = g_bytes_get_data(png, &size);
		if (!g_file_set_contents_full(path, (const gchar *)bytes, (gssize)size,
		    G_FILE_SET_CONTENTS_CONSISTENT, 0600, &error)) {
			fail(inv, error);
			return;
		}
	}
	b = json_builder_new();
	json_builder_begin_object(b);
	add_string_or_null(b, "path", path);
	json_builder_set_member_name(b, "bytes");
	json_builder_add_int_value(b, (gint64)g_bytes_get_size(png));
	json_builder_set_member_name(b, "width");
	json_builder_add_int_value(b, width);
	json_builder_set_member_name(b, "height");
	json_builder_add_int_value(b, height);
	if (inline_png) {
		g_autofree gchar *b64 = NULL;

		b64 = g_base64_encode((const guchar *)g_bytes_get_data(png, NULL),
			g_bytes_get_size(png));
		json_builder_set_member_name(b, "png_base64");
		json_builder_add_string_value(b, b64);
	}
	json_builder_end_object(b);
	gst_control_invocation_return_value(inv, json_builder_get_root(b));
}

static void
m_window_urls(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	JsonNode *result;
	GstTerminal *term;
	GError *error;
	const gchar *pattern;

	(void)server;
	(void)data;
	error = NULL;
	if (!arg_string(gst_control_invocation_get_params(inv), "pattern", &pattern, &error) ||
	    (term = get_terminal(&error)) == NULL) {
		fail(inv, error);
		return;
	}
	result = gst_introspect_urls(term, pattern, &error);
	if (result == NULL) {
		fail(inv, error);
		return;
	}
	gst_control_invocation_return_value(inv, result);
}

/* ------------------------------------------------------------------ */
/* actions.list, action.run, zoom, clipboard.set                       */
/* ------------------------------------------------------------------ */

static void
m_actions_list(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	g_autoptr(JsonBuilder) b = NULL;
	GEnumClass *klass;
	guint i;

	(void)server;
	(void)data;
	klass = (GEnumClass *)g_type_class_ref(GST_TYPE_ACTION);
	b = json_builder_new();
	json_builder_begin_array(b);
	for (i = 0; i < klass->n_values; i++) {
		GstAction action;

		action = (GstAction)klass->values[i].value;
		if (action == GST_ACTION_NONE)
			continue;
		json_builder_add_string_value(b, gst_action_to_string(action));
	}
	json_builder_end_array(b);
	g_type_class_unref(klass);
	gst_control_invocation_return_value(inv, json_builder_get_root(b));
}

/* Runs @action and answers {action, performed}. */
static void
run_action(
	GstControlInvocation *inv,
	GstAction             action
){
	g_autoptr(JsonBuilder) b = NULL;
	gboolean performed;

	performed = gst_module_manager_execute_action(gst_module_manager_get_default(), action);
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "action");
	json_builder_add_string_value(b, gst_action_to_string(action));
	json_builder_set_member_name(b, "performed");
	json_builder_add_boolean_value(b, performed);
	json_builder_end_object(b);
	gst_control_invocation_return_value(inv, json_builder_get_root(b));
}

/*
 * action_from_name:
 *
 * An action by its binding name; '-' and '_' are interchangeable
 * ("zoom-in", "zoom_in", "copy_command_output").
 */
static GstAction
action_from_name(const gchar *name)
{
	g_autofree gchar *alt = NULL;
	GstAction action;

	action = gst_action_from_string(name);
	if (action != GST_ACTION_NONE)
		return action;
	alt = g_strdup(name);
	g_strdelimit(alt, "-", '_');
	action = gst_action_from_string(alt);
	if (action != GST_ACTION_NONE)
		return action;
	g_strdelimit(alt, "_", '-');
	return gst_action_from_string(alt);
}

static void
m_action_run(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	GError *error;
	const gchar *name;
	GstAction action;

	(void)server;
	(void)data;
	error = NULL;
	if (!arg_string(gst_control_invocation_get_params(inv), "name", &name, &error)) {
		fail(inv, error);
		return;
	}
	if (name == NULL) {
		gst_control_invocation_return_error_literal(inv, GST_CONTROL_ERROR_INVALID_PARAMS,
			"missing 'name' (actions.list gives them)");
		return;
	}
	action = action_from_name(name);
	if (action == GST_ACTION_NONE) {
		gst_control_invocation_return_error(inv, GST_CONTROL_ERROR_NOT_FOUND,
			"no action '%s' (actions.list gives them)", name);
		return;
	}
	run_action(inv, action);
}

static void
m_zoom(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	GError *error;
	const gchar *op;

	(void)server;
	(void)data;
	error = NULL;
	if (!arg_string(gst_control_invocation_get_params(inv), "op", &op, &error)) {
		fail(inv, error);
		return;
	}
	if (g_strcmp0(op, "in") == 0)
		run_action(inv, GST_ACTION_ZOOM_IN);
	else if (g_strcmp0(op, "out") == 0)
		run_action(inv, GST_ACTION_ZOOM_OUT);
	else if (g_strcmp0(op, "reset") == 0)
		run_action(inv, GST_ACTION_ZOOM_RESET);
	else
		gst_control_invocation_return_error_literal(inv, GST_CONTROL_ERROR_INVALID_PARAMS,
			"'op' must be in, out or reset");
}

static void
m_clipboard_set(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	g_autoptr(JsonBuilder) b = NULL;
	JsonObject *params;
	GstWindow *window;
	GError *error;
	const gchar *text;
	gboolean primary;

	(void)server;
	(void)data;
	params = gst_control_invocation_get_params(inv);
	error = NULL;
	primary = FALSE;
	if (!arg_string(params, "text", &text, &error) ||
	    !arg_bool(params, "primary", &primary, &error)) {
		fail(inv, error);
		return;
	}
	if (text == NULL) {
		gst_control_invocation_return_error_literal(inv, GST_CONTROL_ERROR_INVALID_PARAMS,
			"missing 'text'");
		return;
	}
	window = get_window(&error);
	if (window == NULL) {
		fail(inv, error);
		return;
	}
	gst_window_set_selection(window, text, !primary);
	if (!primary)
		gst_window_copy_to_clipboard(window);
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "selection");
	json_builder_add_string_value(b, primary ? "primary" : "clipboard");
	json_builder_set_member_name(b, "bytes");
	json_builder_add_int_value(b, (gint64)strlen(text));
	json_builder_end_object(b);
	gst_control_invocation_return_value(inv, json_builder_get_root(b));
}

/* ------------------------------------------------------------------ */
/* config.get, config.set                                              */
/* ------------------------------------------------------------------ */

/*
 * scalar_to_json:
 *
 * A scalar as JSON: true/false, an integer or a number when it reads as
 * one (and was not quoted), else a string.
 */
static JsonNode *
scalar_to_json(YamlNode *node)
{
	JsonNode *out;
	const gchar *text;
	gboolean quoted;
	gchar *end;
	gint64 i;
	gdouble d;

	text = yaml_node_get_scalar(node);
	out = json_node_new(JSON_NODE_VALUE);
	quoted = (yaml_node_get_scalar_style(node) == YAML_SCALAR_STYLE_SINGLE_QUOTED ||
		yaml_node_get_scalar_style(node) == YAML_SCALAR_STYLE_DOUBLE_QUOTED);
	if (text == NULL) {
		json_node_init_null(out);
		return out;
	}
	if (!quoted) {
		if (g_strcmp0(text, "true") == 0 || g_strcmp0(text, "false") == 0) {
			json_node_set_boolean(out, text[0] == 't');
			return out;
		}
		/* Only plain decimal numbers: never inf, nan or hex (JSON has no
		 * such values, and json-glib would write invalid text). */
		if (*text != '\0' && strspn(text, "0123456789+-.eE") == strlen(text)) {
			end = NULL;
			i = g_ascii_strtoll(text, &end, 10);
			if (end != NULL && *end == '\0') {
				json_node_set_int(out, i);
				return out;
			}
			end = NULL;
			d = g_ascii_strtod(text, &end);
			if (end != NULL && *end == '\0' && isfinite(d)) {
				json_node_set_double(out, d);
				return out;
			}
		}
	}
	json_node_set_string(out, text);
	return out;
}

JsonNode *
gst_control_yaml_to_json(gpointer yaml_node)
{
	YamlNode *node;
	JsonNode *out;
	guint i;

	node = (YamlNode *)yaml_node;
	if (node == NULL)
		return json_node_new(JSON_NODE_NULL);
	switch (yaml_node_get_node_type(node)) {
	case YAML_NODE_MAPPING: {
		YamlMapping *m;
		JsonObject *object;

		m = yaml_node_get_mapping(node);
		object = json_object_new();
		for (i = 0; i < yaml_mapping_get_size(m); i++)
			json_object_set_member(object, yaml_mapping_get_key(m, i),
				gst_control_yaml_to_json(yaml_mapping_get_value(m, i)));
		out = json_node_new(JSON_NODE_OBJECT);
		json_node_take_object(out, object);
		return out;
	}
	case YAML_NODE_SEQUENCE: {
		YamlSequence *s;
		JsonArray *array;

		s = yaml_node_get_sequence(node);
		array = json_array_new();
		for (i = 0; i < yaml_sequence_get_length(s); i++)
			json_array_add_element(array,
				gst_control_yaml_to_json(yaml_sequence_get_element(s, i)));
		out = json_node_new(JSON_NODE_ARRAY);
		json_node_take_array(out, array);
		return out;
	}
	case YAML_NODE_SCALAR:
		return scalar_to_json(node);
	case YAML_NODE_NULL:
	default:
		return json_node_new(JSON_NODE_NULL);
	}
}

/*
 * m_config_get:
 *
 * The configuration as gst would save it (every section, every module's
 * options, the bindings) as JSON; "key" (dotted: terminal.shell,
 * modules.scrollback.lines, control.name) picks one part.
 */
static void
m_config_get(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	g_autoptr(YamlNode) root = NULL;
	g_auto(GStrv) parts = NULL;
	YamlNode *node;
	GError *error;
	const gchar *key;
	guint i;

	(void)server;
	(void)data;
	error = NULL;
	if (!arg_string(gst_control_invocation_get_params(inv), "key", &key, &error)) {
		fail(inv, error);
		return;
	}
	root = (YamlNode *)gst_config_to_yaml_node(gst_config_get_default());
	if (root == NULL) {
		gst_control_invocation_return_error_literal(inv, GST_CONTROL_ERROR_FAILED,
			"cannot build the configuration");
		return;
	}
	if (key == NULL || *key == '\0') {
		gst_control_invocation_return_value(inv, gst_control_yaml_to_json(root));
		return;
	}

	/* Walk the dotted key through the mappings. */
	parts = g_strsplit(key, ".", -1);
	node = root;
	for (i = 0; node != NULL && parts[i] != NULL; i++) {
		YamlMapping *m;

		if (yaml_node_get_node_type(node) != YAML_NODE_MAPPING) {
			node = NULL;
			break;
		}
		m = yaml_node_get_mapping(node);
		node = yaml_mapping_has_member(m, parts[i])
			? yaml_mapping_get_member(m, parts[i]) : NULL;
	}
	if (node == NULL) {
		gst_control_invocation_return_error(inv, GST_CONTROL_ERROR_NOT_FOUND,
			"unknown config key '%s' (config.get without a key shows them all)", key);
		return;
	}
	gst_control_invocation_return_value(inv, gst_control_yaml_to_json(node));
}

/*
 * m_config_set:
 *
 * The keys that can change at runtime: window.title (the window and the
 * terminal title) and window.opacity (0.0 to 1.0).
 */
static void
m_config_set(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	g_autoptr(JsonBuilder) b = NULL;
	JsonObject *params;
	JsonNode *value;
	GstWindow *window;
	GError *error;
	const gchar *key;

	(void)server;
	(void)data;
	params = gst_control_invocation_get_params(inv);
	error = NULL;
	if (!arg_string(params, "key", &key, &error)) {
		fail(inv, error);
		return;
	}
	value = member(params, "value");
	if (key == NULL || value == NULL || !JSON_NODE_HOLDS_VALUE(value)) {
		gst_control_invocation_return_error_literal(inv, GST_CONTROL_ERROR_INVALID_PARAMS,
			"'key' and a scalar 'value' are required");
		return;
	}
	window = get_window(&error);
	if (window == NULL) {
		fail(inv, error);
		return;
	}

	if (g_strcmp0(key, "window.title") == 0) {
		GstTerminal *term;
		const gchar *title;

		if (json_node_get_value_type(value) != G_TYPE_STRING) {
			gst_control_invocation_return_error_literal(inv,
				GST_CONTROL_ERROR_INVALID_PARAMS, "window.title takes a string");
			return;
		}
		title = json_node_get_string(value);
		term = get_terminal(NULL);
		if (term != NULL)
			gst_terminal_set_title(term, title);
		else
			gst_window_set_title(window, title);
	} else if (g_strcmp0(key, "window.opacity") == 0) {
		gdouble opacity;

		if (json_node_get_value_type(value) == G_TYPE_STRING)
			opacity = g_ascii_strtod(json_node_get_string(value), NULL);
		else if (json_node_get_value_type(value) == G_TYPE_DOUBLE ||
		         json_node_get_value_type(value) == G_TYPE_INT64)
			opacity = json_node_get_double(value);
		else {
			gst_control_invocation_return_error_literal(inv,
				GST_CONTROL_ERROR_INVALID_PARAMS, "window.opacity takes a number");
			return;
		}
		gst_window_set_opacity(window, CLAMP(opacity, 0.0, 1.0));
	} else {
		gst_control_invocation_return_error(inv, GST_CONTROL_ERROR_NOT_FOUND,
			"'%s' cannot change at runtime (window.title, window.opacity can)", key);
		return;
	}
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "key");
	json_builder_add_string_value(b, key);
	json_builder_set_member_name(b, "value");
	json_builder_add_value(b, json_node_copy(value));
	json_builder_end_object(b);
	gst_control_invocation_return_value(inv, json_builder_get_root(b));
}

/* ------------------------------------------------------------------ */
/* modules.list, modules.toggle                                        */
/* ------------------------------------------------------------------ */

static JsonNode *
module_node(GstModule *module)
{
	g_autoptr(JsonBuilder) b = NULL;
	const gchar *description;

	description = gst_module_get_description(module);
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "name");
	json_builder_add_string_value(b, gst_module_get_name(module));
	json_builder_set_member_name(b, "description");
	json_builder_add_string_value(b, description != NULL ? description : "");
	json_builder_set_member_name(b, "active");
	json_builder_add_boolean_value(b, gst_module_is_active(module));
	json_builder_set_member_name(b, "priority");
	json_builder_add_int_value(b, gst_module_get_priority(module));
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

static gint
compare_infos(
	gconstpointer a,
	gconstpointer b
){
	return g_strcmp0(gst_module_info_get_name((GstModuleInfo *)a),
		gst_module_info_get_name((GstModuleInfo *)b));
}

static void
m_modules_list(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	GstModuleManager *mgr;
	JsonArray *array;
	JsonNode *out;
	GList *infos;
	GList *l;

	(void)server;
	(void)data;
	mgr = gst_module_manager_get_default();
	infos = g_list_sort(gst_module_manager_list_modules(mgr), compare_infos);
	array = json_array_new();
	for (l = infos; l != NULL; l = l->next) {
		GstModule *module;

		module = gst_module_manager_get_module(mgr,
			gst_module_info_get_name((GstModuleInfo *)l->data));
		if (module != NULL)
			json_array_add_element(array, module_node(module));
	}
	g_list_free_full(infos, (GDestroyNotify)gst_module_info_free);
	out = json_node_new(JSON_NODE_ARRAY);
	json_node_take_array(out, array);
	gst_control_invocation_return_value(inv, out);
}

static void
m_modules_toggle(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	JsonObject *params;
	GstModule *module;
	GError *error;
	const gchar *name;
	gboolean enable;

	(void)data;
	params = gst_control_invocation_get_params(inv);
	error = NULL;
	if (!arg_string(params, "name", &name, &error)) {
		fail(inv, error);
		return;
	}
	if (name == NULL) {
		gst_control_invocation_return_error_literal(inv, GST_CONTROL_ERROR_INVALID_PARAMS,
			"missing 'name' (modules.list gives them)");
		return;
	}
	module = gst_module_manager_get_module(gst_module_manager_get_default(), name);
	if (module == NULL) {
		gst_control_invocation_return_error(inv, GST_CONTROL_ERROR_NOT_FOUND,
			"no module '%s' is loaded (modules.list gives them)", name);
		return;
	}

	/* Without "enabled" the module flips. */
	enable = !gst_module_is_active(module);
	if (!arg_bool(params, "enabled", &enable, &error)) {
		fail(inv, error);
		return;
	}
	if (enable && !gst_module_is_active(module))
		gst_module_activate(module);
	else if (!enable && gst_module_is_active(module))
		gst_module_deactivate(module);
	if (enable != gst_module_is_active(module)) {
		gst_control_invocation_return_error(inv, GST_CONTROL_ERROR_FAILED,
			"module '%s' did not %s", name, enable ? "activate" : "deactivate");
		return;
	}

	/* Its control methods follow its state. */
	gst_control_server_refresh_providers(server);
	gst_control_invocation_return_value(inv, module_node(module));
}

/* ------------------------------------------------------------------ */
/* Table                                                               */
/* ------------------------------------------------------------------ */

typedef struct {
	const gchar          *name;
	const gchar          *description;
	const gchar          *params;
	GstControlMethodFunc  handler;
} GstControlCoreMethod;

static const GstControlCoreMethod core_methods[] = {
	{ "instance.info", "pid, version, backend, name, size, title, cwd, shell, focus time",
	  "{}", m_instance_info },
	{ "term.send", "Write text to the shell as if typed; wait: answer when the command "
	  "finishes (needs OSC 133)",
	  "{text: string, paste?: bool, enter?: bool, wait?: bool, timeout?: ms (0 = none)}",
	  m_term_send },
	{ "term.keys", "Press keys for the program in the terminal (\"C-c\", \"Up\", \"M-x\")",
	  "{keys: string (space-separated) | [string]}", m_term_keys },
	{ "term.screen", "The visible screen as lines", "{attributes?: bool}", m_term_screen },
	{ "term.text", "The visible screen as one string", "{trim?: bool (true)}", m_term_text },
	{ "term.cursor", "Cursor position, character under it, visibility, shape", "{}",
	  m_term_cursor },
	{ "term.cell", "One cell's character, colours and attributes", "{row: int, col: int}",
	  m_term_cell },
	{ "term.title", "The title; with title, set it (as OSC 2 would)", "{title?: string}",
	  m_term_title },
	{ "term.cwd", "The shell's directory: OSC 7, else /proc", "{}", m_term_cwd },
	{ "term.resize", "Resize to cols x rows (the window follows)",
	  "{cols?: int, rows?: int}", m_term_resize },
	{ "process.foreground", "The foreground process: pid, command, cmdline", "{}",
	  m_process_foreground },
	{ "process.idle", "Whether the shell is the foreground process", "{}", m_process_idle },
	{ "pty.info", "PTY size, child pid, running, slave device", "{}", m_pty_info },
	{ "command.state", "The OSC 133 command state", "{}", m_command_state },
	{ "command.wait", "Answer when the next command finishes (OSC 133;D)",
	  "{timeout?: ms (0 = none), if_running?: bool}", m_command_wait },
	{ "window.info", "Window backend, size, title, visibility", "{}", m_window_info },
	{ "window.screenshot", "A PNG of the window, to a file and/or inline",
	  "{path?: string, inline?: bool}", m_window_screenshot },
	{ "window.urls", "URLs on the visible screen", "{pattern?: regex}", m_window_urls },
	{ "actions.list", "Every bindable action name", "{}", m_actions_list },
	{ "action.run", "Run an action as its key binding would", "{name: string}",
	  m_action_run },
	{ "zoom", "Change the font size", "{op: in|out|reset}", m_zoom },
	{ "clipboard.set", "Put text on the clipboard (or the primary selection)",
	  "{text: string, primary?: bool}", m_clipboard_set },
	{ "config.get", "The configuration, or one dotted key of it", "{key?: string}",
	  m_config_get },
	{ "config.set", "Change window.title or window.opacity at runtime",
	  "{key: string, value: scalar}", m_config_set },
	{ "modules.list", "The loaded modules", "{}", m_modules_list },
	{ "modules.toggle", "Switch a module on or off (none: flip)",
	  "{name: string, enabled?: bool}", m_modules_toggle },
};

void
gst_control_methods_register(GstControlServer *server)
{
	guint i;

	for (i = 0; i < G_N_ELEMENTS(core_methods); i++) {
		gst_control_server_add_method(server, core_methods[i].name,
			core_methods[i].description, core_methods[i].params,
			core_methods[i].handler, NULL, NULL);
	}
}
