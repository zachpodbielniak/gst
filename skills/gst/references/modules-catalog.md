# Modules

Each module is a `.so` in `modules/<name>/` (installed to `$(LIBDIR)/gst/modules`; `$GST_MODULE_PATH` and `~/.config/gst/modules/` are searched first). It is switched with `modules.<name>.enabled` and reads only the keys below. `gst --list-modules` lists them; `gstctl modules` shows a running instance's; `gstctl module NAME on|off` toggles one for this run. Per-module docs: `docs/modules/*.org`.

| Module | Default | What it does | Options |
|---|---|---|---|
| scrollback | on | History ring buffer, Shift+PgUp/PgDn; control: `scrollback.read`, `.search`, `.scroll` | `lines` (10000), `mouse_scroll_lines` (3) |
| transparency | off | Window opacity | `opacity`, `focus_opacity`, `unfocus_opacity` |
| urlclick | on | Ctrl+click opens URLs | `opener` (xdg-open), `regex`, `modifiers` (Ctrl) |
| externalpipe | off | Pipe the screen to a command | `command`, `key` (Ctrl+Shift+e) |
| boxdraw | on | Pixel-exact box drawing | `bold_offset` |
| visualbell | off | Flash on bell | `duration` (ms) |
| undercurl | on | Curly underlines | — |
| clipboard | on | PRIMARY → CLIPBOARD on select | — |
| font2 | off | Preload fallback fonts | `fonts` (list) |
| keyboard_select | off | Keyboard selection mode | `key`, `show_crosshair`, `highlight_color`, `highlight_alpha`, `search_color`, `search_alpha` |
| kittygfx | off | Kitty graphics protocol | `max_total_ram_mb`, `max_single_image_mb`, `max_placements`, `allow_file_transfer`, `allow_shm_transfer` |
| sixel | off | DEC sixel graphics | `max_width`, `max_height`, `max_colors`, `max_total_ram_mb`, `max_placements` |
| notify | off | Desktop notifications from OSC 9/777/99 | `show_title`, `urgency`, `timeout`, `suppress_focused` |
| dynamic_colors | on | OSC 10/11/12/4/104/… colour changes | `allow_query`, `allow_set` |
| osc52 | off | Remote clipboard | `allow_read` (false), `allow_write`, `max_bytes` |
| sync_update | on | Synchronized updates (mode 2026) | `timeout` (ms) |
| shell_integration | off | OSC 133 prompt marks, exit codes, prompt jumps, copy/export command output; control: `shell.prompts`, `shell.last_output` | `mark_prompts`, `show_exit_code`, `error_color` |
| hyperlinks | off | OSC 8 hyperlinks | `opener`, `modifier`, `underline_hover` |
| search | off | Interactive history search | `highlight_color`, `highlight_alpha`, `current_color`, `current_alpha`, `match_case`, `regex` |
| ligatures | off | HarfBuzz ligatures | `features` (calt, liga), `cache_size` |
| wallpaper | off | Background image | `image_path`, `scale_mode` (fill, fit, stretch, center), `bg_alpha` |
| program_resume | off | Resume programs after restart (OSC 7577) | `policy` (confirm, allow, auto), `allow`, `allow_root` |
| progress | off | OSC 9;4 progress in the title; control: `progress.get` | — |
| osc7 | off | Directory in the title (OSC 7) | — |
| mcp | off | MCP server for AI clients (`MCP=1` builds) | see [mcp.md](mcp.md) |
| webview | off | Read-only (or not) web view over HTTP/WebSocket (`WEBVIEW=1` builds) | `host`, `port`, `read_only`, `auth`, `token`, `password`, `update_interval`, `max_clients` |

## Notes

- The control socket is core, not a module: `cwd` (OSC 7) and command waits (OSC 133) work with every module off.
- Turning a provider module off removes its control methods (`unknown method` errors) until it is on again.
- `data/all-modules.yaml` enables everything with test-safe values: `gst --config data/all-modules.yaml` in a tree.
