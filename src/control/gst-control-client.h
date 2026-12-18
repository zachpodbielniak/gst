/*
 * gst-control-client.h - Find running gst instances and talk to them
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Instances are found by scanning `$XDG_RUNTIME_DIR/gst` for live process
 * directories (their `lock` is held) that have a `control.sock`, plus the
 * `<name>.sock` links named instances keep. A #GstControlClient speaks the
 * control protocol to one of them: blocking calls with a timeout, the same
 * in a worker thread, and the event stream.
 */

#ifndef GST_CONTROL_CLIENT_H
#define GST_CONTROL_CLIENT_H

#include <glib-object.h>
#include <gio/gio.h>
#include <json-glib/json-glib.h>

#include "gst-control-server.h"

G_BEGIN_DECLS

/* ------------------------------------------------------------------ */
/* Instances                                                           */
/* ------------------------------------------------------------------ */

/**
 * GstControlInstance:
 *
 * A running gst with a control socket (an opaque, reference-counted
 * record).
 */
typedef struct _GstControlInstance GstControlInstance;

#define GST_TYPE_CONTROL_INSTANCE (gst_control_instance_get_type())

GType
gst_control_instance_get_type(void) G_GNUC_CONST;

/**
 * gst_control_instance_ref:
 * @self: an instance
 *
 * Returns: (transfer full): @self
 */
GstControlInstance *
gst_control_instance_ref(GstControlInstance *self);

/**
 * gst_control_instance_unref:
 * @self: (transfer full): an instance
 */
void
gst_control_instance_unref(GstControlInstance *self);

/**
 * gst_control_instance_get_pid:
 * @self: an instance
 *
 * Returns: the process id (from the directory name)
 */
gint64
gst_control_instance_get_pid(GstControlInstance *self);

/**
 * gst_control_instance_get_id:
 * @self: an instance
 *
 * Returns: (transfer none): the directory id, `<pid>-XXXXXX`
 */
const gchar *
gst_control_instance_get_id(GstControlInstance *self);

/**
 * gst_control_instance_get_runtime_dir:
 * @self: an instance
 *
 * Returns: (transfer none) (type filename): the process directory
 */
const gchar *
gst_control_instance_get_runtime_dir(GstControlInstance *self);

/**
 * gst_control_instance_get_socket_path:
 * @self: an instance
 *
 * Returns: (transfer none) (type filename): the control socket
 */
const gchar *
gst_control_instance_get_socket_path(GstControlInstance *self);

/**
 * gst_control_instance_get_name:
 * @self: an instance
 *
 * Returns: (transfer none) (nullable): the `control.name`, or %NULL
 */
const gchar *
gst_control_instance_get_name(GstControlInstance *self);

/**
 * gst_control_instance_matches:
 * @self: an instance
 * @spec: a pid, a name or a directory id
 *
 * Returns: whether @spec names @self
 */
gboolean
gst_control_instance_matches(
	GstControlInstance *self,
	const gchar        *spec
);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(GstControlInstance, gst_control_instance_unref)

/**
 * gst_control_get_base_dir:
 *
 * Returns: (transfer full) (type filename): `$XDG_RUNTIME_DIR/gst`
 */
gchar *
gst_control_get_base_dir(void);

/**
 * gst_control_list_instances:
 * @base: (type filename) (nullable): where to look; %NULL for
 *   gst_control_get_base_dir()
 *
 * The running instances, by pid.
 *
 * Returns: (transfer full) (element-type GstControlInstance): the
 *   instances
 */
GPtrArray *
gst_control_list_instances(const gchar *base);

/**
 * gst_control_find_instance:
 * @base: (type filename) (nullable): where to look
 * @spec: a pid, a name or a directory id
 * @error: return location for a #GError
 *
 * Returns: (transfer full) (nullable): the instance, or %NULL with
 *   %GST_CONTROL_ERROR_NOT_FOUND
 */
GstControlInstance *
gst_control_find_instance(
	const gchar  *base,
	const gchar  *spec,
	GError      **error
);

