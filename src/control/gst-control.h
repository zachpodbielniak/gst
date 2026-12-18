/*
 * gst-control.h - The control socket: server, providers and client
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Not part of <gst.h>: these headers use json-glib, which a
 * crispy-compiled C config does not have. Include <gst/control/gst-control.h>.
 * See docs/control.org.
 */

#ifndef GST_CONTROL_H
#define GST_CONTROL_H

#include "gst-control-server.h"
#include "gst-control-provider.h"
#include "gst-control-client.h"
#include "../util/gst-introspect.h"
#include "../util/gst-runtime-dir.h"

#endif /* GST_CONTROL_H */
