// Hello Tab: the smallest VHMM client. A ViceHook plugin with two tabs in the mod menu that show every
// kind of row VHMM has. Build it like any ViceHook plugin, with sdk/vhmm.h on the include path.
#include <windows.h>

#include <cstdio>

#include "main.h"  // ViceHook
#include "vhmm.h"

namespace {

const VhmmApi* g_menu;
VhmmItem g_pressedText;
int g_pressed;

void onToggle(VhmmItem, bool on, void*) { showNotification(on ? "Hello Tab: on" : "Hello Tab: off"); }

void onNumber(VhmmItem, float value, void*) {
    char b[64];
    snprintf(b, sizeof b, "HelloTab: the number is %.0f", value);
    logLine(b);
}

void onChoice(VhmmItem, int index, void*) {
    static const char* const kSaid[] = {"Hello Tab: red", "Hello Tab: green", "Hello Tab: blue"};
    showNotification(kSaid[index]);
}

void onAction(VhmmItem, void*) {
    char b[64];
    g_pressed++;
    snprintf(b, sizeof b, "Pressed %d time%s.", g_pressed, g_pressed == 1 ? "" : "s");
    g_menu->setLabel(g_pressedText, b);  // rows can change at any time
}

void scriptMain() {
    g_menu = vhmmConnect();  // from the script, not DllMain
    if (!g_menu) {
        logLine("HelloTab: VHMM is not installed, no tab");
        for (;;) scriptWait(1000);
    }
    const VhmmTab tab = g_menu->addTab("Hello");
    g_menu->addText(tab, "An example tab, with every kind of row VHMM has.");
    g_menu->addHeading(tab, "Rows");
    const VhmmItem toggle = g_menu->addToggle(tab, "A toggle", true, onToggle, nullptr);
    g_menu->setHelp(toggle, "Enter or Left / Right flips it. This line is the row's help.");
    g_menu->addNumber(tab, "A number", 50.f, 0.f, 100.f, 5.f, "%.0f%%", onNumber, nullptr);
    static const char* const kColors[] = {"Red", "Green", "Blue"};
    g_menu->addChoice(tab, "A choice", kColors, 3, 0, onChoice, nullptr);
    g_menu->addAction(tab, "An action", onAction, nullptr);
    g_pressedText = g_menu->addText(tab, "Not pressed yet.");
    const VhmmItem off = g_menu->addToggle(tab, "A row that cannot change", false, onToggle, nullptr);
    g_menu->setEnabled(off, false);

    const VhmmTab more = g_menu->addTab("Hello again, a tab with a long title");
    g_menu->addText(more, "A plugin can add as many tabs as it likes.");

    // VHMM calls the callbacks from its own script, so this one has nothing to do.
    for (;;) scriptWait(1000);
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        scriptRegister(module, scriptMain);
    } else if (reason == DLL_PROCESS_DETACH && reserved == nullptr) {  // unloaded, not process exit
        vhmmDisconnect(g_menu);
        g_menu = nullptr;
        scriptUnregister(module);
    }
    return TRUE;
}
