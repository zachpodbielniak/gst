/*
 * gst-scrollback-module.c - Scrollback buffer module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Ring buffer scrollback with keyboard navigation and overlay rendering.
 * Captures lines via the "line-scrolled-out" signal, stores them in a
 * ring buffer, and renders history using GstRenderOverlay when the
 * user scrolls back with Shift+Page_Up/Down.
 */

#include "gst-scrollback-module.h"
#include "gst-history.h"
#include "../../src/module/gst-module-manager.h"
#include "../../src/config/gst-config.h"
#include "../../src/core/gst-terminal.h"
#include "../../src/core/gst-line.h"
#include "../../src/boxed/gst-glyph.h"
#include "../../src/rendering/gst-render-context.h"
#include "../../src/control/gst-control-provider.h"

/* keysym values and modifier masks for scrollback navigation */
#include <X11/keysym.h>
#include <X11/X.h>
#include <string.h>

/**
 * SECTION:gst-scrollback-module
 * @title: GstScrollbackModule
 * @short_description: Scrollback buffer with keyboard navigation
 *
 * #GstScrollbackModule maintains a ring buffer of scrolled-out lines
 * and provides keyboard navigation (Shift+PgUp/PgDn/Home/End) to
 * view history. When scrolled back, the module renders the history
 * lines as an overlay on the terminal surface.
 */

/*
 * ScrollLine:
 * @glyphs: array of glyph data for the line
 * @cols: number of columns in this line
 *
 * A saved scrollback line. Stores a copy of the glyph data.
 */
typedef struct
{
	GstGlyph *glyphs;
	gint      cols;
	GstLine  *line;
} ScrollLine;

struct _GstScrollbackModule
{
	GstModule parent_instance;
	GstConfig *config;         /* owned configuration used for shortcut lookup */

	ScrollLine *lines;          /* ring buffer of saved lines */
	gint        capacity;       /* max lines (from config) */
	gint        count;          /* lines currently stored */
	gint        head;           /* write position in ring */
	gint        scroll_offset;  /* 0=live, >0=viewing history */
	gint        scroll_lines;   /* lines per mouse scroll step */
	gulong      sig_id;         /* signal handler ID for disconnection */
};

/* Forward declarations */
static void
gst_scrollback_module_input_init(GstInputHandlerInterface *iface);
static void
gst_scrollback_module_overlay_init(GstRenderOverlayInterface *iface);
static void
gst_scrollback_module_control_init(GstControlProviderInterface *iface);

G_DEFINE_TYPE_WITH_CODE(GstScrollbackModule, gst_scrollback_module,
	GST_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GST_TYPE_INPUT_HANDLER,
		gst_scrollback_module_input_init)
	G_IMPLEMENT_INTERFACE(GST_TYPE_RENDER_OVERLAY,
		gst_scrollback_module_overlay_init)
	G_IMPLEMENT_INTERFACE(GST_TYPE_CONTROL_PROVIDER,
		gst_scrollback_module_control_init))

/* ===== Internal helpers ===== */

/*
 * on_line_scrolled_out:
 *
 * Signal callback for "line-scrolled-out". Copies glyph data
 * from the scrolling-out line into the ring buffer.
 */
static void
on_line_scrolled_out(
	GstTerminal *term,
	GstLine     *line,
	gint         cols,
	gpointer     user_data
){
	GstScrollbackModule *self;
	ScrollLine *sl;

	self = GST_SCROLLBACK_MODULE(user_data);
	(void)term;
	if (self->lines == NULL || self->capacity <= 0)
		return;

	/* Get the slot at the write head */
	sl = &self->lines[self->head];

	/* Free previous data if slot was occupied */
	if (sl->line != NULL)
		gst_line_free(sl->line);

	/* Copy glyph data from the line */
	sl->line = gst_line_copy(line);
	sl->cols = MIN(cols, sl->line->len);
	sl->glyphs = sl->line->glyphs;

	/* Advance head in ring buffer */
	self->head = (self->head + 1) % self->capacity;
	if (self->count < self->capacity) {
		self->count++;
	}
	if (self->scroll_offset > 0)
		self->scroll_offset = MIN(self->count, self->scroll_offset + 1);
}

