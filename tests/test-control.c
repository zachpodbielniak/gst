/*
 * test-control.c - Tests for the control socket (GstControlServer)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Headless: a real GstTerminal (fed escape sequences directly) and, for
 * the input methods, a GstPty running `cat` in raw mode so the bytes the
 * methods write come straight back. No window. Covers the JSON-RPC
 * framing (errors, notifications, batches), the registry, the core
 * methods, the OSC 133 command state and waits, OSC 7, events over a
 * real socket, the instance name link and the client API.
 */

#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include "gst-enums.h"
#include "core/gst-terminal.h"
#include "core/gst-pty.h"
#include "config/gst-config.h"
#include "module/gst-module-manager.h"
#include "control/gst-control.h"

/* The terminal types predate autoptr support; the tests want it. */
G_DEFINE_AUTOPTR_CLEANUP_FUNC(GstTerminal, g_object_unref)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(GstPty, g_object_unref)

static gchar *test_root = NULL;

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

typedef struct {
	gchar    *line;
	gboolean  done;
} DispatchResult;

static void
on_dispatched(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	DispatchResult *out;

	out = (DispatchResult *)user_data;
	out->line = gst_control_server_dispatch_finish(GST_CONTROL_SERVER(source), result);
	out->done = TRUE;
}

/* Pumps the default context until *@flag or 10 s pass. */
static void
pump_until(gboolean *flag)
{
	gint64 deadline;

	deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
	while (!*flag && g_get_monotonic_time() < deadline) {
		if (!g_main_context_iteration(NULL, FALSE))
			g_usleep(1000);
	}
	g_assert_true(*flag);
}

/* Runs @request in-process; the response line (NULL: none). */
static gchar *
dispatch(
	GstControlServer *server,
	const gchar      *request
){
	DispatchResult out;

	out.line = NULL;
	out.done = FALSE;
	gst_control_server_dispatch(server, request, on_dispatched, &out);
	pump_until(&out.done);
	return out.line;
}

/* The response line @line parsed (asserting it parses). */
static JsonNode *
parse(const gchar *line)
{
	g_autoptr(JsonParser) parser = NULL;

	g_assert_nonnull(line);
	parser = json_parser_new();
	g_assert_true(json_parser_load_from_data(parser, line, -1, NULL));
	return json_node_copy(json_parser_get_root(parser));
}

/* Calls @method with @params_json (or none); the "result", asserting success. */
static JsonNode *
call_ok(
	GstControlServer *server,
	const gchar      *method,
	const gchar      *params_json
){
	g_autofree gchar *request = NULL;
	g_autofree gchar *line = NULL;
	g_autoptr(JsonNode) root = NULL;
	JsonObject *object;

	request = g_strdup_printf("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"%s\"%s%s}",
		method, params_json != NULL ? ",\"params\":" : "",
		params_json != NULL ? params_json : "");
	line = dispatch(server, request);
	root = parse(line);
	object = json_node_get_object(root);
	if (json_object_has_member(object, "error"))
		g_error("%s failed: %s", method, line);
	return json_object_dup_member(object, "result");
}

/* Calls @method and returns its error code (asserting it failed). */
static gint64
call_error(
	GstControlServer *server,
	const gchar      *method,
	const gchar      *params_json
){
	g_autofree gchar *request = NULL;
	g_autofree gchar *line = NULL;
	g_autoptr(JsonNode) root = NULL;
	JsonObject *object;

	request = g_strdup_printf("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"%s\"%s%s}",
		method, params_json != NULL ? ",\"params\":" : "",
		params_json != NULL ? params_json : "");
	line = dispatch(server, request);
	root = parse(line);
	object = json_node_get_object(root);
	g_assert_true(json_object_has_member(object, "error"));
	return json_object_get_int_member(json_object_get_object_member(object, "error"), "code");
}

/* Writes @text into the terminal as if the shell had printed it. */
static void
feed(
	GstTerminal *term,
	const gchar *text
){
	gst_terminal_write(term, text, (gssize)strlen(text));
}

/* A fresh terminal registered with the module manager. */
static GstTerminal *
new_terminal(void)
{
	GstTerminal *term;

	term = gst_terminal_new(80, 24);
	gst_module_manager_set_terminal(gst_module_manager_get_default(), term);
	return term;
}

static void
clear_objects(void)
{
	GstModuleManager *mgr;

	mgr = gst_module_manager_get_default();
	gst_module_manager_set_terminal(mgr, NULL);
	gst_module_manager_set_pty(mgr, NULL);
	gst_module_manager_set_action_executor(mgr, NULL, NULL, NULL);
}

/* ------------------------------------------------------------------ */
/* Errors and framing                                                  */
/* ------------------------------------------------------------------ */

