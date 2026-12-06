// Runs the stand-in ViceHook (ViceHook.dll beside this file): host.exe <plugins folder> <output folder>
#include <windows.h>

#include <cstdio>

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) {
        fwprintf(stderr, L"usage: host <plugins folder> <output folder>\n");
        return 2;
    }
    HMODULE vh = LoadLibraryW(L"ViceHook.dll");
    auto run = vh ? reinterpret_cast<int (*)(const wchar_t*, const wchar_t*)>(GetProcAddress(vh, "harnessRun")) : nullptr;
    if (!run) {
        fwprintf(stderr, L"no stand-in ViceHook.dll here\n");
        return 1;
    }
    return run(argv[1], argv[2]);
}