/*
 * mark_all_dirty:
 *
 * Marks all terminal lines as dirty to force a full redraw.
 */
static void
mark_all_dirty(void)
{
	GstModuleManager *mgr;
	GstTerminal *term;
	gint rows;
	gint y;

	mgr = gst_module_manager_get_default();
	term = (GstTerminal *)gst_module_manager_get_terminal(mgr);
	if (term == NULL) {
		return;
	}

	rows = gst_terminal_get_rows(term);
	for (y = 0; y < rows; y++) {
		gst_terminal_mark_dirty(term, y);
	}
}

/* ===== GstInputHandler interface ===== */

/*
 * scroll_by_action:
 *
 * Moves the history view as a scroll action asks: a page, three pages,
 * the top or back to the live screen. Nothing moves on the alternate
 * screen (full-screen programs have no history). Shared by the key
 * handler and the "run-action" signal (action.run on the control socket).
 *
 * Returns: %TRUE when @action is a scroll action this module ran
 */
static gboolean
scroll_by_action(
	GstScrollbackModule *self,
	GstAction            action
){
	GstModuleManager *mgr;
	GstTerminal *term;
	gint rows;
	gint offset;

	mgr = gst_module_manager_get_default();
	term = (GstTerminal *)gst_module_manager_get_terminal(mgr);
	if (term != NULL && gst_terminal_is_altscreen(term))
		return FALSE;
	rows = (term != NULL) ? gst_terminal_get_rows(term) : 24;
	offset = self->scroll_offset;

	switch (action) {
	case GST_ACTION_SCROLL_UP:
		offset += rows;
		break;
	case GST_ACTION_SCROLL_DOWN:
		offset -= rows;
		break;
	case GST_ACTION_SCROLL_UP_FAST:
		offset += rows * 3;
		break;
	case GST_ACTION_SCROLL_DOWN_FAST:
		offset -= rows * 3;
		break;
	case GST_ACTION_SCROLL_TOP:
		offset = self->count;
		break;
	case GST_ACTION_SCROLL_BOTTOM:
		offset = 0;
		break;
	default:
		return FALSE;
	}

	/* Clamps, and redraws when the view moved. */
	gst_scrollback_module_set_scroll_offset(self, offset);
	return TRUE;
}

/*
 * handle_key_event:
 *
 * Handles scrollback navigation keys:
 *  Shift+Page_Up:   scroll up by terminal rows
 *  Shift+Page_Down: scroll down by terminal rows
 *  Shift+Home:      scroll to top of history
 *  Shift+End:       scroll to live view
 */
static gboolean
gst_scrollback_module_handle_key_event(
	GstInputHandler *handler,
	guint            keyval,
	guint            base_keyval,
	guint            keycode,
	guint            state
){
	GstScrollbackModule *self;
	GstAction action;

	(void)keycode;

	self = GST_SCROLLBACK_MODULE(handler);
	/* Respect replacement YAML bindings and layout-specific shifted symbols. */
	action = gst_keybind_lookup_event(gst_config_get_keybinds(self->config),
		keyval, base_keyval, state);
	return scroll_by_action(self, action);
}

/*
 * handle_mouse_event:
 *
 * Handles mouse wheel scrollback navigation:
 *  Button4 (scroll up):   scroll up by scroll_lines
 *  Button5 (scroll down): scroll down by scroll_lines
 */
static gboolean
gst_scrollback_module_handle_mouse_event(
	GstInputHandler *handler,
	guint            button,
	guint            state,
	gint             col,
	gint             row
){
	GstScrollbackModule *self;
	GstTerminal *term;
	gint old_offset;

	(void)state;
	(void)col;
	(void)row;
	term = (GstTerminal *)gst_module_manager_get_terminal(gst_module_manager_get_default());
	if (term != NULL && gst_terminal_is_altscreen(term))
		return FALSE;

	self = GST_SCROLLBACK_MODULE(handler);
	old_offset = self->scroll_offset;

	switch (button) {
	case 4: /* scroll up */
		self->scroll_offset += self->scroll_lines;
		break;
	case 5: /* scroll down */
		self->scroll_offset -= self->scroll_lines;
		break;
	default:
		return FALSE;
	}

	/* Clamp scroll offset */
	if (self->scroll_offset < 0) {
		self->scroll_offset = 0;
	}
	if (self->scroll_offset > self->count) {
		self->scroll_offset = self->count;
	}

	/* If offset changed, trigger redraw */
	if (self->scroll_offset != old_offset) {
		mark_all_dirty();
	}

	return TRUE;
}

