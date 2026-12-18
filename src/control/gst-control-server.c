/*
 * gst-control-server.c - The control socket: JSON-RPC 2.0 over a Unix socket
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Parts:
 *   - errors: the GstControlError domain and its JSON-RPC codes;
 *   - invocations: one call, answered exactly once (now or later);
 *   - requests: a line (one call or a batch) collecting its answers into
 *     the response line, sent to a connection or handed to a GTask
 *     (gst_control_server_dispatch());
 *   - connections: an async line reader, a queue of async writes, the
 *     peer credential check and the event subscription;
 *   - the registry and the built-in methods (methods.list,
 *     events.subscribe, events.unsubscribe);
 *   - events: the terminal, the PTY and the window, turned into event
 *     notifications; OSC 7 / 133 / 9 / 777 are parsed here so cwd,
 *     command and notification events work whatever modules are loaded;
 *   - command waits: invocations answered when OSC 133;D arrives;
 *   - the server's life cycle (socket file, name symlink).
 */

#include "gst-control-server.h"
#include "gst-control-provider.h"
#include "gst-control-private.h"

#include "../core/gst-terminal.h"
#include "../core/gst-pty.h"
#include "../window/gst-window.h"
#include "../module/gst-module.h"
#include "../module/gst-module-manager.h"
#include "../module/gst-module-info.h"
#include "../util/gst-runtime-dir.h"
#include "../util/gst-base64.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <gio/gunixsocketaddress.h>
#include <glib/gstdio.h>

/*
 * The most a connection may have queued for writing (64 MiB): a client
 * that stops reading (a paused `gstctl watch output | less`) is closed
 * instead of growing gst's memory without limit.
 */
#define GST_CONTROL_MAX_QUEUED (64 * 1024 * 1024)

/* The longest request line a connection may send (16 MiB). */
#define GST_CONTROL_MAX_LINE (16 * 1024 * 1024)

/* JSON-RPC error codes. */
#define GST_CONTROL_CODE_PARSE             (-32700)
#define GST_CONTROL_CODE_INVALID_REQUEST   (-32600)
#define GST_CONTROL_CODE_METHOD_NOT_FOUND  (-32601)
#define GST_CONTROL_CODE_INVALID_PARAMS    (-32602)
#define GST_CONTROL_CODE_FAILED            (-32000)
#define GST_CONTROL_CODE_NOT_FOUND         (-32001)
#define GST_CONTROL_CODE_UNSUPPORTED       (-32002)
#define GST_CONTROL_CODE_PERMISSION_DENIED (-32003)
#define GST_CONTROL_CODE_TIMEOUT           (-32004)
#define GST_CONTROL_CODE_CLOSED            (-32005)

/* The topic only a connection that names it receives (high volume). */
#define GST_CONTROL_TOPIC_OUTPUT "output"

/* ------------------------------------------------------------------ */
/* Errors                                                              */
/* ------------------------------------------------------------------ */

G_DEFINE_QUARK(gst-control-error-quark, gst_control_error)

GType
gst_control_error_get_type(void)
{
	static gsize type_id = 0;

	if (g_once_init_enter(&type_id)) {
		static const GEnumValue values[] = {
			{ GST_CONTROL_ERROR_FAILED, "GST_CONTROL_ERROR_FAILED", "failed" },
			{ GST_CONTROL_ERROR_INVALID_PARAMS, "GST_CONTROL_ERROR_INVALID_PARAMS",
			  "invalid-params" },
			{ GST_CONTROL_ERROR_NOT_FOUND, "GST_CONTROL_ERROR_NOT_FOUND", "not-found" },
			{ GST_CONTROL_ERROR_UNSUPPORTED, "GST_CONTROL_ERROR_UNSUPPORTED",
			  "unsupported" },
			{ GST_CONTROL_ERROR_PERMISSION_DENIED,
			  "GST_CONTROL_ERROR_PERMISSION_DENIED", "permission-denied" },
			{ GST_CONTROL_ERROR_METHOD_NOT_FOUND, "GST_CONTROL_ERROR_METHOD_NOT_FOUND",
			  "method-not-found" },
			{ GST_CONTROL_ERROR_PARSE, "GST_CONTROL_ERROR_PARSE", "parse" },
			{ GST_CONTROL_ERROR_INVALID_REQUEST, "GST_CONTROL_ERROR_INVALID_REQUEST",
			  "invalid-request" },
			{ GST_CONTROL_ERROR_TIMEOUT, "GST_CONTROL_ERROR_TIMEOUT", "timeout" },
			{ GST_CONTROL_ERROR_CLOSED, "GST_CONTROL_ERROR_CLOSED", "closed" },
			{ 0, NULL, NULL }
		};
		GType id;

		id = g_enum_register_static("GstControlError", values);
		g_once_init_leave(&type_id, id);
	}
	return (GType)type_id;
}

gint
gst_control_error_to_code(const GError *error)
{
	if (error == NULL)
		return GST_CONTROL_CODE_FAILED;
	if (error->domain == GST_CONTROL_ERROR) {
		switch ((GstControlError)error->code) {
		case GST_CONTROL_ERROR_INVALID_PARAMS:    return GST_CONTROL_CODE_INVALID_PARAMS;
		case GST_CONTROL_ERROR_NOT_FOUND:         return GST_CONTROL_CODE_NOT_FOUND;
		case GST_CONTROL_ERROR_UNSUPPORTED:       return GST_CONTROL_CODE_UNSUPPORTED;
		case GST_CONTROL_ERROR_PERMISSION_DENIED: return GST_CONTROL_CODE_PERMISSION_DENIED;
		case GST_CONTROL_ERROR_METHOD_NOT_FOUND:  return GST_CONTROL_CODE_METHOD_NOT_FOUND;
		case GST_CONTROL_ERROR_PARSE:             return GST_CONTROL_CODE_PARSE;
		case GST_CONTROL_ERROR_INVALID_REQUEST:   return GST_CONTROL_CODE_INVALID_REQUEST;
		case GST_CONTROL_ERROR_TIMEOUT:           return GST_CONTROL_CODE_TIMEOUT;
		case GST_CONTROL_ERROR_CLOSED:            return GST_CONTROL_CODE_CLOSED;
		case GST_CONTROL_ERROR_FAILED:
		default:                                  return GST_CONTROL_CODE_FAILED;
		}
	}
	if (error->domain == G_IO_ERROR) {
		switch (error->code) {
		case G_IO_ERROR_NOT_FOUND:         return GST_CONTROL_CODE_NOT_FOUND;
		case G_IO_ERROR_NOT_SUPPORTED:     return GST_CONTROL_CODE_UNSUPPORTED;
		case G_IO_ERROR_PERMISSION_DENIED: return GST_CONTROL_CODE_PERMISSION_DENIED;
		case G_IO_ERROR_INVALID_ARGUMENT:  return GST_CONTROL_CODE_INVALID_PARAMS;
		default:                           return GST_CONTROL_CODE_FAILED;
		}
	}
	return GST_CONTROL_CODE_FAILED;
}

GstControlError
gst_control_error_from_code(gint code)
{
	switch (code) {
	case GST_CONTROL_CODE_PARSE:             return GST_CONTROL_ERROR_PARSE;
	case GST_CONTROL_CODE_INVALID_REQUEST:   return GST_CONTROL_ERROR_INVALID_REQUEST;
	case GST_CONTROL_CODE_METHOD_NOT_FOUND:  return GST_CONTROL_ERROR_METHOD_NOT_FOUND;
	case GST_CONTROL_CODE_INVALID_PARAMS:    return GST_CONTROL_ERROR_INVALID_PARAMS;
	case GST_CONTROL_CODE_NOT_FOUND:         return GST_CONTROL_ERROR_NOT_FOUND;
	case GST_CONTROL_CODE_UNSUPPORTED:       return GST_CONTROL_ERROR_UNSUPPORTED;
	case GST_CONTROL_CODE_PERMISSION_DENIED: return GST_CONTROL_ERROR_PERMISSION_DENIED;
	case GST_CONTROL_CODE_TIMEOUT:           return GST_CONTROL_ERROR_TIMEOUT;
	case GST_CONTROL_CODE_CLOSED:            return GST_CONTROL_ERROR_CLOSED;
	default:                                 return GST_CONTROL_ERROR_FAILED;
	}
}

/* ------------------------------------------------------------------ */
/* Types                                                               */
/* ------------------------------------------------------------------ */

/* One registered method. */
typedef struct {
	gchar                *name;
	gchar                *description;
	gchar                *params_doc;
	gchar                *provider;      /* the providing module's name, or NULL */
	gboolean              from_provider;
	GstControlMethodFunc  handler;
	gpointer              user_data;
	GDestroyNotify        destroy;
} GstControlMethod;

typedef struct _GstControlConn GstControlConn;

/* One request line: a single call or a batch, collecting its answers. */
typedef struct {
	gint             refs;
	GstControlConn  *conn;      /* the connection to answer on, or NULL */
	GTask           *task;      /* or the dispatch() caller */
	gboolean         batch;
	JsonArray       *answers;   /* response objects */
	guint            pending;   /* calls not yet answered */
	gboolean         issued;    /* every call has been started */
	gboolean         done;
} GstControlRequest;