static void
test_error_codes(void)
{
	g_autoptr(GError) io = NULL;
	gint codes[10];
	guint i;

	codes[0] = -32000; codes[1] = -32602; codes[2] = -32001; codes[3] = -32002;
	codes[4] = -32003; codes[5] = -32601; codes[6] = -32700; codes[7] = -32600;
	codes[8] = -32004; codes[9] = -32005;
	for (i = 0; i < G_N_ELEMENTS(codes); i++) {
		g_autoptr(GError) e = NULL;

		e = g_error_new_literal(GST_CONTROL_ERROR, gst_control_error_from_code(codes[i]), "x");
		g_assert_cmpint(gst_control_error_to_code(e), ==, codes[i]);
	}
	g_assert_cmpint(gst_control_error_from_code(12345), ==, GST_CONTROL_ERROR_FAILED);
	io = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "x");
	g_assert_cmpint(gst_control_error_to_code(io), ==, -32002);
	g_assert_cmpint(gst_control_error_to_code(NULL), ==, -32000);
}

static void
test_framing(void)
{
	g_autoptr(GstControlServer) server = NULL;
	g_autoptr(JsonNode) root = NULL;
	g_autofree gchar *line = NULL;
	JsonArray *array;

	server = gst_control_server_new();

	/* Not JSON, not an object, no method, unknown method, bad params. */
	line = dispatch(server, "{nope");
	g_assert_nonnull(strstr(line, "-32700"));
	g_free(line);
	line = dispatch(server, "42");
	g_assert_nonnull(strstr(line, "-32600"));
	g_free(line);
	line = dispatch(server, "{\"jsonrpc\":\"2.0\",\"id\":3}");
	g_assert_nonnull(strstr(line, "-32600"));
	g_free(line);
	g_assert_cmpint(call_error(server, "no.such", NULL), ==, -32601);
	line = dispatch(server, "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"methods.list\","
		"\"params\":[1]}");
	g_assert_nonnull(strstr(line, "-32602"));
	g_free(line);

	/* A notification is not answered, not even with an error. */
	line = dispatch(server, "{\"jsonrpc\":\"2.0\",\"method\":\"methods.list\"}");
	g_assert_null(line);
	line = dispatch(server, "{\"jsonrpc\":\"2.0\",\"method\":\"no.such\"}");
	g_assert_null(line);

	/* A batch answers its calls in one array; an empty batch is an error. */
	line = dispatch(server, "[{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"methods.list\"},"
		"{\"jsonrpc\":\"2.0\",\"method\":\"methods.list\"},"
		"{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"no.such\"}]");
	root = parse(line);
	g_assert_true(JSON_NODE_HOLDS_ARRAY(root));
	array = json_node_get_array(root);
	g_assert_cmpuint(json_array_get_length(array), ==, 2);
	g_free(line);
	line = dispatch(server, "[]");
	g_assert_nonnull(strstr(line, "-32600"));
}

/* ------------------------------------------------------------------ */
/* Registry                                                            */
/* ------------------------------------------------------------------ */

static void
answer_fortytwo(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	JsonNode *node;

	(void)server;
	(void)data;
	node = json_node_new(JSON_NODE_VALUE);
	json_node_set_int(node, 42);
	gst_control_invocation_return_value(inv, node);
}

static void
count_destroy(gpointer data)
{
	(*(gint *)data)++;
}

static void
test_registry(void)
{
	g_autoptr(GstControlServer) server = NULL;
	g_autoptr(JsonNode) result = NULL;
	g_auto(GStrv) names = NULL;
	gint destroyed;
	guint i;
	static const gchar * const core[] = {
		"methods.list", "events.subscribe", "events.unsubscribe", "instance.info",
		"term.send", "term.keys", "term.screen", "term.text", "term.cursor", "term.cell",
		"term.title", "term.cwd", "term.resize", "process.foreground", "process.idle",
		"pty.info", "command.state", "command.wait", "window.info", "window.screenshot",
		"window.urls", "actions.list", "action.run", "zoom", "clipboard.set", "config.get",
		"config.set", "modules.list", "modules.toggle", NULL
	};

	server = gst_control_server_new();
	for (i = 0; core[i] != NULL; i++)
		g_assert_true(gst_control_server_has_method(server, core[i]));

	/* Add, list (sorted), describe, refuse a duplicate, remove. */
	destroyed = 0;
	g_assert_true(gst_control_server_add_method(server, "test.answer", "the answer", "{}",
		answer_fortytwo, &destroyed, count_destroy));
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*already registered*");
	g_assert_false(gst_control_server_add_method(server, "test.answer", NULL, NULL,
		answer_fortytwo, &destroyed, count_destroy));
	g_test_assert_expected_messages();
	g_assert_cmpint(destroyed, ==, 1);
	result = call_ok(server, "test.answer", NULL);
	g_assert_cmpint(json_node_get_int(result), ==, 42);
	names = gst_control_server_list_methods(server);
	for (i = 1; names[i] != NULL; i++)
		g_assert_cmpstr(names[i - 1], <, names[i]);
	g_clear_pointer(&result, json_node_unref);
	result = call_ok(server, "methods.list", NULL);
	g_assert_true(JSON_NODE_HOLDS_ARRAY(result));
	g_assert_cmpuint(json_array_get_length(json_node_get_array(result)), ==,
		g_strv_length(names));
	g_assert_true(gst_control_server_remove_method(server, "test.answer"));
	g_assert_cmpint(destroyed, ==, 2);
	g_assert_false(gst_control_server_remove_method(server, "test.answer"));

	/* Names. */
	g_assert_true(gst_control_server_set_name(server, "work-1.a_b"));
	g_assert_cmpstr(gst_control_server_get_name(server), ==, "work-1.a_b");
	g_assert_false(gst_control_server_set_name(server, ".hidden"));
	g_assert_false(gst_control_server_set_name(server, "a/b"));
	g_assert_false(gst_control_server_set_name(server, ""));
	g_assert_cmpstr(gst_control_server_get_name(server), ==, "work-1.a_b");
	g_assert_true(gst_control_server_set_name(server, NULL));
	g_assert_null(gst_control_server_get_name(server));
}

