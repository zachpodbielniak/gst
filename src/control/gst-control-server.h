/*
 * gst-control-server.h - The control socket: JSON-RPC 2.0 over a Unix socket
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A #GstControlServer listens on `control.sock` in the process's private
 * runtime directory (`$XDG_RUNTIME_DIR/gst/<pid>-XXXXXX/`) and speaks
 * newline-delimited JSON-RPC 2.0: one request (or batch) per line, one
 * response per line, plus "event" notifications for subscribed
 * connections. gstctl is its command-line client. See docs/control.org.
 *
 * The server acts on the objects the default #GstModuleManager knows: the
 * terminal, the PTY, the window and the config. Modules add methods by
 * implementing #GstControlProvider.
 */

#ifndef GST_CONTROL_SERVER_H
#define GST_CONTROL_SERVER_H

#include <glib-object.h>
#include <gio/gio.h>
#include <json-glib/json-glib.h>

G_BEGIN_DECLS

/**
 * GST_CONTROL_SOCKET_NAME:
 *
 * The file name of the socket inside the runtime directory.
 */
#define GST_CONTROL_SOCKET_NAME "control.sock"

/**
 * GST_CONTROL_ERROR:
 *
 * The #GQuark of the #GstControlError domain.
 */
#define GST_CONTROL_ERROR (gst_control_error_quark())

/**
 * GstControlError:
 * @GST_CONTROL_ERROR_FAILED: the method failed (-32000)
 * @GST_CONTROL_ERROR_INVALID_PARAMS: a parameter is missing or has the
 *   wrong type (-32602)
 * @GST_CONTROL_ERROR_NOT_FOUND: no such module, key or object (-32001)
 * @GST_CONTROL_ERROR_UNSUPPORTED: needs something that is not there: a
 *   window, a module, a backend feature (-32002)
 * @GST_CONTROL_ERROR_PERMISSION_DENIED: refused (-32003)
 * @GST_CONTROL_ERROR_METHOD_NOT_FOUND: no such method (-32601)
 * @GST_CONTROL_ERROR_PARSE: the line is not JSON (-32700)
 * @GST_CONTROL_ERROR_INVALID_REQUEST: not a request object (-32600)
 * @GST_CONTROL_ERROR_TIMEOUT: no reply in time, client side (-32004)
 * @GST_CONTROL_ERROR_CLOSED: the connection closed, client side (-32005)
 *
 * Errors of the control socket; each maps to a JSON-RPC error code.
 */
typedef enum {
	GST_CONTROL_ERROR_FAILED,
	GST_CONTROL_ERROR_INVALID_PARAMS,
	GST_CONTROL_ERROR_NOT_FOUND,
	GST_CONTROL_ERROR_UNSUPPORTED,
	GST_CONTROL_ERROR_PERMISSION_DENIED,
	GST_CONTROL_ERROR_METHOD_NOT_FOUND,
	GST_CONTROL_ERROR_PARSE,
	GST_CONTROL_ERROR_INVALID_REQUEST,
	GST_CONTROL_ERROR_TIMEOUT,
	GST_CONTROL_ERROR_CLOSED
} GstControlError;

GQuark
gst_control_error_quark(void);

GType
gst_control_error_get_type(void) G_GNUC_CONST;

#define GST_TYPE_CONTROL_ERROR (gst_control_error_get_type())

/**
 * gst_control_error_to_code:
 * @error: (nullable): an error
 *
 * The JSON-RPC code for @error: #GstControlError codes map one to one;
 * %G_IO_ERROR_NOT_FOUND, %G_IO_ERROR_NOT_SUPPORTED,
 * %G_IO_ERROR_PERMISSION_DENIED and %G_IO_ERROR_INVALID_ARGUMENT map to
 * -32001, -32002, -32003 and -32602; everything else is -32000.
 *
 * Returns: the JSON-RPC error code
 */
gint
gst_control_error_to_code(const GError *error);

/**
 * gst_control_error_from_code:
 * @code: a JSON-RPC error code
 *
 * Returns: the #GstControlError for @code (%GST_CONTROL_ERROR_FAILED for
 *   codes it does not know)
 */
GstControlError
gst_control_error_from_code(gint code);

#define GST_TYPE_CONTROL_SERVER (gst_control_server_get_type())
G_DECLARE_FINAL_TYPE(GstControlServer, gst_control_server, GST, CONTROL_SERVER, GObject)

#define GST_TYPE_CONTROL_INVOCATION (gst_control_invocation_get_type())
G_DECLARE_FINAL_TYPE(GstControlInvocation, gst_control_invocation, GST,
	CONTROL_INVOCATION, GObject)

/**
 * GstControlMethodFunc:
 * @server: the server
 * @invocation: the call; answer it exactly once, now or later
 * @user_data: (closure): the data given to gst_control_server_add_method()
 *
 * A method handler.
 */
