/*
 * gst-control-client.c - Find running gst instances and talk to them
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The client reads the socket itself (a byte buffer split at newlines,
 * g_socket_condition_timed_wait() for the timeouts) instead of a
 * GDataInputStream, so a call can give up after its timeout and a later
 * read still finds the rest of the line. Event notifications that arrive
 * while a call waits for its answer are queued for
 * gst_control_client_read_event().
 */

#include "gst-control-client.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <gio/gunixsocketaddress.h>
#include <glib/gstdio.h>

#include "../util/gst-runtime-dir.h"

/* ------------------------------------------------------------------ */
/* Instances                                                           */
/* ------------------------------------------------------------------ */

struct _GstControlInstance
{
	gint    refs;
	gint64  pid;
	gchar  *id;
	gchar  *dir;
	gchar  *socket;
	gchar  *name;
};

G_DEFINE_BOXED_TYPE(GstControlInstance, gst_control_instance, gst_control_instance_ref,
	gst_control_instance_unref)

GstControlInstance *
gst_control_instance_ref(GstControlInstance *self)
{
	g_return_val_if_fail(self != NULL, NULL);
	g_atomic_int_inc(&self->refs);
	return self;
}

void
gst_control_instance_unref(GstControlInstance *self)
{
	g_return_if_fail(self != NULL);
	if (!g_atomic_int_dec_and_test(&self->refs))
		return;
	g_free(self->id);
	g_free(self->dir);
	g_free(self->socket);
	g_free(self->name);
	g_free(self);
}

gint64
gst_control_instance_get_pid(GstControlInstance *self)
{
	g_return_val_if_fail(self != NULL, 0);
	return self->pid;
}

const gchar *
gst_control_instance_get_id(GstControlInstance *self)
{
	g_return_val_if_fail(self != NULL, NULL);
	return self->id;
}

const gchar *
gst_control_instance_get_runtime_dir(GstControlInstance *self)
{
	g_return_val_if_fail(self != NULL, NULL);
	return self->dir;
}

const gchar *
gst_control_instance_get_socket_path(GstControlInstance *self)
{
	g_return_val_if_fail(self != NULL, NULL);
	return self->socket;
}

const gchar *
gst_control_instance_get_name(GstControlInstance *self)
{
	g_return_val_if_fail(self != NULL, NULL);
	return self->name;
}

gboolean
gst_control_instance_matches(
	GstControlInstance *self,
	const gchar        *spec
){
	gchar *end;
	gint64 pid;

	g_return_val_if_fail(self != NULL, FALSE);
	if (spec == NULL || *spec == '\0')
		return FALSE;
	if (g_strcmp0(spec, self->name) == 0 || g_strcmp0(spec, self->id) == 0)
		return TRUE;
	end = NULL;
	pid = g_ascii_strtoll(spec, &end, 10);
	return (end != NULL && *end == '\0' && pid == self->pid);
}

gchar *
gst_control_get_base_dir(void)
{
	return gst_runtime_dir_get_base();
}

static gint
compare_instances(
	gconstpointer a,
	gconstpointer b
){
	const GstControlInstance *x;
	const GstControlInstance *y;

	x = *(GstControlInstance * const *)a;
	y = *(GstControlInstance * const *)b;
	if (x->pid != y->pid)
		return (x->pid < y->pid) ? -1 : 1;
	return g_strcmp0(x->id, y->id);
}