/* One client connection. */
struct _GstControlConn {
	gint                refs;
	GstControlServer   *server;      /* NULL once closed */
	GSocketConnection  *connection;
	GDataInputStream   *in;
	GOutputStream      *out;
	GCancellable       *cancellable;
	GQueue              writes;      /* GBytes*, the head being written */
	gsize               queued;      /* bytes in writes */
	gboolean            writing;
	gboolean            closed;
	gboolean            subscribed;
	GHashTable         *topics;      /* subscribed topics; NULL = all core */
};

/* A command.wait (or term.send wait) waiting for OSC 133;D. */
typedef struct {
	GstControlServer     *server;      /* weak via the waiters list */
	GstControlInvocation *invocation;  /* ref */
	guint64               since;
	guint                 timeout_id;
} GstControlWaiter;

struct _GstControlServer
{
	GObject parent_instance;

	GHashTable       *methods;        /* name -> GstControlMethod* */
	gboolean          registering;    /* a provider is registering */
	gchar            *registering_name;
	GSocketService   *service;
	gchar            *path;
	gchar            *name;
	gchar            *link_path;
	GPtrArray        *conns;          /* GstControlConn* (ref) */
	gint64            focused_at;
	gboolean          running;

	/* The objects followed for events (refs while running). */
	GstTerminal      *terminal;
	GstPty           *pty;
	GstWindow        *window;
	gulong            key_hook;
	gulong            button_hook;

	/* State parsed from the shell's escape sequences. */
	gchar            *osc7_cwd;
	gboolean          seen_osc133;
	gboolean          cmd_running;
	gboolean          have_exit;
	gint              last_exit;
	gint64            cmd_started_at;   /* monotonic, 0 = none */
	gint64            cmd_finished_at;
	guint64           n_finished;
	GPtrArray        *waiters;          /* GstControlWaiter* */
};

struct _GstControlInvocation
{
	GObject parent_instance;

	GstControlServer  *server;   /* weak */
	gchar             *method;
	JsonObject        *params;
	JsonNode          *id;       /* NULL for a notification */
	gboolean           notification;
	GstControlRequest *request;
	gboolean           answered;
};

G_DEFINE_FINAL_TYPE(GstControlServer, gst_control_server, G_TYPE_OBJECT)
G_DEFINE_FINAL_TYPE(GstControlInvocation, gst_control_invocation, G_TYPE_OBJECT)

/* The topics a subscription without topics receives. */
static const gchar * const core_topics[] = {
	"title", "cwd", "bell", "focus", "resize", "child", "command",
	"progress", "notify", NULL
};

static void conn_send(GstControlConn *conn, const gchar *line);
static void conn_close(GstControlConn *conn);
static void conn_unref(GstControlConn *conn);
static void request_unref(GstControlRequest *request);
static void waiters_fail(GstControlServer *self, GstControlError code, const gchar *message);

static void
method_free(gpointer data)
{
	GstControlMethod *m;

	m = (GstControlMethod *)data;
	if (m->destroy != NULL)
		m->destroy(m->user_data);
	g_free(m->name);
	g_free(m->description);
	g_free(m->params_doc);
	g_free(m->provider);
	g_free(m);
}

/* One JSON value on one line. */
static gchar *
node_to_line(JsonNode *node)
{
	g_autoptr(JsonGenerator) generator = NULL;

	generator = json_generator_new();
	json_generator_set_root(generator, node);
	return json_generator_to_data(generator, NULL);
}

/* {"jsonrpc":"2.0","id":@id,"error":{"code":..,"message":..}} */
static JsonNode *
error_response(
	JsonNode    *id,
	gint         code,
	const gchar *message
){
	g_autoptr(JsonBuilder) b = NULL;

	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "jsonrpc");
	json_builder_add_string_value(b, "2.0");
	json_builder_set_member_name(b, "id");
	if (id != NULL)
		json_builder_add_value(b, json_node_copy(id));
	else
		json_builder_add_null_value(b);
	json_builder_set_member_name(b, "error");
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "code");
	json_builder_add_int_value(b, code);
	json_builder_set_member_name(b, "message");
	json_builder_add_string_value(b, message != NULL ? message : "error");
	json_builder_end_object(b);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

/* ------------------------------------------------------------------ */
/* Requests                                                            */
/* ------------------------------------------------------------------ */

static GstControlRequest *
request_new(
	GstControlConn *conn,
	GTask          *task,
	gboolean        batch
){
	GstControlRequest *r;

	r = g_new0(GstControlRequest, 1);
	r->refs = 1;
	if (conn != NULL) {
		g_atomic_int_inc(&conn->refs);
		r->conn = conn;
	}
	r->task = (task != NULL) ? (GTask *)g_object_ref(task) : NULL;
	r->batch = batch;
	r->answers = json_array_new();
	return r;
}

static GstControlRequest *
request_ref(GstControlRequest *r)
{
	r->refs++;
	return r;
}

static void
request_unref(GstControlRequest *r)
{
	if (--r->refs > 0)
		return;
	if (r->conn != NULL)
		conn_unref(r->conn);
	g_clear_object(&r->task);
	json_array_unref(r->answers);
	g_free(r);
}

/*
 * request_maybe_finish:
 *
 * Every call issued and answered: send the response line (an object, or
 * an array for a batch; nothing when every call was a notification).
 */
static void
request_maybe_finish(GstControlRequest *r)
{
	g_autofree gchar *line = NULL;

	if (r->done || !r->issued || r->pending > 0)
		return;
	r->done = TRUE;
	if (json_array_get_length(r->answers) > 0) {
		g_autoptr(JsonNode) root = NULL;

		if (r->batch) {
			root = json_node_new(JSON_NODE_ARRAY);
			json_node_set_array(root, r->answers);
		} else {
			root = json_node_copy(json_array_get_element(r->answers, 0));
		}
		line = node_to_line(root);
	}
	if (r->conn != NULL && line != NULL)
		conn_send(r->conn, line);
	if (r->task != NULL)
		g_task_return_pointer(r->task, g_steal_pointer(&line), g_free);
}

/* ------------------------------------------------------------------ */
/* Invocations                                                         */
/* ------------------------------------------------------------------ */

static void
gst_control_invocation_finalize(GObject *object)
{
	GstControlInvocation *self;

	self = GST_CONTROL_INVOCATION(object);
	if (self->server != NULL)
		g_object_remove_weak_pointer(G_OBJECT(self->server), (gpointer *)&self->server);
	g_free(self->method);
	g_clear_pointer(&self->params, json_object_unref);
	g_clear_pointer(&self->id, json_node_unref);
	g_clear_pointer(&self->request, request_unref);
	G_OBJECT_CLASS(gst_control_invocation_parent_class)->finalize(object);
}

static void
gst_control_invocation_class_init(GstControlInvocationClass *klass)
{
	G_OBJECT_CLASS(klass)->finalize = gst_control_invocation_finalize;
}

static void
gst_control_invocation_init(GstControlInvocation *self)
{
	(void)self;
}

GstControlServer *
gst_control_invocation_get_server(GstControlInvocation *self)
{
	g_return_val_if_fail(GST_IS_CONTROL_INVOCATION(self), NULL);
	return self->server;
}

const gchar *
gst_control_invocation_get_method(GstControlInvocation *self)
{
	g_return_val_if_fail(GST_IS_CONTROL_INVOCATION(self), NULL);
	return self->method;
}

JsonObject *
gst_control_invocation_get_params(GstControlInvocation *self)
{
	g_return_val_if_fail(GST_IS_CONTROL_INVOCATION(self), NULL);
	return self->params;
}

gboolean
gst_control_invocation_get_answered(GstControlInvocation *self)
{
	g_return_val_if_fail(GST_IS_CONTROL_INVOCATION(self), TRUE);
	return self->answered;
}

/*
 * invocation_answer:
 *
 * Records @answer (consumed; dropped for a notification), completes the
 * request when it was the last call and drops the server's reference.
 */
static void
invocation_answer(
	GstControlInvocation *self,
	JsonNode             *answer
){
	GstControlRequest *r;

	r = self->request;
	self->answered = TRUE;
	if (answer != NULL && !self->notification)
		json_array_add_element(r->answers, answer);
	else if (answer != NULL)
		json_node_unref(answer);
	r->pending--;
	request_maybe_finish(r);
	/* The reference the server kept while the call was open. */
	g_object_unref(self);
}

void
gst_control_invocation_return_value(
	GstControlInvocation *self,
	JsonNode             *result
){
	g_autoptr(JsonBuilder) b = NULL;

	g_return_if_fail(GST_IS_CONTROL_INVOCATION(self));
	if (self->answered) {
		g_critical("gst control: %s answered twice", self->method);
		if (result != NULL)
			json_node_unref(result);
		return;
	}
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "jsonrpc");
	json_builder_add_string_value(b, "2.0");
	json_builder_set_member_name(b, "id");
	if (self->id != NULL)
		json_builder_add_value(b, json_node_copy(self->id));
	else
		json_builder_add_null_value(b);
	json_builder_set_member_name(b, "result");
	if (result != NULL)
		json_builder_add_value(b, result);
	else
		json_builder_add_null_value(b);
	json_builder_end_object(b);
	invocation_answer(self, json_builder_get_root(b));
}

