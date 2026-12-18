/*
 * gst-introspect.c - Read a running terminal's state as JSON
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "gst-introspect.h"

#include <errno.h>
#include <gio/gio.h>
#include <string.h>
#include <sys/types.h>
#include <termios.h>
#include <unistd.h>

#include "../core/gst-terminal.h"
#include "../core/gst-pty.h"
#include "../core/gst-line.h"
#include "../boxed/gst-glyph.h"
#include "../boxed/gst-cursor.h"
#include "../rendering/gst-renderer.h"

/* ------------------------------------------------------------------ */
/* Screen                                                              */
/* ------------------------------------------------------------------ */

/* The cells of @line as JSON objects (inside an open array). */
static void
add_cells(
	JsonBuilder   *b,
	GstLine       *line,
	gint           cols
){
	gint x;

	for (x = 0; x < cols; x++) {
		const GstGlyph *g;
		gchar buf[8];

		g = gst_line_get_glyph_const(line, x);
		if (g == NULL)
			break;
		json_builder_begin_object(b);
		json_builder_set_member_name(b, "char");
		json_builder_add_string_value(b, gst_glyph_get_text(g, buf));
		json_builder_set_member_name(b, "fg");
		json_builder_add_int_value(b, g->fg);
		json_builder_set_member_name(b, "bg");
		json_builder_add_int_value(b, g->bg);
		json_builder_set_member_name(b, "bold");
		json_builder_add_boolean_value(b, gst_glyph_has_attr(g, GST_GLYPH_ATTR_BOLD));
		json_builder_set_member_name(b, "italic");
		json_builder_add_boolean_value(b, gst_glyph_has_attr(g, GST_GLYPH_ATTR_ITALIC));
		json_builder_set_member_name(b, "underline");
		json_builder_add_boolean_value(b,
			gst_glyph_has_attr(g, GST_GLYPH_ATTR_UNDERLINE));
		json_builder_set_member_name(b, "reverse");
		json_builder_add_boolean_value(b, gst_glyph_has_attr(g, GST_GLYPH_ATTR_REVERSE));
		json_builder_end_object(b);
	}
}

JsonNode *
gst_introspect_screen(
	gpointer terminal,
	gboolean attributes
){
	g_autoptr(JsonBuilder) b = NULL;
	GstTerminal *term;
	gint rows;
	gint cols;
	gint y;

	g_return_val_if_fail(GST_IS_TERMINAL(terminal), NULL);

	term = GST_TERMINAL(terminal);
	gst_terminal_get_size(term, &cols, &rows);

	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "rows");
	json_builder_add_int_value(b, rows);
	json_builder_set_member_name(b, "cols");
	json_builder_add_int_value(b, cols);
	json_builder_set_member_name(b, "lines");
	json_builder_begin_array(b);
	for (y = 0; y < rows; y++) {
		g_autofree gchar *text = NULL;
		GstLine *line;

		line = gst_terminal_get_line(term, y);
		if (line == NULL) {
			json_builder_add_string_value(b, "");
			continue;
		}
		text = gst_line_to_string(line);
		if (!attributes) {
			json_builder_add_string_value(b, text != NULL ? text : "");
			continue;
		}
		json_builder_begin_object(b);
		json_builder_set_member_name(b, "text");
		json_builder_add_string_value(b, text != NULL ? text : "");
		json_builder_set_member_name(b, "cells");
		json_builder_begin_array(b);
		add_cells(b, line, cols);
		json_builder_end_array(b);
		json_builder_end_object(b);
	}
	json_builder_end_array(b);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

