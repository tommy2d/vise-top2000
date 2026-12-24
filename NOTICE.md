# Notices

This plugin is free software under the GNU General Public License, version 3 or (at your option) any
later version. See `LICENSE`. It comes without any warranty.

## GTA6 Custom Radio and GTA6-FM

The native station (`src/native_station.cpp`, parts of `src/game_memory.cpp` and `src/broadcast.hpp`) is
ported from [GTA6 Custom Radio](https://github.com/kunaiss/GTA-6-Custom-Radio-Station) by kunaiss and
contributors, commit `05cd0dc`, GPL-3.0-or-later, which is itself built on
[GTA6-FM](https://github.com/mastersword64/GTA6-FM) by mastersword64. The knowledge of the game (its
functions, memory layouts and record contents) is their work.

Changed here in December 2026: cut down to one station with a live source and a name of its own, all
listening radios share one live position, the files are merged and rewritten, and memory is read and
written without compiler-specific exception handling.

The place and look of the song panel (`src/panel.cpp`) follow its "Now playing" card; the code is new.

## Libraries

- [MinHook](https://github.com/TsudaKageyu/minhook), BSD 2-Clause: `third_party/minhook/LICENSE.txt`.
- [minimp3](https://github.com/lieff/minimp3), CC0: `third_party/minimp3/LICENSE`.

NPO Radio 2 and Top 2000 are names of the NPO, and the logo in `assets/tile.png` is theirs; it is not covered by
the GPL. This project is not affiliated with it.
