# Robert E. Lee: Civil War General for macOS and Windows 10/11

An unofficial port of **Robert E. Lee: Civil War General** (Impressions Games / Sierra, 1996) to Apple
Silicon Macs and modern 64-bit Windows.

It isn't a remake. The app runs the game's own program, `BOBBYLEE.EXE` from your CD, unchanged, inside a
small purpose-built Windows 95 environment: an x86 interpreter plus native versions of the Windows, WinG,
Smacker and Miles Sound System functions the game uses. So the battles, the AI, the officers and the
historical videos all behave as they did in 1996.

**You need your own CD.** Nothing from the game is included in this repository or in the downloads. On first
launch the app asks for an image of your disc and copies the game files out of it.

## Download and install

Get the latest build from the [Releases page](https://github.com/vanseters/CivilWar/releases/latest):

* **Mac** (Apple Silicon, macOS 11 or later): `CivilWarGeneral-Mac.dmg`. Open it, drag **Civil War
  General** into Applications. The first time, macOS can't verify the app: click **Done**, then **System
  Settings → Privacy & Security → Open Anyway**.
* **Windows 10/11** (64-bit): `CivilWarGeneral-Windows.exe`. There's nothing to install; put it anywhere and
  double-click it. If "Windows protected your PC" appears, click **More info → Run anyway**.

The warnings appear because the builds aren't signed with a paid Apple or Microsoft developer certificate.

## First launch

Click **Choose CD image…** and pick your disc image: an `.iso` of the disc, or a `.cue` file (keep the
matching `.bin` in the same folder). You can also drag the file onto the window. If an image with "civil",
"lee" or "rel_" in its name is in your Downloads, Desktop or Documents folder, or next to the app, it's
found automatically.

The game's folder on the disc, `CIVILWAR\ENGLISH` (156 MB: the program, scenarios, art, music and videos), is
copied, and after that the disc image isn't needed any more; you can move or delete it. The disc's
*Multimedia History* (a separate 16-bit program) isn't used.

The disc has no copy protection, so a plain `.iso` is all you need.

## Playing

Everything works as in the original: the mouse for orders, the **menu** button for the menu bar, **F1** or
**Help** for the game's help file (shown in a built-in viewer).

| | |
|---|---|
| Full screen on/off | **Alt+Enter** or **F11** (Windows), **⌘F** or **F11** (Mac) |
| Quit | **File → Exit**, the title screen's **Quit**, or close the window / **⌘Q** |

The window shows the game's screen without the old Windows 95 title bar (the app's own window has the title)
and keeps its shape at any size; pixels are scaled sharply, with black bars in full screen.

Modem and serial-cable games (the original multiplayer options) aren't supported.

## Where your games are kept

* **Mac:** `~/Library/Application Support/Sierra/Civil War General/`
* **Windows:** `%APPDATA%\Sierra\Civil War General\`

Inside, `CD` holds the files copied from your disc (it plays as the CD drive, D:), and
`C/SIERRA/CIVILWAR` is the installed game, laid out the way Sierra's setup does it, with your saved games
in `COMMON/SAVEGAME` and your settings in `FLAGS.CFG`. `civilwar.log` is the port's log, started fresh at
each launch. To re-import the CD, quit and delete the `CD` folder.

## Faithfulness notes

* The game runs at its original 640×480 in 256 colours, drawn through WinG as on Windows 95.
* Smacker videos and Miles sound are decoded and mixed natively; the music and videos come from the CD
  folders, as they did with the original "minimum" install.
* The installed layout and `CIVILWAR.INI` are recreated as Sierra's setup wrote them (`CDRootPath=D:`,
  `GamePath=C:\SIERRA\CivilWar`, English).
* The game is started with `-l`, so it doesn't write its developer logs (AI, combat, modem).

## Building from source

You need CMake 3.20+ and a C++17 compiler (Xcode command line tools on the Mac, Visual Studio 2022 on
Windows). SDL2 and FreeType are downloaded and built automatically.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

On Linux the same build works too; it's used for automated testing. To use system SDL2/FreeType instead of
downloading them, add `-DDH_FETCH_DEPS=OFF`.

Environment variables for testing: `CWG_DATA` (data folder), `CWG_HEADLESS=1` (no window or sound),
`CWG_SCRIPT` (scripted input and screenshots; see `src/main.cpp`), `CWG_LOG`, `CWG_TRACE=1` (log every API
call), `CWG_STATS=1` (speed), `CWG_ARGS` (the game's command line, e.g. `-v` to skip the videos).
`CivilWarGeneral --import <image>` imports a disc image without opening a window.

## How it works

```
src/
  cpu.cpp          32-bit x86 interpreter (i486 + x87)
  emu.cpp          guest memory, heap, API thunks           modules.cpp     PE loader for the EXE and its DLLs
  kernel32*.cpp    files, memory, time, INI files           advapi32.cpp    registry; WINMM
  ui_user_core.cpp windows, messages, input (Win95 look)    ui_user32.cpp   the USER32 functions
  ui_gdi.cpp       8-bit DCs, DIBs, palettes                ui_font.cpp     fonts (FreeType)
  ui_menu.cpp      menu bar and popup menus                 ui_controls.cpp buttons, edits, list boxes, scroll bars
  ui_dialog.cpp    dialog templates, message boxes, file dialogs
  ui_wing.cpp      WinG                                     ui_winhelp.cpp  help viewer for RELCWG.HLP
  smacker.cpp      Smacker video decoder + SMACKW32 API     wail.cpp        Miles (WAIL32) sample API + mixer
  host_sdl.cpp     window, scaling, input, audio            importer.cpp    reads the CD image (ISO 9660, .cue/.bin)
  welcome.cpp      first-run screen
```

The game's resources (menus, dialogs, strings) come from its own `LANGUAGE.DLL`, which is loaded like any
other DLL. The interpreter comes from the [Duck Hunter port](https://github.com/vanseters/DuckHunter), and the
window manager from the [Yukon Trail port](https://github.com/vanseters/YukonTrail), converted from 16 to
32 bits.

## Legal

This is an unofficial fan project, not affiliated with Sierra, Impressions Games or their successors.
*Robert E. Lee: Civil War General* is © 1996 Sierra On-Line, Inc. The game's program, art, music and videos
come only from the user's own CD.

The port's source code is licensed under the GNU General Public License v3.0 (see `LICENSE`). SDL2 is used
under the zlib license and FreeType under the FreeType License. The fonts in `fonts/` are renamed subsets of
the Liberation fonts, under the SIL Open Font License 1.1.
