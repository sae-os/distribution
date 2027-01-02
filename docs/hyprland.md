# Hyprland on SaeOS

[Hyprland](https://hypr.land) 0.57.2 runs on the RX 570 of the
[hardware lab](polaris.md) and [in QEMU](#in-qemu), on top of the
[Aquamarine](aquamarine.md) backend. Its animations, blur, shadows and rounded
corners run at 60 frames per second in 1280x720, and frames reach the display
without a copy.

![Hyprland with foot](images/hyprland.png)

## Build and test

```sh
make hyprland-ports        # target/hyprland/sysroot
make hyprland-test         # load it and check the config in QEMU
make hyprland-virgl-test   # use it in QEMU, with the GPU of the host
make hyprland-venus-test   # the same with a Vulkan program
make hyprland-native-test  # both with the driver of an AMD GPU in the guest
make iso ISO_PROFILE=hyprland OUTPUT=target/live-hyprland.iso
make polaris-hyprland-iso  # original initramfs-only lab image
```

`hyprland-test` needs no GPU and does not start the compositor.
`hyprland-virgl-test` opens windows, takes screenshots, switches terminals and
measures the frame rate. It needs the D-Bus display of QEMU and a GPU on the host.
Both images need ImageMagick on the host, which scales the
wallpaper to the display. The original has 7680x4320 pixels, and decoding it
would add 5 seconds and 130 MiB to every start.

`sources/ports/hypr/hyprland.sh` pins and checks every source archive. Besides
Hyprland, it builds hyprlang, hyprgraphics, hyprcursor, Lua 5.5, re2, muParser,
Little CMS, glslang, libzip, glaze, toml++ and grim. The image has their
licenses in `/usr/share/licenses`.

## In QEMU

The same live image runs on an RX 570 and in QEMU, where the GPU of the host does
the drawing through [VirGL](usage.md#virgl).

```sh
make iso ISO_PROFILE=hyprland OUTPUT=target/live-hyprland.iso
make iso-run OUTPUT=target/live-hyprland.iso
```

QEMU opens a window. Log in as `sae`, and Hyprland starts in it. Ctrl+Alt+G gives
the keyboard to the window or takes it back, so that keys with Super reach Hyprland.

With `make iso-run GPU=native`, an AMD GPU of the host draws everything through its
own [driver](usage.md#native-context) in the guest. With `GPU=venus`, programs can use [Vulkan](usage.md#vulkan) as well.
Hyprland itself keeps drawing with OpenGL. Run `vkcube` in a terminal to try it. On an
RX 570, Vulkan works without any option.

In virt-manager, set *Video* to Virtio with *3D acceleration*, and *Display Spice*
to listen type *None* with *OpenGL*. It has no setting for Vulkan. Keep the CPU on
*host-passthrough* or the RNG device, since Hyprland needs random numbers from one
of them.

## Use it

On a PC, connect the monitor to the HDMI port of the RX 570. Text and Hyprland
both appear there, and either graphics card can be the first display in the
firmware setup. If it is the RX 570, the monitor is dark for a moment while the
driver resets the card. The messages from that time are shown afterwards. The
driver needs VT-d.

The live profile starts Hyprland after the `sae` account logs in on
`tty1`. On the original lab image, log in on `tty1` or `tty2` and run
`start-hyprland`. After a crash, this starts
Hyprland again in safe mode with the config of the image. Leave it and start it
again to use your own. The report of a crash is in `~/.cache/hyprland`. It has
no backtrace, as SaeOS has no `execinfo.h`.

The config is `/etc/xdg/hypr/hyprland.lua`. Copy it to
`~/.config/hypr/hyprland.lua` to change it, then run `hyprctl reload`.

| Keys | Action |
| --- | --- |
| Super+Return | Open foot |
| Super+Shift+Q | Close the window |
| Super+arrows or H, J, K, L | Move the focus, with Shift the window |
| Super+1 to 9 | Go to a workspace, with Shift take the window along |
| Super+V, F, T | Float, fullscreen, turn the split |
| Super+S | Show the scratchpad, with Shift put the window there |
| Super and a mouse button | Move the window (left) or resize it (right) |
| Super+Shift+C, E | Reload the config, leave Hyprland |

`grim picture.png` takes a screenshot.

## Differences

The patches leave out what SaeOS has no library or kernel interface for.

- No XWayland, `hyprpm`, hyprpaper or dialogs from hyprland-guiutils.
- The config is not watched, as there is no inotify.
- No cursor themes. The pointer is the one that is built into Hyprland.
- Images can be PNG or BMP. There is no JPEG, WebP, GIF, AVIF or SVG.
- No libinput settings such as acceleration, no touchpads and no mouse wheel.
- No bell, input capture, DRM leases or gsettings.
- Keymaps use the first text format, which libxkbcommon 1.7 knows.
- The [limits of the backend](aquamarine.md#limits) apply: one mode at 60 Hz, no
  cursor plane, gamma, HDR or adaptive sync.