gchar *
gst_introspect_screen_text(
	gpointer terminal,
	gboolean trim
){
	GstTerminal *term;
	GString *out;
	gint rows;
	gint cols;
	gint y;

	g_return_val_if_fail(GST_IS_TERMINAL(terminal), NULL);

	term = GST_TERMINAL(terminal);
	gst_terminal_get_size(term, &cols, &rows);
	out = g_string_new(NULL);
	for (y = 0; y < rows; y++) {
		g_autofree gchar *text = NULL;
		GstLine *line;

		line = gst_terminal_get_line(term, y);
		text = (line != NULL) ? gst_line_to_string(line) : g_strdup("");
		if (text == NULL)
			text = g_strdup("");
		if (trim)
			g_strchomp(text);
		g_string_append(out, text);
		g_string_append_c(out, '\n');
	}

	/* Trailing empty rows are the unused rest of the screen. */
	if (trim) {
		while (out->len > 0 && out->str[out->len - 1] == '\n')
			g_string_truncate(out, out->len - 1);
		if (out->len > 0)
			g_string_append_c(out, '\n');
	}
	return g_string_free(out, FALSE);
}

JsonNode *
gst_introspect_cursor(gpointer terminal)
{
	g_autoptr(JsonBuilder) b = NULL;
	GstTerminal *term;
	GstCursor *cursor;
	const GstGlyph *cell;
	const gchar *shape;
	gchar buf[8];

	g_return_val_if_fail(GST_IS_TERMINAL(terminal), NULL);

	term = GST_TERMINAL(terminal);
	cursor = gst_terminal_get_cursor(term);
	/* The cursor glyph holds drawing attributes, not the cell under it. */
	cell = gst_terminal_get_glyph(term, cursor->x, cursor->y);
	switch (cursor->shape) {
	case GST_CURSOR_SHAPE_UNDERLINE:
		shape = "underline";
		break;
	case GST_CURSOR_SHAPE_BAR:
		shape = "bar";
		break;
	case GST_CURSOR_SHAPE_BLOCK:
	default:
		shape = "block";
		break;
	}

	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "row");
	json_builder_add_int_value(b, cursor->y);
	json_builder_set_member_name(b, "col");
	json_builder_add_int_value(b, cursor->x);
	json_builder_set_member_name(b, "character");
	json_builder_add_string_value(b, cell != NULL ? gst_glyph_get_text(cell, buf) : "");
	json_builder_set_member_name(b, "visible");
	json_builder_add_boolean_value(b, gst_cursor_is_visible(cursor));
	json_builder_set_member_name(b, "shape");
	json_builder_add_string_value(b, shape);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

JsonNode *
gst_introspect_cell(
	gpointer   terminal,
	gint       row,
	gint       col,
	GError   **error
){
	g_autoptr(JsonBuilder) b = NULL;
	GstTerminal *term;
	const GstGlyph *g;
	gchar buf[8];
	gint rows;
	gint cols;

	g_return_val_if_fail(GST_IS_TERMINAL(terminal), NULL);

	term = GST_TERMINAL(terminal);
	gst_terminal_get_size(term, &cols, &rows);
	if (row < 0 || row >= rows || col < 0 || col >= cols) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"row %d, column %d is outside the %dx%d screen", row, col, cols, rows);
		return NULL;
	}
	g = gst_terminal_get_glyph(term, col, row);
	if (g == NULL) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
			"no glyph at row %d, column %d", row, col);
		return NULL;
	}

	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "row");
	json_builder_add_int_value(b, row);
	json_builder_set_member_name(b, "col");
	json_builder_add_int_value(b, col);
	json_builder_set_member_name(b, "character");
	json_builder_add_string_value(b, gst_glyph_get_text(g, buf));
	json_builder_set_member_name(b, "codepoint");
	json_builder_add_int_value(b, g->rune);
	json_builder_set_member_name(b, "fg");
	json_builder_add_int_value(b, g->fg);
	json_builder_set_member_name(b, "bg");
	json_builder_add_int_value(b, g->bg);
	json_builder_set_member_name(b, "bold");
	json_builder_add_boolean_value(b, gst_glyph_has_attr(g, GST_GLYPH_ATTR_BOLD));
	json_builder_set_member_name(b, "italic");
	json_builder_add_boolean_value(b, gst_glyph_has_attr(g, GST_GLYPH_ATTR_ITALIC));
	json_builder_set_member_name(b, "underline");
	json_builder_add_boolean_value(b, gst_glyph_has_attr(g, GST_GLYPH_ATTR_UNDERLINE));
	json_builder_set_member_name(b, "reverse");
	json_builder_add_boolean_value(b, gst_glyph_has_attr(g, GST_GLYPH_ATTR_REVERSE));
	json_builder_set_member_name(b, "struck");
	json_builder_add_boolean_value(b, gst_glyph_has_attr(g, GST_GLYPH_ATTR_STRUCK));
	json_builder_set_member_name(b, "invisible");
	json_builder_add_boolean_value(b, gst_glyph_has_attr(g, GST_GLYPH_ATTR_INVISIBLE));
	json_builder_set_member_name(b, "wide");
	json_builder_add_boolean_value(b, gst_glyph_is_wide(g));
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