/* ------------------------------------------------------------------ */
/* Terminal methods                                                    */
/* ------------------------------------------------------------------ */

static void
test_screen_methods(void)
{
	g_autoptr(GstControlServer) server = NULL;
	g_autoptr(GstTerminal) term = NULL;
	g_autoptr(JsonNode) result = NULL;
	JsonObject *object;
	const gchar *text;

	server = gst_control_server_new();

	/* Without a terminal: NOT_FOUND. */
	clear_objects();
	g_assert_cmpint(call_error(server, "term.text", NULL), ==, -32001);

	term = new_terminal();
	feed(term, "hello control\r\nsecond line");

	result = call_ok(server, "term.text", NULL);
	text = json_node_get_string(result);
	g_assert_cmpstr(text, ==, "hello control\nsecond line\n");
	g_clear_pointer(&result, json_node_unref);

	result = call_ok(server, "term.screen", NULL);
	object = json_node_get_object(result);
	g_assert_cmpint(json_object_get_int_member(object, "cols"), ==, 80);
	g_assert_cmpint(json_object_get_int_member(object, "rows"), ==, 24);
	g_assert_true(g_str_has_prefix(json_array_get_string_element(
		json_object_get_array_member(object, "lines"), 0), "hello control"));
	g_clear_pointer(&result, json_node_unref);

	result = call_ok(server, "term.screen", "{\"attributes\":true}");
	object = json_array_get_object_element(json_object_get_array_member(
		json_node_get_object(result), "lines"), 0);
	g_assert_cmpstr(json_object_get_string_member(json_array_get_object_element(
		json_object_get_array_member(object, "cells"), 0), "char"), ==, "h");
	g_clear_pointer(&result, json_node_unref);

	result = call_ok(server, "term.cursor", NULL);
	object = json_node_get_object(result);
	g_assert_cmpint(json_object_get_int_member(object, "row"), ==, 1);
	g_assert_cmpint(json_object_get_int_member(object, "col"), ==, 11);
	g_clear_pointer(&result, json_node_unref);

	result = call_ok(server, "term.cell", "{\"row\":0,\"col\":1}");
	g_assert_cmpstr(json_object_get_string_member(json_node_get_object(result), "character"),
		==, "e");
	g_clear_pointer(&result, json_node_unref);
	g_assert_cmpint(call_error(server, "term.cell", "{\"row\":99,\"col\":0}"), ==, -32602);
	g_assert_cmpint(call_error(server, "term.cell", "{\"row\":\"x\",\"col\":0}"), ==, -32602);
	g_assert_cmpint(call_error(server, "term.cell", "{}"), ==, -32602);

	/* The title: set like OSC 2, read back. */
	result = call_ok(server, "term.title", "{\"title\":\"from control\"}");
	g_assert_cmpstr(json_node_get_string(result), ==, "from control");
	g_assert_cmpstr(gst_terminal_get_title(term), ==, "from control");
	g_clear_pointer(&result, json_node_unref);

	/* URLs on screen. */
	feed(term, "\r\nsee https://example.org/a?b=1 here");
	result = call_ok(server, "window.urls", NULL);
	object = json_node_get_object(result);
	g_assert_cmpint(json_object_get_int_member(object, "count"), ==, 1);
	g_assert_cmpstr(json_object_get_string_member(json_array_get_object_element(
		json_object_get_array_member(object, "urls"), 0), "url"), ==,
		"https://example.org/a?b=1");
	g_clear_pointer(&result, json_node_unref);
	g_assert_cmpint(call_error(server, "window.urls", "{\"pattern\":\"(\"}"), ==, -32602);

	/* No window in a headless run: window methods are UNSUPPORTED. */
	g_assert_cmpint(call_error(server, "window.info", NULL), ==, -32002);
	g_assert_cmpint(call_error(server, "clipboard.set", "{\"text\":\"x\"}"), ==, -32002);
	g_assert_cmpint(call_error(server, "window.screenshot", "{\"inline\":true}"), ==, -32002);
	g_assert_cmpint(call_error(server, "window.screenshot", NULL), ==, -32602);

	/* Without a window, resize goes straight to the terminal. */
	result = call_ok(server, "term.resize", "{\"cols\":100,\"rows\":30}");
	g_assert_cmpint(gst_terminal_get_cols(term), ==, 100);
	g_assert_cmpint(gst_terminal_get_rows(term), ==, 30);
	g_clear_pointer(&result, json_node_unref);
	g_assert_cmpint(call_error(server, "term.resize", "{\"cols\":5000}"), ==, -32602);

	clear_objects();
}

