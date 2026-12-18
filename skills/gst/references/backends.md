# Backends

gst draws through one of three backends, chosen at start:

| Backend | Flag | When | Notes |
|---|---|---|---|
| Wayland | `--wayland` | default when `$WAYLAND_DISPLAY` is set | Cairo + wl_shm, xdg-shell, libdecor, fractional scale, text-input (IME), primary selection |
| X11 | `--x11` | default otherwise | Xft + Xrender; `-w ID` embeds in another window; `-n NAME` sets WM_CLASS |
| LRG | `--lrg[=2d]` | only in `make LRG_BACKEND=1` builds | libregnum/graylib (raylib) window; glyphs from cairo-ft so text matches; 3d/3dvr reserved and rejected |

`--lrg` wins over `--x11`, `--wayland` and `$WAYLAND_DISPLAY`. `gstctl info` and `gstctl window` report the backend in use.

## What differs

- Screenshots (`gstctl screenshot`) capture the renderer's pixels on every backend that implements capture; one that does not answers `unsupported` (exit 1).
- `window.visible` reflects the backend's notion; a headless compositor may report it false.
- Opacity (`transparency` module, `gstctl config window.opacity`) needs a compositor that honours it.
- `BUILD_WAYLAND=0` builds an X11-only binary (no cairo dependency).

## Headless runs

For tests and smoke runs never use the user's live session. On the user's machines `xvfb-run` is a wrapper that starts a private headless Wayland compositor (mutter, or `--compositor gowl`) with a private `XDG_RUNTIME_DIR`, so gst runs with the Wayland backend there (`--x11` fails: there is no X display). The control socket and `gstctl` then live in that private runtime directory: run `gstctl` inside the same wrapper invocation.

```bash
xvfb-run bash -c 'gst --control-name t &
  for _ in $(seq 50); do gstctl -i t info >/dev/null 2>&1 && break; sleep 0.1; done
  gstctl -i t send "echo hi" --enter; sleep 0.3; gstctl -i t screen'
```

`tests/run-backend-tests.sh` runs the visual backend tests on private Xvfb/Weston/gowl servers.
