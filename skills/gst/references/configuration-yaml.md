# YAML configuration

`~/.config/gst/config.yaml`, or `--config PATH`; else `/etc/gst/config.yaml`, then `/usr/share/gst/config.yaml` (the first found). `gst --generate-yaml-config [--modules=a,b]` prints the defaults. `ignore_yaml: true` at the top makes gst skip the file (same as `--no-yaml-config`). A C config (`config.c`) runs after the YAML and wins; see [configuration-c.md](configuration-c.md). Full reference: `docs/configuration.org`.

## Sections

```yaml
terminal:
  shell: /bin/bash
  editor: emacsclient        # a real executable that waits (export-command-output)
  term: gst-256color
  tabspaces: 8

window:
  title: gst
  geometry: 80x24            # cols x rows; --geometry overrides
  border: 2

font:
  primary: "Liberation Mono:pixelsize=14"
  fallback:
    - "Noto Color Emoji:pixelsize=14"

colors:
  foreground: 7              # palette index, or "#rrggbb"
  background: 0
  cursor_fg: 0
  cursor_bg: 7
  palette: ["#000000", "#cc0000", ...]   # up to 16 (and beyond for 256)

cursor:
  shape: block               # block, underline, bar
  blink: false
  blink_rate: 500

selection:
  word_delimiters: " `'\"()[]{}|"

draw:
  min_latency: 8             # ms
  max_latency: 33

control:                     # the control socket (gstctl)
  enabled: true
  name: work                 # gstctl -i work; letters, digits, - _ .

keybinds:                    # REPLACES the default map: copy what you keep
  "Ctrl+Shift+c": clipboard_copy
  "Ctrl+Shift+v": clipboard_paste

mousebinds:
  "Button4": scroll_up
  "Shift+Button4": scroll_up_fast

modules:
  scrollback:
    enabled: true
    lines: 10000
```

## Rules

- Every module is switched with `modules.<name>.enabled`; the options are in [modules-catalog.md](modules-catalog.md). Unknown keys are ignored.
- `keybinds:` and `mousebinds:` replace the defaults when present; see [keybindings.md](keybindings.md).
- The command line wins over the file: `-t`, `-g`, `-f`, `--control-name`, `--no-control`.
- Most keys are read at startup: restart gst after editing. A running instance shows its effective values with `gstctl config KEY` (`gstctl config` for all, as JSON with `-j`).
- Check a file without disturbing the user: `gst --config FILE --no-c-config --exec true` (needs a display) and read stderr.

## Shell integration

Waiting on commands (`gstctl send --wait`, `gstctl wait`) needs OSC 133 from the shell, not a module. The `shell_integration` module additionally draws prompt marks and exit codes and provides `gstctl prompts` / `last-output`; `osc7` shows the directory in the title; `progress` shows OSC 9;4 progress. See [gstctl.md](gstctl.md) for a bash snippet.
