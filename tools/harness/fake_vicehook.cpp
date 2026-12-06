// A stand-in for ViceHook.dll, to try VHMM and its clients without the game.
//
// It is ViceHook's own overlay.cpp (the draw list and the software painter) plus the few exports
// plugins call, with scripts run as fibers the way ViceHook runs them, keys pressed from a fixed
// scenario, and each frame of interest painted to a file (out/NAME.raw: "W H left top right bottom\n",
// then W*H premultiplied BGRA pixels; topng.py makes a PNG of it). No window, no game.
#include "overlay.cpp"  // defines VICEHOOK_BUILDING: the exports below are ours

#include <psapi.h>

#include <cstdarg>
#include <cstdio>

void vhLog(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
}
const std::wstring& vhDir() {
    static std::wstring d = L".";
    return d;
}

namespace h {
struct Script {
    HMODULE module;
    void (*main)();
    LPVOID fiber;
    ULONGLONG wake;
    bool dead;
};
std::vector<Script*> scripts;
LPVOID mainFiber;
Script* current;
std::vector<KeyboardHandler> keyboard;
uint32_t blocked;
struct Plugin {
    HMODULE module;
    uintptr_t lo, hi;
};
std::vector<Plugin> plugins;
struct Key {
    int vk;
    bool down;
};
std::vector<Key> keys;
int W = 1920, H = 1080;
std::wstring dir, out;

void WINAPI fiberMain(void* p) {
    auto s = static_cast<Script*>(p);
    s->main();
    for (;;) {
        s->dead = true;
        SwitchToFiber(mainFiber);
    }
}
}  // namespace h

VH_API void scriptRegister(HMODULE module, void (*main)()) {
    auto s = new h::Script{module, main, nullptr, 0, false};
    s->fiber = CreateFiber(256 * 1024, h::fiberMain, s);
    h::scripts.push_back(s);
}
VH_API void scriptUnregister(HMODULE module) {
    for (auto s : h::scripts)
        if (s->module == module) s->dead = true;
}
VH_API void scriptWait(DWORD ms) {
    h::current->wake = GetTickCount64() + ms;
    SwitchToFiber(h::mainFiber);
}
VH_API void nativeInit(uint64_t) {}
VH_API void nativePush64(uint64_t) {}
VH_API uint64_t* nativeCall() {
    static uint64_t zero[8];
    return zero;
}
VH_API BOOL nativeExists(uint64_t) { return FALSE; }
VH_API void keyboardHandlerRegister(KeyboardHandler k) { h::keyboard.push_back(k); }
VH_API void keyboardHandlerUnregister(KeyboardHandler k) {
    h::keyboard.erase(std::remove(h::keyboard.begin(), h::keyboard.end(), k), h::keyboard.end());
}
VH_API void blockGameInput(uint32_t what) { h::blocked |= what; }
VH_API uint32_t getGameVersion() { return 0; }
VH_API uint32_t getHookVersion() { return 0; }
VH_API void logLine(const char* s) {
    printf("  log | %s\n", s);
    fflush(stdout);
}
VH_API void* getGameBase() { return nullptr; }

namespace h {
void frame() {
    overlayBeginFrame();
    blocked = 0;
    const std::vector<KeyboardHandler> hs = keyboard;
    for (auto& k : keys)
        for (auto f : hs) f(k.vk, 1, 0, FALSE, FALSE, k.down ? FALSE : TRUE, k.down ? FALSE : TRUE);
    keys.clear();
    const ULONGLONG now = GetTickCount64();
    for (size_t i = 0; i < scripts.size(); i++) {
        Script* s = scripts[i];
        if (s->dead || now < s->wake) continue;
        current = s;
        SwitchToFiber(s->fiber);
        current = nullptr;
    }
    overlayToasts();
    overlayEndFrame();
    Sleep(16);
}
void frames(int n) {
    while (n-- > 0) frame();
}
void press(int vk) {
    keys.push_back({vk, true});
    frame();
}
void release(int vk) {
    keys.push_back({vk, false});
    frame();
}
void tap(int vk, int times = 1) {
    while (times-- > 0) {
        press(vk);
        release(vk);
    }
}

void dump(const char* name) {
    std::vector<Item> items;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        items = g_published;
    }
    Soft s;
    s.dc = CreateCompatibleDC(nullptr);
    s.fw = W;
    s.fh = H;
    RECT box{0, 0, 0, 0};
    softBounds(s, nullptr, items, &box);
    std::vector<uint32_t> px(static_cast<size_t>(W) * H);
    s.px = px.data();
    s.w = W;
    s.h = H;
    softPaint(s, nullptr, items);
    const std::wstring path = out + L"\\" + std::wstring(name, name + strlen(name)) + L".raw";
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (f) {
        fprintf(f, "%d %d %ld %ld %ld %ld\n", W, H, box.left, box.top, box.right, box.bottom);
        fwrite(px.data(), 4, px.size(), f);
        fclose(f);
    }
    printf("dump %-22s %3zu draw items, box %ld,%ld..%ld,%ld, game input blocked: %u\n", name, items.size(),
           box.left, box.top, box.right, box.bottom, blocked);
    fflush(stdout);
}

