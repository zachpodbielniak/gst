/*
 * gstctl.c - drive a running gst from the shell
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A client of the control socket every gst opens (control.enabled, on by
 * default) at $XDG_RUNTIME_DIR/gst/<pid>-XXXXXX/control.sock: list the
 * instances, pick one (-S PATH, -i PID|NAME, $GST_INSTANCE, the only one
 * running, else the most recently focused), send a command (type text,
 * press keys, read the screen or the history, wait for a command, run an
 * action, take a screenshot), print the result as text or JSON (-j),
 * follow the event stream (watch), or send the same command to every
 * instance (-a). Everything the socket offers is reachable with
 * `call METHOD`. See docs/gstctl.org and docs/control.org.
 */

#include <gst.h>
#include <control/gst-control.h>

#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* Exit statuses. */
#define GSTCTL_EXIT_OK          (0)
#define GSTCTL_EXIT_FAILED      (1)  /* the command failed (the instance said why) */
#define GSTCTL_EXIT_USAGE       (2)
#define GSTCTL_EXIT_NO_INSTANCE (3)  /* no instance, or it could not be reached */
#define GSTCTL_EXIT_REFUSED     (4)  /* refused (permission denied) */

static gchar    *opt_instance = NULL;
static gchar    *opt_socket = NULL;
static gboolean  opt_json = FALSE;
static gboolean  opt_pretty = FALSE;
static gboolean  opt_all = FALSE;
static gdouble   opt_timeout = -1.0;   /* < 0: not given (30 s, or none for waits) */
static gboolean  opt_quiet = FALSE;
static gchar    *opt_completion = NULL;
static gboolean  opt_version = FALSE;
static gboolean  opt_license = FALSE;

static GOptionEntry entries[] = {
	{ "instance", 'i', 0, G_OPTION_ARG_STRING, &opt_instance,
	  "The instance to talk to: a pid, a control.name or a runtime directory id (default: "
	  "$GST_INSTANCE, else the only one running, else the most recently focused)", "ID" },
	{ "socket", 'S', 0, G_OPTION_ARG_FILENAME, &opt_socket,
	  "A control socket's path instead of an instance", "PATH" },
	{ "all", 'a', 0, G_OPTION_ARG_NONE, &opt_all,
	  "Send the command to every running instance", NULL },
	{ "json", 'j', 0, G_OPTION_ARG_NONE, &opt_json,
	  "Print results as JSON (one line; -p to indent)", NULL },
	{ "pretty", 'p', 0, G_OPTION_ARG_NONE, &opt_pretty,
	  "Indent JSON output", NULL },
	{ "timeout", 'T', 0, G_OPTION_ARG_DOUBLE, &opt_timeout,
	  "Seconds to wait for a reply (0: forever; default 30, none for wait and send --wait)",
	  "S" },
	{ "quiet", 'q', 0, G_OPTION_ARG_NONE, &opt_quiet,
	  "Print nothing on success", NULL },
	{ "completion", 0, 0, G_OPTION_ARG_STRING, &opt_completion,
	  "Print a shell completion script (bash) and exit", "SHELL" },
	{ "version", 'V', 0, G_OPTION_ARG_NONE, &opt_version,
	  "Print the version and exit", NULL },
	{ "license", 0, 0, G_OPTION_ARG_NONE, &opt_license,
	  "Print the license and exit", NULL },
	{ NULL }
};

static const gchar license_text[] =
	"gstctl - drive a running gst\n"
	"Copyright (C) 2026 Zach Podbielniak\n"
	"\n"
	"This program is free software: you can redistribute it and/or modify\n"
	"it under the terms of the GNU Affero General Public License as published\n"
	"by the Free Software Foundation, either version 3 of the License, or\n"
	"(at your option) any later version.\n"
	"\n"
	"This program is distributed in the hope that it will be useful,\n"
	"but WITHOUT ANY WARRANTY; without even the implied warranty of\n"
	"MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the\n"
	"GNU Affero General Public License for more details.\n"
	"\n"
	"You should have received a copy of the GNU Affero General Public License\n"
	"along with this program.  If not, see <https://www.gnu.org/licenses/>.\n";

static const gchar help_description[] =
	"Options may come before or after the command; \"--\" ends them. After call,\n"
	"keys, send, title and clipboard every word is the command's (put options\n"
	"before those); a --word a command does not know is text.\n"
	"\n"
	"Commands (gstctl help COMMAND tells one):\n"
	"  list                        the running instances\n"
	"  info                        this instance: pid, version, size, title, cwd\n"
	"  send TEXT... [--enter] [--paste] [--wait]\n"
	"                              type TEXT into the shell (--wait: until the\n"
	"                              command finishes; exits with its status)\n"
	"  keys KEY...                 press keys: C-c, M-x, Up, Enter, F5, S-Tab\n"
	"  screen [--attrs]            the visible screen as text\n"
	"  scrollback [N] [--offset N] the last N history lines (scrollback module)\n"
	"  search PATTERN [--limit N] [--case]   regex search of the history\n"
	"  scroll up|down [N], scroll top|bottom  move the history view\n"
	"  cursor, cell ROW COL        the cursor, one cell's attributes\n"
	"  title [TITLE], cwd          the title (set it), the shell's directory\n"
	"  fg, idle, pty               the foreground process, idle?, the PTY\n"
	"  status, wait [--if-running] the command state (OSC 133), wait for a\n"
	"                              command to finish (exits with its status)\n"
	"  prompts, last-output        prompts and last output (shell_integration)\n"
	"  progress                    the OSC 9;4 progress (progress module)\n"
	"  resize COLSxROWS, window    resize; window size and backend\n"
	"  urls [--pattern RE]         URLs on the screen\n"
	"  screenshot FILE             write a PNG of the window\n"
	"  actions, action NAME        list, run a key-binding action\n"
	"  zoom in|out|reset           change the font size\n"
	"  clipboard TEXT... [--primary]   put TEXT on the clipboard\n"
	"  config [KEY [VALUE]], modules, module NAME [on|off]\n"
	"  methods                     every method of the control socket\n"
	"  watch [TOPIC...]            print events until interrupted (title, cwd,\n"
	"                              bell, focus, resize, child, command,\n"
	"                              progress, notify; output only when named)\n"
	"  call METHOD [JSON|K=V...]   a raw JSON-RPC call\n"
	"  help [COMMAND|--names]      this list, one command, or the names\n"
	"\n"
	"Exit status: 0 ok, 1 the command failed, 2 usage, 3 no instance (or it\n"
	"could not be reached), 4 refused. wait and send --wait exit with the\n"
	"finished command's status instead (0 when the shell sent none).\n"
	"\n"
	"Examples:\n"
	"  gstctl list\n"
	"  gstctl send 'make -j8' --enter --wait && echo built\n"
	"  gstctl keys C-c\n"
	"  gstctl keys Up Enter\n"
	"  gstctl screen | rg error\n"
	"  gstctl scrollback 200 > history.txt\n"
	"  gstctl search 'warning:' --limit 20\n"
	"  gstctl -j fg | yq -p json '.command'\n"
	"  gstctl cwd\n"
	"  gstctl title 'build box'\n"
	"  gstctl screenshot shot.png\n"
	"  gstctl action copy-command-output\n"
	"  gstctl zoom in\n"
	"  gstctl config modules.scrollback.lines\n"
	"  gstctl config window.opacity 0.85\n"
	"  gstctl module transparency on\n"
	"  gstctl watch command cwd\n"
	"  gstctl -i work send 'git status' --enter\n"
	"  gstctl -a title\n"
	"  gstctl call term.cursor\n"
	"  gstctl call term.send text='ls -la' enter=true\n"
	"  source <(gstctl --completion bash)\n";

