/*
 * gst-introspect.h - Read a running terminal's state as JSON
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The control socket's methods and the mcp module's tools answer the same
 * questions (what is on the screen, where is the cursor, what runs in the
 * foreground, ...). These helpers build the answers once, as JSON, so the
 * two interfaces cannot drift apart. They read the objects they are given
 * and touch nothing else.
 *
 * Errors are #G_IO_ERROR: %G_IO_ERROR_NOT_FOUND for a missing object or
 * process, %G_IO_ERROR_INVALID_ARGUMENT for a bad position and
 * %G_IO_ERROR_NOT_SUPPORTED for something the backend cannot do.
 *
 * This header uses json-glib and is not part of <gst.h>.
 */

#ifndef GST_INTROSPECT_H
#define GST_INTROSPECT_H

#include <glib.h>
#include <json-glib/json-glib.h>

G_BEGIN_DECLS

/**
 * gst_introspect_screen:
 * @terminal: (type GstTerminal): the terminal
 * @attributes: include each line's cells with colours and attributes
 *
 * The visible screen: `{rows, cols, lines}`. Without @attributes each
 * line is a string; with it an object `{text, cells: [{char, fg, bg,
 * bold, italic, underline, reverse}]}`.
 *
 * Returns: (transfer full): the screen
 */
JsonNode *
gst_introspect_screen(
	gpointer terminal,
	gboolean attributes
);

/**
 * gst_introspect_screen_text:
 * @terminal: (type GstTerminal): the terminal
 * @trim: strip trailing spaces from each line and trailing empty lines
 *
 * The visible screen as plain text, one line per row.
 *
 * Returns: (transfer full): the text
 */
gchar *
gst_introspect_screen_text(
	gpointer terminal,
	gboolean trim
);

/**
 * gst_introspect_cursor:
 * @terminal: (type GstTerminal): the terminal
 *
 * The cursor: `{row, col, character, visible, shape}`.
 *
 * Returns: (transfer full): the cursor
 */
JsonNode *
gst_introspect_cursor(gpointer terminal);

/**
 * gst_introspect_cell:
 * @terminal: (type GstTerminal): the terminal
 * @row: a row, from 0
 * @col: a column, from 0
 * @error: return location for a #GError
 *
 * One cell: `{row, col, character, codepoint, fg, bg, bold, italic,
 * underline, reverse, struck, invisible, wide}`.
 *
 * Returns: (transfer full) (nullable): the cell, or %NULL with @error
 *   (%G_IO_ERROR_INVALID_ARGUMENT) outside the screen
 */
JsonNode *
gst_introspect_cell(
	gpointer   terminal,
	gint       row,
	gint       col,
	GError   **error
);

/**
 * GST_INTROSPECT_URL_REGEX:
 *
 * The URL pattern gst_introspect_urls() uses without one of its own.
 */
#define GST_INTROSPECT_URL_REGEX \
	"(https?|ftp|file)://[\\w\\-_.~:/?#\\[\\]@!$&'()*+,;=%]+"

/**
 * gst_introspect_match_columns:
 * @line_ptr: (type GstLine): a line
 * @start: a match's first byte in the line's UTF-8 text
 * @end: the byte after its last
 * @start_col: (out): the first cell of the match
 * @end_col: (out): the cell after its last (exclusive)
 *
 * Regex offsets are UTF-8 bytes, not cells: maps a match in
 * gst_line_to_string() text to the cells that hold it, both columns of a
 * wide character and whole clusters included. -1 when nothing matches.
 */
void
gst_introspect_match_columns(
	gpointer  line_ptr,
	gint      start,
	gint      end,
	gint     *start_col,
	gint     *end_col
);

/**
 * gst_introspect_urls:
 * @terminal: (type GstTerminal): the terminal
 * @pattern: (nullable): a regex; %NULL for %GST_INTROSPECT_URL_REGEX
 * @error: return location for a #GError
 *
 * The URLs on the visible screen: `{urls: [{url, row, start_col,
 * end_col}], count}`. Columns are cells (a wide character spans two),
 * `end_col` exclusive.
 *
 * Returns: (transfer full) (nullable): the URLs, or %NULL with @error
 *   (%G_IO_ERROR_INVALID_ARGUMENT) for a bad pattern
 */
JsonNode *
gst_introspect_urls(
	gpointer      terminal,
	const gchar  *pattern,
	GError      **error
);

/**
 * gst_introspect_foreground:
 * @pty: (type GstPty): the PTY
 * @error: return location for a #GError
 *
 * The foreground process of the PTY: `{pid, command, cmdline}` (from
 * /proc where it exists; `command` is "unknown" elsewhere).
 *
 * Returns: (transfer full) (nullable): the process, or %NULL with @error
 */
JsonNode *
gst_introspect_foreground(
	gpointer   pty,
	GError   **error
);

/**
 * gst_introspect_foreground_cwd:
 * @pty: (type GstPty): the PTY
 * @error: return location for a #GError
 *
 * The working directory of the foreground process (/proc/PID/cwd).
 *
 * Returns: (transfer full) (nullable): the directory, or %NULL with
 *   @error
 */
gchar *
gst_introspect_foreground_cwd(
	gpointer   pty,
	GError   **error
);

/**
 * gst_introspect_idle:
 * @pty: (type GstPty): the PTY
 * @error: return location for a #GError
 *
 * Whether the shell is idle: `{idle, shell_pid, foreground_pid}`. The
 * shell is idle when it is the PTY's foreground process group.
 *
 * Returns: (transfer full) (nullable): the state, or %NULL with @error
 */
JsonNode *
gst_introspect_idle(
	gpointer   pty,
	GError   **error
);

/**
 * gst_introspect_pty:
 * @terminal: (type GstTerminal) (nullable): the terminal
 * @pty: (type GstPty): the PTY
 *
 * PTY information: `{cols, rows, child_pid, running, slave}`.
 *
 * Returns: (transfer full): the information
 */
JsonNode *
gst_introspect_pty(
	gpointer terminal,
	gpointer pty
);

/**
 * gst_introspect_screenshot_png:
 * @renderer: (type GstRenderer): the renderer
 * @out_width: (out) (optional): the image width
 * @out_height: (out) (optional): the image height
 * @error: return location for a #GError
 *
 * Captures the window's pixels (gst_renderer_capture_screenshot()) and
 * encodes them as a PNG (deflate through GIO's #GZlibCompressor, so no
 * image library is needed).
 *
 * Returns: (transfer full) (nullable): the PNG file's bytes, or %NULL
 *   with @error (%G_IO_ERROR_NOT_SUPPORTED when the backend cannot
 *   capture)
 */
GBytes *
gst_introspect_screenshot_png(
	gpointer   renderer,
	gint      *out_width,
	gint      *out_height,
	GError   **error
);

/**
 * gst_introspect_encode_png:
 * @rgba: RGBA pixels, 8 bits per channel, row-major
 * @width: the width
 * @height: the height
 * @stride: bytes per row of @rgba
 * @error: return location for a #GError
 *
 * Encodes RGBA pixels as a PNG file.
 *
 * Returns: (transfer full) (nullable): the PNG bytes
 */
GBytes *
gst_introspect_encode_png(
	const guint8  *rgba,
	gint           width,
	gint           height,
	gint           stride,
	GError       **error
);

G_END_DECLS

#endif /* GST_INTROSPECT_H */