/* ------------------------------------------------------------------ */
/* Input methods over a raw `cat`                                      */
/* ------------------------------------------------------------------ */

static void
on_pty_data(
	GstPty   *pty,
	gpointer  data,
	gulong    len,
	gpointer  user_data
){
	(void)pty;
	g_byte_array_append((GByteArray *)user_data, (const guint8 *)data, (guint)len);
}

/* Pumps until @received holds @want bytes (or 10 s). */
static void
pump_bytes(
	GByteArray *received,
	guint       want
){
	gint64 deadline;

	deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
	while (received->len < want && g_get_monotonic_time() < deadline) {
		if (!g_main_context_iteration(NULL, FALSE))
			g_usleep(1000);
	}
}

static void
test_input_methods(void)
{
	g_autoptr(GstControlServer) server = NULL;
	g_autoptr(GstTerminal) term = NULL;
	g_autoptr(GstPty) pty = NULL;
	g_autoptr(GByteArray) received = NULL;
	g_autoptr(JsonNode) result = NULL;
	g_autofree gchar *cat = NULL;
	g_autoptr(GError) error = NULL;
	struct termios tio;

	cat = g_find_program_in_path("cat");
	if (cat == NULL) {
		g_test_skip("cat not available");
		return;
	}
	server = gst_control_server_new();
	term = new_terminal();
	pty = gst_pty_new();
	if (!gst_pty_spawn(pty, cat, NULL, &error)) {
		g_test_skip(error->message);
		clear_objects();
		return;
	}
	if (tcgetattr(gst_pty_get_fd(pty), &tio) == 0) {
		cfmakeraw(&tio);
		tcsetattr(gst_pty_get_fd(pty), TCSANOW, &tio);
	}
	gst_module_manager_set_pty(gst_module_manager_get_default(), pty);
	received = g_byte_array_new();
	g_signal_connect(pty, "data-received", G_CALLBACK(on_pty_data), received);

	/* term.send: the text, then Return with enter. */
	result = call_ok(server, "term.send", "{\"text\":\"abc\",\"enter\":true}");
	g_assert_cmpint(json_object_get_int_member(json_node_get_object(result), "bytes"), ==, 4);
	g_clear_pointer(&result, json_node_unref);
	pump_bytes(received, 4);
	g_assert_cmpmem(received->data, received->len, "abc\r", 4);
	g_byte_array_set_size(received, 0);

	/* Bracketed paste only when the program asked for it. */
	feed(term, "\033[?2004h");
	result = call_ok(server, "term.send", "{\"text\":\"p\",\"paste\":true}");
	g_clear_pointer(&result, json_node_unref);
	pump_bytes(received, 13);
	g_assert_cmpmem(received->data, received->len, "\033[200~p\033[201~", 13);
	g_byte_array_set_size(received, 0);
	feed(term, "\033[?2004l");

	/* term.keys: control characters, cursor keys, Alt, a character. */
	result = call_ok(server, "term.keys", "{\"keys\":\"C-c Up M-x Enter Ctrl+a q\"}");
	g_assert_cmpint(json_object_get_int_member(json_node_get_object(result), "keys"), ==, 6);
	g_clear_pointer(&result, json_node_unref);
	pump_bytes(received, 9);
	g_assert_cmpmem(received->data, received->len, "\003\033[A\033x\r\001q", 9);
	g_byte_array_set_size(received, 0);

	/* Application cursor mode changes what Up sends. */
	feed(term, "\033[?1h");
	result = call_ok(server, "term.keys", "{\"keys\":[\"Up\"]}");
	g_clear_pointer(&result, json_node_unref);
	pump_bytes(received, 3);
	g_assert_cmpmem(received->data, received->len, "\033OA", 3);
	feed(term, "\033[?1l");

	/* Bad input is refused before anything is sent. */
	g_byte_array_set_size(received, 0);
	g_assert_cmpint(call_error(server, "term.keys", "{\"keys\":\"a NoSuchKey\"}"), ==, -32602);
	g_assert_cmpint(call_error(server, "term.keys", "{}"), ==, -32602);
	g_assert_cmpint(call_error(server, "term.send", "{}"), ==, -32602);
	g_assert_cmpint(call_error(server, "term.send", "{\"text\":3}"), ==, -32602);
	/* Waiting needs OSC 133, which this server has not seen. */
	g_assert_cmpint(call_error(server, "term.send", "{\"text\":\"x\",\"wait\":true}"), ==,
		-32002);
	pump_bytes(received, 1);
	g_assert_cmpuint(received->len, ==, 0);

	/* pty.info and process.foreground see cat. */
	result = call_ok(server, "pty.info", NULL);
	g_assert_true(json_object_get_boolean_member(json_node_get_object(result), "running"));
	g_assert_cmpint(json_object_get_int_member(json_node_get_object(result), "child_pid"), ==,
		gst_pty_get_child_pid(pty));
	g_clear_pointer(&result, json_node_unref);
	if (g_file_test("/proc/self/comm", G_FILE_TEST_EXISTS)) {
		result = call_ok(server, "process.foreground", NULL);
		g_assert_cmpstr(json_object_get_string_member(json_node_get_object(result),
			"command"), ==, "cat");
		g_clear_pointer(&result, json_node_unref);
	}
	result = call_ok(server, "process.idle", NULL);
	g_assert_true(json_object_get_boolean_member(json_node_get_object(result), "idle"));
	g_clear_pointer(&result, json_node_unref);

	clear_objects();
}