static const gchar bash_completion[] =
	"# bash completion for gstctl (source <(gstctl --completion bash))\n"
	"_gstctl() {\n"
	"\tlocal cur prev words cword cmd i\n"
	"\t_init_completion 2>/dev/null || { cur=\"${COMP_WORDS[COMP_CWORD]}\"; "
	"prev=\"${COMP_WORDS[COMP_CWORD-1]}\"; words=(\"${COMP_WORDS[@]}\"); cword=${COMP_CWORD}; }\n"
	"\tcase \"${prev}\" in\n"
	"\t\t-i|--instance)\n"
	"\t\t\tmapfile -t COMPREPLY < <(compgen -W \"$(gstctl list --names 2>/dev/null)\" -- \"${cur}\"); return ;;\n"
	"\t\t-S|--socket)\n"
	"\t\t\tmapfile -t COMPREPLY < <(compgen -f -- \"${cur}\"); return ;;\n"
	"\t\t--completion)\n"
	"\t\t\tmapfile -t COMPREPLY < <(compgen -W \"bash\" -- \"${cur}\"); return ;;\n"
	"\tesac\n"
	"\tif [[ \"${cur}\" == -* ]]; then\n"
	"\t\tmapfile -t COMPREPLY < <(compgen -W \"-i --instance -S --socket -a --all -j --json -p --pretty "
	"-T --timeout -q --quiet --completion -V --version --license -h --help --enter --paste --wait "
	"--attrs --offset --limit --case --pattern --primary --if-running --names\" -- \"${cur}\"); return\n"
	"\tfi\n"
	"\tcmd=\"\"\n"
	"\tfor (( i = 1; i < cword; i++ )); do\n"
	"\t\tcase \"${words[i]}\" in\n"
	"\t\t\t-i|--instance|-S|--socket|-T|--timeout|--completion|--offset|--limit|--pattern) (( i++ )) ;;\n"
	"\t\t\t-*) ;;\n"
	"\t\t\t*) cmd=\"${words[i]}\"; break ;;\n"
	"\t\tesac\n"
	"\tdone\n"
	"\tcase \"${cmd}\" in\n"
	"\t\t\"\") mapfile -t COMPREPLY < <(compgen -W \"$(gstctl help --names 2>/dev/null)\" -- \"${cur}\") ;;\n"
	"\t\taction) mapfile -t COMPREPLY < <(compgen -W \"$(gstctl actions --names 2>/dev/null)\" -- \"${cur}\") ;;\n"
	"\t\tmodule) mapfile -t COMPREPLY < <(compgen -W \"$(gstctl modules --names 2>/dev/null) on off\" -- \"${cur}\") ;;\n"
	"\t\tzoom) mapfile -t COMPREPLY < <(compgen -W \"in out reset\" -- \"${cur}\") ;;\n"
	"\t\tscroll) mapfile -t COMPREPLY < <(compgen -W \"up down top bottom\" -- \"${cur}\") ;;\n"
	"\t\tkeys) mapfile -t COMPREPLY < <(compgen -W \"Enter Tab Escape BackSpace Up Down Left Right "
	"Home End PageUp PageDown Delete Insert F1 F2 F3 F4 F5 F6 F7 F8 F9 F10 F11 F12 C-c C-d C-z C-l\" -- \"${cur}\") ;;\n"
	"\t\twatch) mapfile -t COMPREPLY < <(compgen -W \"title cwd bell focus resize child command progress notify output\" -- \"${cur}\") ;;\n"
	"\t\thelp) mapfile -t COMPREPLY < <(compgen -W \"$(gstctl help --names 2>/dev/null) --names\" -- \"${cur}\") ;;\n"
	"\t\tcall) mapfile -t COMPREPLY < <(compgen -W \"$(gstctl methods --names 2>/dev/null)\" -- \"${cur}\") ;;\n"
	"\t\tscreenshot) mapfile -t COMPREPLY < <(compgen -f -- \"${cur}\") ;;\n"
	"\t\t*) COMPREPLY=() ;;\n"
	"\tesac\n"
	"}\n"
	"complete -F _gstctl gstctl\n";

/* ------------------------------------------------------------------ */
/* Output                                                              */
/* ------------------------------------------------------------------ */

static gchar *
json_text(JsonNode *node)
{
	g_autoptr(JsonGenerator) generator = NULL;

	generator = json_generator_new();
	json_generator_set_pretty(generator, opt_pretty);
	json_generator_set_root(generator, node);
	return json_generator_to_data(generator, NULL);
}

/* A value on one line for the human form. */
static gchar *
scalar_text(JsonNode *node)
{
	GType type;

	if (node == NULL || JSON_NODE_HOLDS_NULL(node))
		return g_strdup("-");
	if (!JSON_NODE_HOLDS_VALUE(node))
		return json_text(node);
	type = json_node_get_value_type(node);
	if (type == G_TYPE_STRING)
		return g_strdup(json_node_get_string(node));
	if (type == G_TYPE_BOOLEAN)
		return g_strdup(json_node_get_boolean(node) ? "yes" : "no");
	if (type == G_TYPE_INT64)
		return g_strdup_printf("%" G_GINT64_FORMAT, json_node_get_int(node));
	if (type == G_TYPE_DOUBLE) {
		gchar buffer[G_ASCII_DTOSTR_BUF_SIZE];

		return g_strdup(g_ascii_formatd(buffer, sizeof(buffer), "%.2f",
			json_node_get_double(node)));
	}
	return json_text(node);
}

/* An object of scalars fits one line. */
static gboolean
is_flat(JsonObject *object)
{
	g_autoptr(GList) members = NULL;
	GList *l;

	members = json_object_get_members(object);
	for (l = members; l != NULL; l = l->next) {
		JsonNode *node;

		node = json_object_get_member(object, (const gchar *)l->data);
		if (JSON_NODE_HOLDS_OBJECT(node) || JSON_NODE_HOLDS_ARRAY(node))
			return FALSE;
	}
	return TRUE;
}

/* "key: value  key: value" */
static gchar *
flat_line(JsonObject *object)
{
	g_autoptr(GList) members = NULL;
	GString *line;
	GList *l;

	members = json_object_get_members(object);
	line = g_string_new(NULL);
	for (l = members; l != NULL; l = l->next) {
		g_autofree gchar *value = NULL;

		value = scalar_text(json_object_get_member(object, (const gchar *)l->data));
		g_string_append_printf(line, "%s%s: %s", line->len > 0 ? "  " : "",
			(const gchar *)l->data, value);
	}
	return g_string_free(line, FALSE);
}

/* Any JSON as indented "key: value" lines. */
static void
print_human(
	JsonNode    *node,
	guint        indent,
	const gchar *key
){
	g_autofree gchar *pad = NULL;

	pad = g_strnfill(indent * 2, ' ');
	if (JSON_NODE_HOLDS_OBJECT(node)) {
		g_autoptr(GList) members = NULL;
		JsonObject *object;
		GList *l;

		object = json_node_get_object(node);
		if (key != NULL)
			g_print("%s%s:\n", pad, key);
		members = json_object_get_members(object);
		for (l = members; l != NULL; l = l->next)
			print_human(json_object_get_member(object, (const gchar *)l->data),
				key != NULL ? indent + 1 : indent, (const gchar *)l->data);
		return;
	}
	if (JSON_NODE_HOLDS_ARRAY(node)) {
		g_autofree gchar *inner = NULL;
		JsonArray *array;
		guint i;

		array = json_node_get_array(node);
		inner = g_strnfill((key != NULL ? indent + 1 : indent) * 2, ' ');
		if (key != NULL)
			g_print("%s%s:%s\n", pad, key,
				json_array_get_length(array) == 0 ? " (none)" : "");
		for (i = 0; i < json_array_get_length(array); i++) {
			JsonNode *item;

			item = json_array_get_element(array, i);
			if (JSON_NODE_HOLDS_OBJECT(item) && is_flat(json_node_get_object(item))) {
				g_autofree gchar *line = NULL;

				line = flat_line(json_node_get_object(item));
				g_print("%s- %s\n", inner, line);
			} else if (JSON_NODE_HOLDS_VALUE(item) || JSON_NODE_HOLDS_NULL(item)) {
				g_autofree gchar *value = NULL;

				value = scalar_text(item);
				g_print("%s- %s\n", inner, value);
			} else {
				g_print("%s-\n", inner);
				print_human(item, (key != NULL ? indent + 1 : indent) + 1, NULL);
			}
		}
		return;
	}
	{
		g_autofree gchar *value = NULL;

		value = scalar_text(node);
		if (key != NULL)
			g_print("%s%s: %s\n", pad, key, value);
		else
			g_print("%s%s\n", pad, value);
	}
}

static const gchar *
str_member(
	JsonObject  *object,
	const gchar *name
){
	JsonNode *node;

	if (object == NULL || !json_object_has_member(object, name))
		return "";
	node = json_object_get_member(object, name);
	if (!JSON_NODE_HOLDS_VALUE(node) || json_node_get_value_type(node) != G_TYPE_STRING)
		return "";
	return json_node_get_string(node);
}

static gint64
int_member(
	JsonObject  *object,
	const gchar *name
){
	JsonNode *node;

	if (object == NULL || !json_object_has_member(object, name))
		return 0;
	node = json_object_get_member(object, name);
	if (!JSON_NODE_HOLDS_VALUE(node))
		return 0;
	if (json_node_get_value_type(node) == G_TYPE_INT64)
		return json_node_get_int(node);
	if (json_node_get_value_type(node) == G_TYPE_DOUBLE)
		return (gint64)json_node_get_double(node);
	return 0;
}

static gboolean
bool_member(
	JsonObject  *object,
	const gchar *name
){
	JsonNode *node;

	if (object == NULL || !json_object_has_member(object, name))
		return FALSE;
	node = json_object_get_member(object, name);
	return (JSON_NODE_HOLDS_VALUE(node) &&
		json_node_get_value_type(node) == G_TYPE_BOOLEAN && json_node_get_boolean(node));
}

