/*
 * test-gstctl.c - Tests for the gstctl client binary
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Runs the built gstctl (next to this test binary) as a subprocess
 * against a control server started in this process, with a headless
 * GstTerminal fed escape sequences directly. The main loop runs while
 * gstctl waits for its answers. Covers the local commands (help, version,
 * license, completion), instance selection (-i, -S, the only instance,
 * none), output (text and -j), exit statuses, call K=V, wait and its
 * exit status passthrough, and watch ending when gst quits.
 */

#include <glib.h>
#include <glib/gstdio.h>
#include <gio/gio.h>
#include <string.h>
#include <unistd.h>

#include <termios.h>

#include "core/gst-terminal.h"
#include "core/gst-pty.h"
#include "module/gst-module-manager.h"
#include "control/gst-control.h"

G_DEFINE_AUTOPTR_CLEANUP_FUNC(GstTerminal, g_object_unref)

static gchar            *test_root = NULL;
static gchar            *gstctl_path = NULL;
static GstControlServer *server = NULL;
static GstTerminal      *terminal = NULL;

/* The commands gstctl help --names must list, in order. */
static const gchar * const expected_commands[] = {
	"list", "info", "send", "keys", "screen", "scrollback", "search", "scroll", "cursor",
	"cell", "title", "cwd", "fg", "idle", "pty", "status", "wait", "prompts", "last-output",
	"progress", "resize", "window", "urls", "screenshot", "actions", "action", "zoom",
	"clipboard", "config", "modules", "module", "methods", "watch", "call", "help", NULL
};

typedef struct {
	gchar    *out;
	gchar    *err;
	gint      status;
	gboolean  done;
} Run;

static void
on_communicated(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	Run *run;
	g_autoptr(GError) error = NULL;

	run = (Run *)user_data;
	g_subprocess_communicate_utf8_finish(G_SUBPROCESS(source), result, &run->out,
		&run->err, &error);
	g_assert_no_error(error);
	run->status = g_subprocess_get_if_exited(G_SUBPROCESS(source))
		? g_subprocess_get_exit_status(G_SUBPROCESS(source)) : -1;
	run->done = TRUE;
}

/* Pumps the default context until *@flag or 20 s pass. */
static void
pump_until(gboolean *flag)
{
	gint64 deadline;

	deadline = g_get_monotonic_time() + 20 * G_USEC_PER_SEC;
	while (!*flag && g_get_monotonic_time() < deadline) {
		if (!g_main_context_iteration(NULL, FALSE))
			g_usleep(1000);
	}
	g_assert_true(*flag);
}

/* Starts gstctl with @args (NULL-terminated); the caller pumps @run. */
static GSubprocess *
start_gstctl(
	Run                 *run,
	const gchar * const *args
){
	g_autoptr(GPtrArray) argv = NULL;
	g_autoptr(GError) error = NULL;
	GSubprocess *proc;
	guint i;

	memset(run, 0, sizeof(*run));
	argv = g_ptr_array_new();
	g_ptr_array_add(argv, gstctl_path);
	for (i = 0; args[i] != NULL; i++)
		g_ptr_array_add(argv, (gpointer)args[i]);
	g_ptr_array_add(argv, NULL);
	proc = g_subprocess_newv((const gchar * const *)argv->pdata,
		G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE, &error);
	g_assert_no_error(error);
	g_subprocess_communicate_utf8_async(proc, NULL, NULL, on_communicated, run);
	return proc;
}

/* Runs gstctl with @args to the end. */
static void
gstctl(
	Run                 *run,
	const gchar * const *args
){
	g_autoptr(GSubprocess) proc = NULL;

	proc = start_gstctl(run, args);
	pump_until(&run->done);
}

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

static void
run_clear(Run *run)
{
	g_clear_pointer(&run->out, g_free);
	g_clear_pointer(&run->err, g_free);
}

static void
feed(const gchar *text)
{
	gst_terminal_write(terminal, text, (gssize)strlen(text));
}

/* ------------------------------------------------------------------ */
/* Without an instance                                                 */
/* ------------------------------------------------------------------ */

