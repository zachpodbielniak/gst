# gstctl

`gstctl [OPTION...] COMMAND [ARGUMENTS...]` drives a running gst over its control socket (`$XDG_RUNTIME_DIR/gst/<pid>-XXXXXX/control.sock`). Full reference: `docs/gstctl.org`; protocol: [control-protocol.md](control-protocol.md).

## Choosing an instance

1. `-S PATH`: that socket.
2. `-i ID` (else `$GST_INSTANCE`): a pid, a name, or a directory id. Unknown: exit 3.
3. The only running instance.
4. Of several, the most recently focused (`focused_at` in `gstctl info`).

`-a` runs the command on every instance (`[NAME]` headers, or one `{"instance":..,"result":..}` line each with `-j`). Names come from `control.name` or `gst --control-name NAME`; `gstctl list` shows them.

## Options

| Option | Effect |
|---|---|
| `-i ID`, `-S PATH`, `-a` | Instance selection (above) |
| `-j`, `-p` | JSON output, one line; `-p` indents |
| `-T S` | Reply timeout in seconds (default 30, 0 forever). `wait` and `send --wait` wait forever unless `-T` is given |
| `-q` | Nothing printed on success |
| `--completion bash`, `-V`, `--license`, `-h` | Completion script, version, license, help |

Options go before or after the command; `--` ends them. After `call`, `keys`, `send`, `title` and `clipboard` every word belongs to the command (put `-i`, `-j`, `-T` before those). Only known command flags (`--enter`, `--paste`, `--wait`, `--limit N`, …) are flags: `gstctl send git commit --amend --enter` types `git commit --amend`. `--` makes the rest literal text: `gstctl send -- --enter`.

## Commands

| Command | Method | Notes |
|---|---|---|
| `list [--names]` | local | pid, name, size, title |
| `info` | `instance.info` | pid, version, backend, name, socket, size, title, cwd, shell pid, shell_integration |
| `send TEXT... [--enter] [--paste] [--wait]` | `term.send` | Words joined by spaces. `--wait`: exit with the command's status |
| `keys KEY...` | `term.keys` | `C-c`, `M-x`, `C-M-Left`, `S-Tab`, `Ctrl+Shift+t`, `Up`, `Enter`, `Esc`, `Space`, `PageUp`, `F5`, `a` |
| `screen [--attrs]` | `term.text` | Visible text; `--attrs`/`-j`: `term.screen` with cells |
| `scrollback [N] [--offset N]` | `scrollback.read` | Oldest first; default 100, max 1000 |
| `search PATTERN [--limit N] [--case]` | `scrollback.search` | `INDEX: LINE`, newest first; case-insensitive by default |
| `scroll up\|down [N]`, `scroll top\|bottom` | `scrollback.scroll` | Moves the user's view of the history |
| `cursor`, `cell ROW COL` | `term.cursor`, `term.cell` | Rows and columns from 0 |
| `title [TITLE...]` | `term.title` | Read or set |
| `cwd` | `term.cwd` | OSC 7, else `/proc/PID/cwd` |
| `fg`, `idle`, `pty` | `process.*`, `pty.info` | `idle`/`busy`; `PID TAB COMMAND TAB CMDLINE` |
| `status` | `command.state` | running, finished, last_exit |
| `wait [--if-running]` | `command.wait` | Exit with the next finished command's status |
| `prompts`, `last-output` | `shell.*` | shell_integration module |
| `progress` | `progress.get` | progress module |
| `resize COLSxROWS`, `window` | `term.resize`, `window.info` | |
| `urls [--pattern RE]` | `window.urls` | `ROW:COL TAB URL` |
| `screenshot FILE` | `window.screenshot` | PNG; prints the absolute path |
| `actions`, `action NAME` | `actions.list`, `action.run` | `zoom_in`, `clipboard_paste`, `scroll_top`, `copy-command-output` |
| `zoom in\|out\|reset` | `zoom` | |
| `clipboard TEXT... [--primary]` | `clipboard.set` | |
| `config [KEY [VALUE]]` | `config.get`/`config.set` | Dotted keys; set: `window.title`, `window.opacity` |
| `modules`, `module NAME [on\|off]` | `modules.*` | |
| `methods`, `watch [TOPIC...]`, `call METHOD [K=V...]` | | Raw access |
| `help [COMMAND\|--names]` | local | |

## Exit status

0 ok · 1 failed (message on stderr; `-j` also prints `{"error":{code,message}}`) · 2 usage · 3 no instance / cannot connect · 4 refused. `wait` and `send --wait` exit with the command's status (0 when unknown, clamped to 255); a failed wait (no shell integration, timeout) is 1.

## Shell integration (for waits)

The control server reads OSC 133 itself: `ESC ] 133 ; A BEL` at the prompt, `133;C` before a command's output, `133;D;STATUS` when it ends. A minimal bash setup:

```bash
__gst_mark () { local s=$?; printf '\e]133;D;%d\a\e]7;file://%s%s\a\e]133;A\a' "$s" "$HOSTNAME" "$PWD"; }
PROMPT_COMMAND=__gst_mark
PS0='\[\e]133;C\a\]'
```

The same lines give `cwd` from OSC 7. `gstctl info` shows `shell_integration: yes` once a mark arrived.

## Patterns

```bash
gstctl send 'cargo build' --enter --wait || gstctl last-output | tail -50
gstctl -T 600 send 'make check' --enter --wait      # give up after 10 minutes
gstctl keys C-c; gstctl wait --if-running           # returns at once if idle
gstctl -j screen | yq -p json '.lines[-1]'
gstctl watch command | while read -r line; do echo "$line"; done
gstctl -j watch output                               # raw PTY bytes, base64
```
