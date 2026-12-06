# VHMM, the ViceHook Mod Menu

A [ViceHook](https://github.com/0x000NULL/vicehook) plugin for GTA VI (Xbox Series build) under VIctory,
foxhound, darner or larp: **one menu that other mods add tabs to.**

Instead of every mod bringing its own menu, its own keys and its own look, a mod adds a tab to VHMM and
fills it with rows (toggles, numbers, choices, actions, headings, text). VHMM draws the menu and handles the
keyboard and the controller; the mod gets a callback when the player changes one of its rows.

The first tab is VHMM's own: what the menu is, which mods have tabs, the keys, and the menu's settings.

## Install

VHMM needs ViceHook. Put `VHMM.asi` in the same `mods` folder as your other ViceHook plugins:

- **VIctory or foxhound**: `%LOCALAPPDATA%\victory\mods`
- **darner**: `%LOCALAPPDATA%\darner\mods`
- **larp and its forks**: ViceHook's larp loader `xinput1_4.dll` (from the `larp-support` branch of
  [ACDevkit/vicehook](https://github.com/ACDevkit/vicehook)) beside `larp.exe` in `bin`, and
  `ViceHook.dll` with the plugins in a `mods` folder beside `bin`. Under Wine:
  `WINEDLLOVERRIDES="xinput1_4=n,b"`.

**Under Wine (Linux)** ViceHook's overlay draws with Direct2D, which Wine's d2d1 cannot do for it ("no
Direct2D DC target, drawing is off" in `ViceHook.log`), so nothing ViceHook draws shows there, VHMM
included, until ViceHook can draw without Direct2D.

## Using it

| | Keyboard | Controller |
|---|---|---|
| Open / close | **F5** (`open_key`) | **RB + d-pad down** |
| Switch tabs (on the tab bar) | Left / Right | d-pad left / right |
| Into the tab | Down or Enter | d-pad down or A |
| Choose a row | Up / Down | d-pad up / down |
| Change it | Left / Right (held: repeats, faster after a while) | d-pad left / right |
| Use it | Enter | A |
| Back to the tab bar, then close | Backspace or Esc | B |
| Switch tabs from anywhere | Tab / Shift+Tab, Page Up / Page Down | |

While the menu is open VHMM keeps the keyboard and the controller's d-pad, A and B from the game (other
pad buttons ViceHook cannot hold back). The hints at the bottom of the menu follow whichever you used last.

### Settings (`VHMM.ini`, written beside `VHMM.asi` on first start)

| Key | Default | |
|---|---|---|
| `open_key` | `F5` | `F1`..`F24`, a letter or digit, or a virtual-key code (`0x75`). larp uses F9 and F10, Menyoo and Kerosene F7 and F8. |
| `controller` | `1` | `0`: RB + d-pad down does not open the menu |
| `side` | `left` | `left` or `right` (also on VHMM's tab) |
| `size` | `100` | 50 to 100 percent in steps of 10, 110, 125 or 150 (also on VHMM's tab) |

Read at start and on ViceHook's plugin reload (Insert).

## For mod makers: adding a tab

Copy [`sdk/vhmm.h`](sdk/vhmm.h) into your plugin. It is the whole API: no import library, nothing to link,
and your plugin still loads and runs when VHMM is not installed (`vhmmConnect()` then returns `NULL`).

```cpp
#include "vhmm.h"

static const VhmmApi* g_menu;
static bool g_enabled = true;

static void onEnabled(VhmmItem, bool on, void*) { g_enabled = on; /* save it */ }

void scriptMain() {                       // your ViceHook script
    g_menu = vhmmConnect();               // here, not in DllMain
    if (g_menu) {
        VhmmTab tab = g_menu->addTab("My Mod");
        VhmmItem on = g_menu->addToggle(tab, "Enabled", g_enabled, onEnabled, nullptr);
        g_menu->setHelp(on, "Turns My Mod on and off.");
    }
    for (;;) { /* ... */ scriptWait(0); }
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) scriptRegister(module, scriptMain);
    if (reason == DLL_PROCESS_DETACH && reserved == nullptr) {   // unloaded, not process exit
        vhmmDisconnect(g_menu);           // removes your tabs, lets VHMM unload
        scriptUnregister(module);
    }
    return TRUE;
}
```

[`examples/hello_tab.cpp`](examples/hello_tab.cpp) is a complete plugin with every kind of row, and
[Camera Hold](https://github.com/Woovie/camera-hold) has a real tab (its settings, kept in step with its ini file).

### Rows

| Function | Row | The player | Callback |
|---|---|---|---|
| `addHeading(tab, text)` | section title | cannot select it | |
| `addText(tab, text)` | text, wrapped to the menu | cannot select it | |
| `addAction(tab, label, fn, user)` | a command | Enter / A | `fn(item, user)` |
| `addToggle(tab, label, on, fn, user)` | on / off switch | Enter / A, Left / Right | `fn(item, on, user)` |
| `addNumber(tab, label, value, min, max, step, format, fn, user)` | number, `format` as `"%.0f ms"` | Left / Right | `fn(item, value, user)` |
| `addChoice(tab, label, choices, count, index, fn, user)` | one of a list | Left / Right, Enter / A | `fn(item, index, user)` |

Rows can change at any time: `setLabel`, `setHelp` (a line under the menu while the row is selected),
`setEnabled` (greyed out), `setToggle` / `setNumber` / `setChoice` (a new value without a callback, as
when your settings file changed), `removeItem`. Tabs: `addTab`, `setTabTitle`, `removeTab`. A plugin may
add several tabs. `isOpen()` says whether the menu is on screen.

### Rules

- Call `vhmmConnect()` from your script. ViceHook loads every plugin before it runs any script, so VHMM is
  there by then if it is installed, whatever the load order.
- Callbacks run on the game's script thread (VHMM's script), so they may call natives. Keep them short and
  do not call `scriptWait()` in them.
- Every function may be called from any thread; the strings you pass are copied. Ids are > 0; a call with
  an id that no longer exists does nothing.
- `vhmmConnect()` keeps VHMM loaded until your `vhmmDisconnect()`, so a plugin reload (Insert) never
  leaves your plugin calling into a VHMM that is gone. If a plugin is unloaded without disconnecting, VHMM
  drops its tabs within a second; if a callback crashes, VHMM drops that tab and says so.
- `VhmmApi.size` is the table's size in the VHMM that answered: a newer header against an older VHMM
  checks a later member with `VHMM_HAS(api, member)` before using it. Members are only ever added at the
  end.

## How it works

VHMM is a ViceHook plugin with a script that runs every frame: it reads keys from ViceHook's keyboard
handler (pad buttons arrive there too), keeps input from the game with `blockGameInput` while open, and
draws with ViceHook's `drawRect` / `drawText`. Sizes are fractions of the window's height and x is scaled by
its aspect ratio, so the menu keeps its shape at any resolution. It exports one function, `vhmmGetApi`;
`vhmmConnect()` finds it in whichever module exports it (ViceHook loads plugins from copies with other
names) and pins that module with a reference.

## Building

- **Windows**: Visual Studio 2022 or newer with "Desktop development with C++"; run `build.bat`.
- **Linux**: clang-cl, lld-link and llvm-lib, plus an MSVC/Windows SDK sysroot laid out for `/winsysroot`
  (e.g. by `xwin splat --use-winsysroot-style --preserve-ms-arch-notation`): `MSVC_SDK=/path ./build.sh`.

Output: `build/VHMM.asi`.

### Trying it without the game

`tools/harness` is a stand-in for ViceHook.dll built from ViceHook's own `overlay.cpp`: it loads the
plugins in a folder, runs their scripts as fibers the way ViceHook does, presses keys from a fixed scenario
(open, every row kind, held keys, the controller combo, a plugin reload) and saves each step's frame.

```sh
MSVC_SDK=/path VICEHOOK_SRC=/path/to/vicehook ./tools/harness/build.sh   # also builds build/HelloTab.asi
# then, with build/VHMM.asi and the plugins to try in a folder:
wine build/harness/host.exe 'Z:\path\to\plugins' 'Z:\path\to\out'
python3 tools/harness/topng.py out/01-open.raw 01-open.png --crop
```

## Licence

MIT (`LICENSE`). `sdk/vicehook` is ViceHook's SDK (MIT, see its `LICENSE`). Not affiliated with Rockstar
Games or Take-Two Interactive.
