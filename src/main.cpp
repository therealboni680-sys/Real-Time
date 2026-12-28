#include <Geode/Geode.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/loader/GameEvent.hpp>
#include <Geode/ui/GeodeUI.hpp>
#include <Geode/utils/string.hpp>
#include <Windows.h>
#include <TlHelp32.h>
#include <string>
#include <sstream>
#include <map>
#include <vector>
#include <cwchar>

using namespace geode::prelude;

struct PriorityLevel {
    const char* name;
    DWORD value;
};

static const PriorityLevel PRIORITIES[] = {
    { "Tiempo real", REALTIME_PRIORITY_CLASS },
    { "Alta", HIGH_PRIORITY_CLASS },
    { "Por encima de lo normal", ABOVE_NORMAL_PRIORITY_CLASS },
    { "Normal", NORMAL_PRIORITY_CLASS },
    { "Por debajo de lo normal", BELOW_NORMAL_PRIORITY_CLASS },
    { "Baja", IDLE_PRIORITY_CLASS },
};

static std::string setting(const char* key) {
    return Mod::get()->getSettingValue<std::string>(key);
}

// Devuelve 0 si es "No cambiar"
static DWORD toClass(std::string const& name) {
    for (auto const& p : PRIORITIES) {
        if (name == p.name) return p.value;
    }
    return 0;
}

static void applyPriority() {
    DWORD wanted = toClass(setting("priority"));
    if (wanted && GetPriorityClass(GetCurrentProcess()) != wanted) {
        SetPriorityClass(GetCurrentProcess(), wanted);
    }
}

static void applyCores() {
    DWORD_PTR process = 0, system = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &process, &system)) return;

    auto cores = Mod::get()->getSettingValue<int64_t>("gd-cores");
    DWORD_PTR mask = system;
    if (cores > 0 && cores < 64) {
        mask = system & ((static_cast<DWORD_PTR>(1) << cores) - 1);
    }
    if (mask && mask != process) {
        SetProcessAffinityMask(GetCurrentProcess(), mask);
    }
}

static std::vector<std::wstring> backgroundApps() {
    std::vector<std::wstring> apps;
    std::stringstream list(setting("bg-apps"));
    std::string item;
    while (std::getline(list, item, ',')) {
        auto start = item.find_first_not_of(' ');
        auto end = item.find_last_not_of(' ');
        if (start == std::string::npos) continue;
        apps.push_back(utils::string::utf8ToWide(item.substr(start, end - start + 1)));
    }
    return apps;
}

// Prioridad original de cada proceso cambiado, para devolverla
static std::map<DWORD, DWORD> obsChanged;
static std::map<DWORD, DWORD> bgChanged;

static void changeProcess(DWORD pid, DWORD wanted, std::map<DWORD, DWORD>& changed) {
    HANDLE process = OpenProcess(PROCESS_SET_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return;

    DWORD current = GetPriorityClass(process);
    if (current && current != wanted && SetPriorityClass(process, wanted)) {
        changed.try_emplace(pid, current);
    }
    CloseHandle(process);
}

static void restore(std::map<DWORD, DWORD>& changed) {
    for (auto const& [pid, original] : changed) {
        HANDLE process = OpenProcess(PROCESS_SET_INFORMATION, FALSE, pid);
        if (!process) continue;
        SetPriorityClass(process, original);
        CloseHandle(process);
    }
    changed.clear();
}

static void applyOthers() {
    DWORD obs = toClass(setting("obs-priority"));
    DWORD bg = toClass(setting("bg-priority"));
    if (!obs) restore(obsChanged);
    if (!bg) restore(bgChanged);
    if (!obs && !bg) return;

    auto apps = backgroundApps();
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return;

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL ok = Process32FirstW(snapshot, &entry); ok; ok = Process32NextW(snapshot, &entry)) {
        if (entry.th32ProcessID == GetCurrentProcessId()) continue;

        if (obs && _wcsicmp(entry.szExeFile, L"obs64.exe") == 0) {
            changeProcess(entry.th32ProcessID, obs, obsChanged);
            continue;
        }
        if (!bg) continue;
        for (auto const& app : apps) {
            if (_wcsicmp(entry.szExeFile, app.c_str()) == 0) {
                changeProcess(entry.th32ProcessID, bg, bgChanged);
            }
        }
    }
    CloseHandle(snapshot);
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
    auto path = utils::string::utf8ToWide(setting("obs-path"));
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
    applyCores();
    // Al iniciar solo marca; nunca quita lo que hayas puesto a mano
    if (Mod::get()->getSettingValue<bool>("auto-admin")) setAdmin(gdPath(), true);
    if (Mod::get()->getSettingValue<bool>("obs-admin")) setObsAdmin(true);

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

$on_game(Exiting) {
    restore(obsChanged);
    restore(bgChanged);
}

class $modify(CCScheduler) {
    void update(float dt) {
        CCScheduler::update(dt);
        applyPriority();

        // Lo demas basta revisarlo cada 3 segundos
        static ULONGLONG last = 0;
        ULONGLONG now = GetTickCount64();
        if (now - last >= 3000) {
            last = now;
            applyCores();
            applyOthers();
        }
    }
};