static void
gst_scrollback_module_input_init(GstInputHandlerInterface *iface)
{
	iface->handle_key_event_full = gst_scrollback_module_handle_key_event;
	iface->handle_mouse_event = gst_scrollback_module_handle_mouse_event;
}

/* ===== GstRenderOverlay interface ===== */

/*
 * render:
 *
 * When scroll_offset > 0, renders scrollback history lines
 * as an overlay. Draws stored glyph data using the font cache
 * and XftDraw from the render context.
 */
static void
gst_scrollback_module_render(
	GstRenderOverlay *overlay,
	gpointer          render_context,
	gint              width,
	gint              height
){
	GstScrollbackModule *self;
	GstRenderContext *ctx;
	GstModuleManager *mgr;
	GstTerminal *term;
	gint rows;
	gint cols;
	gint y;
	gchar indicator[64];
	gint ind_len;

	self = GST_SCROLLBACK_MODULE(overlay);

	if (self->scroll_offset <= 0) {
		return;
	}

	ctx = (GstRenderContext *)render_context;
	mgr = gst_module_manager_get_default();
	term = (GstTerminal *)gst_module_manager_get_terminal(mgr);
	if (term == NULL) {
		return;
	}

	gst_terminal_get_size(term, &cols, &rows);
	if (gst_terminal_is_altscreen(term))
		return;

	/* Clear the drawable with background color (index 257 = default bg) */
	gst_render_context_fill_rect(ctx, 0, 0, width, height, 257);

	/*
	 * The viewport is split into two regions:
	 *  - Top: scrollback history lines (rows 0 .. scroll_offset-1)
	 *  - Bottom: live terminal lines pushed down (rows scroll_offset .. rows-1)
	 *    These show live terminal rows 0 .. (rows - scroll_offset - 1).
	 */

	/* Render scrollback lines in the top region */
	for (y = 0; y < self->scroll_offset && y < rows; y++) {
		gint ring_idx;
		ScrollLine *sl;
		gint x;
		gint pixel_y;

		/*
		 * Map visible row y to ring buffer index.
		 * Row 0 = oldest visible, row (scroll_offset-1) = most recent.
		 */
		ring_idx = (self->head - self->scroll_offset + y + self->capacity)
			% self->capacity;

		sl = &self->lines[ring_idx];
		if (sl->glyphs == NULL) {
			continue;
		}

		pixel_y = ctx->borderpx + y * ctx->ch;

		/* Draw each glyph in the line */
		for (x = 0; x < sl->cols && x < cols; x++) {
			GstGlyph *g;
			gint pixel_x;

			g = &sl->glyphs[x];
			if (g->rune == 0) {
				continue;
			}

			if (g->attr & GST_GLYPH_ATTR_WDUMMY) {
				continue;
			}

			pixel_x = ctx->borderpx + x * ctx->cw;

			gst_render_context_draw_cell(ctx, sl->line, x,
				MIN(sl->cols, cols), pixel_x, pixel_y);
		}
	}

	/* Render live terminal lines in the bottom region */
	for (y = self->scroll_offset; y < rows; y++) {
		GstLine *line;
		gint term_row;
		gint x;
		gint pixel_y;

		term_row = y - self->scroll_offset;
		line = gst_terminal_get_line(term, term_row);
		if (line == NULL) {
			continue;
		}

		pixel_y = ctx->borderpx + y * ctx->ch;

		for (x = 0; x < cols; x++) {
			GstGlyph *g;
			gint pixel_x;

			g = gst_line_get_glyph(line, x);
			if (g == NULL || g->rune == 0) {
				continue;
			}

			if (g->attr & GST_GLYPH_ATTR_WDUMMY) {
				continue;
			}

			pixel_x = ctx->borderpx + x * ctx->cw;

			gst_render_context_draw_cell(ctx, line, x, cols,
				pixel_x, pixel_y);
		}
	}

	/* Draw scroll indicator at top-right */
	ind_len = g_snprintf(indicator, sizeof(indicator),
		"[%d/%d]", self->scroll_offset, self->count);
	if (ind_len > 0) {
		gint ind_x;
		gint ind_y;
		gint i;

		ind_x = width - ind_len * ctx->cw - ctx->borderpx;
		ind_y = ctx->borderpx;

		for (i = 0; i < ind_len; i++) {
			gst_render_context_draw_glyph(ctx,
				(GstRune)indicator[i], GST_FONT_STYLE_NORMAL,
				ind_x + i * ctx->cw, ind_y,
				256, 257, 0);
		}
	}
}