void
gst_introspect_match_columns(
	gpointer  line_ptr,
	gint      start,
	gint      end,
	gint     *start_col,
	gint     *end_col
){
	const GstLine *line;
	gsize offset;
	gint col;

	line = (const GstLine *)line_ptr;
	offset = 0;
	*start_col = -1;
	*end_col = -1;
	for (col = 0; col < line->len; col++) {
		const GstGlyph *g;
		gchar buffer[8];
		gsize len;

		g = &line->glyphs[col];
		len = strlen(gst_glyph_get_text(g, buffer));
		if (len > 0 && offset < (gsize)end && offset + len > (gsize)start) {
			if (*start_col < 0)
				*start_col = col;
			*end_col = MIN(line->len, col + (gst_glyph_is_wide(g) ? 2 : 1));
		}
		offset += len;
		if (offset >= (gsize)end)
			break;
	}
}

JsonNode *
gst_introspect_urls(
	gpointer      terminal,
	const gchar  *pattern,
	GError      **error
){
	g_autoptr(JsonBuilder) b = NULL;
	g_autoptr(GRegex) regex = NULL;
	g_autoptr(GError) local = NULL;
	GstTerminal *term;
	gint rows;
	gint cols;
	gint y;
	gint count;

	g_return_val_if_fail(GST_IS_TERMINAL(terminal), NULL);

	regex = g_regex_new(pattern != NULL ? pattern : GST_INTROSPECT_URL_REGEX, 0, 0, &local);
	if (regex == NULL) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"invalid regex: %s", local->message);
		return NULL;
	}
	term = GST_TERMINAL(terminal);
	gst_terminal_get_size(term, &cols, &rows);

	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "urls");
	json_builder_begin_array(b);
	count = 0;
	for (y = 0; y < rows; y++) {
		g_autofree gchar *text = NULL;
		GMatchInfo *match_info;
		GstLine *line;

		line = gst_terminal_get_line(term, y);
		if (line == NULL)
			continue;
		text = gst_line_to_string(line);
		if (text == NULL || text[0] == '\0')
			continue;
		match_info = NULL;
		if (g_regex_match(regex, text, 0, &match_info)) {
			do {
				g_autofree gchar *url = NULL;
				gint start;
				gint end;
				gint start_col;
				gint end_col;

				url = g_match_info_fetch(match_info, 0);
				g_match_info_fetch_pos(match_info, 0, &start, &end);
				if (start < 0 || end <= start)
					continue;
				gst_introspect_match_columns(line, start, end, &start_col, &end_col);
				json_builder_begin_object(b);
				json_builder_set_member_name(b, "url");
				json_builder_add_string_value(b, url);
				json_builder_set_member_name(b, "row");
				json_builder_add_int_value(b, y);
				json_builder_set_member_name(b, "start_col");
				json_builder_add_int_value(b, start_col);
				json_builder_set_member_name(b, "end_col");
				json_builder_add_int_value(b, end_col);
				json_builder_end_object(b);
				count++;
			} while (g_match_info_next(match_info, NULL));
		}
		g_match_info_free(match_info);
	}
	json_builder_end_array(b);
	json_builder_set_member_name(b, "count");
	json_builder_add_int_value(b, count);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