/* ------------------------------------------------------------------ */
/* Client                                                              */
/* ------------------------------------------------------------------ */

#define GST_TYPE_CONTROL_CLIENT (gst_control_client_get_type())
G_DECLARE_FINAL_TYPE(GstControlClient, gst_control_client, GST, CONTROL_CLIENT, GObject)

/**
 * gst_control_client_new:
 *
 * Returns: (transfer full): an unconnected client (timeout 30 s)
 */
GstControlClient *
gst_control_client_new(void);

/**
 * gst_control_client_connect:
 * @self: a client
 * @path: (type filename): a control socket
 * @error: return location for a #GError
 *
 * Returns: whether the client is connected
 */
gboolean
gst_control_client_connect(
	GstControlClient  *self,
	const gchar       *path,
	GError           **error
);

/**
 * gst_control_client_close:
 * @self: a client
 *
 * Closes the connection and drops queued events.
 */
void
gst_control_client_close(GstControlClient *self);

/**
 * gst_control_client_is_connected:
 * @self: a client
 *
 * Returns: whether a connection is open
 */
gboolean
gst_control_client_is_connected(GstControlClient *self);

/**
 * gst_control_client_set_timeout:
 * @self: a client
 * @timeout_ms: milliseconds a call waits for its answer; 0 waits forever
 */
void
gst_control_client_set_timeout(
	GstControlClient *self,
	guint             timeout_ms
);

/**
 * gst_control_client_get_timeout:
 * @self: a client
 *
 * Returns: the call timeout in milliseconds
 */
guint
gst_control_client_get_timeout(GstControlClient *self);

/**
 * gst_control_client_call:
 * @self: a client
 * @method: the method
 * @params: (nullable): the parameters
 * @error: return location for a #GError
 *
 * Calls @method and blocks until its answer (or the timeout: then
 * %GST_CONTROL_ERROR_TIMEOUT). Events that arrive meanwhile are queued
 * for gst_control_client_read_event().
 *
 * Returns: (transfer full) (nullable): the result, or %NULL with @error
 */
JsonNode *
gst_control_client_call(
	GstControlClient  *self,
	const gchar       *method,
	JsonObject        *params,
	GError           **error
);

/**
 * gst_control_client_call_async:
 * @self: a client
 * @method: the method
 * @params: (nullable): the parameters (copied)
 * @cancellable: (nullable): a #GCancellable
 * @callback: (scope async) (closure user_data): called with the result
 * @user_data: data for @callback
 *
 * Runs gst_control_client_call() in a worker thread.
 */
void
gst_control_client_call_async(
	GstControlClient    *self,
	const gchar         *method,
	JsonObject          *params,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

/**
 * gst_control_client_call_finish:
 * @self: a client
 * @result: the result
 * @error: return location for a #GError
 *
 * Returns: (transfer full) (nullable): the result
 */
JsonNode *
gst_control_client_call_finish(
	GstControlClient  *self,
	GAsyncResult      *result,
	GError           **error
);

/**
 * gst_control_client_subscribe:
 * @self: a client
 * @topics: (nullable) (array zero-terminated=1): topics; %NULL or empty
 *   for all but `output`
 * @error: return location for a #GError
 *
 * Returns: whether the subscription is on
 */
gboolean
gst_control_client_subscribe(
	GstControlClient    *self,
	const gchar * const *topics,
	GError             **error
);

/**
 * gst_control_client_read_event:
 * @self: a client
 * @timeout_ms: how long to wait; 0 waits forever
 * @error: return location for a #GError
 *
 * The next event's params `{topic, event, time, data}`.
 *
 * Returns: (transfer full) (nullable): the event, or %NULL on a timeout
 *   (no @error) or a closed connection (@error set)
 */
JsonNode *
gst_control_client_read_event(
	GstControlClient  *self,
	guint              timeout_ms,
	GError           **error
);

G_END_DECLS

#endif /* GST_CONTROL_CLIENT_H */