static void
gst_scrollback_module_overlay_init(GstRenderOverlayInterface *iface)
{
	iface->render = gst_scrollback_module_render;
}

/* ===== GstModule vfuncs ===== */

/* Publish typed callbacks through object data so optional consumers do not
 * depend on shared-object load order or global symbol visibility. */
static gint
history_count(gpointer self)
{
	return gst_scrollback_module_get_count((GstScrollbackModule *)self);
}

static gint
history_offset(gpointer self)
{
	return gst_scrollback_module_get_scroll_offset((GstScrollbackModule *)self);
}

static void
history_set_offset(gpointer self, gint offset)
{
	gst_scrollback_module_set_scroll_offset((GstScrollbackModule *)self, offset);
}

static const GstLine *
history_line(gpointer data, gint index)
{
	GstScrollbackModule *self = (GstScrollbackModule *)data;

	if (index < 0 || index >= self->count)
		return NULL;
	return self->lines[(self->head - 1 - index + self->capacity)
		% self->capacity].line;
}

static const GstHistoryApi history_api = {
	history_count, history_offset, history_set_offset, history_line
};

static const gchar *
gst_scrollback_module_get_name(GstModule *module)
{
	(void)module;
	return "scrollback";
}

static const gchar *
gst_scrollback_module_get_description(GstModule *module)
{
	(void)module;
	return "Scrollback buffer with keyboard navigation";
}

/*
 * activate:
 *
 * Allocates the ring buffer and connects to the terminal's
 * "line-scrolled-out" signal.
 */
static gboolean
gst_scrollback_module_activate(GstModule *module)
{
	GstScrollbackModule *self;
	GstModuleManager *mgr;
	GstTerminal *term;

	self = GST_SCROLLBACK_MODULE(module);

	/* Allocate ring buffer */
	self->lines = g_new0(ScrollLine, (gsize)self->capacity);
	self->count = 0;
	self->head = 0;
	self->scroll_offset = 0;

	/* Connect to terminal's line-scrolled-out signal */
	g_object_set_data(G_OBJECT(self), "gst-history-api", (gpointer)&history_api);
	mgr = gst_module_manager_get_default();
	term = (GstTerminal *)gst_module_manager_get_terminal(mgr);
	if (term != NULL) {
		self->sig_id = g_signal_connect_object(term, "line-scrolled-out",
			G_CALLBACK(on_line_scrolled_out), self, 0);
	}

	g_debug("scrollback: activated (capacity=%d)", self->capacity);
	return TRUE;
}

/*
 * deactivate:
 *
 * Disconnects from the signal and frees the ring buffer.
 */
static void
gst_scrollback_module_deactivate(GstModule *module)
{
	GstScrollbackModule *self;
	GstModuleManager *mgr;
	GstTerminal *term;
	gint i;

	self = GST_SCROLLBACK_MODULE(module);

	/* Disconnect signal */
	g_object_set_data(G_OBJECT(self), "gst-history-api", NULL);
	if (self->sig_id != 0) {
		mgr = gst_module_manager_get_default();
		term = (GstTerminal *)gst_module_manager_get_terminal(mgr);
		if (term != NULL) {
			g_signal_handler_disconnect(term, self->sig_id);
		}
		self->sig_id = 0;
	}

	/* Free ring buffer */
	if (self->lines != NULL) {
		for (i = 0; i < self->capacity; i++) {
			if (self->lines[i].line != NULL)
				gst_line_free(self->lines[i].line);
		}
		g_free(self->lines);
		self->lines = NULL;
	}

	self->count = 0;
	self->head = 0;
	self->scroll_offset = 0;

	g_debug("scrollback: deactivated");
}

