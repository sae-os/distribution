# Aquamarine on SaeOS

[Aquamarine](https://github.com/hyprwm/aquamarine) is the library through which
Hyprland uses displays and input devices. The port gives it a SaeOS backend, so
it needs no KMS, libinput, libseat or udev. [Hyprland](hyprland.md) is a port of
its own.

The pinned versions are Aquamarine 0.16.0 and hyprutils 0.14.5. Both use the
shared C++ runtime from `sources/ports/cxx`, which has exceptions.

## Build and test

```sh
make hypr-ports        # target/hypr/sysroot
make cxx-test          # the C++ runtime
make hypr-test         # the backend in QEMU
make polaris-hypr-iso  # aq-demo with Sway and the Vulkan tools, for the lab
```

`hypr-test` checks 1,000 frames, 50 restarts in one process, 20 VT switches, a
seat that is taken away, injected keys and mouse events, and outputs that
appear, disappear and change size. It needs a QEMU with the D-Bus display.

`aq-demo` draws moving shapes. Run it on `tty1` or `tty2`, press keys, move the
mouse, and press Esc to leave.

## Use the backend

Request `AQ_BACKEND_SAEOS` in `CBackend::create`. The backend takes the seat of
the terminal that the program runs on, so the program must be its foreground
job.

| Variable | Effect |
| --- | --- |
| `SAEOS_VT_TTY` | Take the seat of this terminal instead of `/dev/tty`. |
| `SAEOS_GPU_DEV` | Open this modeset device without a seat. There is no input. |

With a render node, buffers come from GBM and reach the display without a
copy. If there are several GPUs, the backend prefers one that can show them. Without
one, `CSaeosAllocator` gives buffers that the CPU draws into, but
only to the swapchain of an output.

On Polaris, Mesa has no format modifiers. Aquamarine then logs "Allocating with
modifiers failed" as an error and asks for a linear buffer instead, which is
what the display needs.

A commit can carry a fence for the drawing. The backend adds it to the DMA-BUF
of the frame, and the kernel flips once it is done. Without a render node,
`supportsExplicit` is false.

`CSession::active`, its `changeActive` signal and `switchVT` work as on Linux.
Frames cannot be committed while another VT is active. When the VT comes back,
the backend shows the last frame again and asks for a new one.

## Limits

- One XRGB8888 or ARGB8888 plane with a linear layout, at exactly the size of
  the mode. There is no cursor plane, so consumers draw the cursor.
- No fence for the end of a frame, gamma tables, color matrix, HDR, adaptive
  sync or immediate presentation. A commit that asks for one of these fails.
- The kernel does not report refresh rates or monitor names. Modes claim 60 Hz.
  VirtIO finishes a frame at once, so the backend paces it at that rate.
- The seat reports three mouse buttons and no wheel.