void
gst_control_invocation_return_gerror(
	GstControlInvocation *self,
	const GError         *error
){
	g_return_if_fail(GST_IS_CONTROL_INVOCATION(self));
	if (self->answered) {
		g_critical("gst control: %s answered twice", self->method);
		return;
	}
	invocation_answer(self, error_response(self->id, gst_control_error_to_code(error),
		error != NULL ? error->message : "failed"));
}

void
gst_control_invocation_return_error_literal(
	GstControlInvocation *self,
	GstControlError       code,
	const gchar          *message
){
	g_autoptr(GError) error = NULL;

	g_return_if_fail(GST_IS_CONTROL_INVOCATION(self));
	error = g_error_new_literal(GST_CONTROL_ERROR, code,
		message != NULL ? message : "failed");
	gst_control_invocation_return_gerror(self, error);
}

void
gst_control_invocation_return_error(
	GstControlInvocation *self,
	GstControlError       code,
	const gchar          *format,
	...
){
	g_autofree gchar *message = NULL;
	va_list ap;

	g_return_if_fail(GST_IS_CONTROL_INVOCATION(self));
	va_start(ap, format);
	message = g_strdup_vprintf(format, ap);
	va_end(ap);
	gst_control_invocation_return_error_literal(self, code, message);
}

/* ------------------------------------------------------------------ */
/* Calls                                                               */
/* ------------------------------------------------------------------ */

/*
 * handle_call:
 *
 * Runs one request object @node of @r: checks its shape, its params and
 * its method, then hands an invocation to the handler.
 */
static void
handle_call(
	GstControlServer  *self,
	GstControlRequest *r,
	JsonNode          *node
){
	GstControlInvocation *inv;
	GstControlMethod *method;
	JsonObject *object;
	JsonNode *id;
	JsonNode *params;
	JsonNode *method_node;
	const gchar *method_name;

	/*
	 * 1. The shape: an object with a string "method"; an "id" member
	 *    (any value) makes it a call, its absence a notification.
	 */
	id = NULL;
	if (!JSON_NODE_HOLDS_OBJECT(node)) {
		json_array_add_element(r->answers, error_response(NULL,
			GST_CONTROL_CODE_INVALID_REQUEST, "a request must be a JSON object"));
		return;
	}
	object = json_node_get_object(node);
	if (json_object_has_member(object, "id"))
		id = json_object_get_member(object, "id");
	method_node = json_object_has_member(object, "method")
		? json_object_get_member(object, "method") : NULL;
	if (method_node == NULL || !JSON_NODE_HOLDS_VALUE(method_node) ||
	    json_node_get_value_type(method_node) != G_TYPE_STRING) {
		json_array_add_element(r->answers, error_response(id,
			GST_CONTROL_CODE_INVALID_REQUEST, "a request needs a string 'method'"));
		return;
	}
	method_name = json_node_get_string(method_node);

	/* 2. Params: an object, or nothing. */
	params = json_object_has_member(object, "params")
		? json_object_get_member(object, "params") : NULL;
	if (params != NULL && !JSON_NODE_HOLDS_OBJECT(params) && !JSON_NODE_HOLDS_NULL(params)) {
		if (id != NULL)
			json_array_add_element(r->answers, error_response(id,
				GST_CONTROL_CODE_INVALID_PARAMS,
				"'params' must be an object (named parameters)"));
		return;
	}

	/* 3. The method. */
	method = (GstControlMethod *)g_hash_table_lookup(self->methods, method_name);
	if (method == NULL) {
		if (id != NULL) {
			g_autofree gchar *message = NULL;

			message = g_strdup_printf(
				"unknown method '%s' (methods.list gives them)", method_name);
			json_array_add_element(r->answers, error_response(id,
				GST_CONTROL_CODE_METHOD_NOT_FOUND, message));
		}
		return;
	}

	/* 4. The invocation; the server's reference goes with the answer. */
	inv = (GstControlInvocation *)g_object_new(GST_TYPE_CONTROL_INVOCATION, NULL);
	inv->server = self;
	g_object_add_weak_pointer(G_OBJECT(self), (gpointer *)&inv->server);
	inv->method = g_strdup(method_name);
	inv->params = (params != NULL && JSON_NODE_HOLDS_OBJECT(params))
		? json_object_ref(json_node_get_object(params)) : json_object_new();
	inv->id = (id != NULL) ? json_node_copy(id) : NULL;
	inv->notification = (id == NULL);
	inv->request = request_ref(r);
	r->pending++;
	method->handler(self, inv, method->user_data);
}

/* Runs one request line for @conn or @task. */
static void
handle_line(
	GstControlServer *self,
	GstControlConn   *conn,
	GTask            *task,
	const gchar      *line
){
	g_autoptr(JsonParser) parser = NULL;
	g_autoptr(GError) error = NULL;
	GstControlRequest *r;
	JsonNode *root;

	/* 1. Not JSON: a parse error (id null). */
	parser = json_parser_new();
	if (!json_parser_load_from_data(parser, line, -1, &error) ||
	    json_parser_get_root(parser) == NULL) {
		g_autofree gchar *message = NULL;

		message = g_strdup_printf("parse error: %s",
			error != NULL ? error->message : "empty line");
		r = request_new(conn, task, FALSE);
		json_array_add_element(r->answers, error_response(NULL,
			GST_CONTROL_CODE_PARSE, message));
		r->issued = TRUE;
		request_maybe_finish(r);
		request_unref(r);
		return;
	}
	root = json_parser_get_root(parser);

	/* 2. A batch: every element, answered in one array. */
	if (JSON_NODE_HOLDS_ARRAY(root)) {
		JsonArray *array;
		guint i;

		array = json_node_get_array(root);
		r = request_new(conn, task, json_array_get_length(array) > 0);
		if (json_array_get_length(array) == 0)
			json_array_add_element(r->answers, error_response(NULL,
				GST_CONTROL_CODE_INVALID_REQUEST, "an empty batch"));
		for (i = 0; i < json_array_get_length(array); i++)
			handle_call(self, r, json_array_get_element(array, i));
	} else {
		r = request_new(conn, task, FALSE);
		handle_call(self, r, root);
	}
	r->issued = TRUE;
	request_maybe_finish(r);
	request_unref(r);
}

void
gst_control_server_dispatch(
	GstControlServer    *self,
	const gchar         *request,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autoptr(GTask) task = NULL;

	g_return_if_fail(GST_IS_CONTROL_SERVER(self));
	g_return_if_fail(request != NULL);

	task = g_task_new(self, NULL, callback, user_data);
	g_task_set_source_tag(task, gst_control_server_dispatch);
	handle_line(self, NULL, task, request);
}

gchar *
gst_control_server_dispatch_finish(
	GstControlServer *self,
	GAsyncResult     *result
){
	g_return_val_if_fail(GST_IS_CONTROL_SERVER(self), NULL);
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);
	return (gchar *)g_task_propagate_pointer(G_TASK(result), NULL);
}

/* ------------------------------------------------------------------ */
/* Connections                                                         */
/* ------------------------------------------------------------------ */

static void
conn_unref(GstControlConn *conn)
{
	if (!g_atomic_int_dec_and_test(&conn->refs))
		return;
	g_queue_clear_full(&conn->writes, (GDestroyNotify)g_bytes_unref);
	g_clear_object(&conn->in);
	g_clear_object(&conn->cancellable);
	g_clear_object(&conn->connection);
	g_clear_pointer(&conn->topics, g_hash_table_unref);
	g_free(conn);
}

static void on_written(GObject *source, GAsyncResult *result, gpointer user_data);

/* Starts writing the head of the queue unless a write is running. */
static void
conn_flush(GstControlConn *conn)
{
	GBytes *head;
	gsize size;
	gconstpointer data;

	if (conn->writing || conn->closed || g_queue_is_empty(&conn->writes))
		return;
	head = (GBytes *)g_queue_peek_head(&conn->writes);
	data = g_bytes_get_data(head, &size);
	conn->writing = TRUE;
	g_atomic_int_inc(&conn->refs);
	g_output_stream_write_all_async(conn->out, data, size, G_PRIORITY_DEFAULT,
		conn->cancellable, on_written, conn);
}

static void
on_written(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GstControlConn *conn;
	g_autoptr(GError) error = NULL;

	conn = (GstControlConn *)user_data;
	conn->writing = FALSE;
	if (!g_output_stream_write_all_finish(G_OUTPUT_STREAM(source), result, NULL, &error)) {
		conn_close(conn);
		conn_unref(conn);
		return;
	}
	{
		GBytes *done;

		done = (GBytes *)g_queue_pop_head(&conn->writes);
		conn->queued -= g_bytes_get_size(done);
		g_bytes_unref(done);
	}
	conn_flush(conn);
	conn_unref(conn);
}