/* The lines array member of @object, printed one per line. */
static void
print_lines(
	JsonObject  *object,
	const gchar *member,
	gboolean     reversed
){
	JsonArray *lines;
	guint n;
	guint i;

	if (object == NULL || !json_object_has_member(object, member) ||
	    !JSON_NODE_HOLDS_ARRAY(json_object_get_member(object, member)))
		return;
	lines = json_object_get_array_member(object, member);
	n = json_array_get_length(lines);
	for (i = 0; i < n; i++) {
		JsonNode *line;

		line = json_array_get_element(lines, reversed ? n - 1 - i : i);
		if (JSON_NODE_HOLDS_VALUE(line) && json_node_get_value_type(line) == G_TYPE_STRING)
			g_print("%s\n", json_node_get_string(line));
	}
}

/* The human form of command @name's result. */
static void
print_for(
	const gchar *name,
	JsonNode    *result
){
	JsonObject *object;
	JsonArray *array;
	guint i;

	object = JSON_NODE_HOLDS_OBJECT(result) ? json_node_get_object(result) : NULL;
	array = JSON_NODE_HOLDS_ARRAY(result) ? json_node_get_array(result) : NULL;

	/* 1. Silent on success: input and side effects. */
	if (g_strcmp0(name, "send") == 0 || g_strcmp0(name, "keys") == 0 ||
	    g_strcmp0(name, "clipboard") == 0 || g_strcmp0(name, "zoom") == 0 ||
	    g_strcmp0(name, "action") == 0 || g_strcmp0(name, "resize") == 0 ||
	    g_strcmp0(name, "scroll") == 0 || g_strcmp0(name, "wait") == 0)
		return;

	/* 2. Text as it is. */
	if (JSON_NODE_HOLDS_VALUE(result) && json_node_get_value_type(result) == G_TYPE_STRING) {
		const gchar *text;

		text = json_node_get_string(result);
		g_print("%s%s", text, (*text != '\0' && !g_str_has_suffix(text, "\n")) ? "\n" : "");
		return;
	}

	/* 3. The per-command forms. */
	if (g_strcmp0(name, "screen") == 0 && object != NULL) {
		guint n;

		/* --attrs: every line's text, then its cells as JSON. */
		array = json_object_get_array_member(object, "lines");
		n = json_array_get_length(array);
		for (i = 0; i < n; i++) {
			JsonNode *line;

			line = json_array_get_element(array, i);
			if (JSON_NODE_HOLDS_OBJECT(line)) {
				g_autofree gchar *cells = NULL;

				cells = json_text(json_object_get_member(json_node_get_object(line), "cells"));
				g_print("%s\n  %s\n", str_member(json_node_get_object(line), "text"), cells);
			}
		}
		return;
	}
	if (g_strcmp0(name, "scrollback") == 0) {
		/* Oldest first, as the terminal showed it. */
		print_lines(object, "lines", TRUE);
		return;
	}
	if (g_strcmp0(name, "last-output") == 0) {
		print_lines(object, "lines", FALSE);
		return;
	}
	if (g_strcmp0(name, "search") == 0 && object != NULL) {
		array = json_object_get_array_member(object, "matches");
		for (i = 0; array != NULL && i < json_array_get_length(array); i++) {
			JsonObject *m;

			m = json_array_get_object_element(array, i);
			g_print("%" G_GINT64_FORMAT ": %s\n", int_member(m, "line_index"),
				str_member(m, "text"));
		}
		return;
	}
	if (g_strcmp0(name, "urls") == 0 && object != NULL) {
		array = json_object_get_array_member(object, "urls");
		for (i = 0; array != NULL && i < json_array_get_length(array); i++) {
			JsonObject *u;

			u = json_array_get_object_element(array, i);
			g_print("%" G_GINT64_FORMAT ":%" G_GINT64_FORMAT "\t%s\n", int_member(u, "row"),
				int_member(u, "start_col"), str_member(u, "url"));
		}
		return;
	}
	if (g_strcmp0(name, "cwd") == 0 && object != NULL) {
		g_print("%s\n", str_member(object, "cwd"));
		return;
	}
	if (g_strcmp0(name, "fg") == 0 && object != NULL) {
		g_print("%" G_GINT64_FORMAT "\t%s\t%s\n", int_member(object, "pid"),
			str_member(object, "command"), str_member(object, "cmdline"));
		return;
	}
	if (g_strcmp0(name, "idle") == 0 && object != NULL) {
		g_print("%s\n", bool_member(object, "idle") ? "idle" : "busy");
		return;
	}
	if (g_strcmp0(name, "screenshot") == 0 && object != NULL) {
		g_print("%s\n", str_member(object, "path"));
		return;
	}
	if (g_strcmp0(name, "modules") == 0 && array != NULL) {
		for (i = 0; i < json_array_get_length(array); i++) {
			JsonObject *m;

			m = json_array_get_object_element(array, i);
			g_print("%-18s %-3s %s\n", str_member(m, "name"),
				bool_member(m, "active") ? "on" : "off", str_member(m, "description"));
		}
		return;
	}
	if (g_strcmp0(name, "methods") == 0 && array != NULL) {
		for (i = 0; i < json_array_get_length(array); i++) {
			JsonObject *m;

			m = json_array_get_object_element(array, i);
			g_print("%-22s %s%s%s%s\n", str_member(m, "name"), str_member(m, "description"),
				JSON_NODE_HOLDS_NULL(json_object_get_member(m, "provider")) ? "" : " [",
				JSON_NODE_HOLDS_NULL(json_object_get_member(m, "provider")) ? ""
					: str_member(m, "provider"),
				JSON_NODE_HOLDS_NULL(json_object_get_member(m, "provider")) ? "" : "]");
		}
		return;
	}
	if (g_strcmp0(name, "prompts") == 0 && object != NULL) {
		array = json_object_get_array_member(object, "prompts");
		for (i = 0; array != NULL && i < json_array_get_length(array); i++) {
			JsonObject *p;
			JsonNode *exit_node;

			p = json_array_get_object_element(array, i);
			exit_node = json_object_get_member(p, "exit");
			g_print("%-4" G_GINT64_FORMAT " %-6s %s\n", int_member(p, "index"),
				(exit_node == NULL || JSON_NODE_HOLDS_NULL(exit_node)) ? "-" :
					(json_node_get_int(exit_node) == 0 ? "ok" : "fail"),
				str_member(p, "command"));
		}
		return;
	}

	/* 4. Anything else. */
	print_human(result, 0, NULL);
}

static void
print_result(
	const gchar *name,
	const gchar *instance,
	JsonNode    *result
){
	if (opt_quiet)
		return;
	if (opt_json) {
		g_autofree gchar *text = NULL;

		text = json_text(result);
		if (opt_all) {
			g_autoptr(JsonNode) name = NULL;
			g_autofree gchar *quoted = NULL;

			name = json_node_new(JSON_NODE_VALUE);
			json_node_set_string(name, instance);
			quoted = json_to_string(name, FALSE);
			g_print("{\"instance\":%s,\"result\":%s}\n", quoted, text);
		} else {
			g_print("%s\n", text);
		}
		return;
	}
	if (opt_all)
		g_print("[%s]\n", instance);
	print_for(name, result);
}

/* ------------------------------------------------------------------ */
/* Commands                                                            */
/* ------------------------------------------------------------------ */

/* A command's words: positional arguments and --flags. */
typedef struct {
	GPtrArray  *args;    /* gchar* (borrowed) */
	GHashTable *flags;   /* name -> value ("" for a switch); borrowed / static */
} GstctlWords;

/* Command flags that take a value. */
static const gchar * const valued_flags[] = {
	"offset", "limit", "pattern", NULL
};

/*
 * Command switches. Any other `--word` is an argument, so text such as
 * `gstctl send git commit --amend --enter` keeps its --amend.
 */
static const gchar * const switch_flags[] = {
	"enter", "paste", "wait", "attrs", "case", "primary", "if-running", "names", NULL
};

typedef gboolean (*GstctlBuildFunc)(
	GstctlWords  *w,
	JsonObject   *params,
	GError      **error
);

typedef struct {
	const gchar     *name;
	const gchar     *method;      /* NULL: handled locally or chosen by the words */
	const gchar     *usage;
	const gchar     *summary;
	gint             min_args;
	gint             max_args;    /* -1: any */
	gboolean         literal;     /* every word after the command is an argument */
	GstctlBuildFunc  build;
} GstctlCommand;

static gboolean
usage_error(
	GError      **error,
	const gchar  *format,
	...
) G_GNUC_PRINTF(2, 3);

