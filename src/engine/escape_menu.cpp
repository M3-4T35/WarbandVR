// Échap ouvre mbEscapeWindow en campagne, mais directement les options (mbOptionsWindowHelper, commun à
// tous leurs onglets) en bataille personnalisée. frameMove n'est appelé que pour la fenêtre du dessus
// (mbCoreGame::frameMove ne sert qu'elle) : ouvert tant que l'appel revient à chaque image du jeu. Compté en
// images et non en temps : un jeu figé un instant (chargement, capture) refermait le panneau.
#include "engine/escape_menu.h"
#include "render/d3d9_hook.h"
#include "util/log.h"
#include "util/pattern.h"

#include <windows.h>
#include <MinHook.h>

#include <atomic>

#define LOG_ENGINE(...) ::vrlog::Write("[engine]", __VA_ARGS__)

namespace engine {
namespace {

// Début de mbEscapeWindow::frameMove(float), jusqu'au test de son premier bouton
constexpr char kEscapeSig[] = "40 53 48 83 EC 70 48 C7 44 24 20 FE FF FF FF 48 8B D9 48 83 C1 70 E8 ?? ?? ?? ?? "
                              "48 8B 8B ?? ?? ?? ?? 48 8B 01 BA 00 00 01 00 FF 90 ?? ?? ?? ?? 84 C0 74 ?? E8";
// Début de mbOptionsWindowHelper::frameMove(float) : la molette fait défiler la liste des options
constexpr char kOptionsSig[] = "40 53 48 83 EC 30 8B 15 ?? ?? ?? ?? 0F 29 74 24 20 48 8B D9 0F 28 F1 85 D2 74 ?? "
                               "48 8B 01 48 8B 88 ?? ?? ?? ?? 48 85 C9 74 ?? 66 0F 6E CA 0F 5B C9 E8";
constexpr unsigned long long kStaleFrames = 6; // images du jeu sans appel : menu fermé

using FrameMoveFn = void(__fastcall*)(void*, float);
std::atomic<unsigned long long> g_lastFrame{0}; // numéro de l'image du dernier appel, 0 : jamais

template <int N> struct Window {
    static inline FrameMoveFn original = nullptr;
    static inline void* target = nullptr;

    static void __fastcall Hook(void* self, float dt)
    {
        g_lastFrame = render::PresentCount();
        original(self, dt);
    }

    static bool Install(const char* name, const char* signature)
    {
        void* found = pattern::Find(name, signature);
        if (!found)
            return false;
        MH_STATUS st = MH_CreateHook(found, reinterpret_cast<void*>(&Hook), reinterpret_cast<void**>(&original));
        if (st == MH_OK)
            st = MH_EnableHook(found);
        if (st != MH_OK) {
            LOG_ENGINE("ERREUR : detour de %s impossible (%d)", name, static_cast<int>(st));
            return false;
        }
        target = found;
        LOG_ENGINE("%s detourne (panneau des touches des manettes)", name);
        return true;
    }

    static void Remove()
    {
        if (!target)
            return;
        MH_DisableHook(target);
        MH_RemoveHook(target);
        target = nullptr;
    }
};

using EscapeWindow = Window<0>;
using OptionsWindow = Window<1>;

} // namespace

bool InstallEscapeMenuHook()
{
    const MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED)
        return false;
    const bool escape = EscapeWindow::Install("mbEscapeWindow::frameMove", kEscapeSig);
    const bool options = OptionsWindow::Install("mbOptionsWindowHelper::frameMove", kOptionsSig);
    if (!escape || !options)
        LOG_ENGINE("panneau des touches indisponible a cote %s : l'outil de configuration les modifie aussi",
                   escape ? "des options du jeu" : options ? "du menu Echap" : "du menu Echap et des options du jeu");
    return escape || options;
}

void RemoveEscapeMenuHook()
{
    EscapeWindow::Remove();
    OptionsWindow::Remove();
}

bool EscapeMenuOpen()
{
    const unsigned long long last = g_lastFrame;
    return last && render::PresentCount() < last + kStaleFrames;
}

} // namespace engine
