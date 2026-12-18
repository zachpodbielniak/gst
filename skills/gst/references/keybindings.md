# Key and mouse bindings

Full reference: `docs/keybindings.org` and `docs/configuration.org` in the tree.

## Defaults

| Keys | Action |
|---|---|
| Ctrl+Shift+c / Ctrl+Shift+v | `clipboard_copy` / `clipboard_paste` |
| Shift+Insert | `paste_primary` |
| Shift+Page_Up / Shift+Page_Down | `scroll_up` / `scroll_down` (a page) |
| Ctrl+Shift+Page_Up, Ctrl+Shift+Home, Shift+Home | `scroll_top` |
| Ctrl+Shift+Page_Down, Ctrl+Shift+End, Shift+End | `scroll_bottom` |
| Ctrl+Shift+plus / minus / 0 | `zoom_in` / `zoom_out` / `zoom_reset` |
| Ctrl+Shift+y | `copy-command-output` (shell_integration) |
| Ctrl+Shift+o | `export-command-output` (opens it in `terminal.editor`) |
| Button4 / Button5 | `scroll_up` / `scroll_down` (mouse) |
| Shift+Button4 / Shift+Button5 | `scroll_up_fast` / `scroll_down_fast` |

## Syntax

`Mod+Mod+Key`: modifiers `Ctrl`, `Shift`, `Alt`, `Super`, `Hyper`, `Meta`; the key is an X keysym name (`c`, `Page_Up`, `Home`, `plus`, `F5`). With Shift, a lowercase letter is normalised to uppercase. Mouse bindings use `Button1`…`Button5`.

```yaml
keybinds:                  # replaces the whole default map
  "Ctrl+Shift+c": clipboard_copy
  "Ctrl+Shift+v": clipboard_paste
  "Ctrl+Shift+Up": scroll_up
```

C config: `gst_config_clear_keybinds(config); gst_config_add_keybind(config, "Ctrl+Shift+c", "clipboard_copy");`

## Actions

`clipboard_copy`, `clipboard_paste`, `paste_primary`, `scroll_up`, `scroll_down`, `scroll_top`, `scroll_bottom`, `scroll_up_fast`, `scroll_down_fast`, `zoom_in`, `zoom_out`, `zoom_reset`, `copy-command-output`, `export-command-output`. The list is also `gstctl actions`.

Run one in a running terminal exactly as its key would: `gstctl action zoom_in` (`-` and `_` are interchangeable). The scroll actions need the scrollback module; the command-output actions need shell_integration.

## Modules with their own keys

- `keyboard_select`: `key` (Ctrl+Shift+Escape) enters selection mode.
- `externalpipe`: `key` (Ctrl+Shift+e).
- `shell_integration`: jumps between prompts (see `docs/modules/shell-integration.org`).
- `search`: interactive search keys (see `docs/modules/search.org`).

## Keys a script sends

`gstctl keys` presses keys for the program in the terminal, not for gst: `gstctl keys C-c`, `gstctl keys Up Enter`. To trigger gst's own bindings use `gstctl action`.
