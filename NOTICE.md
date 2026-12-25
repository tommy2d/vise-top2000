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

## ViceTV

How the video gets onto a television (`src/tv/tv_screen.cpp`, `src/tv/tv_plugin.cpp`) follows
[ViceTV](https://github.com/xolde50-spec/ViceTV) by xolde: waking the television with a film of the game,
the render target in a size of its own, how it is recognised in Direct3D 12, and the barriers around the
copy. ViceTV is under the MIT License:

> MIT License
>
> Copyright (c) 2026 xolde
>
> Permission is hereby granted, free of charge, to any person obtaining a copy
> of this software and associated documentation files (the "Software"), to deal
> in the Software without restriction, including without limitation the rights
> to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
> copies of the Software, and to permit persons to whom the Software is
> furnished to do so, subject to the following conditions:
>
> The above copyright notice and this permission notice shall be included in all
> copies or substantial portions of the Software.
>
> THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
> IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
> FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
> AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
> LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
> OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
> SOFTWARE.

## Libraries

- [MinHook](https://github.com/TsudaKageyu/minhook), BSD 2-Clause: `third_party/minhook/LICENSE.txt`.
- [minimp3](https://github.com/lieff/minimp3), CC0: `third_party/minimp3/LICENSE`.

NPO Radio 2 and Top 2000 are names of the NPO, and the logo in `assets/tile.png` is theirs; it is not covered by
the GPL. This project is not affiliated with it.