/* ------------------------------------------------------------------ */
/* Actions, config, modules                                            */
/* ------------------------------------------------------------------ */

static GstAction last_action = GST_ACTION_NONE;

static gboolean
test_executor(
	GstAction action,
	gpointer  user_data
){
	(void)user_data;
	last_action = action;
	return TRUE;
}

static void
test_actions_config(void)
{
	g_autoptr(GstControlServer) server = NULL;
	g_autoptr(JsonNode) result = NULL;
	JsonArray *array;
	gboolean found;
	guint i;

	server = gst_control_server_new();
	clear_objects();

	result = call_ok(server, "actions.list", NULL);
	array = json_node_get_array(result);
	found = FALSE;
	for (i = 0; i < json_array_get_length(array); i++)
		found = found || g_strcmp0(json_array_get_string_element(array, i), "zoom_in") == 0;
	g_assert_true(found);
	g_clear_pointer(&result, json_node_unref);

	/* Without an executor nothing performs; with one, '-' and '_' both work. */
	result = call_ok(server, "action.run", "{\"name\":\"zoom_in\"}");
	g_assert_false(json_object_get_boolean_member(json_node_get_object(result), "performed"));
	g_clear_pointer(&result, json_node_unref);
	gst_module_manager_set_action_executor(gst_module_manager_get_default(), test_executor,
		NULL, NULL);
	result = call_ok(server, "action.run", "{\"name\":\"zoom-out\"}");
	g_assert_true(json_object_get_boolean_member(json_node_get_object(result), "performed"));
	g_assert_cmpint(last_action, ==, GST_ACTION_ZOOM_OUT);
	g_clear_pointer(&result, json_node_unref);
	result = call_ok(server, "zoom", "{\"op\":\"reset\"}");
	g_assert_cmpint(last_action, ==, GST_ACTION_ZOOM_RESET);
	g_clear_pointer(&result, json_node_unref);
	g_assert_cmpint(call_error(server, "action.run", "{\"name\":\"fly\"}"), ==, -32001);
	g_assert_cmpint(call_error(server, "action.run", NULL), ==, -32602);
	g_assert_cmpint(call_error(server, "zoom", "{\"op\":\"sideways\"}"), ==, -32602);

	/* config.get: everything, a section, a key, a module key, unknown. */
	result = call_ok(server, "config.get", NULL);
	g_assert_true(json_object_has_member(json_node_get_object(result), "control"));
	g_assert_true(json_object_has_member(json_node_get_object(result), "modules"));
	g_clear_pointer(&result, json_node_unref);
	result = call_ok(server, "config.get", "{\"key\":\"control.enabled\"}");
	g_assert_true(json_node_get_boolean(result));
	g_clear_pointer(&result, json_node_unref);
	result = call_ok(server, "config.get", "{\"key\":\"modules.scrollback.lines\"}");
	g_assert_cmpint(json_node_get_int(result), ==, 10000);
	g_clear_pointer(&result, json_node_unref);
	g_assert_cmpint(call_error(server, "config.get", "{\"key\":\"no.such.key\"}"), ==, -32001);

	/* Strings that read as inf, nan or hex stay strings (valid JSON). */
	gst_config_set_control_name(gst_config_get_default(), "inf");
	result = call_ok(server, "config.get", "{\"key\":\"control.name\"}");
	g_assert_cmpstr(json_node_get_string(result), ==, "inf");
	g_clear_pointer(&result, json_node_unref);
	gst_config_set_control_name(gst_config_get_default(), "0x10");
	result = call_ok(server, "config.get", "{\"key\":\"control.name\"}");
	g_assert_cmpstr(json_node_get_string(result), ==, "0x10");
	g_clear_pointer(&result, json_node_unref);
	gst_config_set_control_name(gst_config_get_default(), NULL);
	g_assert_cmpint(call_error(server, "config.set",
		"{\"key\":\"window.title\",\"value\":\"x\"}"), ==, -32002);

	/* modules.list answers an array; toggling an unknown module fails. */
	result = call_ok(server, "modules.list", NULL);
	g_assert_true(JSON_NODE_HOLDS_ARRAY(result));
	g_clear_pointer(&result, json_node_unref);
	g_assert_cmpint(call_error(server, "modules.toggle", "{\"name\":\"nope\"}"), ==, -32001);
	g_assert_cmpint(call_error(server, "modules.toggle", NULL), ==, -32602);

	/* instance.info works with nothing attached. */
	result = call_ok(server, "instance.info", NULL);
	g_assert_cmpint(json_object_get_int_member(json_node_get_object(result), "pid"), ==,
		getpid());
	g_assert_cmpstr(json_object_get_string_member(json_node_get_object(result), "version"),
		==, GST_VERSION);
	g_clear_pointer(&result, json_node_unref);

	clear_objects();
}