/* Queues @line (and its newline) for @conn. */
static void
conn_send(
	GstControlConn *conn,
	const gchar    *line
){
	gsize size;

	if (conn->closed)
		return;
	size = strlen(line) + 1;
	if (conn->queued + size > GST_CONTROL_MAX_QUEUED) {
		g_warning("gst control: closing a client that stopped reading "
			"(%" G_GSIZE_FORMAT " bytes queued)", conn->queued);
		conn_close(conn);
		return;
	}
	conn->queued += size;
	g_queue_push_tail(&conn->writes, g_bytes_new_take(g_strconcat(line, "\n", NULL), size));
	conn_flush(conn);
}

/* Drops @conn from its server and closes the stream. */
static void
conn_close(GstControlConn *conn)
{
	GstControlServer *server;

	if (conn->closed)
		return;
	server = conn->server;
	conn->closed = TRUE;
	conn->server = NULL;
	g_cancellable_cancel(conn->cancellable);
	g_io_stream_close(G_IO_STREAM(conn->connection), NULL, NULL);
	if (server != NULL)
		g_ptr_array_remove(server->conns, conn);  /* drops the list's ref */
}

static void on_line(GObject *source, GAsyncResult *result, gpointer user_data);

static void
conn_read(GstControlConn *conn)
{
	if (conn->closed)
		return;
	g_atomic_int_inc(&conn->refs);
	g_data_input_stream_read_line_async(conn->in, G_PRIORITY_DEFAULT, conn->cancellable,
		on_line, conn);
}

static void
on_line(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	GstControlConn *conn;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *line = NULL;
	gsize length;

	conn = (GstControlConn *)user_data;
	length = 0;
	line = g_data_input_stream_read_line_finish(G_DATA_INPUT_STREAM(source), result, &length,
		&error);

	/* 1. End of stream, an error or a cancelled read: the client is gone. */
	if (line == NULL || conn->closed || conn->server == NULL) {
		conn_close(conn);
		conn_unref(conn);
		return;
	}

	/* 2. An oversized line ends the connection; a blank one is skipped. */
	if (length > GST_CONTROL_MAX_LINE) {
		g_autoptr(JsonNode) answer = NULL;
		g_autofree gchar *text = NULL;

		answer = error_response(NULL, GST_CONTROL_CODE_INVALID_REQUEST,
			"request line too long");
		text = node_to_line(answer);
		conn_send(conn, text);
		conn_close(conn);
		conn_unref(conn);
		return;
	}
	g_strstrip(line);
	if (*line != '\0')
		handle_line(conn->server, conn, NULL, line);
	conn_read(conn);
	conn_unref(conn);
}

/* Whether the peer of @connection runs as this user. */
static gboolean
peer_is_us(GSocketConnection *connection)
{
	g_autoptr(GCredentials) creds = NULL;
	g_autoptr(GError) error = NULL;
	uid_t uid;

	creds = g_socket_get_credentials(g_socket_connection_get_socket(connection), &error);
	if (creds == NULL)
		return FALSE;
	uid = g_credentials_get_unix_user(creds, &error);
	return (uid != (uid_t)-1 && uid == getuid());
}

static gboolean
on_incoming(
	GSocketService    *service,
	GSocketConnection *connection,
	GObject           *source,
	gpointer           user_data
){
	GstControlServer *self;
	GstControlConn *conn;

	(void)service;
	(void)source;
	self = GST_CONTROL_SERVER(user_data);
	if (!self->running)
		return TRUE;
	if (!peer_is_us(connection)) {
		g_warning("gst control: refused a connection from another user");
		g_io_stream_close(G_IO_STREAM(connection), NULL, NULL);
		return TRUE;
	}
	conn = g_new0(GstControlConn, 1);
	conn->refs = 1;                         /* the server's list */
	conn->server = self;
	conn->connection = (GSocketConnection *)g_object_ref(connection);
	conn->in = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
	g_data_input_stream_set_newline_type(conn->in, G_DATA_STREAM_NEWLINE_TYPE_ANY);
	conn->out = g_io_stream_get_output_stream(G_IO_STREAM(connection));
	conn->cancellable = g_cancellable_new();
	g_queue_init(&conn->writes);
	g_ptr_array_add(self->conns, conn);
	conn_read(conn);
	return TRUE;
}

/* ------------------------------------------------------------------ */
/* Registry                                                            */
/* ------------------------------------------------------------------ */

gboolean
gst_control_server_add_method(
	GstControlServer     *self,
	const gchar          *name,
	const gchar          *description,
	const gchar          *params_doc,
	GstControlMethodFunc  handler,
	gpointer              user_data,
	GDestroyNotify        destroy
){
	GstControlMethod *m;

	g_return_val_if_fail(GST_IS_CONTROL_SERVER(self), FALSE);
	g_return_val_if_fail(handler != NULL, FALSE);

	if (name == NULL || *name == '\0' || g_hash_table_contains(self->methods, name)) {
		if (name != NULL && *name != '\0')
			g_warning("gst control: method '%s' is already registered", name);
		if (destroy != NULL)
			destroy(user_data);
		return FALSE;
	}
	m = g_new0(GstControlMethod, 1);
	m->name = g_strdup(name);
	m->description = g_strdup(description);
	m->params_doc = g_strdup(params_doc);
	m->from_provider = self->registering;
	m->provider = g_strdup(self->registering ? self->registering_name : NULL);
	m->handler = handler;
	m->user_data = user_data;
	m->destroy = destroy;
	g_hash_table_insert(self->methods, m->name, m);
	return TRUE;
}

gboolean
gst_control_server_remove_method(
	GstControlServer *self,
	const gchar      *name
){
	g_return_val_if_fail(GST_IS_CONTROL_SERVER(self), FALSE);
	return (name != NULL && g_hash_table_remove(self->methods, name));
}

gboolean
gst_control_server_has_method(
	GstControlServer *self,
	const gchar      *name
){
	g_return_val_if_fail(GST_IS_CONTROL_SERVER(self), FALSE);
	return (name != NULL && g_hash_table_contains(self->methods, name));
}

static gint
compare_names(
	gconstpointer a,
	gconstpointer b
){
	return g_strcmp0(*(const gchar * const *)a, *(const gchar * const *)b);
}

gchar **
gst_control_server_list_methods(GstControlServer *self)
{
	GPtrArray *names;
	GHashTableIter iter;
	gpointer key;

	g_return_val_if_fail(GST_IS_CONTROL_SERVER(self), NULL);

	names = g_ptr_array_new();
	g_hash_table_iter_init(&iter, self->methods);
	while (g_hash_table_iter_next(&iter, &key, NULL))
		g_ptr_array_add(names, g_strdup((const gchar *)key));
	g_ptr_array_sort(names, compare_names);
	g_ptr_array_add(names, NULL);
	return (gchar **)g_ptr_array_free(names, FALSE);
}

JsonNode *
gst_control_server_describe_methods(GstControlServer *self)
{
	g_auto(GStrv) names = NULL;
	g_autoptr(JsonBuilder) b = NULL;
	guint i;

	g_return_val_if_fail(GST_IS_CONTROL_SERVER(self), NULL);

	names = gst_control_server_list_methods(self);
	b = json_builder_new();
	json_builder_begin_array(b);
	for (i = 0; names[i] != NULL; i++) {
		GstControlMethod *m;

		m = (GstControlMethod *)g_hash_table_lookup(self->methods, names[i]);
		json_builder_begin_object(b);
		json_builder_set_member_name(b, "name");
		json_builder_add_string_value(b, m->name);
		json_builder_set_member_name(b, "description");
		json_builder_add_string_value(b, m->description != NULL ? m->description : "");
		json_builder_set_member_name(b, "params");
		json_builder_add_string_value(b, m->params_doc != NULL ? m->params_doc : "");
		json_builder_set_member_name(b, "provider");
		if (m->provider != NULL)
			json_builder_add_string_value(b, m->provider);
		else
			json_builder_add_null_value(b);
		json_builder_end_object(b);
	}
	json_builder_end_array(b);
	return json_builder_get_root(b);
}

static gboolean
method_is_provided(
	gpointer key,
	gpointer value,
	gpointer user_data
){
	(void)key;
	(void)user_data;
	return ((GstControlMethod *)value)->from_provider;
}

void
gst_control_server_refresh_providers(GstControlServer *self)
{
	GstModuleManager *mgr;
	GList *infos;
	GList *l;

	g_return_if_fail(GST_IS_CONTROL_SERVER(self));

	/* 1. Forget every provider's methods. */
	g_hash_table_foreach_remove(self->methods, method_is_provided, NULL);

	/* 2. Ask each active provider again; what they add is theirs. */
	mgr = gst_module_manager_get_default();
	infos = gst_module_manager_list_modules(mgr);
	for (l = infos; l != NULL; l = l->next) {
		GstModule *module;
		const gchar *name;

		name = gst_module_info_get_name((GstModuleInfo *)l->data);
		module = gst_module_manager_get_module(mgr, name);
		if (module == NULL || !gst_module_is_active(module) ||
		    !GST_IS_CONTROL_PROVIDER(module))
			continue;
		self->registering = TRUE;
		self->registering_name = g_strdup(name);
		gst_control_provider_register_methods(GST_CONTROL_PROVIDER(module), self);
		self->registering = FALSE;
		g_clear_pointer(&self->registering_name, g_free);
	}
	g_list_free_full(infos, (GDestroyNotify)gst_module_info_free);
}

