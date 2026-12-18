# The control protocol

Every gst opens `$XDG_RUNTIME_DIR/gst/<pid>-XXXXXX/control.sock` (mode 0600, same-user peers only; `control.enabled: false` or `--no-control` turns it off). A named instance also has `$XDG_RUNTIME_DIR/gst/NAME.sock` linking to it. Full reference: `docs/control.org`.

## Framing

Newline-delimited JSON-RPC 2.0: one request (or a batch array) per line, one answer per line. `params` is an object or absent. A request without `id` is a notification (no answer). Answers may come out of order: `command.wait` and `term.send` with `wait` answer when a command finishes. Booleans accept `true/false`, `1/0`, `on/off`, `yes/no`; integers accept digit strings.

```bash
printf '%s\n' '{"jsonrpc":"2.0","id":1,"method":"term.text"}' \
  | socat - UNIX-CONNECT:"$XDG_RUNTIME_DIR/gst/work.sock"
```

## Errors

| Code | Meaning |
|---|---|
| -32700 / -32600 | not JSON / not a request |
| -32601 | no such method (also: its module is off) |
| -32602 | bad or missing parameter |
| -32000 | failed (message says why) |
| -32001 | not found: terminal, shell, module, key, action |
| -32002 | unsupported: no window, no shell integration yet, backend cannot capture |
| -32003 | refused |
| -32004 | timeout (a wait ran out) |
| -32005 | closed: the server stopped while the call waited |

## Core methods

| Method | Params | Result |
|---|---|---|
| `methods.list` | | `[{name, description, params, provider}]` |
| `events.subscribe` / `events.unsubscribe` | `topics?` | the subscription |
| `instance.info` | | `{pid, version, backend, name, socket, cols, rows, title, cwd, shell_pid, shell_integration, clients, focused_at, now}` |
| `term.send` | `text`, `enter?`, `paste?`, `wait?`, `timeout?` ms | `{bytes}`, or with `wait` the `command.state` after the next command finishes |
| `term.keys` | `keys`: `"C-c Up"` or `["C-c","Up"]` | `{keys}` |
| `term.screen` | `attributes?` | `{rows, cols, lines}` |
| `term.text` | `trim?` | the screen as a string |
| `term.cursor`, `term.cell` | `row`, `col` | cursor; cell attributes |
| `term.title` | `title?` | the title (set first when given) |
| `term.cwd` | | `{cwd, source: osc7\|proc}` |
| `term.resize` | `cols?`, `rows?` | `{cols, rows, requested}` |
| `process.foreground`, `process.idle`, `pty.info` | | `{pid, command, cmdline}`; `{idle, shell_pid, foreground_pid}`; `{cols, rows, child_pid, running, slave}` |
| `command.state` | | `{shell_integration, running, finished, last_exit, running_ms, finished_ago_ms}` |
| `command.wait` | `timeout?` ms, `if_running?` | `command.state` once the next command finishes |
| `window.info` | | `{backend, width, height, title, visible}` |
| `window.screenshot` | `path?`, `inline?` | `{path, bytes, width, height, png_base64?}` |
| `window.urls` | `pattern?` | `{urls: [{url, row, start_col, end_col}], count}` |
| `actions.list`, `action.run` | `name` | names; `{action, performed}` |
| `zoom` | `op: in\|out\|reset` | as `action.run` |
| `clipboard.set` | `text`, `primary?` | `{selection, bytes}` |
| `config.get` | `key?` (dotted) | the configuration or one key |
| `config.set` | `key`, `value` | `window.title`, `window.opacity` only |
| `modules.list`, `modules.toggle` | `name`, `enabled?` | modules; the module |

## Provider methods (while the module is active)

| Method | Module | Result |
|---|---|---|
| `scrollback.read` `{offset?, count?}` | scrollback | `{total_lines, offset, count, lines}` newest first |
| `scrollback.search` `{pattern, limit?, ignore_case?}` | scrollback | `{matches: [{line_index, text, match_start, match_end}], match_count}` |
| `scrollback.scroll` `{to?: top\|bottom, lines?}` | scrollback | `{offset, total_lines}` |
| `shell.prompts` `{limit?}` | shell_integration | `{count, prompts: [{index, row, command, finished, exit}]}` |
| `shell.last_output` | shell_integration | `{text, lines}` |
| `progress.get` | progress | `{active, state, name, value}` |

## Events

`{"jsonrpc":"2.0","method":"event","params":{"topic","event","time","data"}}`. Topics: `title`, `cwd` (OSC 7), `bell`, `focus` (`focus.in`/`focus.out`), `resize`, `child` (`child.exited`), `command` (`command.prompt`, `command.started`, `command.finished {exit, duration_ms}`), `progress` (OSC 9;4), `notify` (OSC 9/777). `output` (`{data: base64, bytes}`) only when named: a subscription without topics gets everything else.

## Keys (`term.keys`)

`C-`, `M-`/`A-`, `S-`, `s-` prefixes or `Ctrl+`, `Alt+`, `Shift+`, `Super+`; then one character, an X keysym (`Return`, `Up`, `F5`, `Prior`) or an alias (`Enter`, `Esc`, `Space`, `Tab`, `PageUp`, `Del`). Encoded as key presses for the program (kitty/modifyOtherKeys protocols, cursor/keypad modes, control characters, ESC prefix for Alt). gst's own bindings do not see them.

## C client

```c
#include <gst/control/gst-control.h>
g_autoptr(GstControlInstance) inst = gst_control_find_instance(NULL, "work", &error);
g_autoptr(GstControlClient) client = gst_control_client_new();
gst_control_client_connect(client, gst_control_instance_get_socket_path(inst), &error);
g_autoptr(JsonNode) text = gst_control_client_call(client, "term.text", NULL, &error);
```

Link with `pkg-config --libs gst` (it requires json-glib-1.0). `_call_async()` runs in a thread; `_subscribe()` + `_read_event()` follow events.
