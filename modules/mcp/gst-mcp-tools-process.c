/*
 * gst-mcp-tools-process.c - Process awareness MCP tools
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Tools: get_foreground_process, get_working_directory,
 *        is_shell_idle, get_pty_info
 *
 * Uses /proc filesystem to read process info from the PTY child.
 */

#include "gst-mcp-tools.h"
#include "gst-mcp-module.h"

#include <mcp.h>
#include <glib.h>
#include <json-glib/json-glib.h>
#include <unistd.h>
#include <sys/types.h>
#include <termios.h>

#include "../../src/core/gst-terminal.h"
#include "../../src/core/gst-pty.h"
#include "../../src/module/gst-module-manager.h"
#include "../../src/util/gst-introspect.h"

/* The PTY, or NULL. */
static gpointer
get_pty(void)
{
	return gst_module_manager_get_pty(gst_module_manager_get_default());
}

/* ===== get_foreground_process ===== */

/*
 * handle_get_foreground_process:
 *
 * Returns PID, command name, and full command line of the
 * foreground process in the terminal's PTY.
 */
static McpToolResult *
handle_get_foreground_process(
	McpServer   *server,
	const gchar *name,
	JsonObject  *arguments,
	gpointer     user_data
){
	GError *error;
	JsonNode *node;

	(void)server;
	(void)name;
	(void)arguments;
	(void)user_data;

	error = NULL;
	node = gst_introspect_foreground(get_pty(), &error);
	return gst_mcp_tool_result_from_json(node, error);
}

/* ===== get_working_directory ===== */

/*
 * handle_get_working_directory:
 *
 * Returns the current working directory of the foreground process
 * by reading /proc/<pid>/cwd symlink.
 */
static McpToolResult *
handle_get_working_directory(
	McpServer   *server,
	const gchar *name,
	JsonObject  *arguments,
	gpointer     user_data
){
	g_autoptr(JsonBuilder) builder = NULL;
	g_autofree gchar *cwd = NULL;
	g_autoptr(JsonNode) idle = NULL;
	GError *error;

	(void)server;
	(void)name;
	(void)arguments;
	(void)user_data;

	error = NULL;
	cwd = gst_introspect_foreground_cwd(get_pty(), &error);
	if (cwd == NULL)
		return gst_mcp_tool_result_from_json(NULL, error);
	idle = gst_introspect_idle(get_pty(), NULL);
	builder = json_builder_new();
	json_builder_begin_object(builder);
	json_builder_set_member_name(builder, "pid");
	json_builder_add_int_value(builder, idle != NULL
		? json_object_get_int_member(json_node_get_object(idle), "foreground_pid") : -1);
	json_builder_set_member_name(builder, "path");
	json_builder_add_string_value(builder, cwd);
	json_builder_end_object(builder);
	return gst_mcp_tool_result_from_json(json_builder_get_root(builder), NULL);
}

/* ===== is_shell_idle ===== */

/*
 * handle_is_shell_idle:
 *
 * Checks whether the shell is idle (at a prompt) by comparing
 * the foreground process group with the shell PID.
 */
static McpToolResult *
handle_is_shell_idle(
	McpServer   *server,
	const gchar *name,
	JsonObject  *arguments,
	gpointer     user_data
){
	GError *error;
	JsonNode *node;

	(void)server;
	(void)name;
	(void)arguments;
	(void)user_data;

	error = NULL;
	node = gst_introspect_idle(get_pty(), &error);
	return gst_mcp_tool_result_from_json(node, error);
}

/* ===== get_pty_info ===== */

/*
 * handle_get_pty_info:
 *
 * Returns PTY information: terminal dimensions, child PID,
 * running status, and PTY file descriptor.
 */
static McpToolResult *
handle_get_pty_info(
	McpServer   *server,
	const gchar *name,
	JsonObject  *arguments,
	gpointer     user_data
){
	GstModuleManager *mgr;

	(void)server;
	(void)name;
	(void)arguments;
	(void)user_data;

	mgr = gst_module_manager_get_default();
	if (gst_module_manager_get_terminal(mgr) == NULL || gst_module_manager_get_pty(mgr) == NULL) {
		return gst_mcp_tool_result_from_json(NULL, g_error_new_literal(G_IO_ERROR,
			G_IO_ERROR_NOT_FOUND, "Terminal or PTY not available"));
	}
	return gst_mcp_tool_result_from_json(gst_introspect_pty(
		gst_module_manager_get_terminal(mgr), gst_module_manager_get_pty(mgr)), NULL);
}

/* ===== Tool Registration ===== */

void
gst_mcp_tools_process_register(McpServer *server, GstMcpModule *self)
{
	McpTool *tool;
	g_autoptr(JsonNode) schema = NULL;

	schema = json_from_string("{\"type\":\"object\",\"properties\":{}}", NULL);

	if (self->tool_get_foreground_process) {
		tool = mcp_tool_new("get_foreground_process",
			"Get the PID, command name, and command line of the "
			"foreground process running in the terminal.");
		mcp_tool_set_read_only_hint(tool, TRUE);
		mcp_tool_set_open_world_hint(tool, FALSE);
		mcp_tool_set_input_schema(tool, schema);
		mcp_server_add_tool(server, tool, handle_get_foreground_process, self, NULL);
		g_object_unref(tool);
	}

	if (self->tool_get_working_directory) {
		tool = mcp_tool_new("get_working_directory",
			"Get the current working directory of the foreground "
			"process in the terminal.");
		mcp_tool_set_read_only_hint(tool, TRUE);
		mcp_tool_set_open_world_hint(tool, FALSE);
		mcp_tool_set_input_schema(tool, schema);
		mcp_server_add_tool(server, tool, handle_get_working_directory, self, NULL);
		g_object_unref(tool);
	}

	if (self->tool_is_shell_idle) {
		tool = mcp_tool_new("is_shell_idle",
			"Check whether the shell is idle (at a prompt) or "
			"a command is running. Compares the foreground process "
			"group with the shell PID.");
		mcp_tool_set_read_only_hint(tool, TRUE);
		mcp_tool_set_open_world_hint(tool, FALSE);
		mcp_tool_set_input_schema(tool, schema);
		mcp_server_add_tool(server, tool, handle_is_shell_idle, self, NULL);
		g_object_unref(tool);
	}

	if (self->tool_get_pty_info) {
		tool = mcp_tool_new("get_pty_info",
			"Get PTY information: terminal dimensions (cols, rows), "
			"child PID, and running status.");
		mcp_tool_set_read_only_hint(tool, TRUE);
		mcp_tool_set_open_world_hint(tool, FALSE);
		mcp_tool_set_input_schema(tool, schema);
		mcp_server_add_tool(server, tool, handle_get_pty_info, self, NULL);
		g_object_unref(tool);
	}
}
