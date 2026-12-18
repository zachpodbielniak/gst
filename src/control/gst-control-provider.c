/*
 * gst-control-provider.c - Modules that add control methods
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "gst-control-provider.h"

G_DEFINE_INTERFACE(GstControlProvider, gst_control_provider, G_TYPE_OBJECT)

static void
gst_control_provider_default_init(GstControlProviderInterface *iface)
{
	(void)iface;
}

void
gst_control_provider_register_methods(
	GstControlProvider *self,
	GstControlServer   *server
){
	GstControlProviderInterface *iface;

	g_return_if_fail(GST_IS_CONTROL_PROVIDER(self));
	g_return_if_fail(GST_IS_CONTROL_SERVER(server));

	iface = GST_CONTROL_PROVIDER_GET_IFACE(self);
	if (iface->register_methods != NULL)
		iface->register_methods(self, server);
}
