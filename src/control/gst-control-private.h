/*
 * gst-control-private.h - Internals shared by the control server files
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef GST_CONTROL_PRIVATE_H
#define GST_CONTROL_PRIVATE_H

#include "gst-control-server.h"

G_BEGIN_DECLS

/* Registers the core terminal methods (instance.info, term.*, ...). */
G_GNUC_INTERNAL void
gst_control_methods_register(GstControlServer *server);

/* The last directory the shell reported with OSC 7, or NULL. */
G_GNUC_INTERNAL const gchar *
gst_control_server_get_osc7_cwd(GstControlServer *self);

/*
 * The command state OSC 133 reports: {shell_integration, running,
 * finished, last_exit, started_at, finished_at}.
 */
G_GNUC_INTERNAL JsonNode *
gst_control_server_command_state(GstControlServer *self);

/*
 * Whether the shell has sent any OSC 133 mark since the server started
 * (command.wait needs one).
 */
G_GNUC_INTERNAL gboolean
gst_control_server_has_shell_integration(GstControlServer *self);

/*
 * The number of commands that finished (OSC 133;D) since the server
 * started.
 */
G_GNUC_INTERNAL guint64
gst_control_server_get_n_finished(GstControlServer *self);

/*
 * Answers @invocation with the command state once a command finishes
 * after @since (gst_control_server_get_n_finished() before the wait), or
 * with TIMEOUT after @timeout_ms (0 waits forever). Takes a reference on
 * @invocation.
 */
G_GNUC_INTERNAL void
gst_control_server_add_command_waiter(
	GstControlServer     *self,
	GstControlInvocation *invocation,
	guint64               since,
	guint                 timeout_ms
);

/*
 * A JSON value for a YAML node (mappings, sequences and scalars; unquoted
 * scalars that read as booleans or numbers become those).
 */
G_GNUC_INTERNAL JsonNode *
gst_control_yaml_to_json(gpointer yaml_node);

G_END_DECLS

#endif /* GST_CONTROL_PRIVATE_H */