GPtrArray *
gst_control_list_instances(const gchar *base)
{
	g_autofree gchar *scan = NULL;
	GPtrArray *list;
	GDir *dir;
	const gchar *entry;
	guint i;

	scan = (base != NULL) ? g_strdup(base) : gst_control_get_base_dir();
	list = g_ptr_array_new_with_free_func((GDestroyNotify)gst_control_instance_unref);
	dir = g_dir_open(scan, 0, NULL);
	if (dir == NULL)
		return list;

	/* 1. Live process directories with a socket. */
	while ((entry = g_dir_read_name(dir)) != NULL) {
		g_autofree gchar *path = NULL;
		g_autofree gchar *socket = NULL;
		GstControlInstance *inst;

		if (!gst_runtime_dir_is_process_dir_name(entry))
			continue;
		path = g_build_filename(scan, entry, NULL);
		socket = g_build_filename(path, GST_CONTROL_SOCKET_NAME, NULL);
		if (!g_file_test(socket, G_FILE_TEST_EXISTS) || !gst_runtime_dir_is_live(path))
			continue;
		inst = g_new0(GstControlInstance, 1);
		inst->refs = 1;
		inst->pid = g_ascii_strtoll(entry, NULL, 10);
		inst->id = g_strdup(entry);
		inst->dir = (gchar *)g_steal_pointer(&path);
		inst->socket = (gchar *)g_steal_pointer(&socket);
		g_ptr_array_add(list, inst);
	}

	/* 2. Names: "<name>.sock" links pointing at one of the sockets. */
	g_dir_rewind(dir);
	while ((entry = g_dir_read_name(dir)) != NULL) {
		g_autofree gchar *link = NULL;
		g_autofree gchar *target = NULL;

		if (!g_str_has_suffix(entry, ".sock") || strlen(entry) <= strlen(".sock"))
			continue;
		link = g_build_filename(scan, entry, NULL);
		target = g_file_read_link(link, NULL);
		if (target == NULL)
			continue;
		for (i = 0; i < list->len; i++) {
			GstControlInstance *inst;

			inst = (GstControlInstance *)g_ptr_array_index(list, i);
			if (inst->name == NULL && g_strcmp0(inst->socket, target) == 0)
				inst->name = g_strndup(entry, strlen(entry) - strlen(".sock"));
		}
	}
	g_dir_close(dir);
	g_ptr_array_sort(list, compare_instances);
	return list;
}

GstControlInstance *
gst_control_find_instance(
	const gchar  *base,
	const gchar  *spec,
	GError      **error
){
	g_autoptr(GPtrArray) list = NULL;
	guint i;

	list = gst_control_list_instances(base);
	for (i = 0; spec != NULL && i < list->len; i++) {
		GstControlInstance *inst;

		inst = (GstControlInstance *)g_ptr_array_index(list, i);
		if (gst_control_instance_matches(inst, spec))
			return gst_control_instance_ref(inst);
	}
	g_set_error(error, GST_CONTROL_ERROR, GST_CONTROL_ERROR_NOT_FOUND,
		"no running gst instance '%s'", spec != NULL ? spec : "");
	return NULL;
}

/* ------------------------------------------------------------------ */
/* Client                                                              */
/* ------------------------------------------------------------------ */

struct _GstControlClient
{
	GObject parent_instance;

	GSocketConnection *connection;
	GSocket           *socket;      /* borrowed from the connection */
	GString           *buffer;      /* bytes read past the last line */
	GQueue             events;      /* JsonNode* params of queued events */
	guint              timeout_ms;
	gint64             next_id;
	GMutex             lock;
};

G_DEFINE_FINAL_TYPE(GstControlClient, gst_control_client, G_TYPE_OBJECT)

static void
gst_control_client_finalize(GObject *object)
{
	GstControlClient *self;

	self = GST_CONTROL_CLIENT(object);
	gst_control_client_close(self);
	g_string_free(self->buffer, TRUE);
	g_mutex_clear(&self->lock);
	G_OBJECT_CLASS(gst_control_client_parent_class)->finalize(object);
}

static void
gst_control_client_class_init(GstControlClientClass *klass)
{
	G_OBJECT_CLASS(klass)->finalize = gst_control_client_finalize;
}

static void
gst_control_client_init(GstControlClient *self)
{
	self->buffer = g_string_new(NULL);
	g_queue_init(&self->events);
	self->timeout_ms = 30000;
	g_mutex_init(&self->lock);
}

GstControlClient *
gst_control_client_new(void)
{
	return (GstControlClient *)g_object_new(GST_TYPE_CONTROL_CLIENT, NULL);
}

void
gst_control_client_close(GstControlClient *self)
{
	g_return_if_fail(GST_IS_CONTROL_CLIENT(self));
	if (self->connection != NULL)
		g_io_stream_close(G_IO_STREAM(self->connection), NULL, NULL);
	g_clear_object(&self->connection);
	self->socket = NULL;
	g_string_truncate(self->buffer, 0);
	g_queue_clear_full(&self->events, (GDestroyNotify)json_node_unref);
}

