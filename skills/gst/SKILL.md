---
name: gst
description: >
  Drive a running gst terminal with gstctl (type, press keys, read the screen and history, wait for
  a command's exit status, screenshots, events); configure it in YAML or config.c (24 modules, keys,
  shell integration); write modules and control providers, embed libgst, build, troubleshoot.
---

# Skill: gst

gst (GObject Simple Terminal) is a terminal emulator written in C on GLib/GObject: a port of suckless st where nearly everything lives in `libgst.so`, the `gst` binary is a thin `main.c`, and st's patches are runtime-loaded `.so` modules. It runs on X11, Wayland and (built with `LRG_BACKEND=1`) a libregnum/raylib window. Every running gst opens a control socket, and `gstctl` drives it from the shell: type into it, press keys, read the screen and the history, wait for a command and get its exit status, take screenshots and follow events. AI clients can also use the optional MCP module. This skill covers scripting a running terminal, the YAML and C configs, the modules, writing modules and control providers, embedding libgst, and building and testing the source tree.

## When to Use

- The user mentions gst, `gstctl`, `libgst`, `~/.config/gst/config.yaml` or `config.c`, "my terminal" (on Hyacinth Macaw / Immutablue gst is the terminal), st patches, or the GST MCP server.
- Driving a running terminal: run a command and wait for it, send Ctrl-C, read what is on screen or in the history, check the exit status, find the shell's directory, take a screenshot, watch for a command to finish.
- Changing behaviour: a key binding, a module option (scrollback size, transparency, URL clicking, shell integration, notifications, sixel/kitty graphics), the control socket's name.
- Writing a module (`modules/<name>/`), a control provider, or a host that embeds gst.
- Building gst (X11, Wayland, `LRG_BACKEND=1`, `MCP=1`), running its tests, or diagnosing a crash, a warning, a module that does not load or a `gstctl` that finds no instance.

## Prerequisites

- A running terminal for `gstctl` work: `gst` and `gstctl` on `PATH` (`build/release/gst` and `build/release/gstctl` in a source tree).
- For waiting on commands: a shell that sends OSC 133 marks (shell integration; see [references/gstctl.md](references/gstctl.md)).
- For configuration: write access to `~/.config/gst/`. Check which files exist first; the user may keep a C config (`config.c`).
- For source work: the gst tree with submodules (`git submodule update --init --recursive`) and the Fedora packages in [references/building.md](references/building.md).
- `yq` (preferred) or `jq` for `gstctl -j` output in shell.

## Instructions

1. **Decide which part applies.** Pick the row, read its reference, then act.

   | The task | Use | Read |
   |---|---|---|
   | Act on a terminal that is already running | `gstctl` | [references/gstctl.md](references/gstctl.md) |
   | Talk to the control socket from a program | JSON-RPC 2.0 over the socket | [references/control-protocol.md](references/control-protocol.md) |
   | Change settings or bindings, YAML user | `~/.config/gst/config.yaml` | [references/configuration-yaml.md](references/configuration-yaml.md) |
   | Change settings, C config user | `~/.config/gst/config.c` | [references/configuration-c.md](references/configuration-c.md) |
   | Turn a feature on or tune it | the module's section | [references/modules-catalog.md](references/modules-catalog.md) |
   | Keys and actions | `keybinds:`, `mousebinds:` | [references/keybindings.md](references/keybindings.md) |
   | X11, Wayland, LRG; which one runs | `--x11`, `--wayland`, `--lrg` | [references/backends.md](references/backends.md) |
   | An AI client over MCP | `modules.mcp`, `MCP=1` | [references/mcp.md](references/mcp.md) |
   | New behaviour as a module or control provider | `modules/<name>/` | [references/writing-modules.md](references/writing-modules.md) |
   | Build, test, packages | `make` flags | [references/building.md](references/building.md) |
   | Something is broken | symptoms and fixes | [references/troubleshooting.md](references/troubleshooting.md) |