static void
test_local_commands(void)
{
	const gchar * const names[] = { "help", "--names", NULL };
	const gchar * const version[] = { "--version", NULL };
	const gchar * const license[] = { "--license", NULL };
	const gchar * const usage[] = { "nosuchcommand", NULL };
	const gchar * const one[] = { "help", "wait", NULL };
	g_auto(GStrv) lines = NULL;
	g_autofree gchar *want = NULL;
	Run run;
	guint i;

	/* help --names is exactly the command table. */
	gstctl(&run, names);
	g_assert_cmpint(run.status, ==, 0);
	lines = g_strsplit(run.out, "\n", -1);
	for (i = 0; expected_commands[i] != NULL; i++)
		g_assert_cmpstr(lines[i], ==, expected_commands[i]);
	g_assert_cmpstr(lines[i], ==, "");
	run_clear(&run);

	gstctl(&run, version);
	want = g_strdup_printf("gstctl %s\n", GST_VERSION);
	g_assert_cmpstr(run.out, ==, want);
	run_clear(&run);

	gstctl(&run, license);
	g_assert_nonnull(strstr(run.out, "GNU Affero General Public License"));
	run_clear(&run);

	gstctl(&run, usage);
	g_assert_cmpint(run.status, ==, 2);
	run_clear(&run);

	gstctl(&run, one);
	g_assert_true(g_str_has_prefix(run.out, "usage: gstctl wait"));
	g_assert_nonnull(strstr(run.out, "method: command.wait"));
	run_clear(&run);
}

/* The completion script is valid bash. */
static void
test_completion(void)
{
	const gchar * const args[] = { "--completion", "bash", NULL };
	g_autoptr(GSubprocess) bash = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *bash_path = NULL;
	g_autofree gchar *bash_err = NULL;
	Run run;

	gstctl(&run, args);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "complete -F _gstctl gstctl"));
	bash_path = g_find_program_in_path("bash");
	if (bash_path != NULL) {
		bash = g_subprocess_new(G_SUBPROCESS_FLAGS_STDIN_PIPE |
			G_SUBPROCESS_FLAGS_STDERR_PIPE, &error, bash_path, "-n", NULL);
		g_assert_no_error(error);
		g_assert_true(g_subprocess_communicate_utf8(bash, run.out, NULL, NULL, &bash_err,
			&error));
		g_assert_no_error(error);
		g_assert_true(g_subprocess_get_successful(bash));
	}
	run_clear(&run);
}

/* Nothing running: list says so, a command exits 3. */
static void
test_no_instance(void)
{
	const gchar * const list[] = { "list", NULL };
	const gchar * const info[] = { "info", NULL };
	const gchar * const named[] = { "-i", "nobody", "info", NULL };
	Run run;

	gstctl(&run, list);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.err, "no gst is running"));
	run_clear(&run);
	gstctl(&run, info);
	g_assert_cmpint(run.status, ==, 3);
	run_clear(&run);
	gstctl(&run, named);
	g_assert_cmpint(run.status, ==, 3);
	run_clear(&run);
}

/* ------------------------------------------------------------------ */
/* With an instance                                                    */
/* ------------------------------------------------------------------ */

static void
start_server(void)
{
	g_autoptr(GError) error = NULL;

	terminal = gst_terminal_new(80, 24);
	gst_module_manager_set_terminal(gst_module_manager_get_default(), terminal);
	server = gst_control_server_new();
	g_assert_true(gst_control_server_set_name(server, "ctltest"));
	g_assert_true(gst_control_server_start(server, NULL, &error));
	g_assert_no_error(error);
}

static void
stop_server(void)
{
	gst_control_server_stop(server);
	g_clear_object(&server);
	gst_module_manager_set_terminal(gst_module_manager_get_default(), NULL);
	g_clear_object(&terminal);
}

