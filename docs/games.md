# Games on SaeOS

[SuperTuxKart](https://supertuxkart.net) 1.5 runs in Hyprland on an RX 570 or in
QEMU, with its modern renderer (OpenGL ES 3) or with Vulkan, and with sound. It uses
SDL 2.32.10 with the Wayland and OSS (`/dev/dsp`) drivers of SDL. MojoAL turns OpenAL
calls into SDL audio. Shaderc 2026.1 compiles the shaders for Vulkan.

![A race in SuperTuxKart](images/supertuxkart.png)

## Build and test

```sh
make games-ports   # target/games/sysroot
make games-test    # sound and a race without graphics in QEMU
make games-venus-test   # two races in Hyprland in QEMU, with OpenGL and Vulkan
make games-native-test  # the same with the driver of an AMD GPU in the guest
make iso ISO_PROFILE=games OUTPUT=target/live-games.iso
make iso-run GPU=venus OUTPUT=target/live-games.iso   # play in QEMU
```

The first build downloads the release of SuperTuxKart with all tracks (726 MB).
`games-test` plays tones through SDL and OpenAL on both kinds of sound card and
checks the recording. Then the computer drives a race with three karts.
The last two need the D-Bus display of QEMU and a GPU on the host. They leave
pictures of the races in `target/venus`.

## Play

Write the image to a USB stick or copy it to a Ventoy stick, or start it in QEMU.
See [Hyprland](hyprland.md) for the setup of both. Log in on `tty1`, open a
terminal with Super+Return and run:

```sh
supertuxkart
```

The game opens in fullscreen. The arrow keys drive, Space fires, N uses
nitro, V skids and Escape opens the menu.

To go straight to a race:

```sh
supertuxkart --track=olivermath --numkarts=5 --laps=3 --race-now
```

### Vulkan

```sh
supertuxkart --render-driver=vulkan
```

The game remembers this. `--render-driver=opengl` goes back, and so does *Render
driver* in Options, Graphics, Custom settings. In QEMU, this needs `GPU=venus` or
`GPU=native`, see [Vulkan](usage.md#vulkan).

### Best graphics

An RX 570 also runs the best graphics. Raise the level in Options, Graphics,
or start the game with:

```sh
supertuxkart --enable-dynamic-lights --enable-hd-textures --enable-bloom --enable-glow --enable-mlaa --enable-light-shaft --enable-ibl --enable-ssao --shadows=2048 --anisotropic=16
```

Settings and progress are in `~/.config/supertuxkart`. On a live system that is in
memory, so they are gone after a restart.

## Limits

- No online play and no add-ons. The network functions fail.
- No gamepads. Use the keyboard.
- Sound goes to the analog output of the PC. There is none over HDMI.
- The display has 1280x720 pixels at 60 Hz.
- The driver uses 228 MiB of the graphics memory directly and up to 1 GiB of
  the memory of the PC. If the game asks for more, it ends or shows errors.