/* ------------------------------------------------------------------ */
/* Built-in methods                                                    */
/* ------------------------------------------------------------------ */

static void
method_methods_list(
	GstControlServer     *self,
	GstControlInvocation *inv,
	gpointer              data
){
	(void)data;
	gst_control_invocation_return_value(inv, gst_control_server_describe_methods(self));
}

/* The answer of a subscription change. */
static JsonNode *
topics_node(GstControlConn *conn)
{
	g_autoptr(JsonBuilder) b = NULL;

	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "subscribed");
	json_builder_add_boolean_value(b, conn->subscribed);
	json_builder_set_member_name(b, "topics");
	json_builder_begin_array(b);
	if (conn->topics == NULL) {
		guint i;

		for (i = 0; conn->subscribed && core_topics[i] != NULL; i++)
			json_builder_add_string_value(b, core_topics[i]);
	} else {
		g_autoptr(GList) keys = NULL;
		GList *l;

		keys = g_hash_table_get_keys(conn->topics);
		keys = g_list_sort(keys, (GCompareFunc)g_strcmp0);
		for (l = keys; l != NULL; l = l->next)
			json_builder_add_string_value(b, (const gchar *)l->data);
	}
	json_builder_end_array(b);
	json_builder_set_member_name(b, "all");
	json_builder_add_boolean_value(b, conn->subscribed && conn->topics == NULL);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

static void
method_events_subscribe(
	GstControlServer     *self,
	GstControlInvocation *inv,
	gpointer              data
){
	GstControlConn *conn;
	JsonObject *params;
	JsonArray *topics;
	JsonNode *member;
	guint i;

	(void)self;
	(void)data;
	conn = inv->request->conn;
	params = inv->params;
	topics = NULL;
	if (conn == NULL || conn->closed) {
		gst_control_invocation_return_error_literal(inv, GST_CONTROL_ERROR_UNSUPPORTED,
			"events need a socket connection");
		return;
	}

	/* 1. topics: an array of strings; absent or empty = every core topic. */
	member = json_object_has_member(params, "topics")
		? json_object_get_member(params, "topics") : NULL;
	if (member != NULL && !JSON_NODE_HOLDS_NULL(member)) {
		if (!JSON_NODE_HOLDS_ARRAY(member)) {
			gst_control_invocation_return_error_literal(inv,
				GST_CONTROL_ERROR_INVALID_PARAMS, "'topics' must be an array of strings");
			return;
		}
		topics = json_node_get_array(member);
		for (i = 0; i < json_array_get_length(topics); i++) {
			JsonNode *t;

			t = json_array_get_element(topics, i);
			if (!JSON_NODE_HOLDS_VALUE(t) || json_node_get_value_type(t) != G_TYPE_STRING) {
				gst_control_invocation_return_error_literal(inv,
					GST_CONTROL_ERROR_INVALID_PARAMS,
					"'topics' must be an array of strings");
				return;
			}
		}
	}

	/* 2. Replace the subscription. */
	conn->subscribed = TRUE;
	g_clear_pointer(&conn->topics, g_hash_table_unref);
	if (topics != NULL && json_array_get_length(topics) > 0) {
		conn->topics = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
		for (i = 0; i < json_array_get_length(topics); i++)
			g_hash_table_add(conn->topics,
				g_strdup(json_array_get_string_element(topics, i)));
	}
	gst_control_invocation_return_value(inv, topics_node(conn));
}

static void
method_events_unsubscribe(
	GstControlServer     *self,
	GstControlInvocation *inv,
	gpointer              data
){
	GstControlConn *conn;

	(void)self;
	(void)data;
	conn = inv->request->conn;
	if (conn == NULL || conn->closed) {
		gst_control_invocation_return_error_literal(inv, GST_CONTROL_ERROR_UNSUPPORTED,
			"events need a socket connection");
		return;
	}
	conn->subscribed = FALSE;
	g_clear_pointer(&conn->topics, g_hash_table_unref);
	gst_control_invocation_return_value(inv, topics_node(conn));
}

const gchar * const *
gst_control_server_list_topics(void)
{
	return core_topics;
}

/* ------------------------------------------------------------------ */
/* Events                                                              */
/* ------------------------------------------------------------------ */

/*
 * conn_wants:
 *
 * Whether @conn receives @topic: subscribed, and either the topic is
 * named or (no topics named) it is anything but "output".
 */
static gboolean
conn_wants(
	GstControlConn *conn,
	const gchar    *topic
){
	if (!conn->subscribed || conn->closed)
		return FALSE;
	if (conn->topics == NULL)
		return (g_strcmp0(topic, GST_CONTROL_TOPIC_OUTPUT) != 0);
	return g_hash_table_contains(conn->topics, topic);
}

/* Whether any connection receives @topic. */
static gboolean
anyone_wants(
	GstControlServer *self,
	const gchar      *topic
){
	guint i;

	for (i = 0; self->running && i < self->conns->len; i++) {
		if (conn_wants((GstControlConn *)g_ptr_array_index(self->conns, i), topic))
			return TRUE;
	}
	return FALSE;
}

void
gst_control_server_emit_event(
	GstControlServer *self,
	const gchar      *topic,
	const gchar      *event,
	JsonNode         *data
){
	g_autoptr(JsonBuilder) b = NULL;
	g_autoptr(JsonNode) root = NULL;
	g_autoptr(GPtrArray) targets = NULL;
	g_autofree gchar *line = NULL;
	guint i;

	g_return_if_fail(GST_IS_CONTROL_SERVER(self));
	g_return_if_fail(topic != NULL && event != NULL);

	/* 1. Anyone listening? */
	if (!anyone_wants(self, topic)) {
		if (data != NULL)
			json_node_unref(data);
		return;
	}

	/* 2. One notification line for all of them. */
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "jsonrpc");
	json_builder_add_string_value(b, "2.0");
	json_builder_set_member_name(b, "method");
	json_builder_add_string_value(b, "event");
	json_builder_set_member_name(b, "params");
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "topic");
	json_builder_add_string_value(b, topic);
	json_builder_set_member_name(b, "event");
	json_builder_add_string_value(b, event);
	json_builder_set_member_name(b, "time");
	json_builder_add_int_value(b, g_get_monotonic_time());
	json_builder_set_member_name(b, "data");
	if (data != NULL)
		json_builder_add_value(b, data);
	else
		json_builder_add_null_value(b);
	json_builder_end_object(b);
	json_builder_end_object(b);
	root = json_builder_get_root(b);
	line = node_to_line(root);

	/* 3. Send it (to a copy of the list: a failing write may close one). */
	targets = g_ptr_array_new();
	for (i = 0; i < self->conns->len; i++) {
		GstControlConn *conn;

		conn = (GstControlConn *)g_ptr_array_index(self->conns, i);
		if (conn_wants(conn, topic))
			g_ptr_array_add(targets, conn);
	}
	for (i = 0; i < targets->len; i++)
		conn_send((GstControlConn *)g_ptr_array_index(targets, i), line);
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

/* {"title": @title} */
static void
on_title_changed(
	GstTerminal *term,
	const gchar *title,
	gpointer     user_data
){
	g_autoptr(JsonBuilder) b = NULL;

	(void)term;
	b = json_builder_new();
	json_builder_begin_object(b);
	add_string_or_null(b, "title", title);
	json_builder_end_object(b);
	gst_control_server_emit_event(GST_CONTROL_SERVER(user_data), "title", "title",
		json_builder_get_root(b));
}

static void
on_bell(
	GstTerminal *term,
	gpointer     user_data
){
	(void)term;
	gst_control_server_emit_event(GST_CONTROL_SERVER(user_data), "bell", "bell", NULL);
}

/* {"cols": @cols, "rows": @rows} */
static void
on_resize(
	GstTerminal *term,
	gint         cols,
	gint         rows,
	gpointer     user_data
){
	g_autoptr(JsonBuilder) b = NULL;

	(void)term;
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "cols");
	json_builder_add_int_value(b, cols);
	json_builder_set_member_name(b, "rows");
	json_builder_add_int_value(b, rows);
	json_builder_end_object(b);
	gst_control_server_emit_event(GST_CONTROL_SERVER(user_data), "resize", "resize",
		json_builder_get_root(b));
}

/*
 * host_is_local:
 *
 * An OSC 7 host names this machine: empty, "localhost", the host name
 * or the host name followed by a dot (a local FQDN).
 */
