# Top 2000 (`vise-top2000.asi`)

A plugin for [VISE](https://github.com/letilav0/VISE). Puts the station "NPO Radio 2 Top 2000" on the in-game radio wheel and plays the live broadcast of NPO Radio 2 while it is tuned in.
The Top 2000 runs from Christmas Day to 31 December; the rest of the year the station plays regular NPO Radio 2.

- The broadcast never pauses. Tune away, or pause the game, and you come back to what is on air now.
- It shows the artist and song (or the programme) after you tune in and whenever it changes.
- It fades out when you change station, turn the radio off, or pause the game.
- It connects when the game starts and stays connected, so tuning in is instant. That uses about 86 MB an
  hour; set `always_connected = false` in the `.ini` to connect only when you tune in.
- After a dropped connection it reconnects by itself, waiting 1 s at first and up to 30 s.

## Install

Copy into the folder that holds the runner `.exe`:

| File | Goes to |
| :--- | :--- |
| `vise-top2000.asi`, `vise-top2000.ini` | `plugins/` |
| `tile.png` (from `assets/`) | `scripts/top2000/tile.png` |

The settings (stream address, name, tile, volume) are explained in the `.ini`.

## Limits

- Windows builds of VISE only (Wine and Proton included), game build `1.0.2.1`.
- VISE's `radio.station_add` replaces a stock station on the wheel, WKTT first, until the game restarts.
  Its [docs](https://github.com/letilav0/VISE/blob/main/docs/ui/radio.md) list it as not yet run in game.
- The sound does not pass through the game's mixer: the game's music slider does not change it, and it
  is not muffled outside the car. Use `volume` in the `.ini`.
- `assets/tile.png` is a plain placeholder, not the station's logo.

## Build

Needs CMake 3.24+, a C++20 compiler for Windows x64 (Visual Studio 2022 or MinGW-w64) and a VISE checkout
for its headers:

```bash
git clone --depth 1 https://github.com/letilav0/VISE
cmake -S . -B build -DVISE_ROOT=VISE
cmake --build build --config Release
```

This makes `vise-top2000.asi`. The unit tests also build on Linux, where `VISE_ROOT` is not needed.

`top2000_drive` runs the finished `.asi` outside the game, through tuning, pausing and quitting, against
a stand-in `vise_core.dll`. Put the `.ini` beside the `.asi` and pass it the path of the `.asi`.

MP3 decoding is [minimp3](https://github.com/lieff/minimp3) (CC0), in `third_party/`.
