# NPO Radio 2 Top 2000 for VISE

**[Download](https://github.com/tommy2d/vise-top2000/releases/latest)**

**Keep playing, and miss nothing of the Top 2000.** This plugin is ideal if you want to stay in the game while the
list counts down: the live broadcast plays on your car radio, and you see which song is on, its place in the list
and the story behind it, without leaving the game.

A plugin for [VISE](https://github.com/letilav0/VISE). Adds the station "NPO Radio 2 Top 2000" to the in-game radio wheel, with the live broadcast of NPO Radio 2.
The Top 2000 runs from Christmas Day to 31 December; the rest of the year the station plays regular NPO Radio 2.

- It is a station of the game itself: the sound comes from the car, is muffled outside it and follows the
  game's radio volume, and all stock stations stay on the wheel.
- The broadcast never pauses. Tune away, or pause the game, and you come back to what is on air now.
- The wheel shows the artist and song (or the programme), with the song's place in the Top 2000. A panel on the
  left shows more after you tune in and whenever the song changes: the cover, its place this year and the change
  from last year, the release year, its best place, a graph of its places since 1999, and what the station's
  site tells about it. The panel is in Dutch, and parts the site does not have are left out. It stays away for the
  news, talk and songs that are not in the list.
- The panel is drawn by VISE's overlay. Where VISE leaves that out, as it does to keep frame generation
  working, the plugin shows the panel in a see-through window of its own over the game. With
  `show_panel = false` the game's own messages show the title, the place and the text. The `.ini` also sets
  how long the panel stays and on which side.
- It connects the first time you tune in, which takes a few seconds, and then stays connected, so tuning in
  again is instant. That uses about 86 MB an hour; set `always_connected = false` in the `.ini` to disconnect
  a while after you tune away. A radio near you that plays the station counts as tuning in.
- After a dropped connection it reconnects by itself, waiting 1 s at first and up to 30 s.

## Install

Download the zip from the [latest release](https://github.com/tommy2d/vise-top2000/releases/latest) and unzip
it into the folder that holds the runner `.exe`. That puts these files in place:

| File | Goes to |
| :--- | :--- |
| `vise-top2000.asi`, `vise-top2000.ini` | `plugins/` |
| `vise-top2000-tv.asi`, `vise-top2000-tv.ini` (the television, may be left out) | `plugins/` |
| `tile.png` (from `assets/`) | `scripts/top2000/tile.png` |

The settings (stream address, name, tile, volume) are explained in the `.ini`.

## On television

`vise-top2000-tv.asi` puts the live video of NPO Radio 2 on the televisions in the game. It is a file of its
own: put it next to `vise-top2000.asi` together with `vise-top2000-tv.ini`, or leave both out and keep the radio.

Stand within a few metres of a television, look at it and press **F3**. It takes some ten seconds to start. The sound fades
as you walk away; press F3 again, or walk off, to turn it off. The key, quality and volume are in
`vise-top2000-tv.ini`. Turn the radio off yourself; both can play at once.

If it does not work, `vise.log` says why, in the lines with `[top2000-tv]`.

## Limits

- Windows builds of VISE only (Wine and Proton included), game build `1.0.2.1`.
- This project does not contain the game or any part of it, and does not help you get it.
- Do not install it together with the Custom Radio plugin: both change the same parts of the game.
- The list, places, texts and covers come from nporadio2.nl, and the picture hosts it uses, while you play.
  They are not part of this project, and if the site changes, titles go on without them.
- `assets/tile.png` shows the logo of the NPO Radio 2 Top 2000, which belongs to the NPO and is not under this
  project's licence.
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

This makes `vise-top2000.asi` and `vise-top2000-tv.asi`. The unit tests also build on Linux, where `VISE_ROOT` is not needed.

`top2000_drive` runs the finished `.asi` outside the game, through tuning, pausing, loading a save and
quitting, against stand-ins for the game (`tests/fake_game.cpp`) and `vise_core.dll`. Put the `.ini` beside the `.asi` and pass it the path of the `.asi`.

## Licence

GPL-3.0-or-later. The native station is ported from
work by kunaiss and mastersword64. `NOTICE.md` credits and links it, and lists the libraries used.
