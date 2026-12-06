// vhmm.h: the ViceHook Mod Menu (VHMM) API, for ViceHook plugins that want a tab in the menu.
//
// VHMM is itself a ViceHook plugin (VHMM.asi). It draws one menu with tabs; any other plugin can add a
// tab of its own and fill it with rows: toggles, numbers, choices, actions, headings and text. VHMM
// draws the rows and handles the keys and the controller; your plugin gets a callback when the player
// changes something.
//
// This header is all you need: no import library, and your plugin loads and runs the same without VHMM
// installed (vhmmConnect() then returns NULL and you skip the menu).
//
//   #include "vhmm.h"
//
//   static const VhmmApi* g_menu;
//
//   static void onEnabled(VhmmItem item, bool on, void* user) { g_enabled = on; save(); }
//
//   void scriptMain() {                              // your ViceHook script, not DllMain
//       g_menu = vhmmConnect();
//       if (g_menu) {
//           VhmmTab tab = g_menu->addTab("My Mod");
//           VhmmItem on = g_menu->addToggle(tab, "Enabled", g_enabled, onEnabled, NULL);
//           g_menu->setHelp(on, "Turns My Mod on and off.");
//       }
//       for (;;) { ...; scriptWait(0); }
//   }
//
//   BOOL APIENTRY DllMain(HMODULE m, DWORD reason, LPVOID reserved) {
//       if (reason == DLL_PROCESS_DETACH && reserved == NULL) vhmmDisconnect(g_menu);  // unloaded, not exit
//       ...
//   }
//
// Rules:
// - Call vhmmConnect() from your script (scriptMain), not from DllMain: ViceHook loads every plugin
//   before it runs any script, so VHMM is there by then if it is installed.
// - Callbacks run on the game's script thread, on VHMM's script, so they may call natives. Keep them
//   short and do not call scriptWait() in them.
// - Every function may be called from any thread. The strings you pass are copied.
// - VHMM drops a tab whose plugin was unloaded without vhmmDisconnect(), and one whose callback crashed.
// - Ids are > 0. Functions given an id that no longer exists do nothing.
//
// MIT licence (see LICENSE in the VHMM sources).
#pragma once

#include <windows.h>
#include <tlhelp32.h>
#include <stddef.h>
#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define VHMM_API_VERSION 1

typedef int32_t VhmmTab;   // 0: none
typedef int32_t VhmmItem;  // 0: none

typedef void (*VhmmActionFn)(VhmmItem item, void* user);
typedef void (*VhmmToggleFn)(VhmmItem item, bool on, void* user);
typedef void (*VhmmNumberFn)(VhmmItem item, float value, void* user);
typedef void (*VhmmChoiceFn)(VhmmItem item, int index, void* user);

typedef struct VhmmApi {
    // sizeof(VhmmApi) as the VHMM that answered knows it: members past it are missing there (a newer
    // header against an older VHMM). Check with VHMM_HAS(api, member) before using a member added after
    // version 1.
    uint32_t size;
    uint32_t version;     // the VHMM_API_VERSION of that VHMM
    const char* release;  // VHMM's own version, as "1.0.0"

    // ---- Tabs --------------------------------------------------------------------------------------
    // A tab with this title (shortened in the tab bar if long), after the tabs already there.
    VhmmTab (*addTab)(const char* title);
    void (*setTabTitle)(VhmmTab tab, const char* title);
    void (*removeTab)(VhmmTab tab);  // and its rows

    // ---- Rows, added to the end of a tab -------------------------------------------------------------
    // A section title; not selectable.
    VhmmItem (*addHeading)(VhmmTab tab, const char* text);
    // Text, wrapped to the menu's width; not selectable.
    VhmmItem (*addText)(VhmmTab tab, const char* text);
    // Enter / A calls fn.
    VhmmItem (*addAction)(VhmmTab tab, const char* label, VhmmActionFn fn, void* user);
    // On / off; Enter / A and Left / Right flip it and call fn.
    VhmmItem (*addToggle)(VhmmTab tab, const char* label, bool on, VhmmToggleFn fn, void* user);
    // A number from min to max in steps of step; Left / Right change it (held: faster) and call fn.
    // format is a printf format for one float, as "%.0f ms" (NULL: "%g").
    VhmmItem (*addNumber)(VhmmTab tab, const char* label, float value, float min, float max, float step,
                          const char* format, VhmmNumberFn fn, void* user);
    // One of count choices (copied); Left / Right go through them (round) and call fn with the index.
    VhmmItem (*addChoice)(VhmmTab tab, const char* label, const char* const* choices, int count, int index,
                          VhmmChoiceFn fn, void* user);

    // ---- Changing rows ---------------------------------------------------------------------------
    void (*setLabel)(VhmmItem item, const char* label);  // a heading's or text's text too
    void (*setHelp)(VhmmItem item, const char* help);    // shown under the menu while it is selected
    void (*setEnabled)(VhmmItem item, bool enabled);     // false: greyed out, cannot be changed
    // These show a new value without calling the row's fn (as when your settings file changed).
    void (*setToggle)(VhmmItem item, bool on);
    void (*setNumber)(VhmmItem item, float value);
    void (*setChoice)(VhmmItem item, int index);
    void (*removeItem)(VhmmItem item);

    // ---- Other -------------------------------------------------------------------------------------
    bool (*isOpen)(void);  // the menu is on screen (VHMM keeps keys and d-pad from the game meanwhile)
    // Removes every tab the calling plugin added. vhmmDisconnect() calls it.
    void (*removeOwnTabs)(void);
} VhmmApi;

#define VHMM_HAS(api, member) \
    ((api) && (api)->size >= offsetof(VhmmApi, member) + sizeof(((VhmmApi*)0)->member))

// VHMM.asi exports this. version: the VHMM_API_VERSION you built with.
typedef const VhmmApi* (*VhmmGetApiFn)(uint32_t version);

// Finds VHMM in the game and returns its API, or NULL when it is not installed. It also keeps VHMM
// loaded until vhmmDisconnect(), so a plugin reload (Insert) never leaves your plugin calling into a
// VHMM already gone.
static inline const VhmmApi* vhmmConnect(void) {
    // Any module that exports vhmmGetApi (ViceHook loads plugins from copies with other names). If a
    // reload left an old copy loaded too, the newest wins: modules are listed in load order.
    VhmmGetApiFn get = NULL;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        MODULEENTRY32W me;
        me.dwSize = sizeof(me);
        for (BOOL ok = Module32FirstW(snap, &me); ok; ok = Module32NextW(snap, &me)) {
            FARPROC p = GetProcAddress(me.hModule, "vhmmGetApi");
            if (p) get = (VhmmGetApiFn)(void*)p;
        }
        CloseHandle(snap);
    }
    HMODULE pin = NULL;
    if (!get || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)(void*)get, &pin))
        return NULL;
    const VhmmApi* api = get(VHMM_API_VERSION);
    if (!api) FreeLibrary(pin);
    return api;
}

// Removes your tabs and lets VHMM unload. Call it when your plugin is unloaded (DLL_PROCESS_DETACH with
// reserved == NULL); at process exit (reserved != NULL) call nothing. NULL does nothing.
static inline void vhmmDisconnect(const VhmmApi* api) {
    if (!api) return;
    api->removeOwnTabs();
    HMODULE pin = NULL;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)(void*)api->removeOwnTabs, &pin))
        FreeLibrary(pin);
}

#ifdef __cplusplus
}
#endif
