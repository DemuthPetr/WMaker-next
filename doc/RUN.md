# Running WMaker-Next

If not done yet, please follow the [detailled build instructions](BUILD.md) to
build and install from source.

The commands below assume that dependencies and `wmaker-next` were installed to
`${HOME}/.local`.

Once running: Press `Ctrl-Window-Alt+T` to open a terminal (`foot`), or
`Ctrl-Window-Alt+Q` to exit.

## Option 1: Run in a window

The most accessible option is to run WMaker-Next in a window in your
already-running graphical environment. It can run both on a X11 or a Wayland
session.

```bash
${HOME}/.local/bin/wmaker-next
```

## Option 2: Run from a Linux virtual terminal

> [!IMPORTANT]
> Make sure your distribution has `seatd` installed and running.

```
${HOME}/.local/bin/wmaker-next
```

Note: You may need to `su -c "pkill seatd"` to stop `seatd` after you're done.

## Option 3: Run as wayland session

> [!NOTE]
> As of 2024-07-14, this appears to work only with Wayland-only display
> managers. `gdm3` has been found to work, but `lightdm` did not.

> [!IMPORTANT]
> It is not yet recommended to run WMaker-Next as your only compositor. This
> approach will not work if dependencies are not all operating correctly, and
> is hardest to debug.

* Copy `${HOME}/.local/share/wayland-sessions/wmaker-next.desktop` to `/usr/share/wayland-sessions/wmaker-next.desktop`
* Restart your session manager, to reload the sessions.

The desktop entry will execute `${HOME}/.local/bin/wmaker-next`.

## Customize it!

* [etc/Config.plist](../etc/Config.plist) is the where keyboard options, key
  bindings, screensaver details and more can be configured. That file in the
  source tree is the compiled-in default.

  To extend: Create a copy of the file to `~/.config/wmaker-next/Config.plist` and
  modify it according to your needs. Or, move it somewhere else and call
  `wmaker-next` with the `--config_file=...` arugment.

* [etc/Themes/Default.plist](../etc/Themes/Default.plist) is the compiled-in
  default theme. With [etc/Themes/Debian.plist](../etc/Themes/Debian.plist),
  there is an alternative theme you can use -- or extend it on your own.

  Run `wmaker-next` with `--theme_file=...` to use an alternative theme. Or create
  your own in `/etc/xdg/wmaker-next/Themes/Default.plist` or
  `~/.config/wmaker-next/Themes/Default.plist`.

* [etc/RootMenu.plist](../etc/RootMenu.plist) defines the contents of the
  root menu. To customize, copy to `~/.config/wmaker-next/RootMenu.plist` or
  provide via the `--root_menu_file` argument.

* [etc/State.plist](../etc/State.plist) stores state of dock and clip. To
  customize, copy to `~/.config/wmaker-next/State.plist` or provide via the
  `--state_file` argument.

* To run X11 applications in WMaker-Next, XWayland must be enabled. It is
  compiled in, if the `xwayland` package is installed. In that case, use the
  `--start_xwayland` option. The `DISPLAY` environment variable will be set
  suitably.

* To make WMaker-Next look well on a high-resolution screen, you can either
  set the `Output` `Scale` in [etc/Config.plist](../etc/Config.plist) (and
  use `--config_file=...`). This will scale all surfaces.

  Or, you can configure the theme with larger decorations & fonts, as is done
  in [etc/Themes/Debian.plist](../etc/Themes/Debian.plist). That approach will
  not scale application surfaces.

# Debugging issues

> [!NOTE]
> Run `wmaker-next` with the `--log_level=DEBUG` argument to get more verbose debug
> information.

1. `wmaker-next` fails with an *ERROR* log of `Could not initialize renderer`.

    This indicates that `wlroots` was unable to pick a suitable renderer. For
    triaging & debugging, try the following:

    1. Verify whether another `wlroots`-based compositor [^1] starts up. If
        not, it's a `wlroots` issue, please follow up there.

    2. Try using a different renderer, eg. by setting `WLR_RENDERER=pixman` [^2].

    If that does not help: Please file an issue, including a full paste of your
    the configuration & build log, and of the startup attempt.

[^1]: https://gitlab.freedesktop.org/wlroots/wlroots/-/wikis/Projects-which-use-wlroots#compositors
[^2]: https://gitlab.freedesktop.org/wlroots/wlroots/-/blob/master/docs/env_vars.md?ref_type=heads
