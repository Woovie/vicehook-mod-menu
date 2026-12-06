// VHMM, the ViceHook Mod Menu: a ViceHook plugin for GTA VI that other plugins add tabs to.
//
// One menu, drawn with ViceHook's overlay, with a tab per mod. The first tab is VHMM's own: what the menu
// is, its keys and its settings. Any other ViceHook plugin adds tabs through the API in sdk/vhmm.h
// (vhmmGetApi, exported below) and gets a callback when the player changes one of its rows.
//
// Threads: ViceHook runs every plugin's script as a fiber on the game's script thread and calls the
// keyboard handlers on that thread too, before the scripts. API calls may come from any thread, so the
// tabs are behind a lock, which is never held across scriptWait() or while a plugin's callback runs.

#include <windows.h>
#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <initializer_list>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "main.h"
#include "vhmm.h"

#ifndef VK_GAMEPAD_A
#define VK_GAMEPAD_A 0xC3
#define VK_GAMEPAD_B 0xC4
#define VK_GAMEPAD_RIGHT_SHOULDER 0xC7
#define VK_GAMEPAD_DPAD_UP 0xCB
#define VK_GAMEPAD_DPAD_DOWN 0xCC
#define VK_GAMEPAD_DPAD_LEFT 0xCD
#define VK_GAMEPAD_DPAD_RIGHT 0xCE
#define VK_GAMEPAD_RIGHT_THUMBSTICK_LEFT 0xDA
#endif