static gboolean
usage_error(
	GError      **error,
	const gchar  *format,
	...
){
	g_autofree gchar *message = NULL;
	va_list ap;

	va_start(ap, format);
	message = g_strdup_vprintf(format, ap);
	va_end(ap);
	g_set_error_literal(error, G_OPTION_ERROR, G_OPTION_ERROR_BAD_VALUE, message);
	return FALSE;
}

/* @text as an integer member of @params. */
static gboolean
set_int(
	JsonObject   *params,
	const gchar  *member,
	const gchar  *text,
	GError      **error
){
	gchar *end;
	gint64 value;

	end = NULL;
	if (text == NULL || *text == '\0')
		return usage_error(error, "'%s' needs a number", member);
	value = g_ascii_strtoll(text, &end, 10);
	if (end == NULL || *end != '\0')
		return usage_error(error, "'%s' is not a number", text);
	json_object_set_int_member(params, member, value);
	return TRUE;
}

/* The arguments from @from on, joined by spaces. */
static gchar *
joined(
	GstctlWords *w,
	guint        from
){
	GString *text;
	guint i;

	text = g_string_new(NULL);
	for (i = from; i < w->args->len; i++) {
		if (i > from)
			g_string_append_c(text, ' ');
		g_string_append(text, (const gchar *)g_ptr_array_index(w->args, i));
	}
	return g_string_free(text, FALSE);
}

/* "on"/"off" (and their friends) as a boolean. */
static gboolean
parse_switch(
	const gchar  *word,
	gboolean     *out,
	GError      **error
){
	static const gchar * const on[] = { "on", "true", "yes", "1", "enable", NULL };
	static const gchar * const off[] = { "off", "false", "no", "0", "disable", NULL };

	if (g_strv_contains(on, word)) {
		*out = TRUE;
		return TRUE;
	}
	if (g_strv_contains(off, word)) {
		*out = FALSE;
		return TRUE;
	}
	return usage_error(error, "'%s' is not on or off", word);
}

static gboolean
has_flag(
	GstctlWords *w,
	const gchar *name
){
	return g_hash_table_contains(w->flags, name);
}

static gboolean
b_send(
	GstctlWords  *w,
	JsonObject   *params,
	GError      **error
){
	g_autofree gchar *text = NULL;

	if (w->args->len > 0) {
		text = joined(w, 0);
		json_object_set_string_member(params, "text", text);
	} else if (!has_flag(w, "enter")) {
		return usage_error(error, "usage: gstctl send TEXT... [--enter] [--paste] [--wait]");
	}
	if (has_flag(w, "enter"))
		json_object_set_boolean_member(params, "enter", TRUE);
	if (has_flag(w, "paste"))
		json_object_set_boolean_member(params, "paste", TRUE);
	if (has_flag(w, "wait")) {
		json_object_set_boolean_member(params, "wait", TRUE);
		if (opt_timeout > 0.0)
			json_object_set_int_member(params, "timeout", (gint64)(opt_timeout * 1000.0));
	}
	return TRUE;
}

static gboolean
b_keys(
	GstctlWords  *w,
	JsonObject   *params,
	GError      **error
){
	JsonArray *keys;
	guint i;

	(void)error;
	keys = json_array_new();
	for (i = 0; i < w->args->len; i++)
		json_array_add_string_element(keys, (const gchar *)g_ptr_array_index(w->args, i));
	json_object_set_array_member(params, "keys", keys);
	return TRUE;
}

static gboolean
b_screen(
	GstctlWords  *w,
	JsonObject   *params,
	GError      **error
){
	(void)error;
	if (has_flag(w, "attrs"))
		json_object_set_boolean_member(params, "attributes", TRUE);
	return TRUE;
}

static gboolean
b_scrollback(
	GstctlWords  *w,
	JsonObject   *params,
	GError      **error
){
	const gchar *offset;

	if (w->args->len > 0 &&
	    !set_int(params, "count", (const gchar *)g_ptr_array_index(w->args, 0), error))
		return FALSE;
	offset = (const gchar *)g_hash_table_lookup(w->flags, "offset");
	return (offset == NULL || set_int(params, "offset", offset, error));
}

static gboolean
b_search(
	GstctlWords  *w,
	JsonObject   *params,
	GError      **error
){
	const gchar *limit;

	json_object_set_string_member(params, "pattern",
		(const gchar *)g_ptr_array_index(w->args, 0));
	if (has_flag(w, "case"))
		json_object_set_boolean_member(params, "ignore_case", FALSE);
	limit = (const gchar *)g_hash_table_lookup(w->flags, "limit");
	return (limit == NULL || set_int(params, "limit", limit, error));
}

static gboolean
b_scroll(
	GstctlWords  *w,
	JsonObject   *params,
	GError      **error
){
	const gchar *where;
	gint64 lines;

	where = (const gchar *)g_ptr_array_index(w->args, 0);
	if (g_strcmp0(where, "top") == 0 || g_strcmp0(where, "bottom") == 0) {
		if (w->args->len > 1)
			return usage_error(error, "usage: gstctl scroll top|bottom");
		json_object_set_string_member(params, "to", where);
		return TRUE;
	}
	if (g_strcmp0(where, "up") != 0 && g_strcmp0(where, "down") != 0)
		return usage_error(error, "usage: gstctl scroll up|down [N], scroll top|bottom");
	lines = 10;
	if (w->args->len > 1) {
		gchar *end;

		end = NULL;
		lines = g_ascii_strtoll((const gchar *)g_ptr_array_index(w->args, 1), &end, 10);
		if (end == NULL || *end != '\0' || lines <= 0)
			return usage_error(error, "'%s' is not a positive number",
				(const gchar *)g_ptr_array_index(w->args, 1));
	}
	json_object_set_int_member(params, "lines", g_strcmp0(where, "up") == 0 ? lines : -lines);
	return TRUE;
}

static gboolean
b_cell(
	GstctlWords  *w,
	JsonObject   *params,
	GError      **error
){
	return (set_int(params, "row", (const gchar *)g_ptr_array_index(w->args, 0), error) &&
		set_int(params, "col", (const gchar *)g_ptr_array_index(w->args, 1), error));
}

static gboolean
b_title(
	GstctlWords  *w,
	JsonObject   *params,
	GError      **error
){
	g_autofree gchar *title = NULL;

	(void)error;
	if (w->args->len > 0) {
		title = joined(w, 0);
		json_object_set_string_member(params, "title", title);
	}
	return TRUE;
}

static gboolean
b_wait(
	GstctlWords  *w,
	JsonObject   *params,
	GError      **error
){
	(void)error;
	if (has_flag(w, "if-running"))
		json_object_set_boolean_member(params, "if_running", TRUE);
	if (opt_timeout > 0.0)
		json_object_set_int_member(params, "timeout", (gint64)(opt_timeout * 1000.0));
	return TRUE;
}

static gboolean
b_resize(
	GstctlWords  *w,
	JsonObject   *params,
	GError      **error
){
	const gchar *size;
	gchar *end;
	gint64 cols;
	gint64 rows;

	size = (const gchar *)g_ptr_array_index(w->args, 0);
	end = NULL;
	cols = g_ascii_strtoll(size, &end, 10);
	if (end == NULL || (*end != 'x' && *end != 'X') || cols <= 0)
		return usage_error(error, "usage: gstctl resize COLSxROWS (80x24)");
	rows = g_ascii_strtoll(end + 1, &end, 10);
	if (end == NULL || *end != '\0' || rows <= 0)
		return usage_error(error, "usage: gstctl resize COLSxROWS (80x24)");
	json_object_set_int_member(params, "cols", cols);
	json_object_set_int_member(params, "rows", rows);
	return TRUE;
}

static gboolean
b_urls(
	GstctlWords  *w,
	JsonObject   *params,
	GError      **error
){
	const gchar *pattern;

	(void)error;
	pattern = (const gchar *)g_hash_table_lookup(w->flags, "pattern");
	if (pattern != NULL)
		json_object_set_string_member(params, "pattern", pattern);
	return TRUE;
}

static gboolean
b_screenshot(
	GstctlWords  *w,
	JsonObject   *params,
	GError      **error
){
	g_autofree gchar *path = NULL;
	const gchar *file;

	(void)error;
	file = (const gchar *)g_ptr_array_index(w->args, 0);

	/* Relative to the caller's directory, not gst's. */
	if (g_path_is_absolute(file)) {
		path = g_strdup(file);
	} else {
		g_autofree gchar *cwd = NULL;

		cwd = g_get_current_dir();
		path = g_build_filename(cwd, file, NULL);
	}
	json_object_set_string_member(params, "path", path);
	return TRUE;
}

static gboolean
b_action(
	GstctlWords  *w,
	JsonObject   *params,
	GError      **error
){
	(void)error;
	json_object_set_string_member(params, "name",
		(const gchar *)g_ptr_array_index(w->args, 0));
	return TRUE;
}

