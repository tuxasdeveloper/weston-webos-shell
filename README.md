# weston-webos-shell

A shell plugin that lets [Weston](https://gitlab.freedesktop.org/wayland/weston)
take the place of `luna-surfacemanager`, the Qt-based compositor of webOS OSE.
Neither Weston nor this plugin uses Qt.

Apps need no changes. They find the same Wayland protocols and the same Luna
service, `com.webos.surfacemanager`.

This is an independent project. It is not affiliated with LG Electronics or
with the Weston project.

## What it provides

| Part | Provided |
|---|---|
| webOS protocols | `wl_webos_shell`, `wl_webos_foreign` (video windows), `wl_webos_surface_group_compositor`, `wl_webos_input_manager`, `wl_webos_tablet`, and text input for apps and the on-screen keyboard |
| Standard shells | `wl_shell`, which Weston no longer has, and `xdg-shell` through libweston |
| Luna service | `getForegroundAppInfo`, `captureCompositorOutput`, `setAppMirroring`, `getAppMirroring`, `setCursor` |
| Window behaviour | Window types and their stacking, Home and Settings keys, edge gestures, the webOS cursor rules, frame callbacks for hidden windows |
| Startup | The ready files, the `lsm-ready` event and the systemd notification that the rest of webOS waits for |

The window behaviour follows the "auto" UX of webOS OSE.

## Status

Tested on webOS OSE in QEMU x86-64: startup, the Home app, web apps, a Flutter
app, the on-screen keyboard, and YouTube (Cobalt) with video and sound.

Known limits:

- It has not been tested on real hardware such as the Raspberry Pi.
- App mirroring to a second display is missing. `setAppMirroring` always
  returns an error.
- The on-screen keyboard of webOS OSE, MaliitServer, is a Qt program of its
  own. It works with this shell, but an image that has it still contains Qt.
- There is no Yocto recipe yet.

## Build

You need Meson, a C compiler, `wayland-scanner` and:

- Weston 15 (`libweston-15` and its protocols)
- `wayland-server`, `wayland-client`, `wayland-cursor`
- `libdrm` (headers only), `libpng`, `libjpeg`
- `wayland-webos-server` from
  [webos-wayland-extensions](https://github.com/webosose/webos-wayland-extensions)
- for the Luna service: `luna-service2`, `pbnjson_c`, `glib-2.0`

```sh
meson setup build
ninja -C build
ninja -C build install
```

To build on a computer without the webOS libraries, leave out the Luna service
with `-Dluna=disabled`.

## Use on webOS

The installed files replace those of `luna-surfacemanager`:

- `webos-shell.so` goes to Weston's module folder.
- `surface-manager-weston.sh` writes a `weston.ini` from the settings of the
  webOS configuration service and starts Weston. Let
  `surface-manager-daemon.service` run it as its `ExecStart`. Settings of your
  own go in `/etc/surface-manager.d/weston.ini`.
  `/etc/surface-manager.d/weston.env` can set `WEBOS_WESTON_BACKEND=wayland` to
  run as a window on another Wayland desktop, and `WESTON_OPTIONS`.
- `com.webos.surfacemanager.role.json` and `com.webos.surfacemanager.service`
  let `/usr/bin/weston` own the Luna name. They must replace the files with
  the same names, because the Luna hub refuses a second role for one name.

The script starts Weston with the built-in backend of libseat, as webOS has no
login session. libseat must be built with that backend.

## Tests

The tests run the shell in a headless Weston and look at it from the side of an
app. They need no webOS, but `wayland-webos-client`, `wayland-protocols`,
Python 3 and Pillow.

```sh
meson setup build -Dluna=disabled
ninja -C build
python3 tests/run.py /usr/bin/weston build/webos-shell.so build/tests/webos-test-client
```

Names of tests at the end of the command run only those. The Luna service is
not covered by these tests.

## License

Apache License 2.0, see [LICENSE](LICENSE) and [NOTICE](NOTICE).
