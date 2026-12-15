# GetShot

A screenshot tool for X11 that stays out of the way. It is made with XFCE in
mind, and is the X11 sibling of [Jabo](../jabo), which does the same on KDE
Plasma under Wayland.

You press a key, you get a screenshot on the clipboard, ready to paste.
No window opens, nothing asks what to do next, and no file is left behind
unless you ask for one.

There are three modes, meant to be bound to keys:

| Mode | What it captures |
| --- | --- |
| `getshot region` | A rectangle you drag out on a frozen screen |
| `getshot window` | The active window |
| `getshot monitor` | The active monitor |

A fourth, `getshot all`, captures every monitor into one image.

The active monitor is the one the active window is on. When no window is
active (the desktop has the focus, say) it is the one the pointer is on.

## Region mode

The only mode with an interface. The screen freezes and sinks into a cold,
drained dark; whatever you drag over is lit back up in full colour inside a
thin bone-white frame. A small tab standing on its top left corner shows the
size in pixels. Against the top of the screen the tab hangs under the bottom
left corner instead, and goes inside only when there is no room there either.

| Input | Effect |
| --- | --- |
| Drag | Select. Releasing the button takes the screenshot |
| Hold `Space` while dragging | Move the whole selection |
| `Esc` or right click | Cancel |

The screen is captured *before* the overlay appears, and the saved pixels are
exactly the ones you selected: the frame is drawn outside the selection, never
on top of it.

A selection lives on one monitor; it cannot span two.

The ornaments follow the `Xft.dpi` setting (XFCE's **Appearance → Fonts →
DPI**), so they keep their size on a dense screen. `--scale` overrides it.

## Installing on NixOS

Add the flake as an input and put the package in your system packages:

```nix
{
  inputs.getshot.url = "path:/mnt/struct_1/code/getshot";

  outputs = { nixpkgs, getshot, ... }: {
    nixosConfigurations.myhost = nixpkgs.lib.nixosSystem {
      modules = [
        ({ pkgs, ... }: {
          environment.systemPackages = [
            getshot.packages.${pkgs.stdenv.hostPlatform.system}.default
          ];
        })
      ];
    };
  };
}
```

There is also an overlay (`getshot.overlays.default`, which adds
`pkgs.getshot`), and for a quick install without touching the system
configuration:

```sh
nix profile install .
```

## Installing anywhere else

GetShot needs `libxcb` with its `shm`, `randr`, `xfixes`, `composite`,
`shape`, `present` and `xinput` parts, `xcb-util-cursor`, `cairo` and `libpng`, and is built with
Meson. On Debian and its relatives every one of those xcb parts is a separate
`-dev` package, and Meson stops at the first one that is missing, so install
the whole list in one go:

```sh
# Debian, Ubuntu, Mint, Xubuntu:
sudo apt install build-essential meson ninja-build pkg-config libxcb1-dev \
  libxcb-shm0-dev libxcb-randr0-dev libxcb-xfixes0-dev libxcb-composite0-dev \
  libxcb-shape0-dev libxcb-present-dev libxcb-xinput-dev libxcb-cursor-dev \
  libcairo2-dev libpng-dev

meson setup build
ninja -C build
sudo ninja -C build install
```

## Trying it without installing

```sh
./run.sh            # region capture
./run.sh window
./run.sh monitor
./run.sh --help
```

`run.sh` builds the flake and passes its arguments on to `getshot`.

## Binding the keys

In XFCE, open **Settings → Keyboard → Application Shortcuts**, press **Add**
and create one entry per mode:

| Command | Suggested key |
| --- | --- |
| `getshot region` | `Print` |
| `getshot window` | `Super+Print` |
| `getshot monitor` | `Shift+Print` |

XFCE's own screenshooter owns the `Print` keys by default. The dialog offers
to reassign a key that is taken; or remove the `xfce4-screenshooter` entries
from the same list first.

The same from a terminal:

```sh
xfconf-query -c xfce4-keyboard-shortcuts -n -t string -p '/commands/custom/Print' -s 'getshot region'
xfconf-query -c xfce4-keyboard-shortcuts -n -t string -p '/commands/custom/<Super>Print' -s 'getshot window'
xfconf-query -c xfce4-keyboard-shortcuts -n -t string -p '/commands/custom/<Shift>Print' -s 'getshot monitor'
```

Nothing here is tied to XFCE: any window manager or hotkey daemon that can
run a command will do.

## Options

```
getshot <mode> [options]

  -s, --save           Also save a file, into <Pictures>/Screenshots
  -d, --dir DIR        Also save a file, into DIR
  -f, --file FILE      Also save a file, to exactly FILE
  -c, --no-clipboard   Do not copy the image to the clipboard
  -m, --monitor NAME   Monitor to capture in monitor mode (e.g. DP-1)
  -p, --pointer        Include the mouse pointer
  -w, --wait SECONDS   Wait before capturing
      --shadow         Window mode: include the window's shadow
      --no-decoration  Window mode: leave out the title bar and borders
      --font FAMILY    Region mode: font of the size label (default: monospace)
      --scale FACTOR   Region mode: size of the overlay (default: Xft.dpi / 96)
```

