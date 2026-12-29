#include "input/test_script.h"
#include "input/dinput_hook.h"
#include "input/pointer.h"
#include "input/sim_hands.h"
#include "render/frame_share.h"
#include "render/game_window.h"
#include "util/config.h"
#include "util/log.h"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#define LOG_TEST(...) ::vrlog::Write("[test]", __VA_ARGS__)

namespace input {
namespace {

std::vector<std::string> g_lines;

// gauche / droite (ou left / right, 0 / 1) ; -1 sinon
int HandNamed(const char* name)
{
    if (!_stricmp(name, "gauche") || !_stricmp(name, "left") || !strcmp(name, "0"))
        return 0;
    if (!_stricmp(name, "droite") || !_stricmp(name, "right") || !strcmp(name, "1"))
        return 1;
    return -1;
}

// Commande d'une manette Touch, par son nom court ; nullptr si inconnue
const char* ControlPath(const char* name)
{
    if (!strcmp(sim::Profile(), "vive_controller")) {
        static const char* const kVive[][2] = {{"trigger", "input/trigger/click"}, {"grip", "input/squeeze/click"},
                                               {"stick", "input/trackpad/click"}, {"menu", "input/menu/click"}};
        for (const auto& n : kVive)
            if (!_stricmp(name, n[0]))
                return n[1];
        return nullptr;
    }
    static const char* const kNames[][2] = {
        {"trigger", "input/trigger/value"}, {"grip", "input/squeeze/value"}, {"stick", "input/thumbstick/click"},
        {"a", "input/a/click"}, {"b", "input/b/click"}, {"x", "input/x/click"}, {"y", "input/y/click"},
        {"menu", "input/menu/click"}};
    for (const auto& n : kNames)
        if (!_stricmp(name, n[0]))
            return n[1];
    return nullptr;
}

void Click(float u, float v)
{
    SetScriptedPointer(true, u, v);
    Sleep(400); // le jeu lit la position, survol du bouton
    SetPointerButton(true, true);
    Sleep(120);
    SetPointerButton(true, false);
    Sleep(200);
}

DWORD WINAPI Run(LPVOID)
{
    LOG_TEST("script d'entrees : %zu lignes", g_lines.size());
    for (const std::string& line : g_lines) {
        char cmd[16]{};
        float a = 0, b = 0;
        char text[200]{};
        if (sscanf_s(line.c_str(), "%15s", cmd, static_cast<unsigned>(sizeof(cmd))) != 1 || cmd[0] == '#')
            continue;
        const char* rest = line.c_str() + line.find(cmd) + strlen(cmd);
        if (!strcmp(cmd, "wait")) {
            Sleep(static_cast<DWORD>(strtoul(rest, nullptr, 0)));
        } else if (!strcmp(cmd, "click") && sscanf_s(rest, "%f %f", &a, &b) == 2) {
            LOG_TEST("click %.3f %.3f", a, b);
            Click(a, b);
        } else if (!strcmp(cmd, "move") && sscanf_s(rest, "%f %f", &a, &b) == 2) {
            SetScriptedPointer(true, a, b);
        } else if (!strcmp(cmd, "key")) {
            char* end = nullptr;
            const int dik = static_cast<int>(strtoul(rest, &end, 0));
            const DWORD ms = end && *end ? static_cast<DWORD>(strtoul(end, nullptr, 0)) : 0;
            LOG_TEST("key 0x%02X", dik);
            HoldScriptKey(dik, true);
            Sleep(ms ? ms : 100);
            HoldScriptKey(dik, false);
        } else if ((!strcmp(cmd, "hand") || !strcmp(cmd, "point") || !strcmp(cmd, "panel")) &&
                   sscanf_s(rest, "%15s %15s", text, 16u, text + 16, 16u) == 2) {
            // hand <main> <yaw> [pitch] [x y z] [ms] | point <main> <u> <v> | hand/point <main> off
            const int hand = HandNamed(text);
            const bool off = !_stricmp(text + 16, "off"), point = cmd[0] == 'p', panel = !strcmp(cmd, "panel");
            if (hand < 0) {
                LOG_TEST("ERREUR : %s %s : main inconnue", cmd, text);
            } else if (off) {
                point ? sim::SetPoint(hand, false) : sim::SetHand(hand, false);
                LOG_TEST("%s %s off", cmd, text);
            } else if (point) {
                sscanf_s(rest, "%*15s %f %f", &a, &b);
                SetScriptedPointer(false, 0, 0); // la manette pointe elle-même
                sim::SetPoint(hand, true, a, b, panel);
                LOG_TEST("%s %s %.3f %.3f", cmd, text, a, b);
            } else {
                sim::HandTest t = sim::DefaultHand(hand);
                unsigned ms = 0;
                sscanf_s(rest, "%*15s %f %f %f %f %f %u", &t.yaw, &t.pitch, &t.x, &t.y, &t.z, &ms);
                sim::SetHand(hand, true, t, ms);
                LOG_TEST("hand %s %.0f %.0f (%.2f %.2f %.2f) %u ms", text, t.yaw, t.pitch, t.x, t.y, t.z, ms);
                Sleep(ms);
            }
        } else if (!strcmp(cmd, "stick") && sscanf_s(rest, "%15s %f %f", text, 16u, &a, &b) == 3 && HandNamed(text) >= 0) {
            // stick <main> <x> <y> [ms] : remis au centre après ms ; 0 = tenu
            const int hand = HandNamed(text);
            unsigned ms = 0;
            sscanf_s(rest, "%*15s %*f %*f %u", &ms);
            LOG_TEST("stick %s %.1f %.1f %u", text, a, b, ms);
            const bool pad = !strcmp(sim::Profile(), "vive_controller");
            const char* const px = pad ? "input/trackpad/x" : "input/thumbstick/x";
            const char* const py = pad ? "input/trackpad/y" : "input/thumbstick/y";
            sim::SetControl(hand, px, a);
            sim::SetControl(hand, py, b);
            if (ms) {
                Sleep(ms);
                sim::SetControl(hand, px, 0);
                sim::SetControl(hand, py, 0);
                Sleep(150);
            }
        } else if (!strcmp(cmd, "profile") && sscanf_s(rest, "%15s", text, 16u) == 1) {
            sim::SetProfile(text); // touch | vive (associations de ce profil)
            LOG_TEST("profile %s : %s", text, sim::Profile());
        } else if ((!strcmp(cmd, "press") || !strcmp(cmd, "down") || !strcmp(cmd, "up")) &&
                   sscanf_s(rest, "%15s %15s", text, 16u, text + 16, 16u) == 2 && HandNamed(text) >= 0 &&
                   ControlPath(text + 16)) {
            // press <main> <commande> [ms] | down / up <main> <commande>
            const int hand = HandNamed(text);
            const char* path = ControlPath(text + 16);
            unsigned ms = 0;
            sscanf_s(rest, "%*15s %*15s %u", &ms);
            LOG_TEST("%s %s %s %u", cmd, text, text + 16, ms);
            sim::SetControl(hand, path, cmd[0] == 'u' ? 0.0f : 1.0f);
            if (cmd[0] == 'p') {
                Sleep(ms ? ms : 120);
                sim::SetControl(hand, path, 0);
                Sleep(150);
            }
        } else if ((!strcmp(cmd, "trigger") || !strcmp(cmd, "grip")) &&
                   sscanf_s(rest, "%15s", text, 16u) == 1 && HandNamed(text) >= 0) {
            // trigger|grip <main> [ms] : raccourci de press
            const int hand = HandNamed(text);
            unsigned ms = 0;
            sscanf_s(rest, "%*15s %u", &ms);
            LOG_TEST("%s %s %u", cmd, text, ms ? ms : 120);
            sim::SetControl(hand, ControlPath(cmd), 1);
            Sleep(ms ? ms : 120);
            sim::SetControl(hand, ControlPath(cmd), 0);
            Sleep(150);
        } else if (!strcmp(cmd, "held") || !strcmp(cmd, "released")) {
            // held : touches et boutons injectés tenus ; released : il ne doit en rester aucun
            size_t queued = 0;
            const std::string keys = InjectedHeld(queued);
            LOG_TEST("%stenus : %s(%zu en attente)", cmd[0] == 'r' && !keys.empty() ? "ERREUR : encore " : "",
                     keys.empty() ? "rien " : keys.c_str(), queued);
        } else if (!strcmp(cmd, "head")) {
            float roll = 0, pitch = 0, yaw = 0;
            sscanf_s(rest, "%f %f %f", &roll, &pitch, &yaw);
            sim::SetHead(roll, pitch, yaw);
            LOG_TEST("head %.0f %.0f %.0f", roll, pitch, yaw);
        } else if (!strcmp(cmd, "sweep")) {
            float amplitude = 0, period = 0;
            sscanf_s(rest, "%f %f", &amplitude, &period);
            sim::SetSweep(amplitude, period);
            LOG_TEST("sweep %.0f %.0f", amplitude, period);
        } else if (!strcmp(cmd, "griptilt") && sscanf_s(rest, "%f", &a) == 1) {
            sim::SetGripTilt(a);
            LOG_TEST("griptilt %.0f", a);
        } else if (!strcmp(cmd, "cant") && sscanf_s(rest, "%f", &a) == 1) {
            sim::SetCant(a);
            LOG_TEST("cant %.0f", a);
        } else if (!strcmp(cmd, "set") && sscanf_s(rest, "%79s %f", text, 80u, &a) == 2) {
            bool found = false;
            for (int i = 0; i < config::kCount && !found; ++i) {
                const config::Definition& def = config::Def(static_cast<config::Id>(i));
                if (def.kind != config::Kind::Text && std::string(def.section) + "." + def.key == text) {
                    config::Set(static_cast<config::Id>(i), a);
                    found = true;
                }
            }
            LOG_TEST(found ? "set %s %g" : "ERREUR : set %s %g : reglage inconnu", text, a);
        } else if (!strcmp(cmd, "view") && sscanf_s(rest, "%60s", text, 61u) == 1) {
            Sleep(1500); // pose et réglages appliqués jusqu'à l'affichage
            const sim::HeadTest h = sim::Head();
            LOG_TEST("vue %s tete %.1f %.1f %.1f ecrans %.1f roulis %d", text, h.roll, h.pitch, h.yaw, h.cant,
                     config::GetInt(config::Id::RollMode));
            Sleep(2500); // capture par tools\vr_view
        } else if (!strcmp(cmd, "text") && sscanf_s(rest, " %199[^\r\n]", text, static_cast<unsigned>(sizeof(text))) == 1) {
            // Comme le clavier virtuel : WM_CHAR à la fenêtre du jeu (zone de saisie déjà choisie)
            for (const char* c = text; *c; ++c) {
                PostMessageA(render::GameWindow(), WM_CHAR, static_cast<unsigned char>(*c), 1);
                Sleep(60);
            }
            PostMessageA(render::GameWindow(), WM_CHAR, '\r', 1); // valide la saisie
            LOG_TEST("text %s", text);
        } else if (!strcmp(cmd, "shot")) {
            render::RequestDump();
            Sleep(500);
        } else if (!strcmp(cmd, "log") && sscanf_s(rest, " %199[^\r\n]", text, static_cast<unsigned>(sizeof(text))) == 1) {
            LOG_TEST("%s", text);
        } else {
            LOG_TEST("ERREUR : ligne ignoree : %s", line.c_str());
        }
    }
    SetScriptedPointer(false, 0, 0);
    sim::Reset();
    LOG_TEST("script d'entrees termine");
    return 0;
}

} // namespace

void StartTestScript()
{
    // Chemin donné par l'essai (tools\smoke_test.ps1 -Script) aux seuls processus qu'il lance : un
    // fichier déposé à côté de la DLL se rejouait aussi en jeu normal après un essai interrompu
    char path[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableA("WARBANDVR_TEST_SCRIPT", path, MAX_PATH);
    if (!n || n >= MAX_PATH)
        return;
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") || !f) {
        LOG_TEST("ERREUR : script d'entrees %s illisible", path);
        return;
    }
    LOG_TEST("script d'entrees : %s", path);
    char buf[256];
    while (fgets(buf, sizeof(buf), f))
        g_lines.emplace_back(buf);
    fclose(f);
    if (HANDLE t = CreateThread(nullptr, 0, Run, nullptr, 0, nullptr))
        CloseHandle(t);
}

} // namespace input
