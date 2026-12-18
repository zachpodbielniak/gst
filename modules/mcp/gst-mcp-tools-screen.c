/*
 * gst-mcp-tools-screen.c - Screen reading MCP tools
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Tools: read_screen, read_scrollback, search_scrollback,
 *        get_cursor_position, get_cell_attributes
 */

#include "gst-mcp-tools.h"
#include "gst-mcp-module.h"

#include <mcp.h>
#include <glib.h>
#include <json-glib/json-glib.h>

#include "../../src/core/gst-terminal.h"
#include "../../src/core/gst-line.h"
#include "../../src/boxed/gst-glyph.h"
#include "../../src/boxed/gst-cursor.h"
#include "../../src/module/gst-module-manager.h"
#include "../../modules/scrollback/gst-scrollback-module.h"
#include "../../src/util/gst-introspect.h"

/* ===== Shared ===== */

/* The terminal, or NULL. */
static gpointer
get_terminal(void)
{
	return gst_module_manager_get_terminal(gst_module_manager_get_default());
}

/* ===== read_screen ===== */

/*
 * handle_read_screen:
 *
 * Reads the visible terminal screen content as text.
 * Optionally includes per-glyph attributes (bold, fg, bg, etc.)
 * when include_attributes is true.
 */
static McpToolResult *
handle_read_screen(
	McpServer   *server,
	const gchar *name,
	JsonObject  *arguments,
	gpointer     user_data
){
	gpointer term;
	gboolean include_attrs;

	(void)server;
	(void)name;
	(void)user_data;

	term = get_terminal();
	if (term == NULL) {
		return gst_mcp_tool_result_from_json(NULL,
			g_error_new_literal(G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "Terminal not available"));
	}
	include_attrs = FALSE;
	if (arguments != NULL && json_object_has_member(arguments, "include_attributes"))
		include_attrs = json_object_get_boolean_member(arguments, "include_attributes");
	return gst_mcp_tool_result_from_json(gst_introspect_screen(term, include_attrs), NULL);
}

/* ===== read_scrollback ===== */

/*
 * handle_read_scrollback:
 *
 * Reads lines from the scrollback buffer. Requires the scrollback
 * module to be loaded and active. Returns lines as text with an
 * offset and total count.
 */
static McpToolResult *
handle_read_scrollback(
	McpServer   *server,
	const gchar *name,
	JsonObject  *arguments,
	gpointer     user_data
){
	GstModule *sb_mod;
	gint offset;
	gint count;

	(void)server;
	(void)name;
	(void)user_data;

	sb_mod = gst_module_manager_get_module(gst_module_manager_get_default(), "scrollback");
	if (sb_mod == NULL || !gst_module_is_active(sb_mod)) {
		return gst_mcp_tool_result_from_json(NULL, g_error_new_literal(G_IO_ERROR,
			G_IO_ERROR_NOT_FOUND, "Scrollback module not loaded or not active"));
	}
	offset = 0;
	count = 100;
	if (arguments != NULL) {
		if (json_object_has_member(arguments, "offset"))
			offset = (gint)json_object_get_int_member(arguments, "offset");
		if (json_object_has_member(arguments, "count"))
			count = (gint)json_object_get_int_member(arguments, "count");
	}
	return gst_mcp_tool_result_from_json(
		gst_scrollback_module_read_json(GST_SCROLLBACK_MODULE(sb_mod), offset, count), NULL);
}

/* ===== search_scrollback ===== */

/*
 * handle_search_scrollback:
 *
 * Searches scrollback buffer lines with a regex pattern.
 * Returns matching lines with their indices and match positions.
 */
static McpToolResult *
handle_search_scrollback(
	McpServer   *server,
	const gchar *name,
	JsonObject  *arguments,
	gpointer     user_data
){
	GstModule *sb_mod;
	GError *error;
	JsonNode *node;
	gint max_results;

	(void)server;
	(void)name;
	(void)user_data;

	if (arguments == NULL || !json_object_has_member(arguments, "pattern")) {
		return gst_mcp_tool_result_from_json(NULL, g_error_new_literal(G_IO_ERROR,
			G_IO_ERROR_INVALID_ARGUMENT, "Missing required parameter: pattern"));
	}
	sb_mod = gst_module_manager_get_module(gst_module_manager_get_default(), "scrollback");
	if (sb_mod == NULL || !gst_module_is_active(sb_mod)) {
		return gst_mcp_tool_result_from_json(NULL, g_error_new_literal(G_IO_ERROR,
			G_IO_ERROR_NOT_FOUND, "Scrollback module not loaded or not active"));
	}
	max_results = 50;
	if (json_object_has_member(arguments, "max_results"))
		max_results = (gint)json_object_get_int_member(arguments, "max_results");
	error = NULL;
	node = gst_scrollback_module_search_json(GST_SCROLLBACK_MODULE(sb_mod),
		json_object_get_string_member(arguments, "pattern"), TRUE, max_results, &error);
	return gst_mcp_tool_result_from_json(node, error);
}

/* ===== get_cursor_position ===== */

/*
 * handle_get_cursor_position:
 *
 * Returns the cursor position (row, col), the character under the
 * cursor, visibility state, and cursor shape.
 */
static McpToolResult *
handle_get_cursor_position(
	McpServer   *server,
	const gchar *name,
	JsonObject  *arguments,
	gpointer     user_data
){
	gpointer term;

	(void)server;
	(void)name;
	(void)arguments;
	(void)user_data;

	term = get_terminal();
	if (term == NULL) {
		return gst_mcp_tool_result_from_json(NULL,
			g_error_new_literal(G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "Terminal not available"));
	}
	return gst_mcp_tool_result_from_json(gst_introspect_cursor(term), NULL);
}

