#include <Geode/Geode.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Windows.h>

using namespace geode::prelude;

static void applyPriority() {
    auto choice = Mod::get()->getSettingValue<std::string>("priority");
    DWORD wanted = NORMAL_PRIORITY_CLASS;
    if (choice == "Tiempo real") wanted = REALTIME_PRIORITY_CLASS;
    else if (choice == "Alta") wanted = HIGH_PRIORITY_CLASS;

    if (!SetPriorityClass(GetCurrentProcess(), wanted)) {
        log::warn("SetPriorityClass fallo: {}", GetLastError());
    }
}

$on_mod(Loaded) {
    applyPriority();
    listenForSettingChanges<std::string>("priority", [](std::string) {
        applyPriority();
    });
}

class $modify(MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;

        static bool shown = false;
        auto choice = Mod::get()->getSettingValue<std::string>("priority");
        // Sin permisos de administrador, Windows deja el proceso en Alta
        if (!shown && choice == "Tiempo real" &&
            GetPriorityClass(GetCurrentProcess()) != REALTIME_PRIORITY_CLASS) {
            shown = true;
            Notification::create(
                "Sin admin: no se pudo usar Tiempo real",
                NotificationIcon::Warning
            )->show();
        }
        return true;
    }
};