/* ------------------------------------------------------------------ */
/* OSC 133 and OSC 7                                                   */
/* ------------------------------------------------------------------ */

static void
test_command_state(void)
{
	g_autoptr(GstControlServer) server = NULL;
	g_autoptr(GstTerminal) term = NULL;
	g_autoptr(JsonNode) result = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *path = NULL;
	DispatchResult waiting;
	JsonObject *object;

	term = new_terminal();
	server = gst_control_server_new();
	path = g_build_filename(test_root, "state.sock", NULL);
	g_assert_true(gst_control_server_start(server, path, &error));
	g_assert_no_error(error);

	/* Before any mark: no shell integration, waits refused. */
	g_assert_cmpint(call_error(server, "command.wait", NULL), ==, -32002);

	/* A prompt, a command, its end with status 3. */
	feed(term, "\033]133;A\007$ \033]133;B\007make\r\n\033]133;C\007");
	result = call_ok(server, "command.state", NULL);
	object = json_node_get_object(result);
	g_assert_true(json_object_get_boolean_member(object, "shell_integration"));
	g_assert_true(json_object_get_boolean_member(object, "running"));
	g_clear_pointer(&result, json_node_unref);
	feed(term, "oops\r\n\033]133;D;3\007");
	result = call_ok(server, "command.state", NULL);
	object = json_node_get_object(result);
	g_assert_false(json_object_get_boolean_member(object, "running"));
	g_assert_cmpint(json_object_get_int_member(object, "last_exit"), ==, 3);
	g_assert_cmpint(json_object_get_int_member(object, "finished"), ==, 1);
	g_clear_pointer(&result, json_node_unref);

	/* if_running on an idle shell answers at once. */
	result = call_ok(server, "command.wait", "{\"if_running\":true}");
	g_assert_cmpint(json_object_get_int_member(json_node_get_object(result), "finished"), ==, 1);
	g_clear_pointer(&result, json_node_unref);

	/* A wait answers when the next command finishes. */
	waiting.line = NULL;
	waiting.done = FALSE;
	gst_control_server_dispatch(server,
		"{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"command.wait\"}", on_dispatched, &waiting);
	g_main_context_iteration(NULL, FALSE);
	g_assert_false(waiting.done);
	feed(term, "\033]133;A\007\033]133;C\007\033]133;D;0\007");
	pump_until(&waiting.done);
	result = parse(waiting.line);
	object = json_object_get_object_member(json_node_get_object(result), "result");
	g_assert_cmpint(json_object_get_int_member(object, "last_exit"), ==, 0);
	g_assert_cmpint(json_object_get_int_member(object, "finished"), ==, 2);
	g_clear_pointer(&result, json_node_unref);
	g_free(waiting.line);

	/* A wait times out. */
	g_assert_cmpint(call_error(server, "command.wait", "{\"timeout\":50}"), ==, -32004);

	/* A wait still open when the server stops is told so. */
	waiting.line = NULL;
	waiting.done = FALSE;
	gst_control_server_dispatch(server,
		"{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"command.wait\"}", on_dispatched, &waiting);
	gst_control_server_stop(server);
	pump_until(&waiting.done);
	g_assert_nonnull(strstr(waiting.line, "-32005"));
	g_free(waiting.line);

	/* A wait added in-process to the stopped server still ends (its own
	 * timeout; the dispatch task keeps the server alive until then). */
	waiting.line = NULL;
	waiting.done = FALSE;
	gst_control_server_dispatch(server,
		"{\"jsonrpc\":\"2.0\",\"id\":11,\"method\":\"command.wait\",\"params\":"
		"{\"timeout\":50}}", on_dispatched, &waiting);
	g_clear_object(&server);
	pump_until(&waiting.done);
	g_assert_nonnull(strstr(waiting.line, "-32004"));
	g_free(waiting.line);

	clear_objects();
}