static gboolean
host_is_local(const gchar *host)
{
	const gchar *mine;
	gsize length;

	if (host[0] == '\0' || g_ascii_strcasecmp(host, "localhost") == 0)
		return TRUE;
	mine = g_get_host_name();
	if (mine == NULL || mine[0] == '\0')
		return FALSE;
	if (g_ascii_strcasecmp(host, mine) == 0)
		return TRUE;
	length = strlen(mine);
	return (strlen(host) > length && g_ascii_strncasecmp(host, mine, length) == 0 &&
		host[length] == '.');
}

/*
 * osc7_directory:
 *
 * The local directory of an OSC 7 body (`file://HOST/PATH`): percent-
 * decoded, absolute, free of control bytes. A foreign host gives NULL.
 */
static gchar *
osc7_directory(const gchar *rest)
{
	g_autofree gchar *host = NULL;
	const gchar *body;
	const gchar *slash;
	const guchar *cursor;
	gchar *decoded;

	if (rest == NULL || !g_str_has_prefix(rest, "file://"))
		return NULL;
	body = rest + 7;
	slash = strchr(body, '/');
	if (slash == NULL)
		return NULL;
	host = g_strndup(body, (gsize)(slash - body));
	if (!host_is_local(host))
		return NULL;
	decoded = g_uri_unescape_string(slash, NULL);
	if (decoded == NULL)
		return NULL;
	for (cursor = (const guchar *)decoded; *cursor != '\0'; cursor++) {
		if (*cursor < 0x20 || *cursor == 0x7f) {
			g_free(decoded);
			return NULL;
		}
	}
	if (!g_path_is_absolute(decoded)) {
		g_free(decoded);
		return NULL;
	}
	return decoded;
}

/* Answers every command waiter with the command state. */
static void
waiters_finish(GstControlServer *self)
{
	g_autoptr(GPtrArray) done = NULL;
	guint i;

	/* Take the finished waiters out first: answering may add new ones. */
	done = g_ptr_array_new();
	for (i = 0; i < self->waiters->len; ) {
		GstControlWaiter *w;

		w = (GstControlWaiter *)g_ptr_array_index(self->waiters, i);
		if (self->n_finished > w->since) {
			g_ptr_array_add(done, w);
			g_ptr_array_remove_index(self->waiters, i);
		} else {
			i++;
		}
	}
	for (i = 0; i < done->len; i++) {
		GstControlWaiter *w;

		w = (GstControlWaiter *)g_ptr_array_index(done, i);
		if (w->timeout_id != 0)
			g_source_remove(w->timeout_id);
		gst_control_invocation_return_value(w->invocation,
			gst_control_server_command_state(self));
		g_object_unref(w->invocation);
		g_free(w);
	}
}

/*
 * handle_osc133:
 *
 * OSC 133 marks (A prompt, B command, C output, D[;N] done) drive the
 * command state, the "command" events and the command waiters.
 */
static void
handle_osc133(
	GstControlServer *self,
	const gchar      *rest
){
	g_autoptr(JsonBuilder) b = NULL;
	gchar mark;

	if (rest == NULL || rest[0] == '\0' || (rest[1] != '\0' && rest[1] != ';'))
		return;
	mark = rest[0];
	self->seen_osc133 = TRUE;
	b = json_builder_new();
	json_builder_begin_object(b);
	switch (mark) {
	case 'A':
		json_builder_end_object(b);
		gst_control_server_emit_event(self, "command", "command.prompt",
			json_builder_get_root(b));
		return;
	case 'C':
		self->cmd_running = TRUE;
		self->cmd_started_at = g_get_monotonic_time();
		json_builder_end_object(b);
		gst_control_server_emit_event(self, "command", "command.started",
			json_builder_get_root(b));
		return;
	case 'D': {
		gint64 status;
		gchar *end;

		/* The exit status, when the shell sends one. */
		self->have_exit = FALSE;
		if (rest[1] == ';' && rest[2] != '\0') {
			status = g_ascii_strtoll(rest + 2, &end, 10);
			if (end != rest + 2 && (*end == '\0' || *end == ';') &&
			    status >= 0 && status <= G_MAXINT) {
				self->have_exit = TRUE;
				self->last_exit = (gint)status;
			}
		}
		/* A D without a C (an empty command line) still ends a wait. */
		json_builder_set_member_name(b, "exit");
		if (self->have_exit)
			json_builder_add_int_value(b, self->last_exit);
		else
			json_builder_add_null_value(b);
		json_builder_set_member_name(b, "duration_ms");
		if (self->cmd_running && self->cmd_started_at != 0)
			json_builder_add_int_value(b,
				(g_get_monotonic_time() - self->cmd_started_at) / 1000);
		else
			json_builder_add_null_value(b);
		json_builder_end_object(b);
		self->cmd_running = FALSE;
		self->cmd_finished_at = g_get_monotonic_time();
		self->n_finished++;
		gst_control_server_emit_event(self, "command", "command.finished",
			json_builder_get_root(b));
		waiters_finish(self);
		return;
	}
	default:
		json_builder_end_object(b);
		return;
	}
}

/*
 * on_escape_string:
 *
 * OSC sequences the core does not handle itself: 7 (cwd), 133 (shell
 * integration), 9 (a notification, or 9;4 progress) and 777;notify.
 */
static void
on_escape_string(
	GstTerminal *term,
	gchar        str_type,
	const gchar *buf,
	gulong       len,
	gpointer     user_data
){
	GstControlServer *self;
	g_autofree gchar *text = NULL;
	g_autoptr(JsonBuilder) b = NULL;
	const gchar *rest;
	gchar *end;
	gint64 number;

	(void)term;
	self = GST_CONTROL_SERVER(user_data);
	if (str_type != ']' || buf == NULL || len == 0)
		return;
	text = g_strndup(buf, (gsize)len);
	number = g_ascii_strtoll(text, &end, 10);
	if (end == text)
		return;
	rest = (*end == ';') ? end + 1 : end;

	switch (number) {
	case 7: {
		gchar *dir;

		dir = osc7_directory(rest);
		if (dir == NULL)
			return;
		g_free(self->osc7_cwd);
		self->osc7_cwd = dir;
		b = json_builder_new();
		json_builder_begin_object(b);
		add_string_or_null(b, "cwd", dir);
		json_builder_end_object(b);
		gst_control_server_emit_event(self, "cwd", "cwd", json_builder_get_root(b));
		return;
	}
	case 133:
		handle_osc133(self, rest);
		return;
	case 9:
		b = json_builder_new();
		json_builder_begin_object(b);
		if (rest[0] == '4' && (rest[1] == ';' || rest[1] == '\0')) {
			gint64 state;
			gint64 value;

			/* ConEmu progress: 9;4;STATE[;VALUE]. */
			state = 0;
			value = -1;
			if (rest[1] == ';') {
				state = g_ascii_strtoll(rest + 2, &end, 10);
				if (*end == ';')
					value = g_ascii_strtoll(end + 1, NULL, 10);
			}
			json_builder_set_member_name(b, "state");
			json_builder_add_int_value(b, state);
			json_builder_set_member_name(b, "value");
			if (value >= 0)
				json_builder_add_int_value(b, CLAMP(value, 0, 100));
			else
				json_builder_add_null_value(b);
			json_builder_end_object(b);
			gst_control_server_emit_event(self, "progress", "progress",
				json_builder_get_root(b));
			return;
		}
		add_string_or_null(b, "title", NULL);
		add_string_or_null(b, "body", rest);
		json_builder_end_object(b);
		gst_control_server_emit_event(self, "notify", "notify", json_builder_get_root(b));
		return;
	case 777: {
		g_auto(GStrv) parts = NULL;

		/* 777;notify;TITLE;BODY */
		parts = g_strsplit(rest, ";", 3);
		if (parts[0] == NULL || g_ascii_strcasecmp(parts[0], "notify") != 0)
			return;
		b = json_builder_new();
		json_builder_begin_object(b);
		add_string_or_null(b, "title", parts[1] != NULL && parts[2] != NULL
			? parts[1] : NULL);
		add_string_or_null(b, "body", parts[1] == NULL ? "" :
			(parts[2] != NULL ? parts[2] : parts[1]));
		json_builder_end_object(b);
		gst_control_server_emit_event(self, "notify", "notify", json_builder_get_root(b));
		return;
	}
	default:
		return;
	}
}

/* {"status": @status}: the shell is gone. */
static void
on_child_exited(
	GstPty   *pty,
	gint      status,
	gpointer  user_data
){
	GstControlServer *self;
	g_autoptr(JsonBuilder) b = NULL;

	(void)pty;
	self = GST_CONTROL_SERVER(user_data);
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "status");
	json_builder_add_int_value(b, status);
	json_builder_end_object(b);
	gst_control_server_emit_event(self, "child", "child.exited", json_builder_get_root(b));
	waiters_fail(self, GST_CONTROL_ERROR_FAILED, "the shell exited");
}