/* ===== get_cell_attributes ===== */

/*
 * handle_get_cell_attributes:
 *
 * Returns detailed glyph attributes at a specific (row, col) position:
 * character, fg/bg color, bold, italic, underline, reverse, etc.
 */
static McpToolResult *
handle_get_cell_attributes(
	McpServer   *server,
	const gchar *name,
	JsonObject  *arguments,
	gpointer     user_data
){
	gpointer term;
	GError *error;
	JsonNode *node;

	(void)server;
	(void)name;
	(void)user_data;

	if (arguments == NULL || !json_object_has_member(arguments, "row") ||
	    !json_object_has_member(arguments, "col")) {
		return gst_mcp_tool_result_from_json(NULL, g_error_new_literal(G_IO_ERROR,
			G_IO_ERROR_INVALID_ARGUMENT, "Missing required parameters: row, col"));
	}
	term = get_terminal();
	if (term == NULL) {
		return gst_mcp_tool_result_from_json(NULL,
			g_error_new_literal(G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "Terminal not available"));
	}
	error = NULL;
	node = gst_introspect_cell(term, (gint)json_object_get_int_member(arguments, "row"),
		(gint)json_object_get_int_member(arguments, "col"), &error);
	return gst_mcp_tool_result_from_json(node, error);
}

/* ===== Tool Registration ===== */

void
gst_mcp_tools_screen_register(McpServer *server, GstMcpModule *self)
{
	McpTool *tool;
	g_autoptr(JsonNode) schema = NULL;

	if (self->tool_read_screen) {
		tool = mcp_tool_new("read_screen",
			"Read visible terminal screen content as text. "
			"Set include_attributes=true for per-cell color and style info.");
		mcp_tool_set_read_only_hint(tool, TRUE);
		mcp_tool_set_open_world_hint(tool, FALSE);
		schema = json_from_string(
			"{\"type\":\"object\",\"properties\":{"
			"\"include_attributes\":{\"type\":\"boolean\","
			"\"description\":\"Include per-cell fg/bg and style attributes\","
			"\"default\":false}"
			"}}", NULL);
		mcp_tool_set_input_schema(tool, schema);
		mcp_server_add_tool(server, tool, handle_read_screen, self, NULL);
		g_object_unref(tool);
	}

	if (self->tool_read_scrollback) {
		tool = mcp_tool_new("read_scrollback",
			"Read lines from the scrollback history buffer. "
			"Requires the scrollback module to be active.");
		mcp_tool_set_read_only_hint(tool, TRUE);
		mcp_tool_set_open_world_hint(tool, FALSE);
		schema = json_from_string(
			"{\"type\":\"object\",\"properties\":{"
			"\"offset\":{\"type\":\"integer\",\"description\":"
			"\"Line offset (0=most recent)\",\"default\":0},"
			"\"count\":{\"type\":\"integer\",\"description\":"
			"\"Number of lines to read (max 1000)\",\"default\":100}"
			"}}", NULL);
		mcp_tool_set_input_schema(tool, schema);
		mcp_server_add_tool(server, tool, handle_read_scrollback, self, NULL);
		g_object_unref(tool);
	}

	if (self->tool_search_scrollback) {
		tool = mcp_tool_new("search_scrollback",
			"Search scrollback buffer with a regex pattern. "
			"Requires the scrollback module to be active.");
		mcp_tool_set_read_only_hint(tool, TRUE);
		mcp_tool_set_open_world_hint(tool, FALSE);
		schema = json_from_string(
			"{\"type\":\"object\",\"required\":[\"pattern\"],\"properties\":{"
			"\"pattern\":{\"type\":\"string\",\"description\":"
			"\"Regex pattern to search for\"},"
			"\"max_results\":{\"type\":\"integer\",\"description\":"
			"\"Maximum matches to return (max 500)\",\"default\":50}"
			"}}", NULL);
		mcp_tool_set_input_schema(tool, schema);
		mcp_server_add_tool(server, tool, handle_search_scrollback, self, NULL);
		g_object_unref(tool);
	}

	if (self->tool_get_cursor_position) {
		tool = mcp_tool_new("get_cursor_position",
			"Get the current cursor position, character under cursor, "
			"visibility, and shape.");
		mcp_tool_set_read_only_hint(tool, TRUE);
		mcp_tool_set_open_world_hint(tool, FALSE);
		schema = json_from_string("{\"type\":\"object\",\"properties\":{}}", NULL);
		mcp_tool_set_input_schema(tool, schema);
		mcp_server_add_tool(server, tool, handle_get_cursor_position, self, NULL);
		g_object_unref(tool);
	}

	if (self->tool_get_cell_attributes) {
		tool = mcp_tool_new("get_cell_attributes",
			"Get detailed glyph attributes at a specific row and column: "
			"character, codepoint, fg/bg color, bold, italic, etc.");
		mcp_tool_set_read_only_hint(tool, TRUE);
		mcp_tool_set_open_world_hint(tool, FALSE);
		schema = json_from_string(
			"{\"type\":\"object\",\"required\":[\"row\",\"col\"],\"properties\":{"
			"\"row\":{\"type\":\"integer\",\"description\":\"Row (0-based)\"},"
			"\"col\":{\"type\":\"integer\",\"description\":\"Column (0-based)\"}"
			"}}", NULL);
		mcp_tool_set_input_schema(tool, schema);
		mcp_server_add_tool(server, tool, handle_get_cell_attributes, self, NULL);
		g_object_unref(tool);
	}
}