static void
test_commands(void)
{
	const gchar * const list[] = { "list", NULL };
	const gchar * const names[] = { "list", "--names", NULL };
	const gchar * const info_json[] = { "-j", "info", NULL };
	const gchar * const screen[] = { "screen", NULL };
	const gchar * const set_title[] = { "-i", "ctltest", "title", "two", "words", NULL };
	const gchar * const title[] = { "-i", "ctltest", "title", NULL };
	const gchar * const send_flags[] = { "send", "git", "commit", "--amend", "-a", "--enter",
		NULL };
	const gchar * const cell[] = { "call", "term.cell", "row=0", "col=1", NULL };
	const gchar * const by_socket_fmt[] = { "-S", NULL, "cursor", NULL };
	const gchar * const unknown[] = { "call", "no.such", NULL };
	const gchar * const unknown_json[] = { "-j", "call", "no.such", NULL };
	const gchar * const bad_cell[] = { "cell", "x", "1", NULL };
	const gchar * const all[] = { "-a", "-j", "title", NULL };
	const gchar * const methods[] = { "methods", "--names", NULL };
	const gchar * const config[] = { "config", "control.name", NULL };
	g_autoptr(JsonParser) parser = NULL;
	const gchar *by_socket[4];
	Run run;

	start_server();
	feed("first line\r\nsecond");

	gstctl(&run, list);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "ctltest"));
	run_clear(&run);
	gstctl(&run, names);
	g_assert_nonnull(strstr(run.out, "ctltest\n"));
	run_clear(&run);

	/* -j info: JSON with our pid. */
	gstctl(&run, info_json);
	g_assert_cmpint(run.status, ==, 0);
	parser = json_parser_new();
	g_assert_true(json_parser_load_from_data(parser, run.out, -1, NULL));
	g_assert_cmpint(json_object_get_int_member(json_node_get_object(
		json_parser_get_root(parser)), "pid"), ==, getpid());
	run_clear(&run);

	/* screen prints the text; title sets and reads (options anywhere). */
	gstctl(&run, screen);
	g_assert_cmpstr(run.out, ==, "first line\nsecond\n");
	run_clear(&run);
	gstctl(&run, set_title);
	g_assert_cmpstr(gst_terminal_get_title(terminal), ==, "two words");
	run_clear(&run);
	gstctl(&run, title);
	g_assert_cmpstr(run.out, ==, "two words\n");
	run_clear(&run);

	/* call with K=V; -S with the socket path. */
	gstctl(&run, cell);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "character: i"));
	run_clear(&run);
	by_socket[0] = by_socket_fmt[0];
	by_socket[1] = gst_control_server_get_socket_path(server);
	by_socket[2] = by_socket_fmt[2];
	by_socket[3] = NULL;
	gstctl(&run, by_socket);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "row: 1"));
	run_clear(&run);

	/* Failures: exit 1 with the message; -j adds an error object; usage 2. */
	gstctl(&run, unknown);
	g_assert_cmpint(run.status, ==, 1);
	g_assert_nonnull(strstr(run.err, "unknown method 'no.such'"));
	run_clear(&run);
	gstctl(&run, unknown_json);
	g_assert_cmpint(run.status, ==, 1);
	g_assert_nonnull(strstr(run.out, "\"code\":-32601"));
	run_clear(&run);
	gstctl(&run, bad_cell);
	g_assert_cmpint(run.status, ==, 2);
	run_clear(&run);

	/* -a: one JSON line per instance. */
	gstctl(&run, all);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "{\"instance\":\"ctltest\",\"result\":\"two words\"}"));
	run_clear(&run);

	/* send keeps unknown --words and gstctl-like -words as text. */
	{
		g_autofree gchar *cat = NULL;
		g_autoptr(GByteArray) received = NULL;
		GstPty *pty;
		struct termios tio;
		gint64 until;

		cat = g_find_program_in_path("cat");
		pty = gst_pty_new();
		g_assert_nonnull(cat);
		g_assert_true(gst_pty_spawn(pty, cat, NULL, NULL));
		if (tcgetattr(gst_pty_get_fd(pty), &tio) == 0) {
			cfmakeraw(&tio);
			tcsetattr(gst_pty_get_fd(pty), TCSANOW, &tio);
		}
		received = g_byte_array_new();
		g_signal_connect(pty, "data-received", G_CALLBACK(on_pty_data), received);
		gst_module_manager_set_pty(gst_module_manager_get_default(), pty);
		gstctl(&run, send_flags);
		g_assert_cmpint(run.status, ==, 0);
		g_assert_cmpstr(run.out, ==, "");
		until = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
		while (received->len < 22 && g_get_monotonic_time() < until) {
			if (!g_main_context_iteration(NULL, FALSE))
				g_usleep(1000);
		}
		g_assert_cmpmem(received->data, received->len, "git commit --amend -a\r", 22);
		run_clear(&run);
		gst_module_manager_set_pty(gst_module_manager_get_default(), NULL);
		g_object_unref(pty);
	}

	gstctl(&run, methods);
	g_assert_nonnull(strstr(run.out, "term.send\n"));
	run_clear(&run);
	gstctl(&run, config);
	g_assert_cmpstr(run.out, ==, "-\n");
	run_clear(&run);

	stop_server();
}