By default nothing is written to disk: the image only goes to the clipboard.
`--save`, `--dir` or `--file` adds a file; bind `getshot region --save` if
you want one every time.

Files are named `ss_20261214_1657.png` and are never overwritten; a second
capture in the same minute becomes `ss_20261214_1657_2.png`.
`<Pictures>` is your XDG pictures folder.

Monitor names are the ones `xrandr --listmonitors` shows. Asking for one that
does not exist lists those that do.

The path of a saved file is printed on standard output, so scripts can pick
it up:

```sh
file=$(getshot region --save) && some-uploader "$file"
```

Exit status is `0` after a capture, `1` on an error and `2` when a region
selection was cancelled.

## Things X11 decides

- **Open menus.** While a menu is open it holds the pointer and the keyboard,
  so keyboard shortcuts do not fire. To capture a menu, start GetShot with a
  delay and open the menu meanwhile: `getshot window --wait 3`.
- **Games.** A game that keeps the mouse to itself (Quake 3, most first
  person shooters) cannot be made to let go of it. Region mode then listens
  to the raw movements of the mouse instead and follows the pointer from
  those, so selecting works as usual. The game hides the mouse cursor; the
  overlay's own reticle shows where you are. The keyboard is not taken from
  the game either, since some full screen games minimise themselves when
  that happens. The game therefore still receives the same movements,
  clicks and keys (`Esc` included), so expect to have turned around and
  fired a shot by the time you are back in it. The same goes for an open menu:
  a click that lands on one of its entries still reaches the menu.
- **Window mode with a compositor.** With compositing on (xfwm4's
  **Window Manager Tweaks → Compositor**, or picom) the window is read on its
  own: nothing that overlaps it gets into the picture, parts that hang off the
  screen are still there, rounded corners come out transparent and so does
  whatever the window itself leaves transparent. With compositing off the
  picture is what is visible of the window on the screen.
- **Shadows.** `--shadow` keeps the shadow of windows that draw their own
  (GTK applications with a header bar); by default it is cut away. The shadows
  xfwm4 or picom put under other windows are painted by the compositor
  straight onto the screen and are not part of the window, so they are never
  included.

## How it works

- **Capture** is a plain `GetImage` of the root window, through the MIT-SHM
  extension when the X server is on the same machine, so the pixels are never
  copied through the socket. A window on its own is read from the off-screen
  pixmap the Composite extension keeps for it, and trimmed with its shape.
- **Monitors** come from RandR 1.5. Mirrored outputs count once.
- **The region overlay** is one override-redirect window per monitor showing
  that monitor's frozen frame, with the pointer and the keyboard grabbed for
  as long as it is up. The picture is kept on GetShot's side and only the parts
  that change are redrawn and sent to the server. Each frame is put together
  out of sight and handed over through the Present extension, one frame per
  refresh of the monitor. Where the overlay covers the whole screen and
  nothing sits in between (one monitor, compositing off or the compositor
  stepping aside for full screen windows) the server swaps frames in whole,
  which cannot tear. Otherwise it copies them in right after a refresh, and
  with a compositor running it is the compositor that decides when the
  screen gets them: if a fast drag tears there, turn on its vertical sync
  (for xfwm4: `xfconf-query -c xfwm4 -p /general/vblank_mode -s glx`, then
  `xfwm4 --replace`). Servers without Present get the changes drawn straight
  to the window.
- **The clipboard.** On X11 the program that owns the clipboard has to stay
  alive to hand the data out, so after a capture a small `getshot-clip`
  process stays in the background. It exits as soon as you copy something
  else. Images too large for one request are handed over in pieces (`INCR`).
  A clipboard manager such as Clipman simply takes a copy, as it does with
  everything else.

The capture code is isolated in `src/x11.c`.

## Building by hand

```sh
nix develop            # or install the dependencies yourself
meson setup build
ninja -C build
```

The build also produces `build/getshot-preview`, which renders the overlay
into PNG files without touching the screen. It is the quick way to work on the
look, all of which lives in `src/render.c`:

```sh
./build/getshot-preview /tmp/out        # hover.png, select.png, ...
./build/getshot-preview /tmp/out 2      # the same at 2x scale
```

## Source layout

| File | Role |
| --- | --- |
| `src/main.c` | Command line, saving, the order of things |
| `src/x11.c` | Capture: the screen, monitors, the active window |
| `src/region.c` | The overlay: X11 windows, pointer and keyboard |
| `src/render.c` | What the overlay looks like |
| `src/image.c` | Pixel format conversion, cropping, PNG encoding |
| `src/clipboard.c` | The background clipboard owner |
| `tools/` | The overlay preview |

The look in `render.c`, the PNG encoder and the command line started out as
Jabo's. Everything that talks to the display is new.

## License

GPL-3.0-or-later. See [LICENSE](LICENSE).