/*
 * configure:
 *
 * Reads scrollback configuration from the config struct:
 *  - lines: ring buffer capacity
 *  - mouse_scroll_lines: lines per mouse scroll step
 */
static void
gst_scrollback_module_configure(GstModule *module, gpointer config)
{
	GstScrollbackModule *self;
	GstConfig *cfg;

	self = GST_SCROLLBACK_MODULE(module);
	cfg = (GstConfig *)config;
	g_set_object(&self->config, cfg);

	/* Capacity changes take effect at the next activation, never while an
	 * allocation of a different size is still in use. */
	if (self->lines == NULL)
		self->capacity = CLAMP(cfg->modules.scrollback.lines, 1, 1000000);
	self->scroll_lines = CLAMP(cfg->modules.scrollback.mouse_scroll_lines, 1, 1000000);

	g_debug("scrollback: configured (capacity=%d, scroll_lines=%d)",
		self->capacity, self->scroll_lines);
}

/* ===== GObject lifecycle ===== */

static void
gst_scrollback_module_dispose(GObject *object)
{
	GstScrollbackModule *self;

	self = GST_SCROLLBACK_MODULE(object);
	/* Withdraw the optional API before releasing any borrowed line data. */
	gst_scrollback_module_deactivate(GST_MODULE(self));
	g_clear_object(&self->config);

	G_OBJECT_CLASS(gst_scrollback_module_parent_class)->dispose(object);
}

/* The class handler of ::run-action. */
static gboolean
on_run_action(
	GstScrollbackModule *self,
	gint                 action
){
	return scroll_by_action(self, (GstAction)action);
}

static void
gst_scrollback_module_class_init(GstScrollbackModuleClass *klass)
{
	GObjectClass *object_class;
	GstModuleClass *module_class;

	object_class = G_OBJECT_CLASS(klass);
	object_class->dispose = gst_scrollback_module_dispose;

	module_class = GST_MODULE_CLASS(klass);
	module_class->get_name = gst_scrollback_module_get_name;
	module_class->get_description = gst_scrollback_module_get_description;
	module_class->activate = gst_scrollback_module_activate;
	module_class->deactivate = gst_scrollback_module_deactivate;
	module_class->configure = gst_scrollback_module_configure;

	/**
	 * GstScrollbackModule::run-action:
	 * @self: the module
	 * @action: a #GstAction (one of the scroll actions)
	 *
	 * Runs a scroll action as its key binding would. The module manager
	 * emits it for gst_module_manager_execute_action() (action.run).
	 *
	 * Returns: %TRUE when the view moved or the action was a no-op scroll
	 */
	g_signal_new_class_handler("run-action", G_TYPE_FROM_CLASS(klass),
		G_SIGNAL_RUN_LAST | G_SIGNAL_ACTION, G_CALLBACK(on_run_action),
		NULL, NULL, NULL, G_TYPE_BOOLEAN, 1, G_TYPE_INT);
}

static void
gst_scrollback_module_init(GstScrollbackModule *self)
{
	self->config = g_object_ref(gst_config_get_default());
	self->lines = NULL;
	self->capacity = 10000;
	self->count = 0;
	self->head = 0;
	self->scroll_offset = 0;
	self->scroll_lines = 3;
	self->sig_id = 0;
}

/* ===== Public accessors for other modules ===== */

/**
 * gst_scrollback_module_get_count:
 * @self: A #GstScrollbackModule
 *
 * Gets the total number of stored scrollback lines.
 *
 * Returns: the number of stored lines
 */
gint
gst_scrollback_module_get_count(GstScrollbackModule *self)
{
	g_return_val_if_fail(GST_IS_SCROLLBACK_MODULE(self), 0);

	return self->count;
}

/**
 * gst_scrollback_module_get_scroll_offset:
 * @self: A #GstScrollbackModule
 *
 * Gets the current scroll offset.
 *
 * Returns: the current scroll offset
 */
gint
gst_scrollback_module_get_scroll_offset(GstScrollbackModule *self)
{
	g_return_val_if_fail(GST_IS_SCROLLBACK_MODULE(self), 0);

	return self->scroll_offset;
}

