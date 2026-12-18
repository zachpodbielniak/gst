# Writing a module

A module is a `GstModule` subclass in `modules/<name>/` built to `<name>.so`, exporting `G_MODULE_EXPORT GType gst_module_register(void)`. It implements hook interfaces from `src/interfaces/`; the module manager detects them, sorts handlers by priority and dispatches. Full reference: `docs/modules/module-system.org`; the smallest real module is `modules/visualbell/`.

## Steps

1. `mkdir modules/<name>`; copy [../templates/module.c.template](../templates/module.c.template) to `gst-<name>-module.c` and [../templates/module.mk.template](../templates/module.mk.template) to `Makefile` (set `MODULE_NAME`).
2. Implement `get_name`, `get_description`, `activate`, `deactivate`, `configure` and the interfaces you need.
3. Built-in modules read typed options: add a struct to `src/config/gst-module-configs.h`, load/save it in `src/config/gst-config.c`, and add the section to `data/default-config.yaml` (`enabled: false`) **and** `data/all-modules.yaml` (`enabled: true`, test-safe values). Add a row to the built-in table in `src/main.c` (`--list-modules`).
4. `make` (modules are auto-discovered), add `tests/test-<name>.c`, write `docs/modules/<name>.org`, and update [modules-catalog.md](modules-catalog.md).

## Hook interfaces

| Interface | Hook |
|---|---|
| `GstInputHandler` | key and mouse events before the terminal (return TRUE to consume) |
| `GstOutputFilter` | bytes from the PTY |
| `GstEscapeHandler` | OSC/APC/DCS strings the core does not handle (`handle_escape_string`) |
| `GstBellHandler` | the bell |
| `GstRenderOverlay` | draw on top of the grid (`GstRenderContext` API, backend-neutral) |
| `GstBackgroundProvider` | draw behind the grid |
| `GstGlyphTransformer` | change glyphs before drawing |
| `GstColorProvider`, `GstFontProvider` | palette and font changes |
| `GstUrlHandler`, `GstExternalPipe`, `GstSelectionHandler` | URLs, piping, selections |
| `GstControlProvider` | control-socket methods (below) |

The module manager gives access to the core objects: `gst_module_manager_get_terminal()`, `_get_pty()`, `_get_window()`, `_get_renderer()`, `_get_font_cache()`, `_get_color_scheme()`, `_get_backend_type()`.

## Control methods from a module

```c
#include "../../src/control/gst-control-provider.h"

static void
m_status(GstControlServer *server, GstControlInvocation *inv, gpointer data)
{
	JsonNode *node = json_node_new(JSON_NODE_VALUE);

	json_node_set_boolean(node, TRUE);
	gst_control_invocation_return_value(inv, node);   /* exactly once */
}

static void
my_register(GstControlProvider *provider, GstControlServer *server)
{
	gst_control_server_add_method(server, "mymod.status", "Is it on", "{}",
		m_status, provider, NULL);
}

static void
my_control_init(GstControlProviderInterface *iface)
{
	iface->register_methods = my_register;
}
/* G_IMPLEMENT_INTERFACE(GST_TYPE_CONTROL_PROVIDER, my_control_init) */
```

Name methods `<module>.<verb>`; link `json-glib-1.0`; errors with `gst_control_invocation_return_error(inv, GST_CONTROL_ERROR_INVALID_PARAMS, ...)`. Methods appear while the module is active and disappear when it is toggled off. Emit events with `gst_control_server_emit_event(server, "mymod", "mymod.changed", data)`. A gstctl command for a new method goes into `tools/gstctl/gstctl.c` (the command table; `help --names` is checked by tests) plus `docs/gstctl.org`, `data/gstctl.1` and [gstctl.md](gstctl.md).

## Style

gnu89, tabs (4 wide), `/* */` only, return type on its own line, `snake_case` locals, `GstPascalCase` types, zero warnings. Public symbols get one GIR doc block, in the header (the `.c` keeps a plain `/* */` comment); `make BUILD_GIR=1 gir` must stay silent.