void loadPlugins() {
    WIN32_FIND_DATAW d;
    HANDLE f = FindFirstFileW((dir + L"\\*.asi").c_str(), &d);
    if (f == INVALID_HANDLE_VALUE) return;
    do {
        HMODULE m = LoadLibraryW((dir + L"\\" + d.cFileName).c_str());
        MODULEINFO mi{};
        if (m && K32GetModuleInformation(GetCurrentProcess(), m, &mi, sizeof mi)) {
            plugins.push_back({m, reinterpret_cast<uintptr_t>(mi.lpBaseOfDll),
                               reinterpret_cast<uintptr_t>(mi.lpBaseOfDll) + mi.SizeOfImage});
            printf("loaded %ls\n", d.cFileName);
        } else {
            printf("could not load %ls (%lu)\n", d.cFileName, GetLastError());
        }
    } while (FindNextFileW(f, &d));
    FindClose(f);
}

// What ViceHook's reload (Insert) does: every script dead, handlers of the plugins gone, fibers deleted
// where they wait, each plugin freed in load order, then all loaded again.
void reload() {
    for (auto& p : plugins) {
        for (auto s : scripts)
            if (s->module == p.module) s->dead = true;
        keyboard.erase(std::remove_if(keyboard.begin(), keyboard.end(),
                                      [&](KeyboardHandler k) {
                                          auto a = reinterpret_cast<uintptr_t>(k);
                                          return a >= p.lo && a < p.hi;
                                      }),
                       keyboard.end());
    }
    for (auto it = scripts.begin(); it != scripts.end();) {
        if ((*it)->dead) {
            DeleteFiber((*it)->fiber);
            delete *it;
            it = scripts.erase(it);
        } else {
            ++it;
        }
    }
    for (auto& p : plugins) FreeLibrary(p.module);
    plugins.clear();
    printf("reload: plugins unloaded\n");
    loadPlugins();
}
}  // namespace h

extern "C" __declspec(dllexport) int harnessRun(const wchar_t* dir, const wchar_t* out) {
    using namespace h;
    h::dir = dir;
    h::out = out;
    mainFiber = ConvertThreadToFiber(nullptr);
    loadPlugins();
    frames(5);
    dump("00-started");
    tap(VK_F5);
    frames(2);
    dump("01-open");
    tap(VK_DOWN);
    dump("02-home-row");
    tap(VK_DOWN);
    tap(VK_RIGHT, 2);
    dump("03-size-125");
    tap(VK_LEFT, 2);
    tap(VK_DOWN);
    dump("04-down-past-last");
    tap(VK_RIGHT);
    dump("05-tab-2");
    tap(VK_DOWN);
    dump("06-tab-2-down");
    tap(VK_RIGHT);
    dump("07-tab-3");
    tap(VK_DOWN);
    dump("08-tab-3-row");
    tap(VK_DOWN);
    press(VK_RIGHT);
    frames(150);  // held: repeats, then faster
    release(VK_RIGHT);
    dump("09-number-held");
    tap(VK_DOWN);
    tap(VK_RIGHT);
    dump("10-choice");
    tap(VK_DOWN);
    tap(VK_RETURN, 3);
    dump("11-action");
    tap(VK_GAMEPAD_B);
    dump("12-pad-bar");
    tap(VK_GAMEPAD_DPAD_RIGHT);
    dump("13-tab-4");
    tap(VK_TAB);
    dump("14-tab-key-wraps");
    tap(VK_F5);
    dump("15-closed");
    press(VK_GAMEPAD_RIGHT_SHOULDER);
    tap(VK_GAMEPAD_DPAD_DOWN);
    release(VK_GAMEPAD_RIGHT_SHOULDER);
    dump("16-pad-combo");
    reload();
    frames(5);
    tap(VK_F5);
    tap(VK_RIGHT, 3);
    dump("17-after-reload");
    printf("tabs after reload: see 17-after-reload\n");
    return 0;
}
