# Troubleshooting

## gstctl

| Symptom | Cause | Fix |
|---|---|---|
| `no gst is running` (exit 3) | No socket in `$XDG_RUNTIME_DIR/gst` | Is gst running in this session? Started with `--no-control` or `control.enabled: false`? Under `xvfb-run` the runtime dir is private: run gstctl inside the same wrapper |
| `no running gst instance 'NAME'` | The name is not linked | `gstctl list`; another live instance may own the name (gst warned at start); names allow letters, digits, `-`, `_`, `.` |
| `unknown method 'scrollback.read'` | The module is off | `gstctl module scrollback on`, or enable it in the config |
| `waiting needs shell integration (OSC 133)` | The shell sends no OSC 133 marks | Add the PROMPT_COMMAND/PS0 snippet ([gstctl.md](gstctl.md)); `gstctl info` shows `shell_integration` |
| `send --wait` never returns | The command is interactive, or the shell never sends `133;D` | Bound it: `gstctl -T 60 send ... --wait`; check with `gstctl status` |
| `this gst has no window` | An embedded/headless host | Window methods need a window |
| `this backend cannot capture a screenshot` | Backend without capture | Use another backend |
| Keys do nothing in gst itself | `keys` goes to the program | Use `gstctl action NAME` |
| `cwd` wrong after `ssh` | OSC 7 from the remote host is ignored (foreign host) | Expected: the local path is kept |

## gst

| Symptom | Fix |
|---|---|
| `Module 'X' is already registered` warnings | The same module directory is searched twice (`$GST_MODULE_PATH` plus the default); drop one |
| A module does not load | `gst --list-modules`; check `GST_MODULE_PATH`, the `.so` exists, and stderr for `undefined symbol` (rebuild modules after a libgst change) |
| C config changes ignored | `gst --recompile` and read its errors; YAML runs first, C wins |
| Key bindings vanished | A `keybinds:` map replaces the defaults: copy the ones you keep |
| `Cannot open X11 display` | No X server (Wayland-only session): drop `--x11` |
| Glyphs missing | Add a fallback font (`font.fallback`) or enable `font2` |
| Opacity has no effect | The compositor ignores it |

## Diagnostics

```bash
G_MESSAGES_DEBUG=all gst 2>gst.log      # every debug message
gstctl -j info                          # version, backend, socket, shell_integration
gstctl methods                          # what the instance offers now
gstctl watch                            # what happens
ls -l "$XDG_RUNTIME_DIR/gst/"           # sockets and name links
```

A crash: `coredumpctl info gst` (or `gdb -p $(pidof gst)`); rebuild with `make DEBUG=1 ASAN=1` to find the bug.