2. **Driving a running terminal: look before you act.**
   ```bash
   gstctl list                 # running instances: pid, name, size, title
   gstctl info                 # the chosen one: cwd, shell pid, shell integration
   gstctl screen               # what is on screen now
   ```
   - With several instances, pick one with `-i PID|NAME` or `$GST_INSTANCE`; otherwise gstctl takes the only one, else the most recently focused. `-a` sends a command to all. Name a terminal with `gst --control-name NAME` or `control.name`.
   - **Run a command and wait for it** with `gstctl send 'CMD' --enter --wait`: it returns when the command finishes and exits with the command's status. The wait is registered before the text is sent, so a fast command cannot be missed. It needs OSC 133 from the shell (`gstctl info` shows `shell_integration: yes`); without it the call fails at once (exit 1) instead of hanging.
   - Without shell integration, poll instead: `gstctl idle` prints `idle` when the shell is back in the foreground; read the result with `gstctl screen` or `gstctl scrollback N`.
   - Interrupt with `gstctl keys C-c`; answer prompts with `gstctl keys y Enter`. Keys go to the program as key presses (cursor and keypad modes respected); gst's own bindings need `gstctl action NAME`.
   - Use `-j` whenever the output feeds another command; parse it with `yq -p json`.
   - Exit status: 0 ok, 1 the command failed, 2 usage error, 3 no instance or cannot connect, 4 refused; `wait` and `send --wait` exit with the command's status.
   - `scrollback`, `search`, `scroll` need the scrollback module (on by default); `prompts`, `last-output` need shell_integration; `progress` needs progress. The error says `unknown method` when the module is off: `gstctl module NAME on`.
   - Script a repeatable session from [templates/gstctl-session.sh.template](templates/gstctl-session.sh.template).

3. **Configuring: find the user's config first.**
   ```bash
   ls -l ~/.config/gst/
   gst --generate-yaml-config | less   # the defaults, every section
   ```
   - Load order: built-in defaults, then the YAML file (`--config PATH`, `~/.config/gst/config.yaml`, `/etc/gst/config.yaml`, `/usr/share/gst/config.yaml`: the first found), then `~/.config/gst/config.c` compiled and run, then the command line. Later wins.
   - **If `config.c` exists, edit it, not the YAML.** It runs after the YAML. Module options there are struct fields (`config->modules.scrollback.lines = 20000;`). Read [references/configuration-c.md](references/configuration-c.md).
   - A `keybinds:` map **replaces** the default bindings; copy the defaults you want to keep.
   - Modules are switched with `modules.<name>.enabled`. Check what a running instance uses with `gstctl config KEY` (`modules.scrollback.lines`, `control.name`) and `gstctl modules`; toggle one for this run with `gstctl module NAME on|off`.
   - Most configuration is read at startup: restart gst after editing (or ask the user to).

4. **Validating a change before the user restarts.**
   ```bash
   gst --no-c-config --config ~/.config/gst/config.yaml --exec true   # parses, starts, exits
   gst --recompile                                                    # C config only
   ```
   Errors and warnings go to stderr. A warning is a bug: fix it.

5. **Writing code in the tree.** Follow the tree's rules (AGENTS.md): gnu89, tabs, `/* */` comments, GObject-Introspection doc comments, zero warnings, tests and `docs/*.org` in the same commit, this skill updated when `gstctl` commands, control methods, config keys, modules or packages change. Work in a git worktree under `trees/`.

## Output Format

- For a question about a running terminal: the answer, with the `gstctl` command that produced it.
- For a config change: the edited file and lines, and whether a restart is needed.
- For code: the change, the tests run (`make test`), and their result.

## Examples

```bash
# Build, test, and report the exit status of the test run
gstctl -i build send 'make clean all && make test' --enter --wait; echo "exit=$?"

# What went wrong: the last command's output and the errors in the history
gstctl last-output | tail -40
gstctl search 'error:' --limit 20

# Stop a runaway program, confirm the shell is back
gstctl keys C-c && sleep 0.2 && gstctl idle

# Where is the shell, what runs in it
gstctl cwd
gstctl -j fg | yq -p json '.cmdline'

# Follow commands finishing in every terminal
gstctl -a status
gstctl watch command
```

## Constraints

- Never type into a terminal the user is working in without saying what you will send; prefer a named instance started for the task (`gst --control-name agent &`).
- Never send secrets through `gstctl send`: the text lands in the shell's history and on screen.
- Do not set `control.enabled: false` or remove the socket to "fix" something: other tools (and the user's editor) may depend on it.
- Do not edit `/etc/gst` or `/usr/share/gst` files; use `~/.config/gst/`. Never install host packages: on Immutablue list the Fedora packages for the image instead.
- The control socket is same-user only; do not forward it (SSH, network) without the user's explicit request.