static gboolean
b_zoom(
	GstctlWords  *w,
	JsonObject   *params,
	GError      **error
){
	const gchar *op;

	op = (const gchar *)g_ptr_array_index(w->args, 0);
	if (g_strcmp0(op, "in") != 0 && g_strcmp0(op, "out") != 0 && g_strcmp0(op, "reset") != 0)
		return usage_error(error, "usage: gstctl zoom in|out|reset");
	json_object_set_string_member(params, "op", op);
	return TRUE;
}

static gboolean
b_clipboard(
	GstctlWords  *w,
	JsonObject   *params,
	GError      **error
){
	g_autofree gchar *text = NULL;

	(void)error;
	text = joined(w, 0);
	json_object_set_string_member(params, "text", text);
	if (has_flag(w, "primary"))
		json_object_set_boolean_member(params, "primary", TRUE);
	return TRUE;
}

/* One config value word: JSON when it parses (0.85, true), else a string. */
static JsonNode *
value_from_text(const gchar *text)
{
	g_autoptr(JsonParser) parser = NULL;
	JsonNode *node;

	parser = json_parser_new();
	if (json_parser_load_from_data(parser, text, -1, NULL) &&
	    json_parser_get_root(parser) != NULL)
		return json_node_copy(json_parser_get_root(parser));
	node = json_node_new(JSON_NODE_VALUE);
	json_node_set_string(node, text);
	return node;
}

static gboolean
b_config(
	GstctlWords  *w,
	JsonObject   *params,
	GError      **error
){
	(void)error;
	if (w->args->len > 0)
		json_object_set_string_member(params, "key",
			(const gchar *)g_ptr_array_index(w->args, 0));
	if (w->args->len > 1) {
		g_autofree gchar *value = NULL;

		value = joined(w, 1);
		json_object_set_member(params, "value", value_from_text(value));
	}
	return TRUE;
}

static gboolean
b_module(
	GstctlWords  *w,
	JsonObject   *params,
	GError      **error
){
	gboolean enable;

	json_object_set_string_member(params, "name",
		(const gchar *)g_ptr_array_index(w->args, 0));
	if (w->args->len > 1) {
		if (!parse_switch((const gchar *)g_ptr_array_index(w->args, 1), &enable, error))
			return FALSE;
		json_object_set_boolean_member(params, "enabled", enable);
	}
	return TRUE;
}

static const GstctlCommand commands[] = {
	{ "list", NULL, "list [--names]", "the running instances: pid, name, size, title",
	  0, 0, FALSE, NULL },
	{ "info", "instance.info", "info", "this instance: pid, version, backend, name, size, "
	  "title, cwd, shell pid, focus time", 0, 0, FALSE, NULL },
	{ "send", "term.send", "send TEXT... [--enter] [--paste] [--wait]",
	  "type TEXT into the shell (--enter adds Return, --paste brackets it, --wait answers "
	  "when the command finishes and exits with its status)", 0, -1, FALSE, b_send },
	{ "keys", "term.keys", "keys KEY...", "press keys for the program: C-c, M-x, S-Tab, Up, "
	  "Enter, F5, Ctrl+Shift+t, a", 1, -1, FALSE, b_keys },
	{ "screen", NULL, "screen [--attrs]", "the visible screen as text (--attrs: with each "
	  "cell's colours)", 0, 0, FALSE, b_screen },
	{ "scrollback", "scrollback.read", "scrollback [N] [--offset N]",
	  "the last N history lines, oldest first (default 100; scrollback module)",
	  0, 1, FALSE, b_scrollback },
	{ "search", "scrollback.search", "search PATTERN [--limit N] [--case]",
	  "regex search through the history, newest first (--case: case-sensitive)",
	  1, 1, FALSE, b_search },
	{ "scroll", "scrollback.scroll", "scroll up|down [N] | scroll top|bottom",
	  "move the history view N lines (default 10), or to its top or the live screen",
	  1, 2, FALSE, b_scroll },
	{ "cursor", "term.cursor", "cursor", "the cursor: row, column, character, shape",
	  0, 0, FALSE, NULL },
	{ "cell", "term.cell", "cell ROW COL", "one cell: character, colours, attributes",
	  2, 2, FALSE, b_cell },
	{ "title", "term.title", "title [TITLE...]", "print the title, or set it",
	  0, -1, FALSE, b_title },
	{ "cwd", "term.cwd", "cwd", "the shell's directory (OSC 7, else /proc)",
	  0, 0, FALSE, NULL },
	{ "fg", "process.foreground", "fg", "the foreground process: pid, command, cmdline",
	  0, 0, FALSE, NULL },
	{ "idle", "process.idle", "idle", "idle when the shell itself is in the foreground",
	  0, 0, FALSE, NULL },
	{ "pty", "pty.info", "pty", "the PTY: size, child pid, device", 0, 0, FALSE, NULL },
	{ "status", "command.state", "status", "the command state from OSC 133: running, "
	  "last exit status", 0, 0, FALSE, NULL },
	{ "wait", "command.wait", "wait [--if-running]", "wait until the next command finishes "
	  "and exit with its status (--if-running: return at once when idle)",
	  0, 0, FALSE, b_wait },
	{ "prompts", "shell.prompts", "prompts", "the prompts on screen and in history with "
	  "their commands and exit statuses (shell_integration module)", 0, 0, FALSE, NULL },
	{ "last-output", "shell.last_output", "last-output", "the output of the last finished "
	  "command (shell_integration module)", 0, 0, FALSE, NULL },
	{ "progress", "progress.get", "progress", "the OSC 9;4 progress (progress module)",
	  0, 0, FALSE, NULL },
	{ "resize", "term.resize", "resize COLSxROWS", "resize the terminal (the window follows)",
	  1, 1, FALSE, b_resize },
	{ "window", "window.info", "window", "the window: backend, size, title, visible",
	  0, 0, FALSE, NULL },
	{ "urls", "window.urls", "urls [--pattern RE]", "the URLs on the screen: ROW:COL URL",
	  0, 0, FALSE, b_urls },
	{ "screenshot", "window.screenshot", "screenshot FILE", "write a PNG of the window "
	  "(relative to your directory); prints the path", 1, 1, FALSE, b_screenshot },
	{ "actions", "actions.list", "actions [--names]", "every key-binding action",
	  0, 0, FALSE, NULL },
	{ "action", "action.run", "action NAME", "run an action as its key binding would "
	  "(zoom_in, clipboard_paste, scroll_top, copy-command-output)", 1, 1, FALSE, b_action },
	{ "zoom", "zoom", "zoom in|out|reset", "change the font size", 1, 1, FALSE, b_zoom },
	{ "clipboard", "clipboard.set", "clipboard TEXT... [--primary]", "put TEXT on the "
	  "clipboard (--primary: the primary selection)", 1, -1, FALSE, b_clipboard },
	{ "config", NULL, "config [KEY [VALUE]]", "the configuration or one key "
	  "(modules.scrollback.lines); KEY VALUE sets window.title or window.opacity",
	  0, -1, FALSE, b_config },
	{ "modules", "modules.list", "modules [--names]", "the loaded modules, on or off",
	  0, 0, FALSE, NULL },
	{ "module", "modules.toggle", "module NAME [on|off]", "switch a module (no on/off: flip)",
	  1, 2, FALSE, b_module },
	{ "methods", "methods.list", "methods [--names]", "every method of the control socket",
	  0, 0, FALSE, NULL },
	{ "watch", "events.subscribe", "watch [TOPIC...]", "print events until interrupted "
	  "(title, cwd, bell, focus, resize, child, command, progress, notify; output when "
	  "named); ends quietly when gst quits", 0, -1, FALSE, NULL },
	{ "call", NULL, "call METHOD [JSON|K=V...]", "a raw call; K=V values are JSON when they "
	  "parse, else strings; a {...} argument merges in", 1, -1, TRUE, NULL },
	{ "help", NULL, "help [COMMAND|--names]", "this help, one command's usage, or the "
	  "command names", 0, 1, FALSE, NULL },
	{ NULL, NULL, NULL, NULL, 0, 0, FALSE, NULL }
};

static const GstctlCommand *
find_command(const gchar *name)
{
	guint i;

	for (i = 0; commands[i].name != NULL; i++) {
		if (g_strcmp0(commands[i].name, name) == 0)
			return &commands[i];
	}
	return NULL;
}

/* Whether `--@name` (or `--NAME=VALUE`) is a command flag gstctl knows. */
static gboolean
flag_is_known(const gchar *name)
{
	g_autofree gchar *key = NULL;
	const gchar *eq;

	eq = strchr(name, '=');
	key = (eq != NULL) ? g_strndup(name, (gsize)(eq - name)) : g_strdup(name);
	return (g_strv_contains(valued_flags, key) || g_strv_contains(switch_flags, key));
}