gboolean
gst_control_client_connect(
	GstControlClient  *self,
	const gchar       *path,
	GError           **error
){
	g_autoptr(GSocketClient) client = NULL;
	g_autoptr(GSocketAddress) address = NULL;

	g_return_val_if_fail(GST_IS_CONTROL_CLIENT(self), FALSE);
	g_return_val_if_fail(path != NULL, FALSE);

	gst_control_client_close(self);
	client = g_socket_client_new();
	address = g_unix_socket_address_new(path);
	self->connection = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL,
		error);
	if (self->connection == NULL)
		return FALSE;
	self->socket = g_socket_connection_get_socket(self->connection);
	return TRUE;
}

gboolean
gst_control_client_is_connected(GstControlClient *self)
{
	g_return_val_if_fail(GST_IS_CONTROL_CLIENT(self), FALSE);
	return (self->connection != NULL);
}

void
gst_control_client_set_timeout(
	GstControlClient *self,
	guint             timeout_ms
){
	g_return_if_fail(GST_IS_CONTROL_CLIENT(self));
	self->timeout_ms = timeout_ms;
}

guint
gst_control_client_get_timeout(GstControlClient *self)
{
	g_return_val_if_fail(GST_IS_CONTROL_CLIENT(self), 0);
	return self->timeout_ms;
}

/*
 * read_line:
 * @deadline: the monotonic time to give up at; G_MAXINT64 waits forever
 *
 * The next line. FALSE without @error set on a timeout, with @error set
 * when the connection failed or closed.
 */
static gboolean
read_line(
	GstControlClient  *self,
	gint64             deadline,
	gchar            **line,
	GError           **error
){
	gchar chunk[65536];

	*line = NULL;
	for (;;) {
		g_autoptr(GError) local = NULL;
		gchar *newline;
		gint64 wait;
		gssize n;

		/* 1. A whole line in the buffer. */
		newline = (gchar *)memchr(self->buffer->str, '\n', self->buffer->len);
		if (newline != NULL) {
			gsize length;

			length = (gsize)(newline - self->buffer->str);
			*line = g_strndup(self->buffer->str, length);
			g_string_erase(self->buffer, 0, (gssize)length + 1);
			return TRUE;
		}
		if (self->socket == NULL) {
			g_set_error_literal(error, GST_CONTROL_ERROR, GST_CONTROL_ERROR_CLOSED,
				"not connected");
			return FALSE;
		}

		/* 2. Wait for more (bounded). */
		wait = (deadline == G_MAXINT64) ? -1 : MAX(deadline - g_get_monotonic_time(), 0);
		if (!g_socket_condition_timed_wait(self->socket, G_IO_IN, wait, NULL, &local)) {
			if (g_error_matches(local, G_IO_ERROR, G_IO_ERROR_TIMED_OUT))
				return FALSE;
			g_set_error(error, GST_CONTROL_ERROR, GST_CONTROL_ERROR_CLOSED,
				"connection failed: %s", local->message);
			return FALSE;
		}

		/* 3. Read what is there; 0 bytes is the end of the stream. */
		n = g_socket_receive(self->socket, chunk, sizeof(chunk), NULL, &local);
		if (n < 0) {
			if (g_error_matches(local, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK))
				continue;
			g_set_error(error, GST_CONTROL_ERROR, GST_CONTROL_ERROR_CLOSED,
				"connection failed: %s", local->message);
			return FALSE;
		}
		if (n == 0) {
			g_set_error_literal(error, GST_CONTROL_ERROR, GST_CONTROL_ERROR_CLOSED,
				"the instance closed the connection");
			return FALSE;
		}
		g_string_append_len(self->buffer, chunk, n);
	}
}

/* Queues the params of an event notification; TRUE when @node was one. */
static gboolean
queue_event(
	GstControlClient *self,
	JsonNode         *node
){
	JsonObject *object;

	if (!JSON_NODE_HOLDS_OBJECT(node))
		return FALSE;
	object = json_node_get_object(node);
	if (json_object_has_member(object, "id") ||
	    g_strcmp0(json_object_get_string_member_with_default(object, "method", ""),
		"event") != 0)
		return FALSE;
	if (json_object_has_member(object, "params"))
		g_queue_push_tail(&self->events, json_object_dup_member(object, "params"));
	return TRUE;
}