/**
 * gst_scrollback_module_set_scroll_offset:
 * @self: A #GstScrollbackModule
 * @offset: new scroll offset (clamped to [0, count])
 *
 * Sets the scroll position. Triggers a redraw if changed.
 */
void
gst_scrollback_module_set_scroll_offset(
	GstScrollbackModule *self,
	gint                 offset
){
	gint old_offset;

	g_return_if_fail(GST_IS_SCROLLBACK_MODULE(self));

	old_offset = self->scroll_offset;

	self->scroll_offset = offset;
	if (self->scroll_offset < 0)
	{
		self->scroll_offset = 0;
	}
	if (self->scroll_offset > self->count)
	{
		self->scroll_offset = self->count;
	}

	if (self->scroll_offset != old_offset)
	{
		mark_all_dirty();
	}
}

/**
 * gst_scrollback_module_get_line_glyphs:
 * @self: A #GstScrollbackModule
 * @index: line index (0 = most recent, positive = older)
 * @cols_out: (out): number of columns in the returned line
 *
 * Gets the glyph data for a scrollback line.
 *
 * Returns: (transfer none) (nullable): the glyph array, or %NULL
 */
const GstGlyph *
gst_scrollback_module_get_line_glyphs(
	GstScrollbackModule *self,
	gint                 index,
	gint                *cols_out
){
	gint ring_idx;

	g_return_val_if_fail(GST_IS_SCROLLBACK_MODULE(self), NULL);
	g_return_val_if_fail(cols_out != NULL, NULL);

	if (index < 0 || index >= self->count)
	{
		*cols_out = 0;
		return NULL;
	}

	/*
	 * Index 0 = most recent line = head - 1 in ring.
	 * Index N = N lines back from most recent.
	 */
	ring_idx = (self->head - 1 - index + self->capacity) % self->capacity;

	if (self->lines[ring_idx].glyphs == NULL)
	{
		*cols_out = 0;
		return NULL;
	}

	*cols_out = self->lines[ring_idx].cols;
	return self->lines[ring_idx].glyphs;
}

/* ===== JSON views (control socket and mcp) ===== */

/*
 * line_text:
 *
 * The UTF-8 text of history line @index (wide characters' spacer cells
 * skipped, trailing blanks trimmed), or NULL when there is no such line.
 */
static gchar *
line_text(
	GstScrollbackModule *self,
	gint                 index
){
	const GstGlyph *glyphs;
	GString *text;
	gint ncols;
	gint x;

	glyphs = gst_scrollback_module_get_line_glyphs(self, index, &ncols);
	if (glyphs == NULL)
		return NULL;
	text = g_string_new(NULL);
	for (x = 0; x < ncols; x++) {
		gchar buf[8];

		if (gst_glyph_is_dummy(&glyphs[x]))
			continue;
		g_string_append(text, gst_glyph_get_text(&glyphs[x], buf));
	}

	/* History rows are padded to the screen width: drop the padding. */
	while (text->len > 0 && text->str[text->len - 1] == ' ')
		g_string_truncate(text, text->len - 1);
	return g_string_free(text, FALSE);
}

/**
 * gst_scrollback_module_read_json:
 * @self: A #GstScrollbackModule
 * @offset: the first line, 0 = the most recent
 * @count: how many lines (1 to 1000)
 *
 * History lines as JSON: `{total_lines, offset, count, lines}`, newest
 * first. @offset and @count are clamped to the history.
 *
 * Returns: (transfer full): the lines
 */
JsonNode *
gst_scrollback_module_read_json(
	GstScrollbackModule *self,
	gint                 offset,
	gint                 count
){
	g_autoptr(JsonBuilder) b = NULL;
	gint total;
	gint i;

	g_return_val_if_fail(GST_IS_SCROLLBACK_MODULE(self), NULL);

	total = self->count;
	offset = CLAMP(offset, 0, total);
	count = CLAMP(count, 1, 1000);
	if (offset + count > total)
		count = total - offset;

	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "total_lines");
	json_builder_add_int_value(b, total);
	json_builder_set_member_name(b, "offset");
	json_builder_add_int_value(b, offset);
	json_builder_set_member_name(b, "count");
	json_builder_add_int_value(b, count);
	json_builder_set_member_name(b, "lines");
	json_builder_begin_array(b);
	for (i = 0; i < count; i++) {
		g_autofree gchar *text = NULL;

		text = line_text(self, offset + i);
		json_builder_add_string_value(b, text != NULL ? text : "");
	}
	json_builder_end_array(b);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