/* wait exits with the finished command's status. */
static void
test_wait(void)
{
	const gchar * const wait[] = { "wait", NULL };
	const gchar * const idle[] = { "wait", "--if-running", NULL };
	const gchar * const short_wait[] = { "-T", "0.2", "wait", NULL };
	g_autoptr(GSubprocess) proc = NULL;
	gint64 until;
	Run run;

	start_server();

	/* Without OSC 133 seen: refused (exit 1). */
	gstctl(&run, wait);
	g_assert_cmpint(run.status, ==, 1);
	g_assert_nonnull(strstr(run.err, "shell integration"));
	run_clear(&run);

	feed("\033]133;A\007");
	gstctl(&run, idle);
	g_assert_cmpint(run.status, ==, 0);
	run_clear(&run);

	/* A running wait, then a command that ends with 7. */
	proc = start_gstctl(&run, wait);
	until = g_get_monotonic_time() + G_USEC_PER_SEC / 2;
	while (g_get_monotonic_time() < until) {
		if (!g_main_context_iteration(NULL, FALSE))
			g_usleep(1000);
	}
	g_assert_false(run.done);
	feed("\033]133;C\007\033]133;D;7\007");
	pump_until(&run.done);
	g_assert_cmpint(run.status, ==, 7);
	run_clear(&run);
	g_clear_object(&proc);

	/* -T bounds the wait: a timeout is a failure. */
	gstctl(&run, short_wait);
	g_assert_cmpint(run.status, ==, 1);
	run_clear(&run);

	stop_server();
}

/* watch prints events and ends quietly when gst stops. */
static void
test_watch(void)
{
	const gchar * const watch[] = { "watch", "title", "command", NULL };
	g_autoptr(GSubprocess) proc = NULL;
	gint64 until;
	Run run;

	start_server();
	proc = start_gstctl(&run, watch);

	/* Let it subscribe, then make events (a bell it did not ask for). */
	until = g_get_monotonic_time() + G_USEC_PER_SEC / 2;
	while (g_get_monotonic_time() < until) {
		if (!g_main_context_iteration(NULL, FALSE))
			g_usleep(1000);
	}
	feed("\033]2;watched title\007\007\033]133;A\007");
	until = g_get_monotonic_time() + G_USEC_PER_SEC / 2;
	while (g_get_monotonic_time() < until) {
		if (!g_main_context_iteration(NULL, FALSE))
			g_usleep(1000);
	}
	gst_control_server_stop(server);
	pump_until(&run.done);
	g_assert_cmpint(run.status, ==, 0);
	g_assert_nonnull(strstr(run.out, "[title] title title: watched title"));
	g_assert_nonnull(strstr(run.out, "[command] command.prompt"));
	g_assert_null(strstr(run.out, "[bell]"));
	run_clear(&run);
	g_clear_object(&proc);

	stop_server();
}

int
main(
	int    argc,
	char **argv
){
	g_autofree gchar *dir = NULL;
	gint status;

	test_root = g_dir_make_tmp("gst-test-gstctl-XXXXXX", NULL);
	g_assert_nonnull(test_root);
	g_setenv("XDG_RUNTIME_DIR", test_root, TRUE);
	g_unsetenv("GST_INSTANCE");

	/* gstctl is built next to the test binaries. */
	dir = g_path_get_dirname(argv[0]);
	gstctl_path = g_build_filename(dir, "gstctl", NULL);

	g_test_init(&argc, &argv, NULL);
	if (!g_file_test(gstctl_path, G_FILE_TEST_IS_EXECUTABLE)) {
		g_printerr("test-gstctl: %s not built\n", gstctl_path);
		return 77;
	}
	g_test_add_func("/gstctl/local-commands", test_local_commands);
	g_test_add_func("/gstctl/completion", test_completion);
	g_test_add_func("/gstctl/no-instance", test_no_instance);
	g_test_add_func("/gstctl/commands", test_commands);
	g_test_add_func("/gstctl/wait", test_wait);
	g_test_add_func("/gstctl/watch", test_watch);
	status = g_test_run();

	gst_runtime_dir_cleanup();
	gst_runtime_dir_remove_tree(test_root, NULL);
	g_free(test_root);
	g_free(gstctl_path);
	return status;
}