/* The result of answer @object, or NULL with @error from its error. */
static JsonNode *
take_result(
	JsonObject  *object,
	GError     **error
){
	if (json_object_has_member(object, "error")) {
		JsonNode *err;
		gint64 code;
		const gchar *message;

		err = json_object_get_member(object, "error");
		code = -32000;
		message = "error";
		if (JSON_NODE_HOLDS_OBJECT(err)) {
			JsonObject *e;

			e = json_node_get_object(err);
			code = json_object_get_int_member_with_default(e, "code", -32000);
			message = json_object_get_string_member_with_default(e, "message", "error");
		}
		g_set_error_literal(error, GST_CONTROL_ERROR,
			gst_control_error_from_code((gint)code), message);
		return NULL;
	}
	if (json_object_has_member(object, "result"))
		return json_object_dup_member(object, "result");
	return json_node_new(JSON_NODE_NULL);
}

/* Whether answer @object answers request @id. */
static gboolean
answers(
	JsonObject *object,
	gint64      id
){
	JsonNode *node;

	if (!json_object_has_member(object, "id"))
		return FALSE;
	node = json_object_get_member(object, "id");
	return (JSON_NODE_HOLDS_VALUE(node) && json_node_get_value_type(node) == G_TYPE_INT64 &&
		json_node_get_int(node) == id);
}

JsonNode *
gst_control_client_call(
	GstControlClient  *self,
	const gchar       *method,
	JsonObject        *params,
	GError           **error
){
	g_autoptr(JsonBuilder) b = NULL;
	g_autoptr(JsonNode) request = NULL;
	g_autofree gchar *text = NULL;
	g_autofree gchar *framed = NULL;
	g_autoptr(GError) local = NULL;
	JsonNode *result;
	gint64 deadline;
	gint64 id;

	g_return_val_if_fail(GST_IS_CONTROL_CLIENT(self), NULL);
	g_return_val_if_fail(method != NULL, NULL);

	result = NULL;
	g_mutex_lock(&self->lock);
	if (self->connection == NULL) {
		g_mutex_unlock(&self->lock);
		g_set_error_literal(error, GST_CONTROL_ERROR, GST_CONTROL_ERROR_CLOSED,
			"not connected");
		return NULL;
	}

	/* 1. The request line. */
	id = ++self->next_id;
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "jsonrpc");
	json_builder_add_string_value(b, "2.0");
	json_builder_set_member_name(b, "id");
	json_builder_add_int_value(b, id);
	json_builder_set_member_name(b, "method");
	json_builder_add_string_value(b, method);
	if (params != NULL) {
		JsonNode *p;

		p = json_node_new(JSON_NODE_OBJECT);
		json_node_set_object(p, params);
		json_builder_set_member_name(b, "params");
		json_builder_add_value(b, p);
	}
	json_builder_end_object(b);
	request = json_builder_get_root(b);
	text = json_to_string(request, FALSE);
	framed = g_strconcat(text, "\n", NULL);
	if (!g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(self->connection)),
	    framed, strlen(framed), NULL, NULL, &local)) {
		g_mutex_unlock(&self->lock);
		g_set_error(error, GST_CONTROL_ERROR, GST_CONTROL_ERROR_CLOSED,
			"cannot send: %s", local->message);
		return NULL;
	}

	/* 2. Lines until our answer (events go to the queue). */
	deadline = (self->timeout_ms > 0)
		? g_get_monotonic_time() + (gint64)self->timeout_ms * 1000 : G_MAXINT64;
	for (;;) {
		g_autofree gchar *line = NULL;
		g_autoptr(JsonParser) parser = NULL;
		JsonNode *root;

		if (!read_line(self, deadline, &line, &local)) {
			if (local != NULL)
				g_propagate_error(error, (GError *)g_steal_pointer(&local));
			else
				g_set_error(error, GST_CONTROL_ERROR, GST_CONTROL_ERROR_TIMEOUT,
					"no reply to %s within %u ms", method, self->timeout_ms);
			break;
		}
		parser = json_parser_new();
		if (!json_parser_load_from_data(parser, line, -1, NULL) ||
		    (root = json_parser_get_root(parser)) == NULL)
			continue;
		if (queue_event(self, root) || !JSON_NODE_HOLDS_OBJECT(root) ||
		    !answers(json_node_get_object(root), id))
			continue;
		result = take_result(json_node_get_object(root), error);
		break;
	}
	g_mutex_unlock(&self->lock);
	return result;
}