/* Splits a command's words into arguments and --flags. */
static gboolean
parse_words(
	const GstctlCommand  *cmd,
	gint                  argc,
	gchar               **argv,
	GstctlWords          *w,
	GError              **error
){
	gboolean ended;
	gint i;

	ended = FALSE;
	w->args = g_ptr_array_new();
	w->flags = g_hash_table_new(g_str_hash, g_str_equal);
	for (i = 0; i < argc; i++) {
		const gchar *word;
		const gchar *name;
		const gchar *eq;

		word = argv[i];

		/* A literal command (call) takes its flags only before its first
		 * argument. */
		if (ended || !g_str_has_prefix(word, "--") || (cmd->literal && w->args->len > 0)) {
			g_ptr_array_add(w->args, (gpointer)word);
			continue;
		}
		if (strcmp(word, "--") == 0) {
			ended = TRUE;
			continue;
		}
		name = word + 2;
		eq = strchr(name, '=');
		if (!flag_is_known(name)) {
			g_ptr_array_add(w->args, (gpointer)word);
			continue;
		}
		if (eq != NULL) {
			gchar *key;

			key = g_strndup(name, (gsize)(eq - name));
			/* Interned: the table borrows its keys. */
			g_hash_table_insert(w->flags, (gpointer)g_intern_string(key),
				(gpointer)(eq + 1));
			g_free(key);
		} else if (g_strv_contains(valued_flags, name)) {
			if (i + 1 >= argc)
				return usage_error(error, "%s needs a value", word);
			g_hash_table_insert(w->flags, (gpointer)name, argv[++i]);
		} else {
			g_hash_table_insert(w->flags, (gpointer)name, (gpointer)"");
		}
	}
	if ((gint)w->args->len < cmd->min_args ||
	    (cmd->max_args >= 0 && (gint)w->args->len > cmd->max_args))
		return usage_error(error, "usage: gstctl %s", cmd->usage);
	return TRUE;
}

static void
words_clear(GstctlWords *w)
{
	g_clear_pointer(&w->args, g_ptr_array_unref);
	g_clear_pointer(&w->flags, g_hash_table_unref);
}

/* The exit status for a failed call. */
static gint
status_for(const GError *error)
{
	if (error->domain != GST_CONTROL_ERROR)
		return GSTCTL_EXIT_NO_INSTANCE;
	switch (error->code) {
	case GST_CONTROL_ERROR_CLOSED:            return GSTCTL_EXIT_NO_INSTANCE;
	case GST_CONTROL_ERROR_PERMISSION_DENIED: return GSTCTL_EXIT_REFUSED;
	default:                                  return GSTCTL_EXIT_FAILED;
	}
}

static gint
report(
	const gchar  *instance,
	const GError *error
){
	if (opt_json && !opt_quiet) {
		g_autoptr(JsonBuilder) b = NULL;
		g_autoptr(JsonNode) root = NULL;
		g_autofree gchar *text = NULL;

		/* A builder, not g_strescape(): JSON has no octal escapes. */
		b = json_builder_new();
		json_builder_begin_object(b);
		json_builder_set_member_name(b, "error");
		json_builder_begin_object(b);
		json_builder_set_member_name(b, "code");
		json_builder_add_int_value(b, error->domain == GST_CONTROL_ERROR
			? gst_control_error_to_code(error) : -32005);
		json_builder_set_member_name(b, "message");
		json_builder_add_string_value(b, error->message);
		json_builder_end_object(b);
		json_builder_end_object(b);
		root = json_builder_get_root(b);
		text = json_to_string(root, FALSE);
		g_print("%s\n", text);
	}
	g_printerr("gstctl: %s%s%s\n", opt_all ? instance : "", opt_all ? ": " : "",
		error->message);
	return status_for(error);
}

/* `call METHOD [JSON|K=V...]` params. */
static JsonObject *
call_params(
	GstctlWords  *w,
	GError      **error
){
	g_autoptr(JsonObject) params = NULL;
	guint i;

	params = json_object_new();
	for (i = 1; i < w->args->len; i++) {
		const gchar *arg;
		const gchar *eq;

		arg = (const gchar *)g_ptr_array_index(w->args, i);
		eq = strchr(arg, '=');
		if (arg[0] == '{') {
			g_autoptr(JsonParser) parser = NULL;
			g_autoptr(GList) members = NULL;
			JsonObject *object;
			GList *l;

			parser = json_parser_new();
			if (!json_parser_load_from_data(parser, arg, -1, NULL) ||
			    !JSON_NODE_HOLDS_OBJECT(json_parser_get_root(parser))) {
				usage_error(error, "call: '%s' is not a JSON object", arg);
				return NULL;
			}
			object = json_node_get_object(json_parser_get_root(parser));
			members = json_object_get_members(object);
			for (l = members; l != NULL; l = l->next)
				json_object_set_member(params, (const gchar *)l->data,
					json_object_dup_member(object, (const gchar *)l->data));
		} else if (eq != NULL && eq != arg) {
			g_autofree gchar *key = NULL;

			key = g_strndup(arg, (gsize)(eq - arg));
			json_object_set_member(params, key, value_from_text(eq + 1));
		} else {
			usage_error(error, "call: '%s' is neither a JSON object nor KEY=VALUE", arg);
			return NULL;
		}
	}
	return (JsonObject *)g_steal_pointer(&params);
}

static volatile sig_atomic_t interrupted = 0;

static void
on_interrupt(int signum)
{
	(void)signum;
	interrupted = 1;
}

/* Prints events until interrupted or the instance quits. */
static gint
run_watch(
	GstControlClient *client,
	const gchar      *instance,
	GstctlWords      *w
){
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) topics = NULL;
	guint i;

	topics = g_ptr_array_new();
	for (i = 0; i < w->args->len; i++)
		g_ptr_array_add(topics, g_ptr_array_index(w->args, i));
	g_ptr_array_add(topics, NULL);
	if (!gst_control_client_subscribe(client, (const gchar * const *)topics->pdata, &error))
		return report(instance, error);
	signal(SIGINT, on_interrupt);
	signal(SIGTERM, on_interrupt);
	while (!interrupted) {
		g_autoptr(JsonNode) event = NULL;
		JsonObject *object;

		event = gst_control_client_read_event(client, 250, &error);
		if (event == NULL) {
			if (error != NULL) {
				/* The instance quit: the stream simply ends. */
				if (g_error_matches(error, GST_CONTROL_ERROR, GST_CONTROL_ERROR_CLOSED))
					return GSTCTL_EXIT_OK;
				return report(instance, error);
			}
			continue;
		}
		if (opt_json) {
			g_autofree gchar *text = NULL;

			text = json_text(event);
			g_print("%s\n", text);
		} else if (JSON_NODE_HOLDS_OBJECT(event)) {
			g_autofree gchar *line = NULL;
			JsonNode *data;

			object = json_node_get_object(event);
			data = json_object_has_member(object, "data")
				? json_object_get_member(object, "data") : NULL;
			if (data != NULL && JSON_NODE_HOLDS_OBJECT(data) &&
			    is_flat(json_node_get_object(data)))
				line = flat_line(json_node_get_object(data));
			else if (data != NULL && !JSON_NODE_HOLDS_NULL(data))
				line = json_text(data);
			else
				line = g_strdup("");
			g_print("[%s] %s %s\n", str_member(object, "topic"),
				str_member(object, "event"), line);
		}
		fflush(stdout);
	}
	return GSTCTL_EXIT_OK;
}

/* Prints the names of @result: strings, or each element's "name". */
static void
print_names(JsonNode *result)
{
	JsonArray *array;
	guint i;

	array = JSON_NODE_HOLDS_ARRAY(result) ? json_node_get_array(result) : NULL;
	for (i = 0; array != NULL && i < json_array_get_length(array); i++) {
		JsonNode *e;

		e = json_array_get_element(array, i);
		if (JSON_NODE_HOLDS_VALUE(e) && json_node_get_value_type(e) == G_TYPE_STRING)
			g_print("%s\n", json_node_get_string(e));
		else if (JSON_NODE_HOLDS_OBJECT(e))
			g_print("%s\n", str_member(json_node_get_object(e), "name"));
	}
}

/*
 * exit_of_command:
 *
 * The exit status of a finished command (wait, send --wait): its
 * last_exit, 0 when the shell sent none.
 */
static gint
exit_of_command(JsonNode *state)
{
	JsonObject *object;
	JsonNode *node;

	object = JSON_NODE_HOLDS_OBJECT(state) ? json_node_get_object(state) : NULL;
	if (object == NULL || !json_object_has_member(object, "last_exit"))
		return GSTCTL_EXIT_OK;
	node = json_object_get_member(object, "last_exit");
	if (!JSON_NODE_HOLDS_VALUE(node))
		return GSTCTL_EXIT_OK;
	return (gint)CLAMP(json_node_get_int(node), 0, 255);
}

