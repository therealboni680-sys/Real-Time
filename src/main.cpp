#include <Geode/Geode.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/loader/GameEvent.hpp>
#include <Geode/ui/GeodeUI.hpp>
#include <Geode/ui/ScrollLayer.hpp>
#include <Geode/utils/cocos.hpp>
#include <Geode/utils/string.hpp>
#include <Windows.h>
#include <TlHelp32.h>
#include <string>
#include <sstream>
#include <map>
#include <vector>
#include <set>
#include <atomic>
#include <thread>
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

static std::atomic<DWORD> wantedPriority{0};

static void enforcePriority() {
    DWORD wanted = wantedPriority.load();
    if (wanted && GetPriorityClass(GetCurrentProcess()) != wanted) {
        SetPriorityClass(GetCurrentProcess(), wanted);
    }
}

static void applyPriority() {
    wantedPriority = toClass(setting("priority"));
    enforcePriority();
}

// Sigue funcionando aunque el juego este minimizado o sin foco
static void startWatcher() {
    std::thread([] {
        while (true) {
            enforcePriority();
            Sleep(250);
        }
    }).detach();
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
    std::stringstream list(Mod::get()->getSavedValue<std::string>("bg-apps"));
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

// false solo si se sabe que el proceso NO es administrador
static bool isElevated(DWORD pid) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return true;

    bool elevated = true;
    HANDLE token = nullptr;
    if (OpenProcessToken(process, TOKEN_QUERY, &token)) {
        TOKEN_ELEVATION info{};
        DWORD size = 0;
        if (GetTokenInformation(token, TokenElevation, &info, sizeof(info), &size)) {
            elevated = info.TokenIsElevated != 0;
        }
        CloseHandle(token);
    }
    CloseHandle(process);
    return elevated;
}

static void rememberObs(DWORD pid);

