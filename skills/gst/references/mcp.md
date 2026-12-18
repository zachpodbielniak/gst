# The MCP module

An MCP (Model Context Protocol) server inside gst for AI clients. Opt-in twice: built only with `make MCP=1` (needs libsoup3, libdex, libpng and the `deps/mcp-glib` submodule), and every tool is off until its config flag is true. Full reference: `docs/modules/mcp.org`.

## gstctl or MCP?

The control socket (`gstctl`) is always there, needs no build flag, and reaches everything MCP does (and more: command waits, events, keys with terminal modes). Both answer screen, cursor, cell, URL, process and history questions from the same helpers, so the JSON matches. Prefer `gstctl` when the agent has a shell; use MCP when the client only speaks MCP.

## Configuration

```yaml
modules:
  mcp:
    enabled: true
    transport: unix-socket     # unix-socket, http, stdio
    # socket_name: myproject   # gst-mcp-NAME.sock (or --mcp-socket NAME)
    tools:
      read_screen: true
      read_scrollback: true
      search_scrollback: true
      get_cursor_position: true
      get_cell_attributes: true
      get_foreground_process: true
      get_working_directory: true
      is_shell_idle: true
      get_pty_info: true
      list_detected_urls: true
      get_config: true
      list_modules: true
      get_window_info: true
      screenshot: true
      save_screenshot: true
      set_config: false        # runtime changes
      toggle_module: false
      set_window_title: false
      send_text: false         # writes to the PTY: enable deliberately
      send_keys: false
```

## Connecting a client

The unix-socket transport listens at `$XDG_RUNTIME_DIR/gst-mcp-*.sock`. Clients that speak stdio use the relay `gst-mcp` (built with `MCP=1`):

```json
{ "mcpServers": { "gst": { "command": "gst-mcp", "args": ["--socket", "/run/user/1000/gst-mcp-myproject.sock"] } } }
```

Without `--socket` the relay picks the first `gst-mcp-*.sock`; `$GST_MCP_SOCKET` overrides.

## Rules

- Enable input tools (`send_text`, `send_keys`) only when the user asks: they type into a live shell.
- The mcp module cannot toggle itself (`toggle_module` refuses `mcp`).
