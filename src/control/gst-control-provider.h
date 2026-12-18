/*
 * gst-control-provider.h - Modules that add control methods
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A module implementing #GstControlProvider registers extra methods with
 * the control server while it is active. The server asks every active
 * provider when it starts and again after modules.toggle (or any
 * gst_control_server_refresh_providers()); each refresh first removes
 * every provider's methods, so a deactivated module's methods disappear.
 * Name methods `<module>.<verb>`.
 */

#ifndef GST_CONTROL_PROVIDER_H
#define GST_CONTROL_PROVIDER_H

#include <glib-object.h>

#include "gst-control-server.h"

G_BEGIN_DECLS

#define GST_TYPE_CONTROL_PROVIDER (gst_control_provider_get_type())

G_DECLARE_INTERFACE(GstControlProvider, gst_control_provider, GST, CONTROL_PROVIDER,
	GObject)

/**
 * GstControlProviderInterface:
 * @parent_iface: the parent interface
 * @register_methods: add the provider's methods to @server
 *
 * Interface of a module offering control methods.
 */
struct _GstControlProviderInterface
{
	GTypeInterface parent_iface;

	void (*register_methods)(GstControlProvider *self, GstControlServer *server);

	/*< private >*/
	gpointer padding[4];
};

/**
 * gst_control_provider_register_methods:
 * @self: a #GstControlProvider
 * @server: the server to add the methods to
 *
 * Asks @self to register its methods with gst_control_server_add_method().
 * The server calls this; a provider without the vfunc registers nothing.
 */
void
gst_control_provider_register_methods(
	GstControlProvider *self,
	GstControlServer   *server
);

G_END_DECLS

#endif /* GST_CONTROL_PROVIDER_H */
