/*
 * gst-mcp-tools-url.c - URL detection MCP tool
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Tool: list_detected_urls
 * Scans visible terminal screen for URLs using regex.
 * Independent of the urlclick module.
 */

#include "gst-mcp-tools.h"
#include "gst-mcp-module.h"

#include <mcp.h>
#include <glib.h>
#include <json-glib/json-glib.h>

#include "../../src/core/gst-terminal.h"
#include "../../src/core/gst-line.h"
#include "../../src/boxed/gst-glyph.h"
#include "../../src/module/gst-module-manager.h"
#include <string.h>
#include "../../src/util/gst-introspect.h"

/*
 * handle_list_detected_urls:
 *
 * Scans the visible terminal screen for URLs using a regex pattern.
 * Returns all found URLs with their row and column positions.
 * An optional regex parameter overrides the default URL pattern.
 */
static McpToolResult *
handle_list_detected_urls(
	McpServer   *server,
	const gchar *name,
	JsonObject  *arguments,
	gpointer     user_data
){
	gpointer term;
	const gchar *pattern;
	GError *error;
	JsonNode *node;

	(void)server;
	(void)name;
	(void)user_data;

	pattern = NULL;
	if (arguments != NULL && json_object_has_member(arguments, "regex"))
		pattern = json_object_get_string_member(arguments, "regex");
	term = gst_module_manager_get_terminal(gst_module_manager_get_default());
	if (term == NULL) {
		return gst_mcp_tool_result_from_json(NULL,
			g_error_new_literal(G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "Terminal not available"));
	}
	error = NULL;
	node = gst_introspect_urls(term, pattern, &error);
	return gst_mcp_tool_result_from_json(node, error);
}

/* ===== Tool Registration ===== */

void
gst_mcp_tools_url_register(McpServer *server, GstMcpModule *self)
{
	McpTool *tool;
	g_autoptr(JsonNode) schema = NULL;

	if (self->tool_list_detected_urls) {
		tool = mcp_tool_new("list_detected_urls",
			"Scan the visible terminal screen for URLs. "
			"Returns all detected URLs with their row and column positions. "
			"An optional regex parameter overrides the default URL pattern.");
		mcp_tool_set_read_only_hint(tool, TRUE);
		mcp_tool_set_open_world_hint(tool, FALSE);
		schema = json_from_string(
			"{\"type\":\"object\",\"properties\":{"
			"\"regex\":{\"type\":\"string\",\"description\":"
			"\"Custom URL regex (overrides default)\"}"
			"}}", NULL);
		mcp_tool_set_input_schema(tool, schema);
		mcp_server_add_tool(server, tool, handle_list_detected_urls, self, NULL);
		g_object_unref(tool);
	}
}