typedef struct {
	gchar      *method;
	JsonObject *params;
} GstControlCallData;

static void
call_data_free(gpointer data)
{
	GstControlCallData *call;

	call = (GstControlCallData *)data;
	g_free(call->method);
	g_clear_pointer(&call->params, json_object_unref);
	g_free(call);
}

static void
call_thread(
	GTask        *task,
	gpointer      source,
	gpointer      task_data,
	GCancellable *cancellable
){
	GstControlCallData *call;
	GError *error;
	JsonNode *result;

	(void)cancellable;
	call = (GstControlCallData *)task_data;
	error = NULL;
	result = gst_control_client_call(GST_CONTROL_CLIENT(source), call->method,
		call->params, &error);
	if (result == NULL)
		g_task_return_error(task, error);
	else
		g_task_return_pointer(task, result, (GDestroyNotify)json_node_unref);
}

void
gst_control_client_call_async(
	GstControlClient    *self,
	const gchar         *method,
	JsonObject          *params,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autoptr(GTask) task = NULL;
	GstControlCallData *call;

	g_return_if_fail(GST_IS_CONTROL_CLIENT(self));
	g_return_if_fail(method != NULL);

	call = g_new0(GstControlCallData, 1);
	call->method = g_strdup(method);
	if (params != NULL) {
		g_autoptr(JsonNode) wrap = NULL;
		g_autoptr(JsonNode) copy = NULL;

		/* A deep copy: the caller may change @params meanwhile. */
		wrap = json_node_new(JSON_NODE_OBJECT);
		json_node_set_object(wrap, params);
		copy = json_node_copy(wrap);
		call->params = json_object_ref(json_node_get_object(copy));
	}
	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, gst_control_client_call_async);
	g_task_set_task_data(task, call, call_data_free);
	g_task_run_in_thread(task, call_thread);
}

JsonNode *
gst_control_client_call_finish(
	GstControlClient  *self,
	GAsyncResult      *result,
	GError           **error
){
	g_return_val_if_fail(GST_IS_CONTROL_CLIENT(self), NULL);
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);
	return (JsonNode *)g_task_propagate_pointer(G_TASK(result), error);
}

gboolean
gst_control_client_subscribe(
	GstControlClient    *self,
	const gchar * const *topics,
	GError             **error
){
	g_autoptr(JsonObject) params = NULL;
	g_autoptr(JsonNode) result = NULL;
	JsonArray *array;
	guint i;

	g_return_val_if_fail(GST_IS_CONTROL_CLIENT(self), FALSE);

	params = json_object_new();
	array = json_array_new();
	for (i = 0; topics != NULL && topics[i] != NULL; i++)
		json_array_add_string_element(array, topics[i]);
	json_object_set_array_member(params, "topics", array);
	result = gst_control_client_call(self, "events.subscribe", params, error);
	return (result != NULL);
}

JsonNode *
gst_control_client_read_event(
	GstControlClient  *self,
	guint              timeout_ms,
	GError           **error
){
	JsonNode *event;
	gint64 deadline;

	g_return_val_if_fail(GST_IS_CONTROL_CLIENT(self), NULL);

	g_mutex_lock(&self->lock);
	deadline = (timeout_ms > 0)
		? g_get_monotonic_time() + (gint64)timeout_ms * 1000 : G_MAXINT64;
	while (g_queue_is_empty(&self->events)) {
		g_autofree gchar *line = NULL;
		g_autoptr(JsonParser) parser = NULL;

		if (!read_line(self, deadline, &line, error))
			break;
		parser = json_parser_new();
		if (json_parser_load_from_data(parser, line, -1, NULL) &&
		    json_parser_get_root(parser) != NULL)
			queue_event(self, json_parser_get_root(parser));
	}
	event = (JsonNode *)g_queue_pop_head(&self->events);
	g_mutex_unlock(&self->lock);
	return event;
}
