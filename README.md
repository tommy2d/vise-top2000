# NPO Radio 2 Top 2000 for VISE

**[Nederlandse uitleg en installatie: LEESMIJ.md](LEESMIJ.md)** | **[Download](https://github.com/tommy2d/vise-top2000/releases/latest)**

A plugin for [VISE](https://github.com/letilav0/VISE). Adds the station "NPO Radio 2 Top 2000" to the in-game radio wheel, with the live broadcast of NPO Radio 2.
The Top 2000 runs from Christmas Day to 31 December; the rest of the year the station plays regular NPO Radio 2.

- It is a station of the game itself: the sound comes from the car, is muffled outside it and follows the
  game's radio volume, and all stock stations stay on the wheel.
- The broadcast never pauses. Tune away, or pause the game, and you come back to what is on air now.
- The wheel shows the artist and song (or the programme). A notice shows it too, after you tune in and
  whenever it changes.
- For a song in the Top 2000, the notice adds its place this year and the change from last year, such as
  `Billy Joel - Piano Man (#2, same as in 2025)`. After that comes what the station's site tells about
  the song, in Dutch; not every song has such a text. Both can be turned off in the `.ini`.
- It connects when the game starts and stays connected, so tuning in is instant. That uses about 86 MB an
  hour; set `always_connected = false` in the `.ini` to connect only when you tune in.
- After a dropped connection it reconnects by itself, waiting 1 s at first and up to 30 s.

## Install

Download the zip from the [latest release](https://github.com/tommy2d/vise-top2000/releases/latest) and unzip
it into the folder that holds the runner `.exe`. That puts these files in place:

| File | Goes to |
| :--- | :--- |
| `vise-top2000.asi`, `vise-top2000.ini` | `plugins/` |
| `tile.png` (from `assets/`) | `scripts/top2000/tile.png` |

The settings (stream address, name, tile, volume) are explained in the `.ini`.

## Limits

- Windows builds of VISE only (Wine and Proton included), game build `1.0.2.1`.
- This project does not contain the game or any part of it, and does not help you get it.
- Do not install it together with the Custom Radio plugin: both change the same parts of the game.
- The list and the song texts are read from nporadio2.nl while you play, the way its own pages read them.
  They are not part of this project, and if the site changes, titles go on without them.
- `assets/tile.png` is a plain placeholder, not the station's logo.
- This is a fan project, not made or approved by the NPO, NPO Radio 2 or the makers of the game.

If the game is not as the native station expects (another version, for one), the plugin says why in
`vise.log` and falls back to VISE's own `radio.station_add`. The station then replaces a stock one, WKTT
first, and plays over the game: not muffled, and with the loudness set by `volume` in the `.ini`. Set
`native = false` to choose that yourself, for example if the game misbehaves with the native station.

## Build

Needs CMake 3.24+, a C++20 compiler for Windows x64 (Visual Studio 2022 or MinGW-w64) and a VISE checkout
for its headers:

```bash
git clone --depth 1 https://github.com/letilav0/VISE
cmake -S . -B build -DVISE_ROOT=VISE
cmake --build build --config Release
```

This makes `vise-top2000.asi`. The unit tests also build on Linux, where `VISE_ROOT` is not needed.

`top2000_drive` runs the finished `.asi` outside the game, through tuning, pausing, loading a save and
quitting, against stand-ins for the game (`tests/fake_game.cpp`) and `vise_core.dll`. Put the `.ini` beside the `.asi` and pass it the path of the `.asi`.

## Licence

GPL-3.0-or-later. The native station is ported from
work by kunaiss and mastersword64. `NOTICE.md` credits and links it, and lists the libraries used.