typedef void (*GstControlMethodFunc)(
	GstControlServer     *server,
	GstControlInvocation *invocation,
	gpointer              user_data
);

/**
 * gst_control_server_new:
 *
 * Creates a server with the built-in methods (methods.list,
 * events.subscribe, events.unsubscribe) and the core terminal methods. It
 * does not listen until gst_control_server_start().
 *
 * Returns: (transfer full): a new #GstControlServer
 */
GstControlServer *
gst_control_server_new(void);

/**
 * gst_control_server_set_name:
 * @self: a #GstControlServer
 * @name: (nullable): an instance name: letters, digits, '-', '_' and '.',
 *   not starting with '.', at most 64 bytes; %NULL for none
 *
 * Sets the name gstctl can address this instance by (`gstctl -i NAME`).
 * While running, the server keeps `$XDG_RUNTIME_DIR/gst/NAME.sock`
 * pointing at its socket. Call before gst_control_server_start().
 *
 * Returns: %FALSE (and nothing changes) when @name is not valid
 */
gboolean
gst_control_server_set_name(
	GstControlServer *self,
	const gchar      *name
);

/**
 * gst_control_server_get_name:
 * @self: a #GstControlServer
 *
 * Returns: (transfer none) (nullable): the instance name
 */
const gchar *
gst_control_server_get_name(GstControlServer *self);

/**
 * gst_control_server_start:
 * @self: a #GstControlServer
 * @path: (type filename) (nullable): the socket path; %NULL for
 *   `control.sock` in the runtime directory
 * @error: return location for a #GError
 *
 * Starts listening (socket mode 0600, same-user peers only), links the
 * name, asks the active providers for their methods and starts following
 * the terminal, the PTY and the window for events. Call it after the
 * modules are active and the objects are known to the module manager.
 *
 * Returns: %TRUE when the server is listening
 */
gboolean
gst_control_server_start(
	GstControlServer  *self,
	const gchar       *path,
	GError           **error
);

/**
 * gst_control_server_stop:
 * @self: a #GstControlServer
 *
 * Closes every connection, removes the socket and the name link, and
 * stops following events. Pending command waits are answered with
 * %GST_CONTROL_ERROR_CLOSED first.
 */
void
gst_control_server_stop(GstControlServer *self);

/**
 * gst_control_server_is_running:
 * @self: a #GstControlServer
 *
 * Returns: whether the server listens
 */
gboolean
gst_control_server_is_running(GstControlServer *self);

/**
 * gst_control_server_get_socket_path:
 * @self: a #GstControlServer
 *
 * Returns: (transfer none) (type filename) (nullable): the socket path
 *   while running
 */
const gchar *
gst_control_server_get_socket_path(GstControlServer *self);

/**
 * gst_control_server_get_n_clients:
 * @self: a #GstControlServer
 *
 * Returns: the number of open connections
 */
guint
gst_control_server_get_n_clients(GstControlServer *self);

/**
 * gst_control_server_get_focused_at:
 * @self: a #GstControlServer
 *
 * The last time (g_get_monotonic_time()) the window gained the focus or
 * saw a key or button press; the start time before that. gstctl picks
 * the most recently focused of several instances.
 *
 * Returns: a monotonic time in microseconds
 */
gint64
gst_control_server_get_focused_at(GstControlServer *self);

/**
 * gst_control_server_note_focus:
 * @self: a #GstControlServer
 *
 * Records now as the focus time. The server does this itself for the
 * window it follows; a host with other input paths may call it too.
 */
void
gst_control_server_note_focus(GstControlServer *self);

/**
 * gst_control_server_add_method:
 * @self: a #GstControlServer
 * @name: the method name, `<area>.<verb>`
 * @description: (nullable): one line for methods.list
 * @params_doc: (nullable): the parameters, as methods.list shows them
 * @handler: (scope notified) (closure user_data) (destroy destroy): the handler
 * @user_data: data for @handler
 * @destroy: (nullable): frees @user_data
 *
 * Registers a method. Called from a provider's register_methods(), the
 * method belongs to that module and goes away on the next refresh.
 *
 * Returns: %FALSE when @name is taken (then @destroy runs at once)
 */
gboolean
gst_control_server_add_method(
	GstControlServer     *self,
	const gchar          *name,
	const gchar          *description,
	const gchar          *params_doc,
	GstControlMethodFunc  handler,
	gpointer              user_data,
	GDestroyNotify        destroy
);

/**
 * gst_control_server_remove_method:
 * @self: a #GstControlServer
 * @name: a method name
 *
 * Returns: whether a method was removed
 */
gboolean
gst_control_server_remove_method(
	GstControlServer *self,
	const gchar      *name
);

/**
 * gst_control_server_has_method:
 * @self: a #GstControlServer
 * @name: a method name
 *
 * Returns: whether @name is registered
 */
