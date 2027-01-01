> [!NOTE]
> mostly slopped for my personal use, published in case someone else finds it useful<br>
> i did not care enough to read it, and you may not care enough to run it, which is fine either way

# wlskim

Fast Wayland window switcher with live DMA-BUF previews.

![wlskim](https://raw.githubusercontent.com/Z1xus/wlskim/assets/preview.webp)

~0.4 ms trigger latency, 0% idle CPU, on-demand redraw when open, zero-copy DMA-BUF capture, 13 KB CLI / 400 KB daemon.

## Build

```sh
meson setup build --buildtype=release --prefix="$HOME/.local"
meson install -C build
```

Pass `-Dsystemd=false` to skip installing the user unit.

## Usage

Start `wlskimd` (or enable wlskimd.service), then bind:

- Alt+Tab: `wlskim next`
- Alt+Shift+Tab: `wlskim prev`
- Super+Tab: `wlskim toggle`

Use arrows, hjkl, 1-9, or scroll to move, Enter or click to focus, Esc to cancel, and the top-right badge to close a window. Run `wlskim quit` to stop the daemon.

## Config

Optional `~/.config/wlskim/config.toml` (reloaded on open, or pass `--config PATH` to wlskimd):

```toml
[layout]
max_columns = 4

[behavior]
scope = "workspace"

[theme]
follow_compositor = true
```

## Compositors

Requires wlr-layer-shell and either Umbriel IPC or wlr-foreign-toplevel-management. Live previews use ext-foreign-toplevel-list, ext-image-capture-source, and ext-image-copy-capture (falling back to icons otherwise).

On Hyprland, workspace scope filtering works without Umbriel by querying Hyprland's IPC. On other compositors, workspace scope falls back to showing all windows unless Umbriel IPC is available.