/* ------------------------------------------------------------------ */
/* Processes                                                           */
/* ------------------------------------------------------------------ */

/*
 * running_pty:
 *
 * @pty as a running #GstPty, or NULL with @error set.
 */
static GstPty *
running_pty(
	gpointer   pty,
	GError   **error
){
	if (pty == NULL || !GST_IS_PTY(pty) || !gst_pty_is_running(GST_PTY(pty))) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
			"the PTY is not running");
		return NULL;
	}
	return GST_PTY(pty);
}

/* The foreground process group of @pty, or -1 with @error set. */
static pid_t
foreground_pid(
	GstPty   *pty,
	GError  **error
){
	pid_t fg;

	fg = tcgetpgrp(gst_pty_get_fd(pty));
	if (fg < 0) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
			"cannot read the foreground process group: %s", g_strerror(errno));
	}
	return fg;
}

JsonNode *
gst_introspect_foreground(
	gpointer   pty,
	GError   **error
){
	g_autoptr(JsonBuilder) b = NULL;
	g_autofree gchar *comm_path = NULL;
	g_autofree gchar *cmdline_path = NULL;
	g_autofree gchar *comm = NULL;
	g_autofree gchar *cmdline = NULL;
	gsize length;
	gsize i;
	GstPty *p;
	pid_t fg;

	p = running_pty(pty, error);
	if (p == NULL)
		return NULL;
	fg = foreground_pid(p, error);
	if (fg < 0)
		return NULL;

	/* /proc/PID/comm, and /proc/PID/cmdline with its NULs as spaces. */
	comm_path = g_strdup_printf("/proc/%d/comm", (int)fg);
	if (g_file_get_contents(comm_path, &comm, NULL, NULL))
		g_strchomp(comm);
	cmdline_path = g_strdup_printf("/proc/%d/cmdline", (int)fg);
	length = 0;
	if (g_file_get_contents(cmdline_path, &cmdline, &length, NULL)) {
		for (i = 0; i < length; i++) {
			if (cmdline[i] == '\0')
				cmdline[i] = ' ';
		}
		g_strchomp(cmdline);
	}

	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "pid");
	json_builder_add_int_value(b, fg);
	json_builder_set_member_name(b, "command");
	json_builder_add_string_value(b, comm != NULL ? comm : "unknown");
	json_builder_set_member_name(b, "cmdline");
	json_builder_add_string_value(b, cmdline != NULL ? cmdline : "");
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

gchar *
gst_introspect_foreground_cwd(
	gpointer   pty,
	GError   **error
){
	g_autofree gchar *link = NULL;
	gchar *cwd;
	GstPty *p;
	pid_t fg;

	p = running_pty(pty, error);
	if (p == NULL)
		return NULL;
	fg = foreground_pid(p, error);
	if (fg < 0)
		return NULL;
	link = g_strdup_printf("/proc/%d/cwd", (int)fg);
	cwd = g_file_read_link(link, NULL);
	if (cwd == NULL) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
			"cannot read the working directory of process %d", (int)fg);
	}
	return cwd;
}

JsonNode *
gst_introspect_idle(
	gpointer   pty,
	GError   **error
){
	g_autoptr(JsonBuilder) b = NULL;
	GstPty *p;
	pid_t shell;
	pid_t fg;

	p = running_pty(pty, error);
	if (p == NULL)
		return NULL;
	fg = foreground_pid(p, error);
	if (fg < 0)
		return NULL;
	shell = gst_pty_get_child_pid(p);

	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "idle");
	json_builder_add_boolean_value(b, fg == shell);
	json_builder_set_member_name(b, "shell_pid");
	json_builder_add_int_value(b, shell);
	json_builder_set_member_name(b, "foreground_pid");
	json_builder_add_int_value(b, fg);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

