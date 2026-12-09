# XDisplay-Agent-Linux

A Linux host for using an iPad as a **wired, independent second display** with the official Splashtop Wired XDisplay app. It sends a VKMS virtual output over USB rather than mirroring a physical screen. This is an independent project, not affiliated with Splashtop.

## Requirements

- Linux with DRM/VKMS, a **niri** Wayland session, and an active `usbmuxd` service. The host does not start the service or pair the iPad for you.
- Python 3 with PyGObject, GTK 4 (4.10 or newer), and libadwaita (1.4 or newer). Automatic mode needs a StatusNotifierItem tray host; manual mode does not.
- To build: a current stable Rust toolchain with Cargo (tested with Rust 1.100), Make, a C compiler, `pkg-config`, and the development headers for libdrm, libwayland-client and libturbojpeg.
- An iPad with the official Wired XDisplay app and a data-capable cable. Only connect one candidate USB device at a time. A graphical Polkit agent is needed if a VKMS operation requires temporary authorization.

## Release downloads (Linux x86_64)

Download from [GitHub Releases](https://github.com/AL-A-V-Parseval/XDisplay-Agent-Linux/releases). These builds target Ubuntu 24.04 or compatible systems with glibc 2.39+; niri, VKMS and a running usbmuxd are still required.

- **`.deb`**: install with `sudo apt install ./xdisplay-agent-linux_*_amd64.deb`, then launch `xdisplay-agent-linux` or use the application menu. This also installs the system reader.
- **`.tar.gz`**: unpack it and run `./xdisplay-agent-linux` from the extracted directory.
- **`.AppImage`**: `chmod +x XDisplay-Agent-Linux-*.AppImage`, then run the downloaded file. If FUSE is unavailable, pass `--appimage-extract-and-run`.

The archive and AppImage use system Python/PyGObject, GTK/libadwaita, libdrm and libturbojpeg. On Ubuntu 24.04, install `python3-gi gir1.2-gtk-4.0 gir1.2-adw-1 libdrm2 libwayland-client0 libturbojpeg0 pkexec kmod usbmuxd` with `apt`. Use `--check-runtime` to check the GUI and native dependencies without accessing hardware. When using temporary authorization, install the reader from the matching tar archive as described below; the portable formats do not install privileged components automatically.

## Build and run

```sh
make
/usr/bin/python3 -B linux-host/panel.py
```

The build writes executable files only inside the checkout. Do not launch the panel or Rust backend with `sudo`.

1. Open Wired XDisplay on the iPad and connect it by USB.
2. The panel starts automatic connection once the tray host is ready. To change resolution, scale, or input settings, pause the session, change the values, and resume automatic connection. The selected resolution must match the app's negotiated dimensions.
3. Close the window to keep the session in the tray. Use the tray menu to reopen, pause, or quit. If the cable is unplugged, the backend releases its capture and encoding resources before waiting for reconnection.

With a working tray host, closing the window hides it even when idle; use Quit in the tray menu or Ctrl+Q to exit. **静默启动** remembers whether to show just the tray icon on the next startup, including starts from an existing desktop autostart entry. It does not create a login autostart entry or suppress system authorization. Without a tray host the window remains accessible, automatic connection does not start, and closing the window exits normally. The panel allows temporary VKMS reader authorization by default, but checks ordinary-user framebuffer access first. Only a valid selected VKMS framebuffer whose handle is withheld triggers Polkit; other probe errors fail without elevating. You can turn the fallback off.

Bounded manual streams remain available in the backend CLI and the explicit diagnostic window. By default, the panel and automatic mode only clean up outputs they enabled. The kernel module is not unloaded, and the last active desktop display is protected. The host rejects ambiguous USB or VKMS targets and does not install a service or configure login autostart.

## Optional VKMS boot preload and USB-managed output

Use **设置预载 → 开启预载** in the panel to request one-time administrator authorization for the app-owned `/etc/modules-load.d/xdisplay-vkms.conf`. The `.deb` installs the dedicated configuration helper but does not activate preload automatically. For a source checkout or the extracted portable archive, an administrator can install its `vkms-boot-config` helper at `/usr/lib/xdisplay-agent-linux/vkms-boot-config` as root-owned mode 0755 under root-owned, non-user-writable directories. In a source checkout the helper is under `packaging/`. The helper does not overwrite unrelated configuration. **取消本应用的预载** removes only the app-owned file; neither operation loads or unloads the current module.

After VKMS has been loaded, turn on **随 USB 连接启停 VKMS 输出**, then start automatic connection (CLI: add `--manage-vkms-output` to `auto --confirm`). This mode manages the unique verified VKMS output even if it was already active. It turns the output off when usbmuxd confirms no USB device, enables it once the single USB candidate's Wired XDisplay App is reachable, and closes it after the session ends, including on unplug or pause. USB discovery errors and multiple candidates are not treated as evidence that no device is connected. Keep the tray session running for this behavior; boot preload does not start the panel at login. This eliminates module-load prompts in managed mode, not the separate authorization that the current DRM reader may still need.

## One authorization per automatic session

Temporary reader authorization requires the dedicated helper in a root-owned system directory. The `.deb` already installs it. Otherwise, build as a normal user or extract the matching tar archive, then install only this binary once:

```sh
make
sudo install -d -o root -g root -m 0755 /usr/lib/xdisplay-agent-linux
sudo install -o root -g root -m 0755 linux-host/vkms-read /usr/lib/xdisplay-agent-linux/vkms-read
```

After reopening the panel, start automatic connection. After a successful iPad handshake, the app starts the Polkit helper only if the kernel withheld the framebuffer handle; subsequent reconnections can reuse the same helper when needed. The [Linux DRM API](https://docs.kernel.org/gpu/drm-uapi.html#c.DRM_IOCTL_MODE_GETFB2) normally withholds handles from clients that are neither DRM master nor privileged. Opening the DRM node (including via the `video` group) is not enough. The app does not take DRM master or change system authorization policy. Disconnect closes DRM handles and releases frame buffers before output cleanup. Pausing, quitting, or ten minutes without a capture session ends the helper; the next connection may require authorization again. If VKMS is not loaded, loading it can require a separate authorization. Manual test mode still uses one reader per test. No password, reusable Polkit grant, or service is installed; the system copy is not setuid. Reinstall it when updating the helper.

## Scope and testing

JPEG video only; no H.264, native multitouch, audio, or Android support. The GTK panel's experimental single-point touch switch defaults to on for manual and automatic sessions. Turn it off before starting a session for video only; diagnostic sessions keep it off. The Rust CLI still requires `--single-touch` explicitly on `stream` or `auto`. Input requires niri and a verified `Virtual-1`; it forwards left clicking and dragging, plus experimental two-axis scrolling. Tap the intended target on the iPad first; scrolling moves the pointer back to that anchor. No right click, pinch, independent touch contacts, or `/dev/uinput`. Scroll direction and gain still need live iPad verification. Stop the test before rearranging outputs; if the helper cannot bind or complete input, it disables input without ending video. This is not compositor-enforced isolation: live output removal can race with a pointer event. Continuous tray operation and reconnection are covered by offline tests; long-running real-iPad tray use has not been validated. The ordinary stream does not save frames. Optional diagnostics are separate and not enabled in the default build.

```sh
make test
```

Tests use synthetic peers and frames; no iPad or VKMS device is required. Running the full GTK tests also requires `dbus-run-session` and Xvfb. See [LICENSE](LICENSE) for the project's WTFPL v2 terms. Dependencies retain their own licenses.
