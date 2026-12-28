#include <Geode/Geode.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/ui/GeodeUI.hpp>
#include <Geode/utils/string.hpp>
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

// Marca o desmarca "Ejecutar como administrador" para un .exe
static void setAdmin(std::wstring const& exe, bool enabled) {
    const wchar_t* key = L"Software\\Microsoft\\Windows NT\\CurrentVersion\\AppCompatFlags\\Layers";

    wchar_t data[512]{};
    DWORD size = sizeof(data);
    RegGetValueW(HKEY_CURRENT_USER, key, exe.c_str(), RRF_RT_REG_SZ, nullptr, data, &size);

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
        RegDeleteKeyValueW(HKEY_CURRENT_USER, key, exe.c_str());
    }
    else {
        RegSetKeyValueW(HKEY_CURRENT_USER, key, exe.c_str(), REG_SZ, flags.c_str(),
            static_cast<DWORD>((flags.size() + 1) * sizeof(wchar_t)));
    }
}

static std::wstring gdPath() {
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    return exe;
}

static void setObsAdmin(bool enabled) {
    auto path = utils::string::utf8ToWide(Mod::get()->getSettingValue<std::string>("obs-path"));
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        log::warn("No se encontro OBS en la ruta indicada");
        return;
    }
    setAdmin(path, enabled);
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
    // Al iniciar solo marca; nunca quita lo que hayas puesto a mano
    if (Mod::get()->getSettingValue<bool>("auto-admin")) setAdmin(gdPath(), true);
    if (Mod::get()->getSettingValue<bool>("obs-admin")) setObsAdmin(true);

    listenForSettingChanges<std::string>("priority", [](std::string) {
        applyPriority();
    });
    listenForSettingChanges<bool>("auto-admin", [](bool value) {
        setAdmin(gdPath(), value);
    });
    listenForSettingChanges<bool>("obs-admin", [](bool value) {
        setObsAdmin(value);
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