namespace {

constexpr const char* kRelease = "1.0.0";

// ---- Look. Sizes are fractions of the window's height (times the size setting); x is converted with
// the window's aspect ratio, so the menu keeps its shape on any screen.
constexpr uint32_t cPanel = 0x0F1218E8, cHeader = 0x090B10F4, cBar = 0x151922F0, cBarSel = 0x262D3DFF,
                   cAccent = 0x3E9AFFFF, cFocus = 0x3E9AFF66, cSelRow = 0x3E9AFF3A, cText = 0xEEF1F7FF,
                   cDim = 0xA9B0BFFF, cMuted = 0x6A7284FF, cHeading = 0x86BEFFFF, cOn = 0x3CD68AFF,
                   cTrack = 0x394050FF, cKnob = 0xF4F6FAFF, cHelp = 0x0B0D13F0, cScroll = 0xFFFFFF1C;
constexpr float kCharW = 0.58f;   // average advance in em (Segoe UI Semibold 0.56; Wine's fallbacks are wider)
constexpr float kCapMid = 0.74f;  // the middle of capitals, in em below the top of the text box
constexpr float kMargin = 0.022f; // from the screen's edge, of its width
constexpr float kTop = 0.085f;    // of its height
constexpr float kBottom = 0.80f;  // the menu stays above this (ViceHook's notifications are below)

// ---- Tabs and rows ---------------------------------------------------------------------------------
enum class Kind { Heading, Text, Action, Toggle, Number, Choice };

struct Item {
    VhmmItem id = 0;
    Kind kind = Kind::Text;
    std::string label, help, format;
    bool enabled = true, on = false;
    float value = 0, min = 0, max = 1, step = 1;
    std::vector<std::string> choices;
    int index = 0;
    void* fn = nullptr;
    void* user = nullptr;
    bool selectable() const { return enabled && kind != Kind::Heading && kind != Kind::Text; }
};

struct Tab {
    VhmmTab id = 0;
    std::string title;
    HMODULE owner = nullptr;
    std::vector<Item> items;
    VhmmItem selected = 0;
    float scroll = 0;
};

SRWLOCK g_lock = SRWLOCK_INIT;
struct Locked {
    Locked() { AcquireSRWLockExclusive(&g_lock); }
    ~Locked() { ReleaseSRWLockExclusive(&g_lock); }
    Locked(const Locked&) = delete;
    Locked& operator=(const Locked&) = delete;
};

std::vector<Tab> g_tabs;  // [0]: VHMM's own
int32_t g_nextId = 1;
bool g_tabsChanged;
HMODULE g_self;
VhmmTab g_homeTab;
VhmmItem g_modsText;

// ---- Settings (VHMM.ini beside VHMM.asi) ------------------------------------------------------------
std::wstring g_iniPath;
int g_openKey = VK_F5;
std::string g_openKeyName = "F5";
bool g_padOpen = true;
bool g_right = false;
constexpr int kSizes[] = {50, 60, 70, 80, 90, 100, 110, 125, 150};  // smaller is unreadable at 4K
int g_sizePct = 100;

// ---- Menu state (script thread) ---------------------------------------------------------------------
std::atomic<bool> g_open{false};
VhmmTab g_curTab;
bool g_onBar = true;   // the tab bar has the focus, not a row
bool g_linger;         // closed, but keep keys from the game until the menu's keys are let go
bool g_padLast;        // the last key pressed was on a controller: show its buttons in the hints
int g_kick;            // frames left in which the picture changes on purpose (see draw())
float g_aspect = 16.f / 9.f;
uint64_t g_nextHousekeeping;

uint64_t g_diagAt;     // the first time the menu opens: when to log the overlay window's state
bool g_diagDone;

bool g_down[256];
uint16_t g_presses[256];

struct Repeat {
    bool held = false;
    uint64_t since = 0, next = 0;
};
Repeat g_rUp, g_rDown, g_rLeft, g_rRight;

// ---- Small helpers --------------------------------------------------------------------------------------
void note(const char* fmt, ...) {
    char b[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    logLine((std::string("VHMM: ") + b).c_str());
}

std::string str(const char* p) { return p ? p : ""; }

std::string utf8(const std::wstring& w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n : 0, '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

// UTF-8 code points.
size_t cps(const std::string& s) {
    size_t n = 0;
    for (unsigned char c : s) n += (c & 0xC0) != 0x80;
    return n;
}
std::string cpPrefix(const std::string& s, size_t n) {
    size_t i = 0, seen = 0;
    for (; i < s.size(); i++) {
        if ((static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) continue;
        if (seen == n) break;
        seen++;
    }
    return s.substr(0, i);
}
// s cut to n code points, with an ellipsis when cut.
std::string fit(const std::string& s, size_t n) {
    if (cps(s) <= n) return s;
    return (n > 1 ? cpPrefix(s, n - 1) : std::string()) + "\xE2\x80\xA6";
}
// Lines of at most n code points, broken at spaces (and at '\n').
std::vector<std::string> wrap(const std::string& s, size_t n) {
    std::vector<std::string> lines;
    n = std::max<size_t>(n, 4);
    size_t start = 0;
    for (;;) {
        const size_t nl = s.find('\n', start);
        const std::string para = s.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
        std::string line;
        size_t i = 0;
        while (i <= para.size()) {
            size_t sp = para.find(' ', i);
            if (sp == std::string::npos) sp = para.size();
            std::string word = para.substr(i, sp - i);
            i = sp + 1;
            if (word.empty()) continue;
            const std::string joined = line.empty() ? word : line + " " + word;
            if (cps(joined) <= n) {
                line = joined;
                continue;
            }
            if (!line.empty()) lines.push_back(line);
            while (cps(word) > n) {
                const std::string head = cpPrefix(word, n);
                lines.push_back(head);
                word = word.substr(head.size());
            }
            line = word;
        }
        lines.push_back(line);
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return lines;
}

HMODULE moduleOf(const void* p) {
    HMODULE m = nullptr;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              static_cast<LPCWSTR>(p), &m)
               ? m
               : nullptr;
}

std::string moduleName(HMODULE m) {
    wchar_t p[MAX_PATH];
    const DWORD n = m ? GetModuleFileNameW(m, p, MAX_PATH) : 0;  // ViceHook gives the mods folder's name
    if (!n || n >= MAX_PATH) return "?";
    const std::wstring w(p, n);
    const size_t slash = w.find_last_of(L"\\/");
    return utf8(slash == std::wstring::npos ? w : w.substr(slash + 1));
}

// A printf format for one float: the client's, if it is one, else "%g".
std::string numberFormat(const char* f) {
    if (!f || !*f) return "%g";
    int conversions = 0;
    for (const char* p = f; *p; p++) {
        if (*p != '%') continue;
        if (p[1] == '%') {
            p++;
            continue;
        }
        const char* q = p + 1;
        while (*q && strchr("-+ #0", *q)) q++;
        while (*q >= '0' && *q <= '9') q++;
        if (*q == '.') {
            q++;
            while (*q >= '0' && *q <= '9') q++;
        }
        if (!*q || !strchr("fFeEgG", *q)) return "%g";
        conversions++;
        p = q;
    }
    return conversions == 1 ? f : "%g";
}

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wformat-nonliteral"
#endif
std::string formatNumber(const Item& it) {
    char b[64];
    snprintf(b, sizeof b, it.format.c_str(), static_cast<double>(it.value));
    return b;
}
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

float clampNumber(const Item& it, float v) {
    if (!std::isfinite(v)) v = it.min;
    return std::min(it.max, std::max(it.min, v));
}
// v on the step grid from min.
float snapNumber(const Item& it, float v) {
    v = clampNumber(it, v);
    return clampNumber(it, it.min + std::round((v - it.min) / it.step) * it.step);
}

// ---- Finding things (under the lock) --------------------------------------------------------------------
Tab* findTab(VhmmTab id) {
    for (auto& t : g_tabs)
        if (t.id == id) return &t;
    return nullptr;
}

Item* findItem(VhmmItem id, Tab** in = nullptr) {
    for (auto& t : g_tabs)
        for (auto& it : t.items)
            if (it.id == id) {
                if (in) *in = &t;
                return &it;
            }
    return nullptr;
}

VhmmItem addItem(VhmmTab tab, Item it) {
    Tab* t = findTab(tab);
    if (!t) return 0;
    it.id = g_nextId++;
    t->items.push_back(std::move(it));
    return t->items.back().id;
}

void eraseTab(VhmmTab id) {
    if (id == g_homeTab) return;
    const auto before = g_tabs.size();
    g_tabs.erase(std::remove_if(g_tabs.begin(), g_tabs.end(), [&](const Tab& t) { return t.id == id; }),
                 g_tabs.end());
    if (g_tabs.size() != before) g_tabsChanged = true;
}

// ---- VHMM's own tab -------------------------------------------------------------------------------------
void saveSetting(const wchar_t* key, const std::wstring& value) {
    if (!WritePrivateProfileStringW(L"VHMM", key, value.c_str(), g_iniPath.c_str()))
        note("could not save %ls to VHMM.ini", key);
}

void onSide(VhmmItem, int index, void*) {
    g_right = index == 1;
    saveSetting(L"side", g_right ? L"right" : L"left");
}

void onSize(VhmmItem, int index, void*) {
    if (index < 0 || index >= static_cast<int>(std::size(kSizes))) return;
    g_sizePct = kSizes[index];
    saveSetting(L"size", std::to_wstring(g_sizePct));
}

void updateModsText() {
    std::string mods;
    int n = 0;
    for (auto& t : g_tabs) {
        if (t.id == g_homeTab) continue;
        mods += (n++ ? ", " : "") + t.title;
    }
    if (Item* it = findItem(g_modsText))
        it->label = n ? "Tabs from mods: " + mods + "."
                      : "No mod has added a tab yet. Mods that support VHMM add theirs when the game starts.";
}

void ensureHome() {
    if (g_homeTab) return;
    Tab home;
    home.id = g_homeTab = g_nextId++;
    home.title = "VHMM";
    home.owner = g_self;
    g_tabs.insert(g_tabs.begin(), std::move(home));
    g_curTab = g_homeTab;

    auto text = [](const std::string& s) {
        Item it;
        it.kind = Kind::Text;
        it.label = s;
        return addItem(g_homeTab, std::move(it));
    };
    auto heading = [](const char* s) {
        Item it;
        it.kind = Kind::Heading;
        it.label = s;
        addItem(g_homeTab, std::move(it));
    };
    auto choice = [](const char* label, std::vector<std::string> choices, int index, VhmmChoiceFn fn,
                     const char* help) {
        Item it;
        it.kind = Kind::Choice;
        it.label = label;
        it.choices = std::move(choices);
        it.index = index;
        it.fn = reinterpret_cast<void*>(fn);
        it.help = help;
        addItem(g_homeTab, std::move(it));
    };

    text("One menu for ViceHook mods: each mod that supports it adds a tab of its own here.");
    heading("Mods");
    g_modsText = text("");
    updateModsText();
    heading("Keys");
    text("Open and close: " + g_openKeyName + (g_padOpen ? ", or RB + d-pad down on a controller." : "."));
    text("Left / Right switch tabs, Down goes into one. There, Up / Down choose a row, Left / Right change it, "
         "Enter (A) uses it, Backspace (B) goes back. Tab and Page Up / Down switch tabs from anywhere.");
    heading("Menu");
    int sizeIndex = 0;
    std::vector<std::string> sizes;
    for (size_t i = 0; i < std::size(kSizes); i++) {
        if (kSizes[i] == g_sizePct) sizeIndex = static_cast<int>(i);
        sizes.push_back(std::to_string(kSizes[i]) + "%");
    }
    choice("Side", {"Left", "Right"}, g_right ? 1 : 0, onSide, "Which side of the screen the menu is on.");
    choice("Size", std::move(sizes), sizeIndex, onSize, "How big the menu is drawn.");
    heading("Making a mod");
    text("A ViceHook plugin adds a tab with VHMM's sdk/vhmm.h: one header, no library, and the plugin still "
         "runs without VHMM. See VHMM's README.");
}

// ---- The API ----------------------------------------------------------------------------------------------
// addTab and removeOwnTabs tell plugins apart by the module they are called from: keep them out of line,
// so _ReturnAddress() is the caller's.
__declspec(noinline) VhmmTab apiAddTab(const char* title) {
    const HMODULE owner = moduleOf(_ReturnAddress());
    Locked l;
    ensureHome();
    Tab t;
    t.id = g_nextId++;
    t.title = title && *title ? title : "Mod";
    t.owner = owner;
    g_tabs.push_back(std::move(t));
    g_tabsChanged = true;
    note("tab \"%s\" added by %s", g_tabs.back().title.c_str(), moduleName(owner).c_str());
    return g_tabs.back().id;
}

void apiSetTabTitle(VhmmTab tab, const char* title) {
    Locked l;
    if (Tab* t = findTab(tab); t && title && *title) {
        t->title = title;
        g_tabsChanged = true;
    }
}

void apiRemoveTab(VhmmTab tab) {
    Locked l;
    eraseTab(tab);
}

VhmmItem apiAddHeading(VhmmTab tab, const char* text) {
    Item it;
    it.kind = Kind::Heading;
    it.label = str(text);
    Locked l;
    return addItem(tab, std::move(it));
}

VhmmItem apiAddText(VhmmTab tab, const char* text) {
    Item it;
    it.kind = Kind::Text;
    it.label = str(text);
    Locked l;
    return addItem(tab, std::move(it));
}

VhmmItem apiAddAction(VhmmTab tab, const char* label, VhmmActionFn fn, void* user) {
    Item it;
    it.kind = Kind::Action;
    it.label = str(label);
    it.fn = reinterpret_cast<void*>(fn);
    it.user = user;
    Locked l;
    return addItem(tab, std::move(it));
}

VhmmItem apiAddToggle(VhmmTab tab, const char* label, bool on, VhmmToggleFn fn, void* user) {
    Item it;
    it.kind = Kind::Toggle;
    it.label = str(label);
    it.on = on;
    it.fn = reinterpret_cast<void*>(fn);
    it.user = user;
    Locked l;
    return addItem(tab, std::move(it));
}

VhmmItem apiAddNumber(VhmmTab tab, const char* label, float value, float min, float max, float step,
                      const char* format, VhmmNumberFn fn, void* user) {
    Item it;
    it.kind = Kind::Number;
    it.label = str(label);
    it.min = std::isfinite(min) ? min : 0.f;
    it.max = std::isfinite(max) ? max : 1.f;
    if (it.max < it.min) std::swap(it.min, it.max);
    it.step = std::isfinite(step) && step > 0 ? step : (it.max > it.min ? (it.max - it.min) / 100.f : 1.f);
    it.value = clampNumber(it, value);
    it.format = numberFormat(format);
    it.fn = reinterpret_cast<void*>(fn);
    it.user = user;
    Locked l;
    return addItem(tab, std::move(it));
}

VhmmItem apiAddChoice(VhmmTab tab, const char* label, const char* const* choices, int count, int index,
                      VhmmChoiceFn fn, void* user) {
    Item it;
    it.kind = Kind::Choice;
    it.label = str(label);
    for (int i = 0; choices && i < count && i < 256; i++) it.choices.push_back(str(choices[i]));
    it.index = it.choices.empty() ? 0 : std::clamp(index, 0, static_cast<int>(it.choices.size()) - 1);
    it.fn = reinterpret_cast<void*>(fn);
    it.user = user;
    Locked l;
    return addItem(tab, std::move(it));
}

void apiSetLabel(VhmmItem item, const char* label) {
    Locked l;
    if (Item* it = findItem(item)) it->label = str(label);
}

void apiSetHelp(VhmmItem item, const char* help) {
    Locked l;
    if (Item* it = findItem(item)) it->help = str(help);
}

void apiSetEnabled(VhmmItem item, bool enabled) {
    Locked l;
    if (Item* it = findItem(item)) it->enabled = enabled;
}

void apiSetToggle(VhmmItem item, bool on) {
    Locked l;
    if (Item* it = findItem(item); it && it->kind == Kind::Toggle) it->on = on;
}

void apiSetNumber(VhmmItem item, float value) {
    Locked l;
    if (Item* it = findItem(item); it && it->kind == Kind::Number) it->value = clampNumber(*it, value);
}

void apiSetChoice(VhmmItem item, int index) {
    Locked l;
    if (Item* it = findItem(item); it && it->kind == Kind::Choice && !it->choices.empty())
        it->index = std::clamp(index, 0, static_cast<int>(it->choices.size()) - 1);
}

void apiRemoveItem(VhmmItem item) {
    Locked l;
    Tab* t = nullptr;
    if (!findItem(item, &t)) return;
    t->items.erase(std::remove_if(t->items.begin(), t->items.end(), [&](const Item& it) { return it.id == item; }),
                   t->items.end());
}

bool apiIsOpen() { return g_open.load(); }

__declspec(noinline) void apiRemoveOwnTabs() {
    const HMODULE owner = moduleOf(_ReturnAddress());
    if (!owner || owner == g_self) return;
    Locked l;
    const auto before = g_tabs.size();
    g_tabs.erase(std::remove_if(g_tabs.begin(), g_tabs.end(),
                                [&](const Tab& t) { return t.owner == owner && t.id != g_homeTab; }),
                 g_tabs.end());
    if (g_tabs.size() != before) {
        g_tabsChanged = true;
        note("%zu tab(s) of %s removed", before - g_tabs.size(), moduleName(owner).c_str());
    }
}

const VhmmApi kApi = {
    sizeof(VhmmApi), VHMM_API_VERSION, kRelease,
    apiAddTab,     apiSetTabTitle, apiRemoveTab,
    apiAddHeading, apiAddText,     apiAddAction,  apiAddToggle, apiAddNumber, apiAddChoice,
    apiSetLabel,   apiSetHelp,     apiSetEnabled, apiSetToggle, apiSetNumber, apiSetChoice, apiRemoveItem,
    apiIsOpen,     apiRemoveOwnTabs,
};

// ---- Calling a plugin back ---------------------------------------------------------------------------------
struct Call {
    Kind kind = Kind::Text;
    void* fn = nullptr;
    void* user = nullptr;
    VhmmItem item = 0;
    VhmmTab tab = 0;
    HMODULE owner = nullptr;
    bool on = false;
    float value = 0;
    int index = 0;
};

// No C++ objects here: the structured exception handler catches a crash in the plugin's callback.
bool invoke(const Call* c) {
    __try {
        switch (c->kind) {
        case Kind::Action: reinterpret_cast<VhmmActionFn>(c->fn)(c->item, c->user); break;
        case Kind::Toggle: reinterpret_cast<VhmmToggleFn>(c->fn)(c->item, c->on, c->user); break;
        case Kind::Number: reinterpret_cast<VhmmNumberFn>(c->fn)(c->item, c->value, c->user); break;
        case Kind::Choice: reinterpret_cast<VhmmChoiceFn>(c->fn)(c->item, c->index, c->user); break;
        default: break;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

void run(const Call& c) {
    if (!c.fn) return;
    // Its plugin must still be loaded: one unloaded without vhmmDisconnect() leaves its tab behind.
    if (!moduleOf(c.fn) || moduleOf(c.owner) != c.owner) {
        Locked l;
        note("the plugin of tab %d is gone; tab removed", c.tab);
        eraseTab(c.tab);
        return;
    }
    if (invoke(&c)) return;
    std::string title;
    {
        Locked l;
        if (Tab* t = findTab(c.tab)) title = t->title;
        note("a callback of tab \"%s\" (%s) crashed; tab removed", title.c_str(), moduleName(c.owner).c_str());
        eraseTab(c.tab);
    }
    showNotification(("VHMM: the \"" + title + "\" tab crashed and was removed").c_str());
}

// ---- Settings -----------------------------------------------------------------------------------------------
constexpr const char kDefaultIni[] =
    "; VHMM (ViceHook Mod Menu). Read when the game starts and on ViceHook's plugin reload (Insert).\r\n"
    "[VHMM]\r\n"
    "; The key that opens and closes the menu: F1 to F24, a letter or digit, or a Windows virtual-key code\r\n"
    "; (0x75 or 117 for F6). larp uses F9 and F10; Menyoo and Kerosene F7 and F8.\r\n"
    "open_key = F5\r\n"
    "; 1: RB + d-pad down on a controller opens and closes it too. 0: only the key.\r\n"
    "controller = 1\r\n"
    "; Where the menu is: left or right. The menu's own tab changes it too.\r\n"
    "side = left\r\n"
    "; Its size in percent: 50 to 100 in steps of 10, 110, 125 or 150.\r\n"
    "size = 100\r\n";

std::wstring iniString(const wchar_t* key, const wchar_t* def) {
    wchar_t b[64];
    GetPrivateProfileStringW(L"VHMM", key, def, b, 64, g_iniPath.c_str());
    std::wstring s = b;
    while (!s.empty() && iswspace(s.back())) s.pop_back();
    while (!s.empty() && iswspace(s.front())) s.erase(s.begin());
    return s;
}

// F1..F24, a letter or digit, or a number (decimal or 0x hex). 0: not a key.
int parseKey(const std::wstring& s, std::string* name) {
    if (s.size() >= 2 && (s[0] == L'F' || s[0] == L'f') && iswdigit(s[1])) {
        const int n = _wtoi(s.c_str() + 1);
        if (n >= 1 && n <= 24) {
            *name = "F" + std::to_string(n);
            return VK_F1 + n - 1;
        }
        return 0;
    }
    if (s.size() == 1 && iswalnum(s[0])) {
        const wchar_t c = towupper(s[0]);
        if ((c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9')) {
            *name = std::string(1, static_cast<char>(c));
            return c;
        }
    }
    wchar_t* end = nullptr;
    const long v = wcstol(s.c_str(), &end, 0);
    if (!s.empty() && end && !*end && v > 0 && v < 255) {
        char b[24];
        snprintf(b, sizeof b, "key 0x%02lX", v);
        *name = b;
        return static_cast<int>(v);
    }
    return 0;
}

void loadSettings() {
    if (GetFileAttributesW(g_iniPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        const HANDLE f = CreateFileW(g_iniPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL,
                                     nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD written;
            WriteFile(f, kDefaultIni, sizeof kDefaultIni - 1, &written, nullptr);
            CloseHandle(f);
        }
    }
    const std::wstring key = iniString(L"open_key", L"F5");
    std::string name;
    if (const int vk = parseKey(key, &name); vk && vk != VK_INSERT && vk != VK_OEM_3) {
        g_openKey = vk;
        g_openKeyName = name;
    } else {
        note("open_key = %ls is not a key VHMM can use; F5 opens the menu", key.c_str());
    }
    g_padOpen = GetPrivateProfileIntW(L"VHMM", L"controller", 1, g_iniPath.c_str()) != 0;
    g_right = _wcsicmp(iniString(L"side", L"left").c_str(), L"right") == 0;
    const int size = static_cast<int>(GetPrivateProfileIntW(L"VHMM", L"size", 100, g_iniPath.c_str()));
    // The nearest size there is (one saved by an older VHMM may not be).
    g_sizePct = 100;
    for (int s : kSizes)
        if (std::abs(s - size) < std::abs(g_sizePct - size)) g_sizePct = s;
}

// ---- Navigation -------------------------------------------------------------------------------------------
// A press, then repeats while held: after 380 ms, every 75 ms, every 40 ms after 2 s.
bool repeatFire(Repeat& r, bool held, bool pressed, uint64_t now) {
    if (pressed) {
        r = {true, now, now + 380};
        return true;
    }
    if (!held || !r.held) {
        r.held = false;
        return false;
    }
    if (now < r.next) return false;
    r.next = now + (now - r.since > 2000 ? 40 : 75);
    return true;
}

Tab& currentTab() {
    Tab* t = findTab(g_curTab);
    if (!t) {
        t = &g_tabs.front();
        g_curTab = t->id;
    }
    return *t;
}

int tabIndex(VhmmTab id) {
    for (size_t i = 0; i < g_tabs.size(); i++)
        if (g_tabs[i].id == id) return static_cast<int>(i);
    return 0;
}

// The tab's selected row as an index, or -1 for none (and none selectable).
int selectedIndex(Tab& t) {
    for (size_t i = 0; i < t.items.size(); i++)
        if (t.items[i].id == t.selected && t.items[i].selectable()) return static_cast<int>(i);
    return -1;
}

// The next selectable row from index i in direction dir (exclusive), or -1.
int nextSelectable(const Tab& t, int i, int dir) {
    for (int j = i + dir; j >= 0 && j < static_cast<int>(t.items.size()); j += dir)
        if (t.items[j].selectable()) return j;
    return -1;
}

bool hasSelectable(const Tab& t) {
    for (auto& it : t.items)
        if (it.selectable()) return true;
    return false;
}

void switchTab(int dir) {
    const int n = static_cast<int>(g_tabs.size());
    g_curTab = g_tabs[(tabIndex(g_curTab) + dir + n) % n].id;
    Tab& t = currentTab();
    if (!g_onBar && selectedIndex(t) < 0) {
        const int first = nextSelectable(t, -1, 1);
        if (first < 0) g_onBar = true;
        else t.selected = t.items[first].id;
    }
}

// Moves into the tab's rows, at its first (dir 1) or last (dir -1) selectable row, or where it was.
void enterRows(Tab& t, int dir) {
    int i = selectedIndex(t);
    if (i < 0 || dir < 0) i = dir > 0 ? nextSelectable(t, -1, 1) : nextSelectable(t, static_cast<int>(t.items.size()), -1);
    if (i < 0) return;
    t.selected = t.items[i].id;
    g_onBar = false;
}

bool held(std::initializer_list<int> keys) {
    for (int k : keys)
        if (g_down[k]) return true;
    return false;
}

const std::initializer_list<int> kUp{VK_UP, VK_NUMPAD8, VK_GAMEPAD_DPAD_UP},
    kDown{VK_DOWN, VK_NUMPAD2, VK_GAMEPAD_DPAD_DOWN}, kLeft{VK_LEFT, VK_NUMPAD4, VK_GAMEPAD_DPAD_LEFT},
    kRight{VK_RIGHT, VK_NUMPAD6, VK_GAMEPAD_DPAD_RIGHT}, kUse{VK_RETURN, VK_NUMPAD5, VK_GAMEPAD_A},
    kBack{VK_BACK, VK_ESCAPE, VK_GAMEPAD_B}, kTabs{VK_TAB, VK_PRIOR, VK_NEXT};

bool menuKeyHeld() {
    return g_down[g_openKey] || g_down[VK_GAMEPAD_RIGHT_SHOULDER] || held(kUp) || held(kDown) || held(kLeft) ||
           held(kRight) || held(kUse) || held(kBack) || held(kTabs);
}

void open(bool on) {
    g_open = on;
    note("menu %s", on ? "opened" : "closed");
    if (on) g_kick = 30;
    if (on && !g_diagDone) g_diagAt = GetTickCount64() + 700;
    if (on) {
        g_rUp = g_rDown = g_rLeft = g_rRight = Repeat{};
    } else {
        g_linger = true;
    }
}

// One frame of keys while the menu is open. Returns the plugin callback a change asks for (run after the
// lock is let go).
Call navigate(const bool* press, uint64_t now) {
    auto pressed = [&](std::initializer_list<int> keys) {
        for (int k : keys)
            if (press[k]) return true;
        return false;
    };
    const bool up = repeatFire(g_rUp, held(kUp), pressed(kUp), now);
    const bool down = repeatFire(g_rDown, held(kDown), pressed(kDown), now);
    const bool left = repeatFire(g_rLeft, held(kLeft), pressed(kLeft), now);
    const bool right = repeatFire(g_rRight, held(kRight), pressed(kRight), now);
    const bool use = pressed(kUse), back = pressed(kBack);

    Call call;
    Locked l;
    Tab* tab = &currentTab();

    int tabDir = 0;
    if (press[VK_TAB]) tabDir = g_down[VK_SHIFT] ? -1 : 1;
    if (press[VK_NEXT]) tabDir = 1;
    if (press[VK_PRIOR]) tabDir = -1;
    if (g_onBar && (left || right)) tabDir = left ? -1 : 1;
    if (tabDir) {
        switchTab(tabDir);
        return call;
    }

    if (g_onBar) {
        if (back) {
            open(false);
        } else if (down || use) {
            if (hasSelectable(*tab)) enterRows(*tab, 1);
            else if (down) tab->scroll += 0.07f;  // nothing to select: scroll the text
        } else if (up) {
            if (hasSelectable(*tab)) enterRows(*tab, -1);
            else tab->scroll = std::max(0.f, tab->scroll - 0.07f);
        }
        return call;
    }

    const int sel = selectedIndex(*tab);
    if (sel < 0) {
        g_onBar = true;
        return call;
    }
    if (back) {
        g_onBar = true;
        return call;
    }
    if (up || down) {
        const int next = nextSelectable(*tab, sel, up ? -1 : 1);
        if (next < 0) g_onBar = true;
        else tab->selected = tab->items[next].id;
        return call;
    }
    Item& it = tab->items[sel];
    const int dir = left ? -1 : right ? 1 : 0;
    bool changed = false;
    switch (it.kind) {
    case Kind::Action: changed = use; break;
    case Kind::Toggle:
        if (use || dir) {
            it.on = !it.on;
            changed = true;
        }
        break;
    case Kind::Number:
        if (dir) {
            const Repeat& r = dir < 0 ? g_rLeft : g_rRight;
            const float steps = now - r.since > 1500 ? 5.f : 1.f;  // held: faster
            const float v = snapNumber(it, it.value + dir * steps * it.step);
            changed = v != it.value;
            it.value = v;
        }
        break;
    case Kind::Choice:
        if ((use || dir) && !it.choices.empty()) {
            const int n = static_cast<int>(it.choices.size());
            it.index = (it.index + (dir ? dir : 1) + n) % n;
            changed = true;
        }
        break;
    default: break;
    }
    if (changed) {
        call.kind = it.kind;
        call.fn = it.fn;
        call.user = it.user;
        call.item = it.id;
        call.tab = tab->id;
        call.owner = tab->owner;
        call.on = it.on;
        call.value = it.value;
        call.index = it.index;
    }
    return call;
}

// ---- Drawing (under the lock) -------------------------------------------------------------------------------
// x and widths in fractions of the window's height, like y: converted here.
void rect(float x, float y, float w, float h, uint32_t c) { drawRect(x / g_aspect, y, w / g_aspect, h, c); }
void label(const std::string& s, float x, float y, float size, uint32_t c, int align = 0) {
    if (!s.empty()) drawText(s.c_str(), x / g_aspect, y, size, c, align);
}
// Text centred on a band from top to top + h.
void labelMid(const std::string& s, float x, float top, float h, float size, uint32_t c, int align = 0) {
    label(s, x, top + h / 2 - kCapMid * size, size, c, align);
}
size_t maxChars(float width, float size) { return static_cast<size_t>(std::max(1.f, width / (kCharW * size))); }

uint32_t dimmed(uint32_t c, bool enabled) { return enabled ? c : (c & 0xFFFFFF00u) | ((c & 0xFF) * 2 / 5); }

void draw() {
    Locked l;
    Tab& tab = currentTab();
    const float s = g_sizePct / 100.f;
    const float W = 0.46f * s, pad = 0.014f * s;
    const float x0 = g_right ? g_aspect * (1 - kMargin) - W : g_aspect * kMargin;
    float y = kTop;

    // Title
    const float headerH = 0.048f * s;
    rect(x0, y, W, headerH, cHeader);
    // For half a second after opening, a pixel of the title bar changes (by 1/255) every frame, so the
    // overlay repaints after it is shown: ViceHook's window under Wine's Wayland driver shows nothing
    // painted before it appeared, and a menu that does not change would never be repainted.
    if (g_kick > 0) rect(x0, y, 0.002f, 0.002f, (g_kick-- & 1) ? 0x00000001u : 0x00000002u);
    rect(x0, y, W, 0.003f * s, cAccent);
    labelMid("Mod Menu", x0 + pad, y, headerH, 0.024f * s, cText);
    labelMid(std::string("VHMM ") + kRelease, x0 + W - pad, y, headerH, 0.0125f * s, cMuted, 2);
    y += headerH;

    // Tab bar: up to three tabs at a time, the shown one kept in view.
    const float barH = 0.038f * s, barText = 0.0165f * s;
    rect(x0, y, W, barH, cBar);
    const int n = static_cast<int>(g_tabs.size()), cur = tabIndex(tab.id);
    const int vis = std::min(n, 3);
    const int first = std::clamp(cur - vis / 2, 0, n - vis);
    const float cw = W / vis;
    for (int i = 0; i < vis; i++) {
        const Tab& t = g_tabs[first + i];
        const bool on = first + i == cur;
        const float cx = x0 + i * cw;
        if (on) {
            rect(cx, y, cw, barH, g_onBar ? cFocus : cBarSel);
            rect(cx, y + barH - 0.003f * s, cw, 0.003f * s, cAccent);
        }
        labelMid(fit(t.title, maxChars(cw - 2.4f * pad, barText)), cx + cw / 2, y, barH, barText, on ? cText : cDim, 1);
    }
    if (first > 0) labelMid("<", x0 + 0.005f * s, y, barH, barText, cDim);
    if (first + vis < n) labelMid(">", x0 + W - 0.005f * s, y, barH, barText, cDim, 2);
    y += barH;

    // Rows: laid out, then scrolled so the selected one shows.
    const float rowH = 0.034f * s, rowText = 0.0172f * s, headH = 0.032f * s, headText = 0.0138f * s,
                lineH = 0.0235f * s, lineText = 0.0152f * s, helpLineH = 0.022f * s, helpText = 0.0145f * s,
                footH = 0.028f * s, footText = 0.0125f * s;
    const float innerW = W - 2 * pad;
    struct Row {
        int item;
        float y, h;
        std::vector<std::string> lines;
    };
    std::vector<Row> rows;
    float total = 0.006f * s;
    for (size_t i = 0; i < tab.items.size(); i++) {
        const Item& it = tab.items[i];
        Row r{static_cast<int>(i), total, rowH, {}};
        if (it.kind == Kind::Heading) {
            r.h = headH + (i ? 0.006f * s : 0.f);
        } else if (it.kind == Kind::Text) {
            r.lines = wrap(it.label, maxChars(innerW, lineText));
            r.h = r.lines.size() * lineH + 0.004f * s;
        }
        total += r.h;
        rows.push_back(std::move(r));
    }
    total += 0.006f * s;
    if (tab.items.empty()) total = rowH;

    const int sel = g_onBar ? -1 : selectedIndex(tab);
    std::vector<std::string> help;
    if (sel >= 0 && !tab.items[sel].help.empty()) {
        help = wrap(tab.items[sel].help, maxChars(innerW, helpText));
        if (help.size() > 4) help.resize(4);
    }
    const float helpH = help.empty() ? 0.f : help.size() * helpLineH + 0.012f * s;
    const float viewH = std::min(total, std::max(rowH * 3, kBottom - y - helpH - footH));
    const float maxScroll = std::max(0.f, total - viewH);
    if (sel >= 0) {
        const Row& r = rows[sel];
        if (r.y < tab.scroll) tab.scroll = r.y;
        if (r.y + r.h > tab.scroll + viewH) tab.scroll = r.y + r.h - viewH;
        // At the first or last row, show what is above or below it too, if it still fits.
        if (nextSelectable(tab, sel, -1) < 0 && r.y + r.h <= viewH) tab.scroll = 0;
        if (nextSelectable(tab, sel, 1) < 0 && r.y >= maxScroll) tab.scroll = maxScroll;
    } else if (hasSelectable(tab)) {
        tab.scroll = 0;
    }
    tab.scroll = std::clamp(tab.scroll, 0.f, maxScroll);

    rect(x0, y, W, viewH, cPanel);
    const float top = y, bottom = y + viewH, eps = 0.0005f;
    if (tab.items.empty()) labelMid("This tab is empty.", x0 + pad, top, rowH, rowText, cMuted);
    for (const Row& r : rows) {
        const Item& it = tab.items[r.item];
        const float ry = top + r.y - tab.scroll;
        if (it.kind == Kind::Text) {
            for (size_t k = 0; k < r.lines.size(); k++) {
                const float ly = ry + 0.002f * s + k * lineH;
                if (ly < top - eps || ly + lineH > bottom + eps) continue;
                labelMid(r.lines[k], x0 + pad, ly, lineH, lineText, dimmed(cDim, it.enabled));
            }
            continue;
        }
        if (ry < top - eps || ry + r.h > bottom + eps) continue;
        if (it.kind == Kind::Heading) {
            labelMid(fit(it.label, maxChars(innerW, headText)), x0 + pad, ry + r.h - headH, headH, headText,
                     cHeading);
            continue;
        }
        const bool selected = r.item == sel;
        if (selected) {
            rect(x0, ry, W, r.h, cSelRow);
            rect(x0, ry, 0.005f * s, r.h, cAccent);
        }
        const uint32_t textC = dimmed(selected ? cText : 0xDCE0E8FF, it.enabled);
        const float right = x0 + W - pad;
        float valueW = 0;  // what the value takes on the right
        switch (it.kind) {
        case Kind::Toggle: {
            const float tw = 0.040f * s, th = 0.019f * s, k = th - 0.006f * s;
            const float tx = right - tw, ty = ry + (r.h - th) / 2;
            rect(tx, ty, tw, th, dimmed(it.on ? cOn : cTrack, it.enabled));
            rect(it.on ? tx + tw - k - 0.003f * s : tx + 0.003f * s, ty + 0.003f * s, k, k, dimmed(cKnob, it.enabled));
            valueW = tw + pad;
            break;
        }
        case Kind::Number:
        case Kind::Choice: {
            std::string v = it.kind == Kind::Number ? formatNumber(it)
                            : it.choices.empty()     ? std::string("-")
                                                     : it.choices[it.index];
            v = fit(v, maxChars(innerW * 0.45f, rowText));
            if (selected) v = "<  " + v + "  >";
            labelMid(v, right, ry, r.h, rowText, textC, 2);
            valueW = (cps(v) + 1) * kCharW * rowText;
            if (it.kind == Kind::Number && it.max > it.min) {
                const float bw = std::min(0.12f * s, std::max(0.05f * s, valueW - kCharW * rowText));
                const float f = (it.value - it.min) / (it.max - it.min);
                rect(right - bw, ry + r.h - 0.006f * s, bw, 0.0025f * s, cScroll);
                rect(right - bw, ry + r.h - 0.006f * s, bw * f, 0.0025f * s, dimmed(cAccent, it.enabled));
            }
            break;
        }
        case Kind::Action:
            labelMid(">", right, ry, r.h, rowText, dimmed(cMuted, it.enabled), 2);
            valueW = 2 * kCharW * rowText;
            break;
        default: break;
        }
        labelMid(fit(it.label, maxChars(innerW - valueW, rowText)), x0 + pad, ry, r.h, rowText, textC);
    }
    if (maxScroll > 0) {
        const float bw = 0.0035f * s, th = viewH * viewH / total;
        rect(x0 + W - bw, top, bw, viewH, cScroll);
        rect(x0 + W - bw, top + (viewH - th) * (tab.scroll / maxScroll), bw, th, cDim);
    }
    y = bottom;

    if (!help.empty()) {
        rect(x0, y, W, helpH, cHelp);
        for (size_t k = 0; k < help.size(); k++)
            labelMid(help[k], x0 + pad, y + 0.006f * s + k * helpLineH, helpLineH, helpText, cDim);
        y += helpH;
    }

    rect(x0, y, W, footH, cHeader);
    const char* hint = g_onBar ? (g_padLast ? "D-pad Left/Right: tab    Down: into it    B: close"
                                            : "Left/Right: tab    Down: into it    Backspace: close")
                               : (g_padLast ? "D-pad: choose, change    A: use    B: tab bar"
                                            : "Arrows: choose, change    Enter: use    Backspace: tab bar");
    labelMid(hint, x0 + pad, y, footH, footText, cMuted);
}

// ---- Once a second ------------------------------------------------------------------------------------------
void housekeeping() {
    // The game window's shape, from the foreground window when it is ours.
    if (HWND fg = GetForegroundWindow()) {
        DWORD pid = 0;
        GetWindowThreadProcessId(fg, &pid);
        RECT r;
        if (pid == GetCurrentProcessId() && GetClientRect(fg, &r) && r.right > 0 && r.bottom > 0) {
            const float aspect = static_cast<float>(r.right) / static_cast<float>(r.bottom);
            if (aspect != g_aspect) note("game window %ldx%ld", r.right, r.bottom);
            g_aspect = aspect;
        }
    }
    Locked l;
    // Tabs of plugins unloaded without vhmmDisconnect().
    for (size_t i = 0; i < g_tabs.size();) {
        Tab& t = g_tabs[i];
        if (t.id != g_homeTab && moduleOf(t.owner) != t.owner) {
            note("the plugin of tab \"%s\" is gone; tab removed", t.title.c_str());
            g_tabs.erase(g_tabs.begin() + static_cast<std::ptrdiff_t>(i));
            g_tabsChanged = true;
            continue;
        }
        i++;
    }
    if (g_tabsChanged) {
        g_tabsChanged = false;
        updateModsText();
    }
}

std::string describeWindow(HWND w) {
    if (!w) return "none";
    wchar_t cls[64] = L"";
    GetClassNameW(w, cls, 64);
    RECT r{};
    GetWindowRect(w, &r);
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    char b[256];
    snprintf(b, sizeof b, "%p class %ls, %s, rect %ld,%ld..%ld,%ld, style %08lx ex %08lx, owner %p, pid %s", w, cls,
             IsWindowVisible(w) ? "visible" : "hidden", r.left, r.top, r.right, r.bottom,
             static_cast<unsigned long>(GetWindowLongW(w, GWL_STYLE)),
             static_cast<unsigned long>(GetWindowLongW(w, GWL_EXSTYLE)), GetWindow(w, GW_OWNER),
             pid == GetCurrentProcessId() ? "ours" : "other");
    return b;
}

// Once, shortly after the menu first opens: what ViceHook's overlay window is doing (for when the menu
// does not show).
void logOverlayState() {
    g_diagDone = true;
    note("foreground window: %s", describeWindow(GetForegroundWindow()).c_str());
    HWND ov = FindWindowW(L"ViceHookOverlay", nullptr);
    note("overlay window: %s", describeWindow(ov).c_str());
    if (ov) {
        BYTE alpha = 0;
        DWORD flags = 0;
        COLORREF key = 0;
        const BOOL got = GetLayeredWindowAttributes(ov, &key, &alpha, &flags);
        HWND above = GetWindow(ov, GW_HWNDPREV);
        note("overlay: layered attributes %s (alpha %u, flags %lu); window above it: %s", got ? "set" : "unset",
             alpha, flags, describeWindow(above).c_str());
    }
}

void tick() {
    const uint64_t now = GetTickCount64();
    bool press[256];
    for (int k = 0; k < 256; k++) {
        press[k] = g_presses[k] != 0;
        g_presses[k] = 0;
        if (press[k]) g_padLast = k >= VK_GAMEPAD_A && k <= VK_GAMEPAD_RIGHT_THUMBSTICK_LEFT;
    }
    if (now >= g_nextHousekeeping) {
        g_nextHousekeeping = now + 1000;
        housekeeping();
    }

    const bool combo = g_padOpen && press[VK_GAMEPAD_DPAD_DOWN] && g_down[VK_GAMEPAD_RIGHT_SHOULDER];
    if (press[g_openKey] || combo) {
        open(!g_open);
        press[VK_GAMEPAD_DPAD_DOWN] = false;
    }
    if (!g_open) {
        if (g_linger && menuKeyHeld()) blockGameInput(VH_BLOCK_KEYBOARD | VH_BLOCK_PAD_NAV);
        else g_linger = false;
        return;
    }
    blockGameInput(VH_BLOCK_KEYBOARD | VH_BLOCK_PAD_NAV);
    if (g_diagAt && now >= g_diagAt) {
        g_diagAt = 0;
        logOverlayState();
    }
    const Call call = navigate(press, now);
    if (call.fn) run(call);
    if (g_open) draw();
}

void onKey(DWORD key, WORD, BYTE, BOOL, BOOL, BOOL, BOOL isUpNow) {
    if (key == 0 || key > 255) return;
    if (isUpNow) {
        g_down[key] = false;
    } else {
        g_down[key] = true;
        if (g_presses[key] < 0xFFFF) g_presses[key]++;
    }
}

void scriptMain() {
    {
        Locked l;
        ensureHome();
    }
    note("%s ready: %s%s opens the menu", kRelease, g_openKeyName.c_str(),
         g_padOpen ? " (or RB + d-pad down)" : "");
    showNotification(("Mod menu (VHMM): " + g_openKeyName + (g_padOpen ? " or RB + d-pad down" : "")).c_str());
    for (;;) {
        tick();
        scriptWait(0);
    }
}

}  // namespace

// What other plugins look up (sdk/vhmm.h: vhmmConnect).
extern "C" __declspec(dllexport) const VhmmApi* vhmmGetApi(uint32_t version) {
    if (version == 0) return nullptr;
    Locked l;
    ensureHome();
    return &kApi;
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    switch (reason) {
    case DLL_PROCESS_ATTACH: {
        DisableThreadLibraryCalls(module);
        g_self = module;
        wchar_t path[MAX_PATH];
        const DWORD n = GetModuleFileNameW(module, path, MAX_PATH);  // the mods folder's path (ViceHook)
        g_iniPath.assign(path, n < MAX_PATH ? n : 0);
        const size_t dot = g_iniPath.find_last_of(L'.');
        g_iniPath = (dot == std::wstring::npos ? g_iniPath : g_iniPath.substr(0, dot)) + L".ini";
        loadSettings();
        keyboardHandlerRegister(onKey);
        scriptRegister(module, scriptMain);
        break;
    }
    case DLL_PROCESS_DETACH:
        if (reserved == nullptr) {  // unloaded (ViceHook's reload), not process exit
            keyboardHandlerUnregister(onKey);
            scriptUnregister(module);
        }
        break;
    }
    return TRUE;
}