/* Runs command @cmd (words @w) on the instance at @path. */
static gint
run_on(
	const gchar         *path,
	const gchar         *instance,
	const GstctlCommand *cmd,
	GstctlWords         *w
){
	g_autoptr(GstControlClient) client = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(JsonObject) params = NULL;
	g_autoptr(JsonNode) result = NULL;
	const gchar *method;
	gboolean waits;

	client = gst_control_client_new();
	method = cmd->method;
	if (!gst_control_client_connect(client, path, &error)) {
		g_printerr("gstctl: %s: cannot connect: %s\n", instance, error->message);
		return GSTCTL_EXIT_NO_INSTANCE;
	}

	/* 1. The timeout: 30 s, none for the waits unless -T says so. */
	waits = (g_strcmp0(cmd->name, "wait") == 0 ||
		(g_strcmp0(cmd->name, "send") == 0 && has_flag(w, "wait")));
	if (opt_timeout >= 0.0)
		gst_control_client_set_timeout(client,
			opt_timeout > 0.0 ? (guint)(opt_timeout * 1000.0) + (waits ? 2000 : 0) : 0);
	else
		gst_control_client_set_timeout(client, waits ? 0 : 30000);

	/* 2. The specials. */
	if (g_strcmp0(cmd->name, "watch") == 0)
		return run_watch(client, instance, w);
	if (g_strcmp0(cmd->name, "call") == 0) {
		method = (const gchar *)g_ptr_array_index(w->args, 0);
		params = call_params(w, &error);
		if (params == NULL) {
			g_printerr("gstctl: %s\n", error->message);
			return GSTCTL_EXIT_USAGE;
		}
	} else if (g_strcmp0(cmd->name, "config") == 0) {
		method = (w->args->len > 1) ? "config.set" : "config.get";
	} else if (g_strcmp0(cmd->name, "screen") == 0) {
		method = (has_flag(w, "attrs") || opt_json) ? "term.screen" : "term.text";
	}

	/* 3. The params. */
	if (params == NULL) {
		params = json_object_new();
		if (cmd->build != NULL && !cmd->build(w, params, &error)) {
			g_printerr("gstctl: %s\n", error->message);
			return GSTCTL_EXIT_USAGE;
		}
	}

	/* 4. The call and its answer. */
	result = gst_control_client_call(client, method, params, &error);
	if (result == NULL)
		return report(instance, error);
	if (has_flag(w, "names") && !opt_json) {
		print_names(result);
		return GSTCTL_EXIT_OK;
	}
	print_result(cmd->name, instance, result);
	if (waits)
		return exit_of_command(result);
	return GSTCTL_EXIT_OK;
}

/* ------------------------------------------------------------------ */
/* Instances                                                           */
/* ------------------------------------------------------------------ */

/* A label for @inst: its name, else its pid. */
static gchar *
label_for(GstControlInstance *inst)
{
	if (gst_control_instance_get_name(inst) != NULL)
		return g_strdup(gst_control_instance_get_name(inst));
	return g_strdup_printf("%" G_GINT64_FORMAT, gst_control_instance_get_pid(inst));
}

/* instance.info of @inst, or NULL. */
static JsonNode *
info_of(GstControlInstance *inst)
{
	g_autoptr(GstControlClient) client = NULL;

	client = gst_control_client_new();
	if (!gst_control_client_connect(client, gst_control_instance_get_socket_path(inst), NULL))
		return NULL;
	gst_control_client_set_timeout(client, 3000);
	return gst_control_client_call(client, "instance.info", NULL, NULL);
}

static gint
cmd_list(gboolean names_only)
{
	g_autoptr(GPtrArray) list = NULL;
	g_autoptr(JsonBuilder) b = NULL;
	guint i;

	list = gst_control_list_instances(NULL);
	if (names_only) {
		for (i = 0; i < list->len; i++) {
			GstControlInstance *inst;

			inst = (GstControlInstance *)g_ptr_array_index(list, i);
			if (gst_control_instance_get_name(inst) != NULL)
				g_print("%s\n", gst_control_instance_get_name(inst));
			g_print("%" G_GINT64_FORMAT "\n", gst_control_instance_get_pid(inst));
		}
		return GSTCTL_EXIT_OK;
	}
	if (opt_json) {
		b = json_builder_new();
		json_builder_begin_array(b);
	}
	for (i = 0; i < list->len; i++) {
		g_autoptr(JsonNode) info = NULL;
		GstControlInstance *inst;
		JsonObject *object;

		inst = (GstControlInstance *)g_ptr_array_index(list, i);
		info = info_of(inst);
		object = (info != NULL && JSON_NODE_HOLDS_OBJECT(info))
			? json_node_get_object(info) : NULL;
		if (b != NULL) {
			json_builder_begin_object(b);
			json_builder_set_member_name(b, "pid");
			json_builder_add_int_value(b, gst_control_instance_get_pid(inst));
			json_builder_set_member_name(b, "name");
			if (gst_control_instance_get_name(inst) != NULL)
				json_builder_add_string_value(b, gst_control_instance_get_name(inst));
			else
				json_builder_add_null_value(b);
			json_builder_set_member_name(b, "id");
			json_builder_add_string_value(b, gst_control_instance_get_id(inst));
			json_builder_set_member_name(b, "socket");
			json_builder_add_string_value(b, gst_control_instance_get_socket_path(inst));
			json_builder_set_member_name(b, "info");
			if (info != NULL)
				json_builder_add_value(b, json_node_copy(info));
			else
				json_builder_add_null_value(b);
			json_builder_end_object(b);
			continue;
		}
		if (opt_quiet)
			continue;
		g_print("%-8" G_GINT64_FORMAT " %-12s %4" G_GINT64_FORMAT "x%-4" G_GINT64_FORMAT
			" %s\n", gst_control_instance_get_pid(inst),
			gst_control_instance_get_name(inst) != NULL
				? gst_control_instance_get_name(inst) : "-",
			int_member(object, "cols"), int_member(object, "rows"),
			str_member(object, "title"));
	}
	if (b != NULL) {
		g_autoptr(JsonNode) root = NULL;
		g_autofree gchar *text = NULL;

		json_builder_end_array(b);
		root = json_builder_get_root(b);
		text = json_text(root);
		g_print("%s\n", text);
	}
	if (list->len == 0 && !opt_json && !opt_quiet)
		g_printerr("gstctl: no gst is running\n");
	return GSTCTL_EXIT_OK;
}

/*
 * pick_instance:
 *
 * -S, else -i / $GST_INSTANCE, else the only instance, else the most
 * recently focused one (instance.info focused_at). Sets @path and
 * @label; returns an exit status (GSTCTL_EXIT_OK when found).
 */
static gint
pick_instance(
	gchar **path,
	gchar **label
){
	g_autoptr(GPtrArray) list = NULL;
	const gchar *spec;
	gint64 best_time;
	gint best;
	guint i;

	spec = (opt_instance != NULL) ? opt_instance : g_getenv("GST_INSTANCE");
	if (opt_socket != NULL) {
		*path = g_strdup(opt_socket);
		*label = g_strdup(opt_socket);
		return GSTCTL_EXIT_OK;
	}
	if (spec != NULL && *spec != '\0') {
		g_autoptr(GError) error = NULL;
		g_autoptr(GstControlInstance) inst = NULL;

		inst = gst_control_find_instance(NULL, spec, &error);
		if (inst == NULL) {
			g_printerr("gstctl: %s (gstctl list shows the running ones)\n", error->message);
			return GSTCTL_EXIT_NO_INSTANCE;
		}
		*path = g_strdup(gst_control_instance_get_socket_path(inst));
		*label = label_for(inst);
		return GSTCTL_EXIT_OK;
	}
	list = gst_control_list_instances(NULL);
	if (list->len == 0) {
		g_printerr("gstctl: no gst is running\n");
		return GSTCTL_EXIT_NO_INSTANCE;
	}
	best = -1;
	best_time = G_MININT64;
	if (list->len == 1) {
		best = 0;
	} else {
		for (i = 0; i < list->len; i++) {
			g_autoptr(JsonNode) info = NULL;
			gint64 at;

			info = info_of((GstControlInstance *)g_ptr_array_index(list, i));
			if (info == NULL || !JSON_NODE_HOLDS_OBJECT(info))
				continue;
			at = int_member(json_node_get_object(info), "focused_at");
			if (best < 0 || at > best_time) {
				best = (gint)i;
				best_time = at;
			}
		}
		if (best < 0)
			best = (gint)list->len - 1;
	}
	*path = g_strdup(gst_control_instance_get_socket_path(
		(GstControlInstance *)g_ptr_array_index(list, best)));
	*label = label_for((GstControlInstance *)g_ptr_array_index(list, best));
	return GSTCTL_EXIT_OK;
}