static void
test_osc7_cwd(void)
{
	g_autoptr(GstControlServer) server = NULL;
	g_autoptr(GstTerminal) term = NULL;
	g_autoptr(JsonNode) result = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *path = NULL;
	JsonObject *object;

	term = new_terminal();
	server = gst_control_server_new();
	path = g_build_filename(test_root, "cwd.sock", NULL);
	g_assert_true(gst_control_server_start(server, path, &error));

	/* A foreign host is ignored; a local one, percent-decoded, is kept. */
	feed(term, "\033]7;file://elsewhere.example/etc\007");
	g_assert_cmpint(call_error(server, "term.cwd", NULL), ==, -32001);
	feed(term, "\033]7;file://localhost/tmp/a%20b\007");
	result = call_ok(server, "term.cwd", NULL);
	object = json_node_get_object(result);
	g_assert_cmpstr(json_object_get_string_member(object, "cwd"), ==, "/tmp/a b");
	g_assert_cmpstr(json_object_get_string_member(object, "source"), ==, "osc7");

	gst_control_server_stop(server);
	clear_objects();
}

/* ------------------------------------------------------------------ */
/* The socket, events and the client                                   */
/* ------------------------------------------------------------------ */

typedef struct {
	GstControlClient *client;
	JsonNode         *node;
	GError           *error;
	gboolean          done;
} ClientCall;

static void
on_client_call(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	ClientCall *call;

	call = (ClientCall *)user_data;
	call->node = gst_control_client_call_finish(GST_CONTROL_CLIENT(source), result,
		&call->error);
	call->done = TRUE;
}

/* A client call on a worker thread while this thread serves. */
static JsonNode *
client_call(
	GstControlClient  *client,
	const gchar       *method,
	JsonObject        *params,
	GError           **error
){
	ClientCall call;

	memset(&call, 0, sizeof(call));
	gst_control_client_call_async(client, method, params, NULL, on_client_call, &call);
	pump_until(&call.done);
	if (call.error != NULL)
		g_propagate_error(error, call.error);
	return call.node;
}

typedef struct {
	GstControlClient *client;
	JsonNode         *event;
	gboolean          done;
} EventRead;

static gpointer
read_event_thread(gpointer data)
{
	EventRead *read;

	read = (EventRead *)data;
	read->event = gst_control_client_read_event(read->client, 5000, NULL);
	g_atomic_int_set(&read->done, TRUE);
	return NULL;
}