JsonNode *
gst_introspect_pty(
	gpointer terminal,
	gpointer pty
){
	g_autoptr(JsonBuilder) b = NULL;
	const gchar *slave;
	gint cols;
	gint rows;

	cols = 0;
	rows = 0;
	if (terminal != NULL && GST_IS_TERMINAL(terminal))
		gst_terminal_get_size(GST_TERMINAL(terminal), &cols, &rows);
	slave = (pty != NULL && GST_IS_PTY(pty)) ? gst_pty_get_slave_name(GST_PTY(pty)) : NULL;

	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "cols");
	json_builder_add_int_value(b, cols);
	json_builder_set_member_name(b, "rows");
	json_builder_add_int_value(b, rows);
	json_builder_set_member_name(b, "child_pid");
	json_builder_add_int_value(b, (pty != NULL && GST_IS_PTY(pty))
		? gst_pty_get_child_pid(GST_PTY(pty)) : -1);
	json_builder_set_member_name(b, "running");
	json_builder_add_boolean_value(b, pty != NULL && GST_IS_PTY(pty) &&
		gst_pty_is_running(GST_PTY(pty)));
	json_builder_set_member_name(b, "slave");
	if (slave != NULL)
		json_builder_add_string_value(b, slave);
	else
		json_builder_add_null_value(b);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

/* ------------------------------------------------------------------ */
/* PNG                                                                 */
/* ------------------------------------------------------------------ */

/* The CRC-32 (ISO 3309, as PNG uses it) of @data, continued from @crc. */
static guint32
png_crc(
	guint32        crc,
	const guint8  *data,
	gsize          len
){
	static guint32 table[256];
	static gsize table_ready = 0;
	gsize i;

	if (g_once_init_enter(&table_ready)) {
		guint32 n;

		for (n = 0; n < 256; n++) {
			guint32 c;
			gint k;

			c = n;
			for (k = 0; k < 8; k++)
				c = (c & 1) ? (0xedb88320u ^ (c >> 1)) : (c >> 1);
			table[n] = c;
		}
		g_once_init_leave(&table_ready, 1);
	}
	crc ^= 0xffffffffu;
	for (i = 0; i < len; i++)
		crc = table[(crc ^ data[i]) & 0xff] ^ (crc >> 8);
	return crc ^ 0xffffffffu;
}

static void
put_u32(
	GByteArray *out,
	guint32     v
){
	guint8 be[4];

	be[0] = (guint8)(v >> 24);
	be[1] = (guint8)(v >> 16);
	be[2] = (guint8)(v >> 8);
	be[3] = (guint8)v;
	g_byte_array_append(out, be, 4);
}

/* Appends one PNG chunk: length, type, data, CRC over type and data. */
static void
put_chunk(
	GByteArray    *out,
	const gchar   *type,
	const guint8  *data,
	gsize          len
){
	guint32 crc;

	put_u32(out, (guint32)len);
	g_byte_array_append(out, (const guint8 *)type, 4);
	if (len > 0)
		g_byte_array_append(out, data, (guint)len);
	crc = png_crc(0, (const guint8 *)type, 4);
	crc = png_crc(crc, data, len);
	put_u32(out, crc);
}

/* Deflates @raw into zlib format with GIO's compressor. */
static GBytes *
zlib_compress(
	const guint8  *raw,
	gsize          raw_len,
	GError       **error
){
	g_autoptr(GZlibCompressor) compressor = NULL;
	GByteArray *out;
	gsize in_pos;
	guint8 buffer[65536];

	compressor = g_zlib_compressor_new(G_ZLIB_COMPRESSOR_FORMAT_ZLIB, 1);
	out = g_byte_array_new();
	in_pos = 0;
	for (;;) {
		GConverterResult res;
		gsize read;
		gsize written;

		read = 0;
		written = 0;
		res = g_converter_convert(G_CONVERTER(compressor), raw + in_pos,
			raw_len - in_pos, buffer, sizeof(buffer), G_CONVERTER_INPUT_AT_END,
			&read, &written, error);
		if (res == G_CONVERTER_ERROR) {
			g_byte_array_unref(out);
			return NULL;
		}
		in_pos += read;
		g_byte_array_append(out, buffer, (guint)written);
		if (res == G_CONVERTER_FINISHED)
			break;
	}
	return g_byte_array_free_to_bytes(out);
}