/**
 * gst_scrollback_module_search_json:
 * @self: A #GstScrollbackModule
 * @pattern: a regular expression
 * @caseless: match case-insensitively
 * @max_results: the most matches to return (1 to 500)
 * @error: return location for a #GError
 *
 * Searches the history, newest line first: `{pattern, total_lines,
 * matches: [{line_index, text, match_start, match_end}], match_count}`.
 * Match positions are byte offsets into `text`.
 *
 * Returns: (transfer full) (nullable): the matches, or %NULL with @error
 *   (%G_IO_ERROR_INVALID_ARGUMENT) for a bad pattern
 */
JsonNode *
gst_scrollback_module_search_json(
	GstScrollbackModule  *self,
	const gchar          *pattern,
	gboolean              caseless,
	gint                  max_results,
	GError              **error
){
	g_autoptr(JsonBuilder) b = NULL;
	g_autoptr(GRegex) regex = NULL;
	g_autoptr(GError) local = NULL;
	gint found;
	gint i;

	g_return_val_if_fail(GST_IS_SCROLLBACK_MODULE(self), NULL);
	g_return_val_if_fail(pattern != NULL, NULL);

	regex = g_regex_new(pattern, caseless ? G_REGEX_CASELESS : 0, 0, &local);
	if (regex == NULL) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"invalid regex: %s", local->message);
		return NULL;
	}
	max_results = CLAMP(max_results, 1, 500);

	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "pattern");
	json_builder_add_string_value(b, pattern);
	json_builder_set_member_name(b, "total_lines");
	json_builder_add_int_value(b, self->count);
	json_builder_set_member_name(b, "matches");
	json_builder_begin_array(b);
	found = 0;
	for (i = 0; i < self->count && found < max_results; i++) {
		g_autofree gchar *text = NULL;
		GMatchInfo *match_info;

		text = line_text(self, i);
		if (text == NULL)
			continue;
		match_info = NULL;
		if (g_regex_match(regex, text, 0, &match_info)) {
			gint start;
			gint end;

			g_match_info_fetch_pos(match_info, 0, &start, &end);
			json_builder_begin_object(b);
			json_builder_set_member_name(b, "line_index");
			json_builder_add_int_value(b, i);
			json_builder_set_member_name(b, "text");
			json_builder_add_string_value(b, text);
			json_builder_set_member_name(b, "match_start");
			json_builder_add_int_value(b, start);
			json_builder_set_member_name(b, "match_end");
			json_builder_add_int_value(b, end);
			json_builder_end_object(b);
			found++;
		}
		g_match_info_free(match_info);
	}
	json_builder_end_array(b);
	json_builder_set_member_name(b, "match_count");
	json_builder_add_int_value(b, found);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

/* ===== Control methods: scrollback.read, .search, .scroll ===== */

/* An integer parameter, or @fallback when absent. */
static gboolean
param_int(
	JsonObject  *params,
	const gchar *name,
	gint        *out,
	gint         fallback
){
	JsonNode *node;

	*out = fallback;
	if (!json_object_has_member(params, name))
		return TRUE;
	node = json_object_get_member(params, name);
	if (JSON_NODE_HOLDS_NULL(node))
		return TRUE;
	if (!JSON_NODE_HOLDS_VALUE(node) || (json_node_get_value_type(node) != G_TYPE_INT64 &&
	    json_node_get_value_type(node) != G_TYPE_DOUBLE))
		return FALSE;
	*out = (gint)json_node_get_int(node);
	return TRUE;
}

/* {offset, total_lines}: where the view is now. */
static JsonNode *
view_node(GstScrollbackModule *self)
{
	g_autoptr(JsonBuilder) b = NULL;

	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "offset");
	json_builder_add_int_value(b, self->scroll_offset);
	json_builder_set_member_name(b, "total_lines");
	json_builder_add_int_value(b, self->count);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

