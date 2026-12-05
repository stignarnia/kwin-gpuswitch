# kwin-gpuswitch

> [!WARNING]
> This project was written with the help of AI.

A KWin plugin that moves Plasma's compositing from one GPU to another during a
running Wayland session. You stay logged in and every app keeps running:
browsers, Electron, GTK and Flutter apps, games, and X11 apps through
Xwayland.

It switches on command, or automatically based on which screens are on.

## Why

On a laptop with two GPUs, KWin composites on one of them for the whole
session. By default it picks the GPU that drives the laptop panel, usually the
integrated one. That saves battery, and costs performance when the screen in
use is plugged into a port wired to the discrete GPU, as the HDMI port is on
many gaming laptops. Each frame of a game then travels like this:

```
game renders on dGPU → copied to iGPU for compositing → copied back to dGPU → HDMI
```

KWin can be told to use another GPU through `KWIN_DRM_DEVICES`, which only
takes effect at the next login. Restarting KWin in place keeps Qt and KDE apps
alive, but closes Chromium, Electron, Firefox, GTK, Flutter and X11 apps.

KWin 6.8 can move compositing to another GPU inside the running process. It
does this when an external GPU is unplugged. kwin-gpuswitch makes that
available on demand and can drive it from your screen setup.

## Tested on

| Device | CPU | iGPU | dGPU |
| --- | --- | --- | --- |
| ASUS ROG Zephyrus G14 2025 (GA403WR) | 24 × AMD Ryzen AI 9 HX 370 w/ Radeon 890M | AMD Radeon 890M Graphics | NVIDIA GeForce RTX 5070 Ti Laptop GPU |
| ASUS TUF Gaming F15 FX506LI | 12 × Intel® Core™ i7-10750H CPU @ 2.60GHz | Intel® UHD Graphics | NVIDIA GeForce GTX 1650 Ti |

## Requirements

- KDE Plasma 6.8 or newer, Wayland session
- A machine with two or more GPUs
- Build tools: `cmake`, `extra-cmake-modules`, `vulkan-headers`, a C++23
  compiler, and the KWin development headers (included in the `kwin` package
  on Arch Linux)