GBytes *
gst_introspect_encode_png(
	const guint8  *rgba,
	gint           width,
	gint           height,
	gint           stride,
	GError       **error
){
	static const guint8 signature[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
	g_autoptr(GBytes) idat = NULL;
	GByteArray *out;
	guint8 *raw;
	guint8 ihdr[13];
	gsize row_len;
	gsize raw_len;
	gint y;

	g_return_val_if_fail(rgba != NULL, NULL);
	if (width <= 0 || height <= 0 || stride < width * 4) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"bad image size %dx%d (stride %d)", width, height, stride);
		return NULL;
	}

	/* 1. The scanlines, each led by filter type 0 (none). */
	row_len = (gsize)width * 4;
	raw_len = (row_len + 1) * (gsize)height;
	raw = (guint8 *)g_malloc(raw_len);
	for (y = 0; y < height; y++) {
		raw[(gsize)y * (row_len + 1)] = 0;
		memcpy(raw + (gsize)y * (row_len + 1) + 1, rgba + (gsize)y * (gsize)stride, row_len);
	}
	idat = zlib_compress(raw, raw_len, error);
	g_free(raw);
	if (idat == NULL)
		return NULL;

	/* 2. Signature, IHDR (8-bit RGBA), IDAT, IEND. */
	out = g_byte_array_new();
	g_byte_array_append(out, signature, sizeof(signature));
	ihdr[0] = (guint8)((guint32)width >> 24);
	ihdr[1] = (guint8)((guint32)width >> 16);
	ihdr[2] = (guint8)((guint32)width >> 8);
	ihdr[3] = (guint8)width;
	ihdr[4] = (guint8)((guint32)height >> 24);
	ihdr[5] = (guint8)((guint32)height >> 16);
	ihdr[6] = (guint8)((guint32)height >> 8);
	ihdr[7] = (guint8)height;
	ihdr[8] = 8;    /* bit depth */
	ihdr[9] = 6;    /* colour type: RGBA */
	ihdr[10] = 0;   /* deflate */
	ihdr[11] = 0;   /* adaptive filtering */
	ihdr[12] = 0;   /* no interlace */
	put_chunk(out, "IHDR", ihdr, sizeof(ihdr));
	put_chunk(out, "IDAT", (const guint8 *)g_bytes_get_data(idat, NULL),
		g_bytes_get_size(idat));
	put_chunk(out, "IEND", NULL, 0);
	return g_byte_array_free_to_bytes(out);
}

GBytes *
gst_introspect_screenshot_png(
	gpointer   renderer,
	gint      *out_width,
	gint      *out_height,
	GError   **error
){
	g_autoptr(GBytes) pixels = NULL;
	gint width;
	gint height;
	gint stride;

	if (renderer == NULL || !GST_IS_RENDERER(renderer)) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
			"no renderer (gst runs without a window)");
		return NULL;
	}
	width = 0;
	height = 0;
	stride = 0;
	pixels = gst_renderer_capture_screenshot(GST_RENDERER(renderer), &width, &height,
		&stride);
	if (pixels == NULL || width <= 0 || height <= 0) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
			"this backend cannot capture a screenshot");
		return NULL;
	}
	if (out_width != NULL)
		*out_width = width;
	if (out_height != NULL)
		*out_height = height;
	return gst_introspect_encode_png((const guint8 *)g_bytes_get_data(pixels, NULL),
		width, height, stride, error);
}
