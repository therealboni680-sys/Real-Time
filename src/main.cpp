#include <Geode/Geode.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/ui/GeodeUI.hpp>
#include <Windows.h>
#include <string>

using namespace geode::prelude;

static void applyPriority() {
    auto choice = Mod::get()->getSettingValue<std::string>("priority");
    DWORD wanted = NORMAL_PRIORITY_CLASS;
    if (choice == "Tiempo real") wanted = REALTIME_PRIORITY_CLASS;
    else if (choice == "Alta") wanted = HIGH_PRIORITY_CLASS;
    SetPriorityClass(GetCurrentProcess(), wanted);
}

// Marca o desmarca "Ejecutar como administrador" para este .exe
static void applyAdmin(bool enabled) {
    const wchar_t* key = L"Software\\Microsoft\\Windows NT\\CurrentVersion\\AppCompatFlags\\Layers";
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);

    wchar_t data[512]{};
    DWORD size = sizeof(data);
    RegGetValueW(HKEY_CURRENT_USER, key, exe, RRF_RT_REG_SZ, nullptr, data, &size);

    std::wstring flags = data;
    auto pos = flags.find(L" RUNASADMIN");

    if (enabled && pos == std::wstring::npos) {
        if (flags.empty()) flags = L"~";
        flags += L" RUNASADMIN";
    }
    else if (!enabled && pos != std::wstring::npos) {
        flags.erase(pos, 11);
    }
    else return;

    if (flags == L"~") {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, key, exe);
    }
    else {
        RegSetKeyValueW(HKEY_CURRENT_USER, key, exe, REG_SZ, flags.c_str(),
            static_cast<DWORD>((flags.size() + 1) * sizeof(wchar_t)));
    }
}

$on_mod(Loaded) {
    applyPriority();
    applyAdmin(Mod::get()->getSettingValue<bool>("auto-admin"));

    listenForSettingChanges<std::string>("priority", [](std::string) {
        applyPriority();
    });
    listenForSettingChanges<bool>("auto-admin", [](bool value) {
        applyAdmin(value);
    });
    listenForKeybindSettingPresses("menu-key", [](Keybind const&, bool down, bool repeat, double) {
        if (down && !repeat) openSettingsPopup(Mod::get());
    });
}

class $modify(CCScheduler) {
    void update(float dt) {
        CCScheduler::update(dt);

        static ULONGLONG last = 0;
        ULONGLONG now = GetTickCount64();
        if (now - last >= 1000) {
            last = now;
            applyPriority();
        }
    }
};