static void
test_socket(void)
{
	g_autoptr(GstControlServer) server = NULL;
	g_autoptr(GstControlClient) client = NULL;
	g_autoptr(GstTerminal) term = NULL;
	g_autoptr(JsonNode) result = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) list = NULL;
	g_autoptr(GstControlInstance) found = NULL;
	g_autofree gchar *link = NULL;
	g_autofree gchar *base = NULL;
	g_autofree gchar *socket_path = NULL;
	const gchar * const topics[] = { "title", NULL };
	EventRead read;
	GThread *thread;
	GStatBuf st;

	term = new_terminal();
	server = gst_control_server_new();
	g_assert_true(gst_control_server_set_name(server, "unit"));
	g_assert_true(gst_control_server_start(server, NULL, &error));
	g_assert_no_error(error);
	g_assert_true(gst_control_server_is_running(server));
	socket_path = g_strdup(gst_control_server_get_socket_path(server));

	/* The socket is 0600 and the name links to it. */
	g_assert_cmpint(g_stat(socket_path, &st), ==, 0);
	g_assert_cmpint(st.st_mode & 0777, ==, 0600);
	base = gst_control_get_base_dir();
	link = g_build_filename(base, "unit.sock", NULL);
	g_assert_true(g_file_test(link, G_FILE_TEST_IS_SYMLINK));

	/* Discovery finds it by pid, by name and by directory id. */
	list = gst_control_list_instances(NULL);
	g_assert_cmpuint(list->len, ==, 1);
	g_assert_cmpstr(gst_control_instance_get_name(g_ptr_array_index(list, 0)), ==, "unit");
	g_assert_cmpint(gst_control_instance_get_pid(g_ptr_array_index(list, 0)), ==, getpid());
	found = gst_control_find_instance(NULL, "unit", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(gst_control_instance_get_socket_path(found), ==, socket_path);
	g_assert_true(gst_control_instance_matches(found,
		gst_control_instance_get_id(found)));
	g_assert_null(gst_control_find_instance(NULL, "nobody", &error));
	g_assert_error(error, GST_CONTROL_ERROR, GST_CONTROL_ERROR_NOT_FOUND);
	g_clear_error(&error);

	/* A call over the socket. */
	client = gst_control_client_new();
	g_assert_true(gst_control_client_connect(client, socket_path, &error));
	result = client_call(client, "instance.info", NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(json_object_get_string_member(json_node_get_object(result), "name"), ==,
		"unit");
	g_clear_pointer(&result, json_node_unref);
	g_assert_cmpuint(gst_control_server_get_n_clients(server), ==, 1);

	/* An error comes back as a GError with the code's domain value. */
	g_assert_null(client_call(client, "no.such", NULL, &error));
	g_assert_error(error, GST_CONTROL_ERROR, GST_CONTROL_ERROR_METHOD_NOT_FOUND);
	g_clear_error(&error);

	/* Events: subscribe to title, change the title, read the event. */
	{
		g_autoptr(JsonObject) params = NULL;
		JsonArray *array;

		params = json_object_new();
		array = json_array_new();
		json_array_add_string_element(array, topics[0]);
		json_object_set_array_member(params, "topics", array);
		result = client_call(client, "events.subscribe", params, &error);
		g_assert_no_error(error);
		g_assert_false(json_object_get_boolean_member(json_node_get_object(result), "all"));
		g_clear_pointer(&result, json_node_unref);
	}
	feed(term, "\033]2;event title\007");
	feed(term, "\007");   /* a bell: not subscribed, never sent */
	memset(&read, 0, sizeof(read));
	read.client = client;
	thread = g_thread_new("read-event", read_event_thread, &read);
	pump_until(&read.done);
	g_thread_join(thread);
	g_assert_nonnull(read.event);
	g_assert_cmpstr(json_object_get_string_member(json_node_get_object(read.event), "topic"),
		==, "title");
	g_assert_cmpstr(json_object_get_string_member(json_object_get_object_member(
		json_node_get_object(read.event), "data"), "title"), ==, "event title");
	json_node_unref(read.event);

	/* Stopping removes the socket and the link and closes the client. */
	gst_control_server_stop(server);
	g_assert_false(g_file_test(socket_path, G_FILE_TEST_EXISTS));
	g_assert_false(g_file_test(link, G_FILE_TEST_EXISTS));
	g_assert_null(gst_control_client_call(client, "instance.info", NULL, &error));
	g_assert_error(error, GST_CONTROL_ERROR, GST_CONTROL_ERROR_CLOSED);
	g_clear_error(&error);
	g_assert_null(gst_control_find_instance(NULL, "unit", NULL));

	(void)topics;
	clear_objects();
}

/* control.enabled and control.name: defaults, YAML, save and load. */
static void
test_config_control_keys(void)
{
	g_autoptr(GstConfig) config = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *saved = NULL;
	g_autoptr(GstConfig) reread = NULL;
	g_autoptr(GFile) file = NULL;

	/* Defaults, YAML, save/load round trip. */
	config = gst_config_new();
	g_assert_true(gst_config_get_control_enabled(config));
	g_assert_null(gst_config_get_control_name(config));
	path = g_build_filename(test_root, "control.yaml", NULL);
	g_assert_true(g_file_set_contents(path,
		"control:\n  enabled: false\n  name: work\n", -1, NULL));
	g_assert_true(gst_config_load_from_path(config, path, &error));
	g_assert_no_error(error);
	g_assert_false(gst_config_get_control_enabled(config));
	g_assert_cmpstr(gst_config_get_control_name(config), ==, "work");

	saved = g_build_filename(test_root, "saved.yaml", NULL);
	file = g_file_new_for_path(saved);
	g_assert_true(gst_config_save_to_file(config, file, &error));
	reread = gst_config_new();
	g_assert_true(gst_config_load_from_path(reread, saved, &error));
	g_assert_false(gst_config_get_control_enabled(reread));
	g_assert_cmpstr(gst_config_get_control_name(reread), ==, "work");

	/* No name saves as null and loads back as none. */
	gst_config_set_control_name(reread, NULL);
	g_assert_true(gst_config_save_to_file(reread, file, &error));
	g_assert_true(gst_config_load_from_path(config, saved, &error));
	g_assert_no_error(error);
	g_assert_null(gst_config_get_control_name(config));

	/* An empty name means none. */
	g_assert_true(g_file_set_contents(path, "control:\n  name: \"\"\n", -1, NULL));
	g_assert_true(gst_config_load_from_path(reread, path, &error));
	g_assert_null(gst_config_get_control_name(reread));
}

int
main(
	int    argc,
	char **argv
){
	gint status;

	test_root = g_dir_make_tmp("gst-test-control-XXXXXX", NULL);
	g_assert_nonnull(test_root);
	g_setenv("XDG_RUNTIME_DIR", test_root, TRUE);

	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/control/error-codes", test_error_codes);
	g_test_add_func("/control/framing", test_framing);
	g_test_add_func("/control/registry", test_registry);
	g_test_add_func("/control/screen-methods", test_screen_methods);
	g_test_add_func("/control/input-methods", test_input_methods);
	g_test_add_func("/control/actions-config", test_actions_config);
	g_test_add_func("/control/command-state", test_command_state);
	g_test_add_func("/control/osc7-cwd", test_osc7_cwd);
	g_test_add_func("/control/socket", test_socket);
	g_test_add_func("/control/config-keys", test_config_control_keys);
	status = g_test_run();

	gst_runtime_dir_cleanup();
	gst_runtime_dir_remove_tree(test_root, NULL);
	g_free(test_root);
	return status;
}