/* ------------------------------------------------------------------ */
/* Arguments                                                           */
/* ------------------------------------------------------------------ */

/* The global options that take a value as the next word. */
static gboolean
takes_value(const gchar *word)
{
	static const gchar * const valued[] = { "-i", "--instance", "-S", "--socket", "-T",
		"--timeout", "--completion", NULL };

	return g_strv_contains(valued, word);
}

/* Whether @word is one of gstctl's own options (not a command flag). */
static gboolean
is_global_option(const gchar *word)
{
	static const gchar * const switches[] = { "-a", "--all", "-j", "--json", "-p",
		"--pretty", "-q", "--quiet", "-V", "--version", "--license", "-h", "--help", "-?",
		"--help-all", NULL };
	static const gchar * const prefixes[] = { "--instance=", "--socket=", "--timeout=",
		"--completion=", NULL };
	guint i;

	if (takes_value(word) || g_strv_contains(switches, word))
		return TRUE;
	for (i = 0; prefixes[i] != NULL; i++) {
		if (g_str_has_prefix(word, prefixes[i]))
			return TRUE;
	}

	/* Bundled short switches such as -jp, or -i5 / -T2. */
	if (word[0] == '-' && word[1] != '-' && word[1] != '\0' && !g_ascii_isdigit(word[1])) {
		const gchar *p;

		if (strchr("iST", word[1]) != NULL)
			return TRUE;
		for (p = word + 1; *p != '\0'; p++) {
			if (strchr("ajpqVh", *p) == NULL)
				return FALSE;
		}
		return TRUE;
	}
	return FALSE;
}

/*
 * split_arguments:
 *
 * Splits the command line into gstctl's options (argv[0] first, for
 * GOption) and the command's words: options anywhere until "--" or, for
 * call, until the command word. After keys, send, title and clipboard,
 * words that look like gstctl options (-a, -q) are keys or text, so those
 * stop gstctl's option parsing too (their own --flags still work).
 */
static void
split_arguments(
	gint         argc,
	gchar      **argv,
	GPtrArray  **out_options,
	GPtrArray  **out_words
){
	GPtrArray *options;
	GPtrArray *words;
	gboolean ended;
	gboolean have_command;
	gint i;

	options = g_ptr_array_new();
	words = g_ptr_array_new();
	ended = FALSE;
	have_command = FALSE;
	g_ptr_array_add(options, argv[0]);
	for (i = 1; i < argc; i++) {
		if (have_command && ended) {
			g_ptr_array_add(words, argv[i]);
			continue;
		}
		if (!ended && strcmp(argv[i], "--") == 0) {
			/* Before the command it ends gstctl's options; after it, the
			 * command's own flags (parse_words sees it). */
			if (have_command)
				g_ptr_array_add(words, argv[i]);
			ended = TRUE;
			continue;
		}
		if (!ended && is_global_option(argv[i])) {
			g_ptr_array_add(options, argv[i]);
			if (takes_value(argv[i]) && i + 1 < argc)
				g_ptr_array_add(options, argv[++i]);
			continue;
		}
		if (!have_command) {
			const GstctlCommand *cmd;

			cmd = find_command(argv[i]);
			have_command = TRUE;
			if (cmd != NULL && (cmd->literal || g_strcmp0(cmd->name, "keys") == 0 ||
			    g_strcmp0(cmd->name, "send") == 0 || g_strcmp0(cmd->name, "title") == 0 ||
			    g_strcmp0(cmd->name, "clipboard") == 0))
				ended = TRUE;
		}
		g_ptr_array_add(words, argv[i]);
	}
	g_ptr_array_add(options, NULL);
	g_ptr_array_add(words, NULL);
	*out_options = options;
	*out_words = words;
}

static gint
cmd_help(
	gint             argc,
	gchar          **argv,
	GOptionContext  *context
){
	const GstctlCommand *cmd;
	guint i;

	if (argc > 0 && strcmp(argv[0], "--names") == 0) {
		for (i = 0; commands[i].name != NULL; i++)
			g_print("%s\n", commands[i].name);
		return GSTCTL_EXIT_OK;
	}
	if (argc > 0) {
		cmd = find_command(argv[0]);
		if (cmd == NULL) {
			g_printerr("gstctl: unknown command '%s' (gstctl help lists them)\n", argv[0]);
			return GSTCTL_EXIT_USAGE;
		}
		g_print("usage: gstctl %s\n  %s\n", cmd->usage, cmd->summary);
		if (cmd->method != NULL)
			g_print("  method: %s\n", cmd->method);
		return GSTCTL_EXIT_OK;
	}
	{
		g_autofree gchar *help = NULL;

		help = g_option_context_get_help(context, TRUE, NULL);
		g_print("%s", help);
	}
	return GSTCTL_EXIT_OK;
}

int
main(
	int    argc,
	char **argv
){
	g_autoptr(GOptionContext) context = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) options = NULL;
	g_autoptr(GPtrArray) words_argv = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *label = NULL;
	const GstctlCommand *cmd;
	GstctlWords w;
	gint status;

	w.args = NULL;
	w.flags = NULL;
	context = g_option_context_new("COMMAND [ARGUMENTS...] - drive a running gst");
	g_option_context_set_summary(context,
		"Talks to a running gst's control socket\n"
		"($XDG_RUNTIME_DIR/gst/<pid>-XXXXXX/control.sock; control.enabled in the config).");
	g_option_context_set_description(context, help_description);
	g_option_context_add_main_entries(context, entries, NULL);

	split_arguments(argc, argv, &options, &words_argv);
	{
		gchar **vector;
		gint n;

		n = (gint)options->len - 1;
		vector = (gchar **)options->pdata;
		if (!g_option_context_parse(context, &n, &vector, &error)) {
			g_printerr("gstctl: %s\n", error->message);
			return GSTCTL_EXIT_USAGE;
		}
		if (n > 1) {
			g_printerr("gstctl: unexpected '%s'\n", vector[1]);
			return GSTCTL_EXIT_USAGE;
		}
	}
	argc = (gint)words_argv->len - 1;
	argv = (gchar **)words_argv->pdata;

	/* 1. What needs no instance. */
	if (opt_version) {
		g_print("gstctl %s\n", GST_VERSION);
		return GSTCTL_EXIT_OK;
	}
	if (opt_license) {
		g_print("%s", license_text);
		return GSTCTL_EXIT_OK;
	}
	if (opt_completion != NULL) {
		if (strcmp(opt_completion, "bash") != 0) {
			g_printerr("gstctl: --completion: only bash is supported\n");
			return GSTCTL_EXIT_USAGE;
		}
		g_print("%s", bash_completion);
		return GSTCTL_EXIT_OK;
	}
	if (argc < 1) {
		g_autofree gchar *help = NULL;

		help = g_option_context_get_help(context, TRUE, NULL);
		g_printerr("%s", help);
		return GSTCTL_EXIT_USAGE;
	}
	cmd = find_command(argv[0]);
	if (cmd == NULL) {
		g_printerr("gstctl: unknown command '%s' (gstctl help lists them)\n", argv[0]);
		return GSTCTL_EXIT_USAGE;
	}
	if (g_strcmp0(cmd->name, "help") == 0)
		return cmd_help(argc - 1, argv + 1, context);
	if (!parse_words(cmd, argc - 1, argv + 1, &w, &error)) {
		g_printerr("gstctl: %s\n", error->message);
		words_clear(&w);
		return GSTCTL_EXIT_USAGE;
	}
	if (g_strcmp0(cmd->name, "list") == 0) {
		status = cmd_list(has_flag(&w, "names"));
		words_clear(&w);
		return status;
	}

	/* 2. Every instance. */
	if (opt_all) {
		g_autoptr(GPtrArray) list = NULL;
		guint i;

		list = gst_control_list_instances(NULL);
		if (list->len == 0) {
			g_printerr("gstctl: no gst is running\n");
			words_clear(&w);
			return GSTCTL_EXIT_NO_INSTANCE;
		}
		status = GSTCTL_EXIT_OK;
		for (i = 0; i < list->len; i++) {
			g_autofree gchar *name = NULL;
			GstControlInstance *inst;
			gint one;

			inst = (GstControlInstance *)g_ptr_array_index(list, i);
			name = label_for(inst);
			one = run_on(gst_control_instance_get_socket_path(inst), name, cmd, &w);
			if (one != GSTCTL_EXIT_OK)
				status = one;
		}
		words_clear(&w);
		return status;
	}

	/* 3. One instance. */
	status = pick_instance(&path, &label);
	if (status == GSTCTL_EXIT_OK)
		status = run_on(path, label, cmd, &w);
	words_clear(&w);
	return status;
}