/* {"data": base64}: only built when a connection asked for "output". */
static void
on_data_received(
	GstPty   *pty,
	gpointer  data,
	gulong    len,
	gpointer  user_data
){
	GstControlServer *self;
	g_autoptr(JsonBuilder) b = NULL;
	g_autofree gchar *encoded = NULL;

	(void)pty;
	self = GST_CONTROL_SERVER(user_data);
	if (len == 0 || !anyone_wants(self, GST_CONTROL_TOPIC_OUTPUT))
		return;
	encoded = gst_base64_encode((const guchar *)data, (gsize)len);
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "data");
	json_builder_add_string_value(b, encoded != NULL ? encoded : "");
	json_builder_set_member_name(b, "bytes");
	json_builder_add_int_value(b, (gint64)len);
	json_builder_end_object(b);
	gst_control_server_emit_event(self, GST_CONTROL_TOPIC_OUTPUT, "output",
		json_builder_get_root(b));
}

static void
on_focus_change(
	GstWindow *window,
	gboolean   focused,
	gpointer   user_data
){
	GstControlServer *self;
	g_autoptr(JsonBuilder) b = NULL;

	(void)window;
	self = GST_CONTROL_SERVER(user_data);
	if (focused)
		gst_control_server_note_focus(self);
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "focused");
	json_builder_add_boolean_value(b, focused);
	json_builder_end_object(b);
	gst_control_server_emit_event(self, "focus", focused ? "focus.in" : "focus.out",
		json_builder_get_root(b));
}

/*
 * on_input_hook:
 *
 * An emission hook on GstWindow::key-event and ::button-press: the user
 * touched the window. A hook sees every emission (a handler connected
 * after the host's would never run: key-event stops at the first handler
 * that returns TRUE).
 */
static gboolean
on_input_hook(
	GSignalInvocationHint *hint,
	guint                  n_values,
	const GValue          *values,
	gpointer               user_data
){
	GstControlServer *self;
	gpointer instance;

	(void)hint;
	self = GST_CONTROL_SERVER(user_data);
	if (n_values == 0)
		return TRUE;
	instance = g_value_peek_pointer(&values[0]);
	if (self->running && instance == (gpointer)self->window)
		gst_control_server_note_focus(self);
	return TRUE;
}

/* Follows the module manager's terminal, PTY and window for events. */
static void
watch_all(GstControlServer *self)
{
	GstModuleManager *mgr;
	gpointer terminal;
	gpointer pty;
	gpointer window;

	mgr = gst_module_manager_get_default();
	terminal = gst_module_manager_get_terminal(mgr);
	pty = gst_module_manager_get_pty(mgr);
	window = gst_module_manager_get_window(mgr);

	if (terminal != NULL && GST_IS_TERMINAL(terminal)) {
		self->terminal = (GstTerminal *)g_object_ref(terminal);
		g_signal_connect_object(terminal, "title-changed",
			G_CALLBACK(on_title_changed), self, 0);
		g_signal_connect_object(terminal, "bell", G_CALLBACK(on_bell), self, 0);
		g_signal_connect_object(terminal, "resize", G_CALLBACK(on_resize), self, 0);
		g_signal_connect_object(terminal, "escape-string",
			G_CALLBACK(on_escape_string), self, 0);
	}
	if (pty != NULL && GST_IS_PTY(pty)) {
		self->pty = (GstPty *)g_object_ref(pty);
		g_signal_connect_object(pty, "child-exited", G_CALLBACK(on_child_exited), self, 0);
		g_signal_connect_object(pty, "data-received",
			G_CALLBACK(on_data_received), self, 0);
	}
	if (window != NULL && GST_IS_WINDOW(window)) {
		self->window = (GstWindow *)g_object_ref(window);
		g_signal_connect_object(window, "focus-change",
			G_CALLBACK(on_focus_change), self, 0);
		self->key_hook = g_signal_add_emission_hook(
			g_signal_lookup("key-event", GST_TYPE_WINDOW), 0,
			on_input_hook, self, NULL);
		self->button_hook = g_signal_add_emission_hook(
			g_signal_lookup("button-press", GST_TYPE_WINDOW), 0,
			on_input_hook, self, NULL);
	}
}

static void
unwatch_all(GstControlServer *self)
{
	if (self->terminal != NULL) {
		g_signal_handlers_disconnect_by_data(self->terminal, self);
		g_clear_object(&self->terminal);
	}
	if (self->pty != NULL) {
		g_signal_handlers_disconnect_by_data(self->pty, self);
		g_clear_object(&self->pty);
	}
	if (self->window != NULL) {
		g_signal_handlers_disconnect_by_data(self->window, self);
		if (self->key_hook != 0)
			g_signal_remove_emission_hook(
				g_signal_lookup("key-event", GST_TYPE_WINDOW), self->key_hook);
		if (self->button_hook != 0)
			g_signal_remove_emission_hook(
				g_signal_lookup("button-press", GST_TYPE_WINDOW), self->button_hook);
		self->key_hook = 0;
		self->button_hook = 0;
		g_clear_object(&self->window);
	}
}

/* ------------------------------------------------------------------ */
/* Command state and waits                                             */
/* ------------------------------------------------------------------ */

const gchar *
gst_control_server_get_osc7_cwd(GstControlServer *self)
{
	g_return_val_if_fail(GST_IS_CONTROL_SERVER(self), NULL);
	return self->osc7_cwd;
}

gboolean
gst_control_server_has_shell_integration(GstControlServer *self)
{
	g_return_val_if_fail(GST_IS_CONTROL_SERVER(self), FALSE);
	return self->seen_osc133;
}

guint64
gst_control_server_get_n_finished(GstControlServer *self)
{
	g_return_val_if_fail(GST_IS_CONTROL_SERVER(self), 0);
	return self->n_finished;
}

JsonNode *
gst_control_server_command_state(GstControlServer *self)
{
	g_autoptr(JsonBuilder) b = NULL;
	gint64 now;

	g_return_val_if_fail(GST_IS_CONTROL_SERVER(self), NULL);

	now = g_get_monotonic_time();
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "shell_integration");
	json_builder_add_boolean_value(b, self->seen_osc133);
	json_builder_set_member_name(b, "running");
	json_builder_add_boolean_value(b, self->cmd_running);
	json_builder_set_member_name(b, "finished");
	json_builder_add_int_value(b, (gint64)self->n_finished);
	json_builder_set_member_name(b, "last_exit");
	if (self->have_exit)
		json_builder_add_int_value(b, self->last_exit);
	else
		json_builder_add_null_value(b);
	/* Ages rather than monotonic stamps: a client can use them as is. */
	json_builder_set_member_name(b, "running_ms");
	if (self->cmd_running && self->cmd_started_at != 0)
		json_builder_add_int_value(b, (now - self->cmd_started_at) / 1000);
	else
		json_builder_add_null_value(b);
	json_builder_set_member_name(b, "finished_ago_ms");
	if (self->cmd_finished_at != 0)
		json_builder_add_int_value(b, (now - self->cmd_finished_at) / 1000);
	else
		json_builder_add_null_value(b);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

static gboolean
on_waiter_timeout(gpointer user_data)
{
	GstControlWaiter *w;

	w = (GstControlWaiter *)user_data;
	w->timeout_id = 0;
	if (w->server != NULL)
		g_ptr_array_remove(w->server->waiters, w);
	gst_control_invocation_return_error_literal(w->invocation, GST_CONTROL_ERROR_TIMEOUT,
		"no command finished in time");
	g_object_unref(w->invocation);
	g_free(w);
	return G_SOURCE_REMOVE;
}

void
gst_control_server_add_command_waiter(
	GstControlServer     *self,
	GstControlInvocation *invocation,
	guint64               since,
	guint                 timeout_ms
){
	GstControlWaiter *w;

	g_return_if_fail(GST_IS_CONTROL_SERVER(self));
	g_return_if_fail(GST_IS_CONTROL_INVOCATION(invocation));

	w = g_new0(GstControlWaiter, 1);
	w->server = self;
	w->invocation = (GstControlInvocation *)g_object_ref(invocation);
	w->since = since;
	if (timeout_ms > 0)
		w->timeout_id = g_timeout_add(timeout_ms, on_waiter_timeout, w);
	g_ptr_array_add(self->waiters, w);
	/* Already done (a command finished between the snapshot and now). */
	waiters_finish(self);
}

/* Answers every waiter with an error (the server stops, the shell died). */
static void
waiters_fail(
	GstControlServer *self,
	GstControlError   code,
	const gchar      *message
){
	while (self->waiters->len > 0) {
		GstControlWaiter *w;

		w = (GstControlWaiter *)g_ptr_array_steal_index(self->waiters,
			self->waiters->len - 1);
		if (w->timeout_id != 0)
			g_source_remove(w->timeout_id);
		gst_control_invocation_return_error_literal(w->invocation, code, message);
		g_object_unref(w->invocation);
		g_free(w);
	}
}

/* ------------------------------------------------------------------ */
/* The server                                                          */
/* ------------------------------------------------------------------ */

/* A name of letters, digits, '-', '_' and '.', not starting with '.'. */
static gboolean
name_is_valid(const gchar *name)
{
	const gchar *p;

	if (name == NULL || *name == '\0' || *name == '.' || strlen(name) > 64)
		return FALSE;
	for (p = name; *p != '\0'; p++) {
		if (!g_ascii_isalnum(*p) && *p != '-' && *p != '_' && *p != '.')
			return FALSE;
	}
	return TRUE;
}