static void applyOthers() {
    DWORD obs = toClass(setting("obs-priority"));
    DWORD bg = toClass(setting("bg-priority"));
    if (!obs) restore(obsChanged);
    if (!bg) restore(bgChanged);

    static bool warned = false;
    auto apps = backgroundApps();
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return;

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL ok = Process32FirstW(snapshot, &entry); ok; ok = Process32NextW(snapshot, &entry)) {
        if (entry.th32ProcessID == GetCurrentProcessId()) continue;

        if (_wcsicmp(entry.szExeFile, L"obs64.exe") == 0) {
            rememberObs(entry.th32ProcessID);
            if (!warned && !isElevated(entry.th32ProcessID)) {
                warned = true;
                Notification::create(
                    "OBS no es administrador: puede que no capture el juego",
                    NotificationIcon::Warning, 5.f
                )->show();
            }
            if (obs) changeProcess(entry.th32ProcessID, obs, obsChanged);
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

static bool fileExists(std::wstring const& path) {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

static std::wstring readRegistry(HKEY root, const wchar_t* key, const wchar_t* value, DWORD view = 0) {
    wchar_t data[MAX_PATH]{};
    DWORD size = sizeof(data);
    if (RegGetValueW(root, key, value, RRF_RT_REG_SZ | view, nullptr, data, &size) != ERROR_SUCCESS) {
        return L"";
    }
    return data;
}

// Busca obs64.exe: instalador, Steam y carpeta por defecto
static std::wstring findObs() {
    const std::wstring exe = L"\\bin\\64bit\\obs64.exe";
    std::vector<std::wstring> folders;

    // Registro de 64 y de 32 bits (RRF_SUBKEY_WOW6464KEY y WOW6432KEY)
    for (DWORD view : { DWORD(0x00010000), DWORD(0x00020000) }) {
        folders.push_back(readRegistry(HKEY_LOCAL_MACHINE, L"SOFTWARE\\OBS Studio", nullptr, view));
    }
    auto steam = readRegistry(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath");
    if (!steam.empty()) folders.push_back(steam + L"\\steamapps\\common\\OBS Studio");
    folders.push_back(L"C:\\Program Files\\obs-studio");

    for (auto& folder : folders) {
        if (folder.empty()) continue;
        for (auto& c : folder) {
            if (c == L'/') c = L'\\';
        }
        if (fileExists(folder + exe)) return folder + exe;
    }
    return L"";
}

// Si OBS esta abierto, su ruta real es la mas fiable
static void rememberObs(DWORD pid) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return;

    wchar_t path[MAX_PATH]{};
    DWORD size = MAX_PATH;
    if (QueryFullProcessImageNameW(process, 0, path, &size)) {
        auto found = utils::string::wideToUtf8(path);
        if (Mod::get()->getSavedValue<std::string>("obs-found") != found) {
            Mod::get()->setSavedValue<std::string>("obs-found", found);
            if (Mod::get()->getSettingValue<bool>("obs-admin")) setAdmin(path, true);
        }
    }
    CloseHandle(process);
}

static void setObsAdmin(bool enabled) {
    auto path = utils::string::utf8ToWide(Mod::get()->getSavedValue<std::string>("obs-found"));
    if (path.empty() || !fileExists(path)) path = findObs();
    if (path.empty()) {
        log::warn("No se encontro OBS; abrelo con el juego abierto para detectarlo");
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

// Programas que tienen una ventana visible
static BOOL CALLBACK collectWindow(HWND window, LPARAM param) {
    if (!IsWindowVisible(window) || GetWindowTextLengthW(window) == 0) return TRUE;

    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (pid == GetCurrentProcessId()) return TRUE;

    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return TRUE;

    wchar_t path[MAX_PATH]{};
    DWORD size = MAX_PATH;
    if (QueryFullProcessImageNameW(process, 0, path, &size)) {
        std::wstring full = path;
        auto name = full.substr(full.find_last_of(L'\\') + 1);
        if (_wcsicmp(name.c_str(), L"explorer.exe") != 0 && _wcsicmp(name.c_str(), L"obs64.exe") != 0) {
            reinterpret_cast<std::set<std::wstring>*>(param)->insert(name);
        }
    }
    CloseHandle(process);
    return TRUE;
}

class AppsPopup : public Popup {
protected:
    std::vector<std::string> m_names;
    std::set<std::string> m_selected;

    bool init() {
        if (!Popup::init(320.f, 260.f)) return false;
        this->setTitle("Apps de fondo");

        std::set<std::wstring> open;
        EnumWindows(collectWindow, reinterpret_cast<LPARAM>(&open));
        // Las ya elegidas salen aunque ahora esten cerradas
        for (auto const& app : backgroundApps()) {
            m_selected.insert(utils::string::wideToUtf8(app));
        }
        std::set<std::string> all = m_selected;
        for (auto const& app : open) all.insert(utils::string::wideToUtf8(app));
        m_names.assign(all.begin(), all.end());

        auto scroll = ScrollLayer::create(CCSize(280.f, 190.f));
        scroll->setPosition({ 20.f, 25.f });

        float row = 30.f;
        float height = row * m_names.size();
        if (height < 190.f) height = 190.f;
        scroll->m_contentLayer->setContentSize({ 280.f, height });

        auto menu = CCMenu::create();
        menu->setPosition({ 0.f, 0.f });
        scroll->m_contentLayer->addChild(menu);

        for (size_t i = 0; i < m_names.size(); i++) {
            float y = height - row * i - row / 2;

            auto toggler = CCMenuItemToggler::createWithStandardSprites(
                this, menu_selector(AppsPopup::onApp), .6f
            );
            toggler->setTag(static_cast<int>(i));
            toggler->toggle(m_selected.count(m_names[i]) > 0);
            toggler->setPosition({ 20.f, y });
            menu->addChild(toggler);

            auto label = CCLabelBMFont::create(m_names[i].c_str(), "bigFont.fnt");
            label->setAnchorPoint({ 0.f, .5f });
            label->setPosition({ 40.f, y });
            label->limitLabelWidth(230.f, .5f, .1f);
            scroll->m_contentLayer->addChild(label);
        }

        m_mainLayer->addChild(scroll);
        scroll->scrollToTop();
        handleTouchPriority(this);
        return true;
    }

    void onApp(CCObject* sender) {
        auto const& name = m_names[static_cast<CCNode*>(sender)->getTag()];
        if (!m_selected.erase(name)) m_selected.insert(name);

        std::string list;
        for (auto const& app : m_selected) {
            if (!list.empty()) list += ", ";
            list += app;
        }
        Mod::get()->setSavedValue<std::string>("bg-apps", list);
        restore(bgChanged);
    }

public:
    static AppsPopup* create() {
        auto popup = new AppsPopup();
        if (popup->init()) {
            popup->autorelease();
            return popup;
        }
        delete popup;
        return nullptr;
    }
};

// F8 abre los ajustes y el segundo F8 los cierra
static void toggleMenu() {
    // No se destruye a proposito, para no fallar al cerrar el juego
    static auto* menu = new Ref<Popup>();

    if (*menu && (*menu)->getParent()) {
        static_cast<CCLayer*>(menu->data())->keyBackClicked();
        return;
    }
    *menu = openSettingsPopup(Mod::get(), false);
    showStatus();
}

$on_mod(Loaded) {
    applyPriority();
    startWatcher();
    applyCores();
    // Al iniciar solo marca; nunca quita lo que hayas puesto a mano
    if (Mod::get()->getSettingValue<bool>("auto-admin")) setAdmin(gdPath(), true);
    if (Mod::get()->getSettingValue<bool>("obs-admin")) setObsAdmin(true);

    listenForSettingChanges<bool>("auto-admin", [](bool value) {
        setAdmin(gdPath(), value);
    });
    listenForSettingChanges<bool>("obs-admin", [](bool value) {
        setObsAdmin(value);
        if (!value) {
            queueInMainThread([] {
                FLAlertLayer::create(
                    "Advertencia",
                    "Si OBS no es administrador, puede que no capture el juego.",
                    "OK"
                )->show();
            });
        }
    });
    ButtonSettingPressedEventV3(Mod::get(), "apps-menu").listen([](std::string_view) {
        if (auto popup = AppsPopup::create()) popup->show();
    }).leak();
    listenForKeybindSettingPresses("menu-key", [](Keybind const&, bool down, bool repeat, double) {
        // Espera entre pulsaciones para que no crashee al spamear F8
        static ULONGLONG last = 0;
        ULONGLONG now = GetTickCount64();
        if (!down || repeat || now - last < 500) return;
        last = now;
        queueInMainThread([] { toggleMenu(); });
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