On Arch Linux and derivatives (CachyOS, EndeavourOS, Manjaro) a pacman hook
rebuilds the plugin after every KWin update. Other distributions are
supported with a manual rebuild step, see [Updates](#updates).

## Install

```sh
git clone https://github.com/stignarnia/kwin-gpuswitch.git
cd kwin-gpuswitch
sudo ./install.sh
```

The installer builds the plugin against your installed KWin, installs it, sets
up the rebuild hook and loads the plugin into your running session. There is
no need to log out.

Login screens that run their own KWin (Plasma Login Manager, SDDM) load the
plugin as well; there it stays inactive and changes nothing.

Installed files:

| File | Purpose |
| --- | --- |
| `/usr/lib/qt6/plugins/kwin/plugins/kwin_gpuswitch.so` | the plugin |
| `/usr/local/src/kwin-gpuswitch/` | source, kept for rebuilds |
| `/usr/local/lib/kwin-gpuswitch/rebuild` | rebuild script |
| `/etc/pacman.d/hooks/90-kwin-gpuswitch.hook` | rebuilds after KWin updates (Arch) |
| `/usr/local/bin/kwin-gpu` | command-line tool |

## Usage

```sh
kwin-gpu status          # current GPU, all GPUs and the screens each one drives
kwin-gpu nvidia          # composite on the NVIDIA GPU
kwin-gpu amd             # composite on the AMD GPU
kwin-gpu discrete        # vendor-neutral names work too:
kwin-gpu integrated      #   discrete, integrated, nvidia, amd, intel
kwin-gpu 0000:64:00.0    #   or a PCI address
kwin-gpu auto on|off     # turn automatic switching on or off
```

`kwin-gpu` runs as your user and talks to KWin over D-Bus.

The screen flickers for a fraction of a second while KWin sets up rendering
on the new GPU. Windows, their contents and their positions stay as they are.
If Plasma's shell (panels, wallpaper, desktop widgets) renders on the old GPU,
it is restarted right after so that it renders on the new one; it is back
within a couple of seconds. Without that restart KWin would copy every update
of the panels and wallpaper from the old GPU, which costs frames on the new
one. Latte Dock gets the same treatment when it is running, and so does any
other app listed in `RestartApps` (see [Configuration](#configuration)).
systemd allows the shell three starts per minute, so restarts are kept at
least 31 seconds apart: a second switch within that time restarts them a
little later.

An app is restarted only when it runs as a systemd service of its own, as
Plasma's shell does and as apps started from Autostart do. An app started from
a terminal or an app launcher can't be restarted that way and stays on the old
GPU until you restart it.

### Automatic switching

Automatic switching is on by default. It runs once at login, and again shortly
after any change to your screens: a monitor plugged in or out, a screen turned
on or off, the lid closed. It looks at the screens that are on:

- All of them driven by the same GPU: KWin composites on that GPU. A single
  monitor on an HDMI port wired to the dGPU gives the dGPU. The laptop panel
  alone gives the iGPU.
- Spread across GPUs: KWin composites on the fallback GPU, the integrated one
  by default. A mixed setup always needs a copy between GPUs, and the
  integrated GPU is the conservative place to do it.
- No screen on: no change.

The plugin reads from the kernel which port is wired to which GPU, so there is
no per-laptop configuration. MUX switch modes, such as ASUS "Ultimate" mode
moving the laptop panel to the dGPU, are handled the same way.

A manual `kwin-gpu <gpu>` overrides the automatic choice until your screen
setup changes.

### Configuration

`~/.config/kwingpuswitchrc`:

```ini
[General]
AutoSwitch=true        # automatic switching on/off
FallbackGpu=auto       # GPU for mixed setups: auto (= integrated) or a PCI address
SettleDelayMs=1500     # how long to wait after the last screen change before deciding
RestartApps=plasmashell,latte-dock,latte-dock-ng   # apps restarted on the new GPU after a switch
```

`RestartApps` takes executable names. Apps in the list that aren't installed
or running are skipped. An empty value turns the restarts off.

Changes apply immediately.

## Running apps

- Every app keeps running. No app loses its connection to KWin.
- Open apps keep rendering on the GPU they started on. KWin displays them
  from either GPU by copying each update of their windows to the compositing
  GPU, which costs some performance while they redraw.
- Native Wayland apps started after a switch default to the new GPU. Restart a
  browser or Electron app to move it.
- X11 apps, such as the Steam client and older games, render through
  Xwayland, which keeps its GPU for the whole session. Start X11 apps with
  `prime-run` (or the `__NV_PRIME_RENDER_OFFLOAD` variables) to put them on
  the dGPU. For Steam games, set `prime-run %command%` as the launch option.
- Vulkan games (Proton, DXVK, native Vulkan) usually choose the discrete GPU
  themselves, whatever KWin uses. With the game, KWin and the monitor on the
  same GPU, frames never cross between GPUs.

## Suspend and hibernate

The plugin takes no part in suspend or hibernate; KWin stays on whatever GPU
it uses. Whether the discrete GPU's outputs survive sleep depends on the
driver setup. On the ROG Zephyrus G14 (NVIDIA open kernel modules 615, s2idle,
hibernation to an encrypted swap file) this needed:

- NVIDIA video memory preservation (`nvidia.NVreg_PreserveVideoMemoryAllocations=1`)
  with `nvidia-suspend`, `nvidia-resume` and `nvidia-hibernate` enabled.
  Without it, the HDMI output on the NVIDIA GPU stayed dead after resume until
  a reboot.
- No NVIDIA modules in the initramfs. With preservation on, an NVIDIA driver
  loaded before the hibernation image is restored refuses to freeze and the
  restore fails.
- No device wake sources armed while entering hibernation. A wake event from
  the NVIDIA GPU's PCIe root port made the kernel roll back instead of
  powering off, and the rollback left the machine hung.

These are system settings outside this project, and other machines may need
something different.

## Updates

KWin binary plugins must be built for the exact KWin version they run in.

- Arch-based systems: the pacman hook rebuilds the plugin right after every
  `kwin` update. Nothing to do.
- Other distributions: run `sudo /usr/local/lib/kwin-gpuswitch/rebuild` after
  each KWin update.

If a rebuild fails, for example because a KWin release changes something the
plugin depends on, your session still starts normally: KWin only loads
plugins built for its own version. Live switching is unavailable until a
rebuild succeeds. In that state `kwin-gpu` reports the problem and changes
nothing; it never restarts KWin. See `kwin-gpu status` and
`journalctl -t kwin-gpuswitch`.

## D-Bus API

Service `org.kde.KWin`, object `/GpuSwitch`, interface `org.kde.KWin.GpuSwitch`.

| Member | Kind | Description |
| --- | --- | --- |
| `Current` | property `s` | PCI address of the GPU KWin composites on |
| `Gpus` | property `a(sss)` | PCI address, vendor and device node of every GPU |
| `AutoSwitch` | property `b`, writable | automatic switching on/off |
| `SwitchTo(s gpu)` | method → `b` | switch to a GPU (PCI address, device node, or `discrete`/`integrated`/`nvidia`/`amd`/`intel`) |
| `Switched(s gpu, s reason)` | signal | emitted after every switch; reason is `manual` or `auto` |

```sh
qdbus6 org.kde.KWin /GpuSwitch org.kde.KWin.GpuSwitch.SwitchTo discrete
```

## Uninstall

```sh
sudo ./uninstall.sh
```

This unloads the plugin from the running session and removes every installed
file. From the next login KWin uses its default GPU choice.

## Troubleshooting

- `kwin-gpu status` says the plugin is not loaded: run
  `sudo /usr/local/lib/kwin-gpuswitch/rebuild`, then `kwin-gpu status`.
- Plugin and KWin log for the current boot:
  `journalctl --user -u plasma-kwin_wayland -b | grep -i -e gpuswitch -e "primary GPU"`
- Rebuild log, written by the pacman hook and the rebuild script:
  `journalctl -t kwin-gpuswitch`

## How it works

When an external GPU is unplugged, KWin 6.8 stops compositing, picks a new
primary GPU and starts compositing again within the same process. The Wayland
socket, the client connections and Xwayland stay up throughout.
kwin-gpuswitch runs the same sequence with the GPU you choose. All rendering
is KWin's own code; the plugin only selects the GPU.

## License

GPL-2.0-or-later, the same as KWin, which it links against.