gboolean
gst_control_server_set_name(
	GstControlServer *self,
	const gchar      *name
){
	g_return_val_if_fail(GST_IS_CONTROL_SERVER(self), FALSE);
	if (name != NULL && !name_is_valid(name))
		return FALSE;
	g_free(self->name);
	self->name = g_strdup(name);
	return TRUE;
}

const gchar *
gst_control_server_get_name(GstControlServer *self)
{
	g_return_val_if_fail(GST_IS_CONTROL_SERVER(self), NULL);
	return self->name;
}

/*
 * link_name:
 *
 * Keeps `<base>/<name>.sock` pointing at our socket, unless a live
 * instance holds the name.
 */
static void
link_name(GstControlServer *self)
{
	g_autofree gchar *base = NULL;
	g_autofree gchar *file = NULL;
	g_autofree gchar *link = NULL;
	g_autofree gchar *target = NULL;

	if (self->name == NULL)
		return;
	base = gst_runtime_dir_get_base();
	if (g_mkdir_with_parents(base, 0700) != 0)
		return;
	file = g_strconcat(self->name, ".sock", NULL);
	link = g_build_filename(base, file, NULL);

	/* 1. Someone has the name: keep it if they are alive. */
	target = g_file_read_link(link, NULL);
	if (target != NULL && g_strcmp0(target, self->path) != 0) {
		g_autofree gchar *dir = NULL;

		dir = g_path_get_dirname(target);
		if (gst_runtime_dir_is_live(dir) && g_file_test(target, G_FILE_TEST_EXISTS)) {
			g_warning("gst control: the name '%s' belongs to a running instance (%s)",
				self->name, target);
			return;
		}
	}

	/* 2. Take it. */
	if (g_unlink(link) != 0 && errno != ENOENT)
		return;
	if (symlink(self->path, link) != 0) {
		g_warning("gst control: cannot link %s: %s", link, g_strerror(errno));
		return;
	}
	self->link_path = (gchar *)g_steal_pointer(&link);
}

static void
unlink_name(GstControlServer *self)
{
	g_autofree gchar *target = NULL;

	if (self->link_path == NULL)
		return;
	target = g_file_read_link(self->link_path, NULL);
	if (g_strcmp0(target, self->path) == 0)
		(void)g_unlink(self->link_path);
	g_clear_pointer(&self->link_path, g_free);
}

gboolean
gst_control_server_start(
	GstControlServer  *self,
	const gchar       *path,
	GError           **error
){
	g_autoptr(GSocketAddress) address = NULL;
	g_autofree gchar *socket_path = NULL;
	GStatBuf st;

	g_return_val_if_fail(GST_IS_CONTROL_SERVER(self), FALSE);
	if (self->running)
		return TRUE;

	/* 1. The path: given, or control.sock in the private runtime dir. */
	if (path != NULL) {
		socket_path = g_strdup(path);
	} else {
		const gchar *dir;

		dir = gst_runtime_dir_get(error);
		if (dir == NULL)
			return FALSE;
		socket_path = g_build_filename(dir, GST_CONTROL_SOCKET_NAME, NULL);
	}

	/* 2. A stale socket (or file) there goes; a directory does not. */
	if (g_lstat(socket_path, &st) == 0) {
		if (S_ISDIR(st.st_mode) || g_unlink(socket_path) != 0) {
			g_set_error(error, G_IO_ERROR, G_IO_ERROR_EXISTS,
				"cannot replace %s", socket_path);
			return FALSE;
		}
	}

	/* 3. Listen, owner-only. */
	self->service = g_socket_service_new();
	address = g_unix_socket_address_new(socket_path);
	if (!g_socket_listener_add_address(G_SOCKET_LISTENER(self->service), address,
			G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_DEFAULT, NULL, NULL, error)) {
		g_clear_object(&self->service);
		return FALSE;
	}
	if (g_chmod(socket_path, 0600) != 0) {
		g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno),
			"cannot restrict %s: %s", socket_path, g_strerror(errno));
		g_socket_listener_close(G_SOCKET_LISTENER(self->service));
		g_clear_object(&self->service);
		(void)g_unlink(socket_path);
		return FALSE;
	}
	g_signal_connect(self->service, "incoming", G_CALLBACK(on_incoming), self);
	self->path = (gchar *)g_steal_pointer(&socket_path);
	self->running = TRUE;
	self->focused_at = g_get_monotonic_time();
	g_socket_service_start(self->service);

	/* 4. The name, the providers' methods and the event sources. */
	link_name(self);
	gst_control_server_refresh_providers(self);
	watch_all(self);
	return TRUE;
}

void
gst_control_server_stop(GstControlServer *self)
{
	g_return_if_fail(GST_IS_CONTROL_SERVER(self));
	if (!self->running)
		return;

	/* 1. Open waits learn why they end, then every connection goes. */
	waiters_fail(self, GST_CONTROL_ERROR_CLOSED, "the control server stopped");
	self->running = FALSE;
	while (self->conns->len > 0)
		conn_close((GstControlConn *)g_ptr_array_index(self->conns, self->conns->len - 1));

	/* 2. The listener, the socket file and the name. */
	g_signal_handlers_disconnect_by_data(self->service, self);
	g_socket_service_stop(self->service);
	g_socket_listener_close(G_SOCKET_LISTENER(self->service));
	g_clear_object(&self->service);
	unlink_name(self);
	(void)g_unlink(self->path);
	g_clear_pointer(&self->path, g_free);

	/* 3. The event sources. */
	unwatch_all(self);
}

gboolean
gst_control_server_is_running(GstControlServer *self)
{
	g_return_val_if_fail(GST_IS_CONTROL_SERVER(self), FALSE);
	return self->running;
}

const gchar *
gst_control_server_get_socket_path(GstControlServer *self)
{
	g_return_val_if_fail(GST_IS_CONTROL_SERVER(self), NULL);
	return self->path;
}

guint
gst_control_server_get_n_clients(GstControlServer *self)
{
	g_return_val_if_fail(GST_IS_CONTROL_SERVER(self), 0);
	return self->conns->len;
}

gint64
gst_control_server_get_focused_at(GstControlServer *self)
{
	g_return_val_if_fail(GST_IS_CONTROL_SERVER(self), 0);
	return self->focused_at;
}

void
gst_control_server_note_focus(GstControlServer *self)
{
	g_return_if_fail(GST_IS_CONTROL_SERVER(self));
	self->focused_at = g_get_monotonic_time();
}

static void
conn_list_free(gpointer data)
{
	conn_unref((GstControlConn *)data);
}

static void
gst_control_server_dispose(GObject *object)
{
	GstControlServer *self;

	self = GST_CONTROL_SERVER(object);
	gst_control_server_stop(self);
	/* Waits added in-process on a stopped server have timers too. */
	if (self->waiters != NULL)
		waiters_fail(self, GST_CONTROL_ERROR_CLOSED, "the control server is gone");
	G_OBJECT_CLASS(gst_control_server_parent_class)->dispose(object);
}

static void
gst_control_server_finalize(GObject *object)
{
	GstControlServer *self;

	self = GST_CONTROL_SERVER(object);
	g_clear_pointer(&self->methods, g_hash_table_unref);
	g_clear_pointer(&self->conns, g_ptr_array_unref);
	g_clear_pointer(&self->waiters, g_ptr_array_unref);
	g_free(self->name);
	g_free(self->registering_name);
	g_free(self->osc7_cwd);
	G_OBJECT_CLASS(gst_control_server_parent_class)->finalize(object);
}

static void
gst_control_server_class_init(GstControlServerClass *klass)
{
	GObjectClass *object_class;

	object_class = G_OBJECT_CLASS(klass);
	object_class->dispose = gst_control_server_dispose;
	object_class->finalize = gst_control_server_finalize;
}

static void
gst_control_server_init(GstControlServer *self)
{
	self->methods = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, method_free);
	self->conns = g_ptr_array_new_with_free_func(conn_list_free);
	self->waiters = g_ptr_array_new();
	self->last_exit = -1;
}

GstControlServer *
gst_control_server_new(void)
{
	GstControlServer *self;

	self = (GstControlServer *)g_object_new(GST_TYPE_CONTROL_SERVER, NULL);

	/* The built-in methods, then the core set. */
	gst_control_server_add_method(self, "methods.list",
		"Every method with its description, parameters and provider (null = core)",
		"{}", method_methods_list, NULL, NULL);
	gst_control_server_add_method(self, "events.subscribe",
		"Stream events on this connection as 'event' notifications; returns the "
		"subscription. Topics: title, cwd, bell, focus, resize, child, command, "
		"progress, notify (and any a module emits); 'output' only when named",
		"{topics?: [string] (default: all but output)}",
		method_events_subscribe, NULL, NULL);
	gst_control_server_add_method(self, "events.unsubscribe",
		"Stop the event stream on this connection", "{}",
		method_events_unsubscribe, NULL, NULL);
	gst_control_methods_register(self);
	return self;
}
