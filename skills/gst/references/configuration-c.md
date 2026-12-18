# C configuration

`~/.config/gst/config.c` (or `--c-config PATH`; also `/etc/gst/config.c`, `/usr/share/gst/config.c`) is compiled with crispy into a cached `.so` at start and its `gst_config_init()` runs after the YAML, so it wins. `gst --generate-c-config` prints a template; `gst --recompile` compiles it and exits (nonzero on errors, without starting a terminal); `--no-c-config` skips it. Full reference: `docs/c-config.org`.

## Shape

```c
#include <gst/gst.h>

G_MODULE_EXPORT gboolean
gst_config_init(void)
{
	GstConfig *config;

	config = gst_config_get_default();
	gst_config_set_font_primary(config, "JetBrains Mono:pixelsize=14");
	gst_config_set_cursor_shape(config, GST_CURSOR_SHAPE_BAR);

	/* The control socket: gstctl -i main */
	gst_config_set_control_name(config, "main");

	/* Modules: plain struct fields. */
	config->modules.scrollback.lines = 20000;
	config->modules.shell_integration.enabled = TRUE;
	GST_CONFIG_SET_STRING(config->modules.urlclick.opener, "xdg-open");

	/* Bindings: clear first to replace the defaults. */
	gst_config_clear_keybinds(config);
	gst_config_add_keybind(config, "Ctrl+Shift+c", "clipboard_copy");
	gst_config_add_keybind(config, "Ctrl+Shift+v", "clipboard_paste");
	return TRUE;
}
```

Start from [../templates/config.c.template](../templates/config.c.template).

## Setters (selection)

| Area | Calls |
|---|---|
| Terminal | `gst_config_set_shell`, `_set_term_name`, `_set_tabspaces`, `_set_editor` |
| Window | `_set_title`, `_set_cols`, `_set_rows`, `_set_border_px` |
| Font | `_set_font_primary`, `_set_font_fallbacks` |
| Colors | `_set_fg_index`, `_set_bg_index`, `_set_fg_hex`, `_set_bg_hex`, `_set_cursor_fg_hex`, `_set_cursor_bg_hex`, `_set_palette_hex(config, strv, n)` |
| Cursor | `_set_cursor_shape(GST_CURSOR_SHAPE_*)`, `_set_cursor_blink`, `_set_blink_rate` |
| Selection, draw | `_set_word_delimiters`, `_set_min_latency`, `_set_max_latency` |
| Control socket | `_set_control_enabled`, `_set_control_name` |
| Bindings | `_clear_keybinds`, `_add_keybind(config, "Keys", "action")`, `_clear_mousebinds`, `_add_mousebind` |

Module options are fields of `config->modules.<name>` (structs in `src/config/gst-module-configs.h`); strings go through `GST_CONFIG_SET_STRING()`.

## Rules

- gnu89, `/* */` comments, tabs. The file is C: a typo fails the compile and gst starts with the YAML/defaults (stderr says why). Run `gst --recompile` after editing.
- Keep the YAML and the C config from fighting: if the user has `config.c`, change it there.
- The cached `.so` is rebuilt when the source changes; `--recompile` forces it.
