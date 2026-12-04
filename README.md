# <img src="share/wmaker-next.svg" style="height: 1.1em; width: 1.1em;" align="top"> WMaker-Next

A [Wayland](https://wayland.freedesktop.org/) compositor inspired by
[Window Maker](https://www.windowmaker.org/).

WMaker-Next is a fork of [wlmaker](https://github.com/phkaeser/wlmaker)
(WaylandMaker) by Philipp Kaeser, which it builds on and keeps in step with.
Thank you, Philipp! For wlmaker itself, its releases and its documentation,
see [its project page](https://github.com/phkaeser/wlmaker) and
[manual](http://phkaeser.github.io/wlmaker).

Key features:

* Compositor for windows in stacking mode.
* Supports multiple workspaces.
* Appearance inspired by Window Maker, following the look and feel of NeXTSTEP.
* Easy to use, lightweight, low gimmicks and fast.
* Dock and clip, to be extended for dockable apps.

How it looks, running in a window using the default theme:

![Screenshot of WMaker-Next running in a window](doc/wlmaker-default-screenshot.png)

### What WMaker-Next adds

* Minimizing windows to an icon area, as Window Maker's mini-windows.
* Alt+Tab switcher in a stable order, with optional window thumbnails.
* Exposé: all windows side by side, with a search bar. On a key (eg.
  Logo+Tab) or a hot corner.
* Panes (dock, clip, icon area) placed at any edge, corner or centered, above
  or below the windows; maximized windows keep clear of them.
* Window snapping and tiling to halves and quarters; a geometry box while
  moving or resizing.
* Wallpapers per workspace; a primary display; tooltips.
* Saving and restoring the session's applications; a graceful logout that
  lets applications save their state.
* `xdg-activation`, virtual pointer & keyboard, screen capture for
  screenshot tools, better XWayland window positions, and many fixes.

The installed program is `wmaker-next`. It reads its configuration from
`~/.config/wmaker-next/` (`Config.plist`, `State.plist`, `RootMenu.plist`)
and its data from `${XDG_DATA_DIRS}/wmaker-next/`.

### All the details?

wlmaker's manual applies to WMaker-Next too: http://phkaeser.github.io/wlmaker,
for:

* How to configure it (the files are the same, in `~/.config/wmaker-next/`).
* Startup options.
* Supported Wayland protocols.

### Build & use it!

* From source: Please follow the [detailed build instructions](doc/BUILD.md)
  for a step-by-step guide.

* Once compiled, see the [these instructions](doc/RUN.md) on how to run
  WMaker-Next in a window or standalone, and to configure it for your needs.

## Contributing

Bug reports for WMaker-Next are welcome in this repository. Changes that
belong to wlmaker itself are best contributed upstream. See
[`CONTRIBUTING.md`](CONTRIBUTING.md) for details, and
[code of conduct](CODE_OF_CONDUCT.md) for more.

## License

Apache 2.0, as wlmaker; see [`LICENSE`](LICENSE) for details.