gboolean
gst_control_server_has_method(
	GstControlServer *self,
	const gchar      *name
);

/**
 * gst_control_server_list_methods:
 * @self: a #GstControlServer
 *
 * Returns: (transfer full) (array zero-terminated=1): the method names,
 *   sorted
 */
gchar **
gst_control_server_list_methods(GstControlServer *self);

/**
 * gst_control_server_describe_methods:
 * @self: a #GstControlServer
 *
 * Returns: (transfer full): the methods.list answer:
 *   `[{name, description, params, provider}]`
 */
JsonNode *
gst_control_server_describe_methods(GstControlServer *self);

/**
 * gst_control_server_refresh_providers:
 * @self: a #GstControlServer
 *
 * Removes every provider's methods, then asks each active module that
 * implements #GstControlProvider to register its methods again.
 */
void
gst_control_server_refresh_providers(GstControlServer *self);

/**
 * gst_control_server_emit_event:
 * @self: a #GstControlServer
 * @topic: the topic (subscriptions filter on it)
 * @event: the event name
 * @data: (transfer full) (nullable): the event data
 *
 * Sends `{"jsonrpc":"2.0","method":"event","params":{topic, event, time,
 * data}}` to every connection subscribed to @topic.
 */
void
gst_control_server_emit_event(
	GstControlServer *self,
	const gchar      *topic,
	const gchar      *event,
	JsonNode         *data
);

/**
 * gst_control_server_list_topics:
 *
 * The core topics, the ones a subscription without topics receives.
 * `output` is not among them: it is only sent to a connection that names
 * it.
 *
 * Returns: (transfer none) (array zero-terminated=1): the topics
 */
const gchar * const *
gst_control_server_list_topics(void);

/**
 * gst_control_server_dispatch:
 * @self: a #GstControlServer
 * @request: one request line (a call or a batch)
 * @callback: (scope async) (closure user_data): called with the response line
 * @user_data: data for @callback
 *
 * Runs @request in-process, without a socket. Events cannot be
 * subscribed this way.
 */
void
gst_control_server_dispatch(
	GstControlServer    *self,
	const gchar         *request,
	GAsyncReadyCallback  callback,
	gpointer             user_data
);

/**
 * gst_control_server_dispatch_finish:
 * @self: a #GstControlServer
 * @result: the result
 *
 * Returns: (transfer full) (nullable): the response line, or %NULL when
 *   the request was only notifications
 */
gchar *
gst_control_server_dispatch_finish(
	GstControlServer *self,
	GAsyncResult     *result
);

/**
 * gst_control_invocation_get_server:
 * @self: a #GstControlInvocation
 *
 * Returns: (transfer none) (nullable): the server, %NULL once it is gone
 */
GstControlServer *
gst_control_invocation_get_server(GstControlInvocation *self);

/**
 * gst_control_invocation_get_method:
 * @self: a #GstControlInvocation
 *
 * Returns: (transfer none): the method name
 */
const gchar *
gst_control_invocation_get_method(GstControlInvocation *self);

/**
 * gst_control_invocation_get_params:
 * @self: a #GstControlInvocation
 *
 * Returns: (transfer none): the parameters (an empty object when absent)
 */
JsonObject *
gst_control_invocation_get_params(GstControlInvocation *self);

/**
 * gst_control_invocation_get_answered:
 * @self: a #GstControlInvocation
 *
 * Returns: whether the call has been answered
 */
gboolean
gst_control_invocation_get_answered(GstControlInvocation *self);

/**
 * gst_control_invocation_return_value:
 * @self: a #GstControlInvocation
 * @result: (transfer full) (nullable): the result (%NULL: null)
 *
 * Answers the call with @result.
 */
void
gst_control_invocation_return_value(
	GstControlInvocation *self,
	JsonNode             *result
);

/**
 * gst_control_invocation_return_gerror:
 * @self: a #GstControlInvocation
 * @error: the error
 *
 * Answers the call with @error (see gst_control_error_to_code()).
 */
void
gst_control_invocation_return_gerror(
	GstControlInvocation *self,
	const GError         *error
);

/**
 * gst_control_invocation_return_error:
 * @self: a #GstControlInvocation
 * @code: the error
 * @format: a printf() format for the message
 * @...: the arguments
 *
 * Answers the call with an error.
 */
void
gst_control_invocation_return_error(
	GstControlInvocation *self,
	GstControlError       code,
	const gchar          *format,
	...
) G_GNUC_PRINTF(3, 4);

/**
 * gst_control_invocation_return_error_literal:
 * @self: a #GstControlInvocation
 * @code: the error
 * @message: the message
 *
 * Answers the call with an error.
 */
void
gst_control_invocation_return_error_literal(
	GstControlInvocation *self,
	GstControlError       code,
	const gchar          *message
);

G_END_DECLS

#endif /* GST_CONTROL_SERVER_H */
