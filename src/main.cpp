#include <Geode/Geode.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/ui/GeodeUI.hpp>
#include <Windows.h>
#include <string>

using namespace geode::prelude;

struct Priority {
    const char* name;
    DWORD value;
};

static const Priority PRIORITIES[] = {
    { "Tiempo real", REALTIME_PRIORITY_CLASS },
    { "Alta", HIGH_PRIORITY_CLASS },
    { "Por encima de lo normal", ABOVE_NORMAL_PRIORITY_CLASS },
    { "Normal", NORMAL_PRIORITY_CLASS },
    { "Por debajo de lo normal", BELOW_NORMAL_PRIORITY_CLASS },
    { "Baja", IDLE_PRIORITY_CLASS },
};

static void applyPriority() {
    auto choice = Mod::get()->getSettingValue<std::string>("priority");
    for (auto const& p : PRIORITIES) {
        if (choice == p.name && GetPriorityClass(GetCurrentProcess()) != p.value) {
            SetPriorityClass(GetCurrentProcess(), p.value);
        }
    }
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

static void showStatus() {
    DWORD now = GetPriorityClass(GetCurrentProcess());
    std::string name = "Desconocida";
    for (auto const& p : PRIORITIES) {
        if (now == p.value) name = p.name;
    }
    Notification::create("Prioridad actual: " + name, NotificationIcon::Info)->show();
}

// F8 abre los ajustes y el segundo F8 los cierra
static void toggleMenu() {
    static WeakRef<Popup> menu;

    if (auto open = menu.lock()) {
        if (open->getParent()) {
            static_cast<CCLayer*>(open.data())->keyBackClicked();
            return;
        }
    }
    menu = openSettingsPopup(Mod::get(), false);
    showStatus();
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
        if (down && !repeat) toggleMenu();
    });
}

class $modify(CCScheduler) {
    void update(float dt) {
        CCScheduler::update(dt);
        applyPriority();
    }
};