static void
m_scrollback_read(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	GstScrollbackModule *self;
	JsonObject *params;
	gint offset;
	gint count;

	(void)server;
	self = GST_SCROLLBACK_MODULE(data);
	params = gst_control_invocation_get_params(inv);
	if (!param_int(params, "offset", &offset, 0) ||
	    !param_int(params, "count", &count, 100)) {
		gst_control_invocation_return_error_literal(inv,
			GST_CONTROL_ERROR_INVALID_PARAMS, "'offset' and 'count' must be integers");
		return;
	}
	gst_control_invocation_return_value(inv,
		gst_scrollback_module_read_json(self, offset, count));
}

static void
m_scrollback_search(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	GstScrollbackModule *self;
	JsonObject *params;
	JsonNode *result;
	GError *error;
	const gchar *pattern;
	gboolean caseless;
	gint limit;

	(void)server;
	self = GST_SCROLLBACK_MODULE(data);
	params = gst_control_invocation_get_params(inv);
	error = NULL;
	pattern = json_object_get_string_member_with_default(params, "pattern", NULL);
	if (pattern == NULL || *pattern == '\0') {
		gst_control_invocation_return_error_literal(inv,
			GST_CONTROL_ERROR_INVALID_PARAMS, "missing 'pattern'");
		return;
	}
	if (!param_int(params, "limit", &limit, 50)) {
		gst_control_invocation_return_error_literal(inv,
			GST_CONTROL_ERROR_INVALID_PARAMS, "'limit' must be an integer");
		return;
	}
	caseless = json_object_get_boolean_member_with_default(params, "ignore_case", TRUE);
	result = gst_scrollback_module_search_json(self, pattern, caseless, limit, &error);
	if (result == NULL) {
		gst_control_invocation_return_gerror(inv, error);
		g_error_free(error);
		return;
	}
	gst_control_invocation_return_value(inv, result);
}

static void
m_scrollback_scroll(
	GstControlServer     *server,
	GstControlInvocation *inv,
	gpointer              data
){
	GstScrollbackModule *self;
	JsonObject *params;
	const gchar *to;
	gint lines;

	(void)server;
	self = GST_SCROLLBACK_MODULE(data);
	params = gst_control_invocation_get_params(inv);
	to = json_object_get_string_member_with_default(params, "to", NULL);

	/* to: top / bottom (live); lines: +N older, -N newer. */
	if (to != NULL) {
		if (g_strcmp0(to, "top") == 0)
			gst_scrollback_module_set_scroll_offset(self, self->count);
		else if (g_strcmp0(to, "bottom") == 0 || g_strcmp0(to, "live") == 0)
			gst_scrollback_module_set_scroll_offset(self, 0);
		else {
			gst_control_invocation_return_error(inv, GST_CONTROL_ERROR_INVALID_PARAMS,
				"'to' must be top or bottom, not '%s'", to);
			return;
		}
	} else if (param_int(params, "lines", &lines, 0)) {
		gst_scrollback_module_set_scroll_offset(self, self->scroll_offset + lines);
	} else {
		gst_control_invocation_return_error_literal(inv,
			GST_CONTROL_ERROR_INVALID_PARAMS, "'lines' must be an integer");
		return;
	}
	gst_control_invocation_return_value(inv, view_node(self));
}

static void
gst_scrollback_module_register_methods(
	GstControlProvider *provider,
	GstControlServer   *server
){
	gst_control_server_add_method(server, "scrollback.read",
		"History lines, newest first", "{offset?: int (0), count?: int (100, max 1000)}",
		m_scrollback_read, provider, NULL);
	gst_control_server_add_method(server, "scrollback.search",
		"Regex search through the history, newest first",
		"{pattern: string, limit?: int (50), ignore_case?: bool (true)}",
		m_scrollback_search, provider, NULL);
	gst_control_server_add_method(server, "scrollback.scroll",
		"Move the history view; answers {offset, total_lines}",
		"{to?: top|bottom, lines?: int (+older, -newer)}",
		m_scrollback_scroll, provider, NULL);
}

static void
gst_scrollback_module_control_init(GstControlProviderInterface *iface)
{
	iface->register_methods = gst_scrollback_module_register_methods;
}

G_MODULE_EXPORT GType
gst_module_register(void)
{
	return GST_TYPE_SCROLLBACK_MODULE;
}
