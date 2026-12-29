// Tests hors jeu de la logique pure de WarbandVR (sans casque ni jeu) : réglages et filtre de
// pointeurs. Lancés par ctest ; code de sortie = nombre de vérifications échouées.
#include "engine/gun_grip.h"
#include "util/bindings.h"
#include "util/config.h"
#include "util/pointer_filter.h"
#include "xr/eye_order.h"
#include "xr/mapping_view.h"
#include "xr/pacing.h"

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failed = 0;
int g_checked = 0;

void Check(bool ok, const char* what, const char* file, int line)
{
    ++g_checked;
    if (!ok) {
        ++g_failed;
        std::printf("ECHEC %s:%d : %s\n", file, line, what);
    }
}
#define CHECK(x) Check((x), #x, __FILE__, __LINE__)

using config::Id;

std::string TempFile(const char* name)
{
    char dir[MAX_PATH]{};
    GetTempPathA(MAX_PATH, dir);
    return std::string(dir) + "warbandvr_test_" + std::to_string(GetCurrentProcessId()) + "_" + name;
}

// La table des réglages et l'enum Id sont rangées dans le même ordre : un décalage fait lire à un
// réglage la valeur d'un autre (déjà arrivé : game_fps_limit lisait openxr_runtime).
void TestConfigTable()
{
    const struct {
        Id id;
        const char* key;
    } expected[] = {
        {Id::GameDir, "game_dir"},
        {Id::OpenXRRuntime, "openxr_runtime"},
        {Id::RollMode, "head_roll"},
        {Id::RenderScale, "render_scale"},
        {Id::GameFpsLimit, "game_fps_limit"},
        {Id::RefreshRate, "refresh_rate"},
        {Id::MapUiScale, "map_ui_scale"},
        {Id::MapUiFollow, "map_ui_follow"},
        {Id::TurnSpeed, "turn_speed"},
        {Id::AimSource, "aim_source"},
        {Id::Gestures, "gestures"},
        {Id::AlwaysActive, "always_active_weapon"},
        {Id::ShieldAlwaysActive, "always_active_shield"},
        {Id::BowMaxPrecision, "bow_max_precision"},
        {Id::Haptics, "haptics"},
        {Id::GunAlign, "gun_align"},
        {Id::GunPitch, "gun_pitch"},
        {Id::GunYaw, "gun_yaw"},
        {Id::GunBarrelPitch, "gun_barrel_pitch"},
        {Id::GunBarrelYaw, "gun_barrel_yaw"},
        {Id::AimGain, "aim_gain"},
        {Id::TrueStereo, "true_stereo"},
        {Id::ScreenInHandsLayer, "screen_in_hands_layer"},
        {Id::DebugCapture, "debug_capture"},
        {Id::HeadPredictionMs, "head_prediction_ms"},
        {Id::LightGpuSync, "light_gpu_sync"},
        {Id::CopyWaitYield, "copy_wait_yield"},
        {Id::MouseTurning, "mouse_turning"},
        {Id::MouseTurnSpeed, "mouse_turn_speed"},
    };
    for (const auto& e : expected) {
        const bool same = std::strcmp(config::Def(e.id).key, e.key) == 0;
        if (!same)
            std::printf("  reglage %d : cle \"%s\", attendue \"%s\"\n", static_cast<int>(e.id), config::Def(e.id).key,
                        e.key);
        CHECK(same);
    }

    std::set<std::string> keys;
    for (int i = 0; i < config::kCount; ++i) {
        const Id id = static_cast<Id>(i);
        const config::Definition& d = config::Def(id);
        CHECK(d.section && d.key && d.label.en && d.label.fr && d.help.en && d.help.fr);
        CHECK(keys.insert(std::string(d.section) + "." + d.key).second); // clé unique
        if (d.kind == config::Kind::Text)
            continue;
        const bool inRange = d.minValue <= d.defaultValue && d.defaultValue <= d.maxValue;
        if (!inRange)
            std::printf("  %s : defaut %g hors de [%g, %g]\n", d.key, d.defaultValue, d.minValue, d.maxValue);
        CHECK(inRange);
        if (d.kind == config::Kind::Choice)
            CHECK(d.choices.en && d.choices.fr && std::strchr(d.choices.en, '|'));
    }
}

void TestConfigValues()
{
    config::ResetDefaults();
    for (int i = 0; i < config::kCount; ++i) {
        const Id id = static_cast<Id>(i);
        if (config::Def(id).kind != config::Kind::Text)
            CHECK(config::Get(id) == config::Def(id).defaultValue);
    }
    // Bornes
    const config::Definition& scale = config::Def(Id::RenderScale);
    config::Set(Id::RenderScale, scale.maxValue + 100.0f);
    CHECK(config::Get(Id::RenderScale) == scale.maxValue);
    config::Set(Id::RenderScale, scale.minValue - 100.0f);
    CHECK(config::Get(Id::RenderScale) == scale.minValue);

    // Enregistrement puis relecture : mêmes valeurs
    config::ResetDefaults();
    config::Set(Id::RenderScale, 0.85f);
    config::Set(Id::TrueStereo, 0.0f);
    config::Set(Id::HeadPredictionMs, 10.0f);
    config::Set(Id::MouseTurning, 1.0f);
    config::SetText(Id::Module, "Native");
    const std::string path = TempFile("settings.ini");
    CHECK(config::Save(path));
    config::ResetDefaults();
    config::SetText(Id::Module, "");
    CHECK(config::Load(path));
    CHECK(config::Get(Id::RenderScale) == 0.85f);
    CHECK(!config::GetBool(Id::TrueStereo));
    CHECK(config::Get(Id::HeadPredictionMs) == 10.0f);
    CHECK(config::GetBool(Id::MouseTurning));
    CHECK(config::GetText(Id::Module) == "Native");
    CHECK(config::Get(Id::TurnSpeed) == config::Def(Id::TurnSpeed).defaultValue);

    // Valeur hors bornes dans le fichier : ramenée dans les bornes ; clé absente : valeur par défaut
    WritePrivateProfileStringA("Display", "render_scale", "99", path.c_str());
    WritePrivateProfileStringA("Advanced", "head_prediction_ms", nullptr, path.c_str());
    config::Load(path);
    CHECK(config::Get(Id::RenderScale) == scale.maxValue);
    CHECK(config::Get(Id::HeadPredictionMs) == config::Def(Id::HeadPredictionMs).defaultValue);
    DeleteFileA(path.c_str());
}

void TestPresets()
{
    CHECK(config::BuiltinPresetCount() >= 2);
    // Les réglages de lancement sont propres à la machine : hors préréglages
    CHECK(!config::InPreset(Id::GameDir));
    CHECK(!config::InPreset(Id::OpenXRRuntime));
    CHECK(config::InPreset(Id::RenderScale));

    // PCVR = valeurs par défaut
    config::Set(Id::RenderScale, 0.5f);
    config::Set(Id::OpenXRRuntime, 1.0f);
    config::ApplyBuiltinPreset(0);
    CHECK(config::Get(Id::RenderScale) == config::Def(Id::RenderScale).defaultValue);
    CHECK(config::Get(Id::OpenXRRuntime) == 1.0f); // lancement : inchangé
    CHECK(!config::GetBool(Id::LightGpuSync));

    // Steam Frame autonome
    config::ApplyBuiltinPreset(1);
    CHECK(config::Get(Id::RenderScale) == 0.85f);
    CHECK(config::GetBool(Id::TrueStereo));
    CHECK(config::GetBool(Id::LightGpuSync));
    CHECK(config::GetBool(Id::CopyWaitYield));
    CHECK(config::Get(Id::HeadPredictionMs) == 10.0f);
    CHECK(!config::GetBool(Id::MouseTurning)); // saccades sur le Frame : jamais dans ce préréglage

    // Préréglage de l'utilisateur : enregistré, relu ; un réglage absent reprend sa valeur par défaut
    config::ResetDefaults();
    config::Set(Id::SnapAngle, 45.0f);
    const std::string path = TempFile("preset.ini");
    CHECK(config::SavePreset(path));
    config::Set(Id::SnapAngle, 15.0f);
    config::Set(Id::RenderScale, 0.6f);
    CHECK(config::LoadPreset(path));
    CHECK(config::Get(Id::SnapAngle) == 45.0f);
    CHECK(config::Get(Id::RenderScale) == config::Def(Id::RenderScale).defaultValue);
    DeleteFileA(path.c_str());
    config::ResetDefaults();
}

void TestPointerFilter()
{
    static util::PointerFilter filter;
    std::vector<std::vector<char>> blocks(600, std::vector<char>(0x9200)); // taille proche d'un squelette
    // Jamais de faux négatif
    for (size_t i = 0; i < 300; ++i)
        filter.Add(blocks[i].data());
    for (size_t i = 0; i < 300; ++i)
        CHECK(filter.MayContain(blocks[i].data()));
    // Peu de faux positifs : le filtre doit écarter la plupart des pointeurs absents
    int falsePositives = 0;
    for (size_t i = 300; i < 600; ++i)
        falsePositives += filter.MayContain(blocks[i].data());
    std::printf("  filtre : %d faux positifs sur 300 (300 pointeurs ajoutes)\n", falsePositives);
    CHECK(falsePositives < 60);
    filter.Clear();
    for (size_t i = 0; i < 300; ++i)
        CHECK(!filter.MayContain(blocks[i].data()));

    // Cas du jeu : une vingtaine de squelettes proches, des centaines de lointains
    for (size_t i = 0; i < 20; ++i)
        filter.Add(blocks[i].data());
    falsePositives = 0;
    for (size_t i = 20; i < 600; ++i)
        falsePositives += filter.MayContain(blocks[i].data());
    std::printf("  filtre : %d faux positifs sur 580 (20 pointeurs ajoutes)\n", falsePositives);
    CHECK(falsePositives < 12);
    filter.Clear();

    // Ajouts simultanés depuis plusieurs threads : aucun perdu
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
        threads.emplace_back([&, t] {
            for (size_t i = t; i < 400; i += 4)
                filter.Add(blocks[i].data());
        });
    for (auto& th : threads)
        th.join();
    for (size_t i = 0; i < 400; ++i)
        CHECK(filter.MayContain(blocks[i].data()));
}

// Ordre des yeux (xr/eye_order) sur des images synthétiques : texture aléatoire vue de loin en haut
// (même direction pour les deux yeux) et de près en bas (écart angulaire entre les yeux)
namespace eo = xr::eyeorder;

// Texture lisse dans l'espace des tangentes : valeurs aléatoires sur une grille, interpolées
float Texture(float t, float s)
{
    constexpr float kCell = 0.02f;
    const float gx = t / kCell + 1000.0f, gy = s / kCell + 1000.0f;
    const int ix = static_cast<int>(gx), iy = static_cast<int>(gy);
    const float fx = gx - ix, fy = gy - iy;
    const auto lattice = [](int x, int y) {
        unsigned h = static_cast<unsigned>(x) * 73856093u ^ static_cast<unsigned>(y) * 19349663u;
        h ^= h >> 13;
        h *= 0x5bd1e995u;
        h ^= h >> 15;
        return static_cast<float>(h & 255u);
    };
    const float top = lattice(ix, iy) * (1 - fx) + lattice(ix + 1, iy) * fx;
    const float bottom = lattice(ix, iy + 1) * (1 - fx) + lattice(ix + 1, iy + 1) * fx;
    return top * (1 - fy) + bottom * fy;
}

// Image d'un œil (eye : -1 gauche, +1 droit) rendue avec la vue v (champ de vue et orientation dans
// le repère de la tête, où la scène est définie) ; disparity : écart angulaire (tangentes) des points
// proches entre les deux yeux, 0 = scène plate ; period : proche fait de barres verticales de cette
// période (tangentes, texture répétitive), 0 = texture aléatoire
eo::Image RenderEye(const eo::View& v, int eye, float disparity, float turn = 0.0f, float period = 0.0f,
                    int w = 400, int h = 440)
{
    eo::Image img;
    img.width = w;
    img.height = h;
    img.luma.resize(size_t(w) * h);
    const float tl = std::tan(v.angleLeft), tr = std::tan(v.angleRight);
    const float tu = std::tan(v.angleUp), td = std::tan(v.angleDown);
    // Œil -> tête : matrice de l'orientation de la vue
    const float qx = v.qx, qy = v.qy, qz = v.qz, qw = v.qw;
    const float r00 = 1 - 2 * (qy * qy + qz * qz), r01 = 2 * (qx * qy - qz * qw), r02 = 2 * (qx * qz + qy * qw);
    const float r10 = 2 * (qx * qy + qz * qw), r11 = 1 - 2 * (qx * qx + qz * qz), r12 = 2 * (qy * qz - qx * qw);
    const float r20 = 2 * (qx * qz - qy * qw), r21 = 2 * (qy * qz + qx * qw), r22 = 1 - 2 * (qx * qx + qy * qy);
    for (int y = 0; y < h; ++y) {
        const float se = tu - (y + 0.5f) / h * (tu - td);
        for (int x = 0; x < w; ++x) {
            const float te = tl + (x + 0.5f) / w * (tr - tl);
            const float dx = r00 * te + r01 * se - r02, dy = r10 * te + r11 * se - r12, dz = r20 * te + r21 * se - r22;
            float& out = img.luma[size_t(y) * w + x];
            if (dz > -1e-4f) {
                out = 0;
                continue;
            }
            const float t = dx / -dz, s = dy / -dz; // tangentes dans le repère de la tête
            // Un point proche vu dans la direction t_c depuis le centre de la tête apparaît en
            // t_c + d/2 pour l'œil gauche et t_c - d/2 pour le droit
            // (turn : caméra tournée entre les deux images, tout décalé)
            const float shift = (s < 0 ? eye * disparity * 0.5f : 0.0f) + turn;
            if (period > 0 && s < 0)
                out = 128.0f + 100.0f * std::sin(6.2831853f * (t + shift) / period);
            else
                out = Texture(t + shift, s);
        }
    }
    return img;
}

// Vue tournée de deg degrés autour de l'axe vertical (positif : vers la gauche)
eo::View Yawed(eo::View v, float deg)
{
    const float half = deg * 3.14159265f / 360.0f;
    v.qx = 0, v.qy = std::sin(half), v.qz = 0, v.qw = std::cos(half);
    return v;
}

eo::View Fov(float left, float right, float up, float down)
{
    constexpr float k = 3.14159265f / 180.0f;
    eo::View v;
    v.angleLeft = left * k, v.angleRight = right * k, v.angleUp = up * k, v.angleDown = down * k;
    return v;
}

void TestEyeOrder()
{
    const auto run = [](const char* what, const eo::View& vl, const eo::View& vr, float disparity,
                        float turn = 0.0f, float period = 0.0f) {
        const eo::Image left = RenderEye(vl, -1, disparity, 0.0f, period);
        const eo::Image right = RenderEye(vr, +1, disparity, turn, period);
        const eo::Result ok = eo::Analyze(left, right, vl, vr);
        const eo::Result swapped = eo::Analyze(right, left, vl, vr);
        std::printf("  yeux %s : a leur place %d/%d/%d (+/-/apparies) %d/%d/%d echangees ; "
                    "echangees %d/%d/%d %d/%d/%d\n",
                    what, ok.asLabelled.positive, ok.asLabelled.negative, ok.asLabelled.matched,
                    ok.exchanged.positive, ok.exchanged.negative, ok.exchanged.matched,
                    swapped.asLabelled.positive, swapped.asLabelled.negative, swapped.asLabelled.matched,
                    swapped.exchanged.positive, swapped.exchanged.negative, swapped.exchanged.matched);
        return std::pair{ok.verdict, swapped.verdict};
    };
    // Champ de vue symétrique (casque simulé), puis asymétrique en miroir (proche du Quest 2)
    const auto [symOk, symSwapped] = run("symetriques", Fov(-45, 45, 45, -45), Fov(-45, 45, 45, -45), 0.03f);
    CHECK(symOk == eo::Verdict::Correct);
    CHECK(symSwapped == eo::Verdict::Swapped);
    const auto [asymOk, asymSwapped] = run("asymetriques", Fov(-52, 44, 48, -52), Fov(-44, 52, 48, -52), 0.03f);
    CHECK(asymOk == eo::Verdict::Correct);
    CHECK(asymSwapped == eo::Verdict::Swapped);
    // Écrans inclinés (type Pimax) : chaque œil tourné de 10 degrés vers l'extérieur, champ de vue
    // asymétrique dans son propre repère (vues non parallèles : rectification par les orientations)
    const auto [cantOk, cantSwapped] =
        run("inclines", Yawed(Fov(-50, 40, 45, -45), 10), Yawed(Fov(-40, 50, 45, -45), -10), 0.03f);
    CHECK(cantOk == eo::Verdict::Correct);
    CHECK(cantSwapped == eo::Verdict::Swapped);
    // Barrière proche (barres verticales répétées) dont la vraie disparité (28 px rectifiés) dépasse la
    // recherche (24) : seul un alias (-16 px, une période de 44 px plus loin) y tombe. Il ne doit pas
    // passer pour un appariement net (fausse alerte « yeux inversés » sinon). Champ de vue symétrique :
    // 177,8 px rectifiés par unité de tangente.
    const auto [fenceOk, fenceSwapped] = run("barriere proche", Fov(-45, 45, 45, -45), Fov(-45, 45, 45, -45),
                                             28.0f / 177.78f, 0.0f, 44.0f / 177.78f);
    CHECK(fenceOk != eo::Verdict::Swapped);
    CHECK(fenceSwapped != eo::Verdict::Correct);
    // Sans relief (mêmes images) : rien à conclure
    const auto [flat, flatSwapped] = run("sans relief", Fov(-45, 45, 45, -45), Fov(-45, 45, 45, -45), 0.0f);
    CHECK(flat == eo::Verdict::Undetermined);
    CHECK(flatSwapped == eo::Verdict::Undetermined);
    // Caméra tournée entre les deux images (rendu alterné en tournant) : lointain non recalé, rien à
    // conclure, dans un sens comme dans l'autre (autre sens : proche recalé, lointain décalé, ce qui
    // ressemble à une paire inversée sauf que le bas de l'image serait plus lointain que le haut)
    const auto [turned, turnedSwapped] =
        run("camera tournee", Fov(-45, 45, 45, -45), Fov(-45, 45, 45, -45), 0.03f, 0.03f);
    CHECK(turned == eo::Verdict::Undetermined);
    CHECK(turnedSwapped == eo::Verdict::Undetermined);
    const auto [turnedBack, turnedBackSwapped] =
        run("camera tournee (autre sens)", Fov(-45, 45, 45, -45), Fov(-45, 45, 45, -45), 0.03f, -0.03f);
    CHECK(turnedBack == eo::Verdict::Undetermined);
    CHECK(turnedBackSwapped == eo::Verdict::Undetermined);
    // Sans texture : rien à conclure
    eo::Image blank;
    blank.width = 400;
    blank.height = 440;
    blank.luma.assign(size_t(400) * 440, 128.0f);
    CHECK(eo::Analyze(blank, blank, Fov(-45, 45, 45, -45), Fov(-45, 45, 45, -45)).verdict ==
          eo::Verdict::Undetermined);
}

// --- Touches des manettes -----------------------------------------------------------------
using bindings::Control;
using bindings::Family;
using bindings::Function;
using bindings::Layer;

Function At(const Function (&list)[bindings::kControls], Control c)
{
    return list[static_cast<int>(c)];
}

void TestBindingDefaults()
{
    bindings::ResetAll();
    // Commandes d'avant les touches modifiables, manette par manette
    const bindings::Map t = bindings::Effective(Family::Touch);
    CHECK(At(t.press, Control::LeftTrigger) == Function::Block && At(t.press, Control::LeftGrip) == Function::Use);
    CHECK(At(t.press, Control::LeftStick) == Function::Orders && At(t.press, Control::LeftSecondary) == Function::Tab);
    CHECK(At(t.press, Control::LeftPrimary) == Function::Escape && At(t.hold, Control::LeftPrimary) == Function::AimSource);
    CHECK(At(t.press, Control::RightTrigger) == Function::MainHand && At(t.press, Control::RightGrip) == Function::Attack);
    CHECK(At(t.press, Control::RightStick) == Function::Kick && At(t.hold, Control::RightStick) == Function::View);
    CHECK(At(t.press, Control::RightPrimary) == Function::NextWeapon && At(t.hold, Control::RightPrimary) == Function::WeaponMode);
    CHECK(At(t.press, Control::RightSecondary) == Function::Shield && At(t.press, Control::RightStickUp) == Function::Jump);
    CHECK(At(t.menu, Control::LeftPrimary) == Function::Escape && At(t.menu, Control::RightSecondary) == Function::RightClick);
    CHECK(At(t.menu, Control::LeftGrip) == Function::Ctrl && !t.escapeForced);
    for (Family f : {Family::Vive, Family::Wmr}) {
        const bindings::Map m = bindings::Effective(f);
        CHECK(At(m.press, Control::LeftStick) == Function::Orders && At(m.hold, Control::LeftStick) == Function::AimSource);
        CHECK(At(m.menu, Control::RightGrip) == Function::RightClick && !m.escapeForced);
        CHECK(At(m.press, Control::RightSecondary) == Function::None && At(m.press, Control::LeftPrimary) == Function::None);
    }
    CHECK(At(bindings::Effective(Family::Wmr).press, Control::LeftSecondary) == Function::Tab);
    CHECK(At(bindings::Effective(Family::Vive).press, Control::LeftSecondary) == Function::None);

    // Chaque commande a un nom dans les deux langues, et une clé de fichier unique
    std::set<std::string> keys;
    for (int i = 0; i < bindings::kFunctions; ++i) {
        const auto f = static_cast<Function>(i);
        CHECK(*bindings::FunctionName(f, config::Lang::English) && *bindings::FunctionName(f, config::Lang::French));
        CHECK(keys.insert(bindings::FunctionKey(f)).second);
        CHECK(bindings::Allowed(f, Layer::Press) || bindings::Allowed(f, Layer::Menu));
    }
    for (int i = 0; i < static_cast<int>(bindings::Slots().size()); ++i)
        for (Family f : {Family::Touch, Family::Index, Family::Vive, Family::Wmr, Family::Simple})
            CHECK(bindings::Allowed(bindings::DefaultOf(f, i), bindings::Slots()[i].layer));
}

void TestBindingRules()
{
    bindings::ResetAll();
    // Une commande tenue annule l'appui long du même bouton
    bindings::Set(bindings::SlotIndex(Layer::Press, Control::RightPrimary), Function::Block);
    CHECK(At(bindings::Effective(Family::Touch).hold, Control::RightPrimary) == Function::None);
    // Pas de parade en appui long, pas de clic droit en combat : refusé (défaut)
    bindings::Set(bindings::SlotIndex(Layer::Hold, Control::RightPrimary), Function::Block);
    CHECK(bindings::Get(bindings::SlotIndex(Layer::Hold, Control::RightPrimary)) == Function::Default);
    bindings::Set(bindings::SlotIndex(Layer::Press, Control::LeftGrip), Function::RightClick);
    CHECK(bindings::Get(bindings::SlotIndex(Layer::Press, Control::LeftGrip)) == Function::Default);
    // Échap retiré partout (fichier modifié à la main) : rendu à X
    bindings::Set(bindings::SlotIndex(Layer::Press, Control::LeftPrimary), Function::Jump);
    bindings::Map m = bindings::Effective(Family::Touch);
    CHECK(m.escapeForced && At(m.press, Control::LeftPrimary) == Function::Escape);
    // Échap sur un autre bouton : X est libre
    bindings::Set(bindings::SlotIndex(Layer::Hold, Control::LeftSecondary), Function::Escape);
    m = bindings::Effective(Family::Touch);
    CHECK(!m.escapeForced && At(m.press, Control::LeftPrimary) == Function::Jump);
    bindings::ResetAll();
}

void TestBindingFiles()
{
    bindings::ResetAll();
    const std::string ini = TempFile("touches.ini"), shared = TempFile("partage.ini"), other = TempFile("autre.ini");
    const int y = bindings::SlotIndex(Layer::Press, Control::LeftSecondary);
    const int grip = bindings::SlotIndex(Layer::Menu, Control::LeftGrip);
    CHECK(config::Save(ini));
    bindings::Set(y, Function::Crouch);
    bindings::Set(grip, Function::Inventory);
    CHECK(bindings::SaveChoices(ini) && bindings::Export(shared));
    bindings::ResetAll();
    CHECK(config::Load(ini)); // relu par la DLL et le lanceur
    CHECK(bindings::Get(y) == Function::Crouch && bindings::Get(grip) == Function::Inventory);
    CHECK(config::Save(ini)); // réécrit par le lanceur : gardé
    bindings::ResetAll();
    CHECK(config::Load(ini) && bindings::Get(y) == Function::Crouch);
    // Un préréglage ne touche pas aux boutons
    CHECK(config::SavePreset(other));
    bindings::Set(y, Function::Zoom);
    CHECK(config::LoadPreset(other) && bindings::Get(y) == Function::Zoom);
    config::ApplyBuiltinPreset(1);
    CHECK(bindings::Get(y) == Function::Zoom);
    // Import : un fichier sans touches est refusé sans rien changer
    CHECK(!bindings::Import(other) && bindings::Get(y) == Function::Zoom);
    CHECK(!bindings::Import(TempFile("absent.ini")));
    CHECK(bindings::Import(shared) && bindings::Get(y) == Function::Crouch && bindings::Get(grip) == Function::Inventory);
    // Nom inconnu (version plus récente) : défaut
    WritePrivateProfileStringA("Buttons", "left_secondary", "danser", shared.c_str());
    CHECK(bindings::Import(shared) && bindings::Get(y) == Function::Default && bindings::Get(grip) == Function::Inventory);
    for (const std::string& f : {ini, shared, other})
        DeleteFileA(f.c_str());
    bindings::ResetAll();
    config::ResetDefaults();
}

void TestButtonMachine()
{
    bindings::ResetAll();
    const bindings::Map m = bindings::Effective(Family::Touch);
    bindings::ButtonMachine machine;
    bool down[bindings::kControls]{};
    unsigned long long now = 1000;
    const auto step = [&](unsigned ms) {
        now += ms;
        machine.Update(down, m.press, m.hold, now);
    };
    const auto set = [&](Control c, bool on) { down[static_cast<int>(c)] = on; };
    step(0);
    // X court : Échap au relâchement seulement ; tenu 1 s : réticule, sans Échap
    set(Control::LeftPrimary, true), step(10);
    CHECK(!machine.Tapped(Function::Escape));
    set(Control::LeftPrimary, false), step(200);
    CHECK(machine.Tapped(Function::Escape));
    step(10);
    CHECK(!machine.Tapped(Function::Escape));
    set(Control::LeftPrimary, true), step(10), step(900);
    CHECK(!machine.Tapped(Function::AimSource));
    step(100);
    CHECK(machine.Tapped(Function::AimSource));
    step(100);
    CHECK(!machine.Tapped(Function::AimSource));
    set(Control::LeftPrimary, false), step(10);
    CHECK(!machine.Tapped(Function::Escape));
    // Parade : dès l'appui et tant que la gâchette est tenue
    set(Control::LeftTrigger, true), step(10);
    CHECK(machine.Held(Function::Block) && !machine.Tapped(Function::Block));
    step(3000);
    CHECK(machine.Held(Function::Block));
    set(Control::LeftTrigger, false), step(10);
    CHECK(!machine.Held(Function::Block));
    // Bouclier : une fois, à l'appui. Utiliser : touche tenue, pas tapée en plus
    set(Control::RightSecondary, true), set(Control::LeftGrip, true), step(10);
    CHECK(machine.Tapped(Function::Shield) && machine.Held(Function::Use) && !machine.Tapped(Function::Use));
    step(10);
    CHECK(!machine.Tapped(Function::Shield));
    set(Control::RightSecondary, false), set(Control::LeftGrip, false), step(10);
    // Menu radial : X pris pour « retour », même tenu ; Échap n'est pas donné
    machine.Capture(Control::LeftPrimary);
    set(Control::LeftPrimary, true), step(10);
    CHECK(machine.Pressed(Control::LeftPrimary));
    machine.Capture(Control::Count);
    step(1500);
    CHECK(!machine.Tapped(Function::AimSource) && !machine.Pressed(Control::LeftPrimary));
    set(Control::LeftPrimary, false), step(10);
    CHECK(!machine.Tapped(Function::Escape));
    // Changement de mode bouton tenu : pas de commande au relâchement
    set(Control::RightPrimary, true), step(10);
    machine.Reset();
    set(Control::RightPrimary, false), step(10);
    CHECK(!machine.Tapped(Function::NextWeapon));
}

// Image du panneau dans un fichier BMP (--panneau), pour le regarder sans casque
bool SaveView(xr::MappingView& view, const std::string& path)
{
    BITMAPINFOHEADER bi{sizeof(bi), xr::MappingView::kWidth, -xr::MappingView::kHeight, 1, 32, BI_RGB};
    void* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bmp = CreateDIBSection(dc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(dc, bmp);
    view.Draw(dc);
    GdiFlush();
    const DWORD size = xr::MappingView::kWidth * xr::MappingView::kHeight * 4;
    BITMAPFILEHEADER fh{0x4D42, static_cast<DWORD>(sizeof(fh) + sizeof(bi) + size), 0, 0, sizeof(fh) + sizeof(bi)};
    FILE* f = nullptr;
    const bool ok = fopen_s(&f, path.c_str(), "wb") == 0 && f && fwrite(&fh, sizeof(fh), 1, f) == 1 &&
                    fwrite(&bi, sizeof(bi), 1, f) == 1 && fwrite(bits, size, 1, f) == 1;
    if (f)
        fclose(f);
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    return ok;
}

using Action = xr::MappingView::Action;

// Clic au centre du premier élément qui porte cette action (et cet argument) ; false s'il n'y en a pas
bool ClickOn(xr::MappingView& view, Action action, int arg = -1)
{
    view.Update(false, 0, 0, false);
    for (const auto& i : view.Items())
        if (i.action == action && (arg < 0 || i.arg == arg)) {
            view.Update(true, (i.rect.left + i.rect.right) / 2.0f / xr::MappingView::kWidth,
                        (i.rect.top + i.rect.bottom) / 2.0f / xr::MappingView::kHeight, true);
            return true;
        }
    return false;
}

void TestMappingView()
{
    bindings::ResetAll();
    char dir[MAX_PATH]{};
    GetTempPathA(MAX_PATH, dir);
    const std::string folder = std::string(dir) + "warbandvr_test_panneau_" + std::to_string(GetCurrentProcessId());
    CreateDirectoryA(folder.c_str(), nullptr);
    const std::string ini = folder + "\\warband_vr.ini";
    CHECK(config::Save(ini));
    // Rien ne déborde ni ne se chevauche, sur chaque page et chaque manette
    for (Family family : {Family::Touch, Family::Index, Family::Vive, Family::Wmr, Family::Simple})
        for (int page = 0; page < 4; ++page) {
            xr::MappingView v;
            v.Configure(family, config::Lang::French, ini);
            if (page == 1 || page == 3)
                ClickOn(v, page == 1 ? Action::TabMenus : Action::Import);
            else if (page == 2)
                CHECK(ClickOn(v, Action::Cell));
            v.Update(false, 0, 0, false);
            const auto& items = v.Items();
            bool inside = true, apart = true;
            for (size_t i = 0; i < items.size(); ++i) {
                const RECT& r = items[i].rect;
                inside = inside && r.left >= 0 && r.top >= 0 && r.right <= xr::MappingView::kWidth && r.bottom <= xr::MappingView::kHeight;
                for (size_t j = i + 1; j < items.size(); ++j) {
                    RECT common;
                    apart = apart && !IntersectRect(&common, &r, &items[j].rect);
                }
            }
            CHECK(inside);
            CHECK(apart);
        }

    xr::MappingView view;
    view.Configure(Family::Touch, config::Lang::French, ini);
    const int b = bindings::SlotIndex(Layer::Press, Control::RightSecondary);
    const int x = bindings::SlotIndex(Layer::Press, Control::LeftPrimary);
    // Choisir une commande : appliquée et enregistrée aussitôt
    CHECK(ClickOn(view, Action::Cell, b) && ClickOn(view, Action::Choose, static_cast<int>(Function::Crouch)));
    CHECK(view.TakeChanged() && bindings::Get(b) == Function::Crouch);
    bindings::ResetAll();
    bindings::Read(ini);
    CHECK(bindings::Get(b) == Function::Crouch);
    // Dernier Échap : refusé
    CHECK(ClickOn(view, Action::Cell, x) && ClickOn(view, Action::Choose, static_cast<int>(Function::None)));
    CHECK(bindings::Get(x) == Function::Default && !view.TakeChanged());
    // Exporter, tout remettre par défaut, annuler, importer
    CHECK(ClickOn(view, Action::Export) && bindings::SharedFiles(ini).size() == 1);
    CHECK(ClickOn(view, Action::Reset) && bindings::Get(b) == Function::Default);
    CHECK(ClickOn(view, Action::Undo) && bindings::Get(b) == Function::Crouch);
    CHECK(ClickOn(view, Action::Reset) && ClickOn(view, Action::Import) && ClickOn(view, Action::File, 0));
    CHECK(bindings::Get(b) == Function::Crouch);
    // Un clic à côté ne fait rien
    view.TakeChanged();
    view.Update(true, 0.001f, 0.001f, true);
    CHECK(!view.TakeChanged());
    for (const std::string& f : bindings::SharedFiles(ini))
        DeleteFileA((bindings::ShareDir(ini) + "\\" + f).c_str());
    RemoveDirectoryA(bindings::ShareDir(ini).c_str());
    DeleteFileA(ini.c_str());
    RemoveDirectoryA(folder.c_str());
    bindings::ResetAll();
}

int DrawPanels(const std::string& prefix)
{
    const std::string ini = prefix + "_reglages.ini";
    bool ok = config::Save(ini);
    bindings::Set(bindings::SlotIndex(Layer::Press, Control::RightSecondary), Function::Crouch);
    for (int page = 0; page < 4; ++page) {
        xr::MappingView v;
        v.Configure(Family::Touch, config::Lang::French, ini);
        if (page == 1)
            ClickOn(v, Action::TabMenus);
        else if (page == 2)
            ClickOn(v, Action::Cell, bindings::SlotIndex(Layer::Press, Control::RightSecondary));
        else if (page == 3)
            ClickOn(v, Action::Cell, bindings::SlotIndex(Layer::Press, Control::LeftPrimary)), ClickOn(v, Action::Choose, 1);
        v.Update(true, 0.5f, 0.3f, false);
        ok = SaveView(v, prefix + std::to_string(page) + ".bmp") && ok;
    }
    DeleteFileA(ini.c_str());
    return ok ? 0 : 1;
}

// --- Cadence (xr/pacing) ---

// Machine simulée : capacité (images/s) variable, limitée par le niveau choisi ; renvoie les changements
struct PacingSim {
    xr::LevelControl level;
    double now = 0, frames = 0;
    int downs = 0, probes = 0, kept = 0, failed = 0;
    PacingSim() { level.Reset(0, 0); }
    template <typename F>
    void Run(double seconds, F capacity, double costMs = 0)
    {
        const double step = 1000.0 / 72, end = now + seconds * 1000;
        while (now < end) {
            now += step;
            frames += std::min(72.0 / level.Level(), static_cast<double>(capacity(now))) * step / 1000;
            switch (level.Update(now, static_cast<uint64_t>(frames), 72, costMs)) {
            case xr::LevelControl::Event::Down: ++downs; break;
            case xr::LevelControl::Event::ProbeStart: ++probes; break;
            case xr::LevelControl::Event::ProbeKept: ++kept; break;
            case xr::LevelControl::Event::ProbeFailed: ++failed; break;
            default: break;
            }
        }
    }
};

void TestLevelControl()
{
    const auto fast = [](double) { return 200.0; };
    const auto slow = [](double) { return 45.0; };
    {
        PacingSim s; // machine assez rapide, ou presque (68 images/s) : jamais de baisse
        s.Run(60, fast);
        s.Run(60, [](double) { return 68.0; });
        CHECK(s.level.Level() == 1 && s.downs == 0 && s.probes == 0);
    }
    {
        PacingSim s; // creux de 4 s : pas de baisse
        s.Run(20, fast);
        s.Run(4, slow);
        s.Run(20, fast);
        CHECK(s.level.Level() == 1 && s.downs == 0);
    }
    {
        PacingSim s; // vrai manque de puissance : baisse en moins de 9 s
        s.Run(20, fast);
        s.Run(9, slow);
        CHECK(s.level.Level() == 2 && s.downs == 1);
        // Le temps de rendu mesuré dit que 72 ne tiendra pas : aucun essai pendant 100 s
        s.Run(100, slow, 20.0);
        CHECK(s.probes == 0 && s.level.Level() == 2);
        s.Run(40, slow, 20.0); // mais un quand même au bout de 2 min
        CHECK(s.probes == 1 && s.failed == 1 && s.level.Level() == 2);
        // Scène redevenue légère : remontée
        s.Run(60, fast, 6.0);
        CHECK(s.kept == 1 && s.level.Level() == 1);
    }
    {
        PacingSim s; // temps de rendu inconnu : essais de plus en plus rares
        s.Run(600, slow);
        CHECK(s.downs == 1 && s.kept == 0 && s.failed >= 3 && s.failed <= 5);
    }
    {
        // Charge en dents de scie (30 s lourde, 20 s légère) pendant 10 min : l'ancienne règle remontait à chaque fois
        PacingSim s;
        s.Run(600, [](double t) { return std::fmod(t, 50000) < 30000 ? 45.0 : 200.0; });
        CHECK(s.downs + s.kept <= 8);
    }
    {
        PacingSim s; // blocage de 3 s (disque) : pas un manque de puissance
        s.Run(20, fast);
        for (int i = 0; i < 6; ++i) {
            s.Run(3, [](double) { return 0.0; });
            s.Run(1, fast);
        }
        CHECK(s.level.Level() == 1);
    }
    {
        PacingSim s; // trois niveaux au plus
        s.Run(120, [](double) { return 10.0; });
        CHECK(s.level.Level() == 3);
    }
}

// Jeu simulé : durée minimale par image, paires disponibles deux images plus tard avec une gigue ; casque à 72 Hz.
// Renvoie les paires sautées + répétées après 5 s de mise en place
int PhaseMisses(bool lock, double jitterMs, double limiterErrorMs, double startMs, int level = 1)
{
    const double period = 1000.0 / 72;
    std::srand(1);
    xr::PhaseLock phase;
    double nextStart = startMs, correction = 0;
    std::vector<double> ready; // instants de disponibilité
    size_t shown = 0;
    int misses = 0, sinceNew = 0;
    for (int tick = 1; tick < 72 * 65; ++tick) {
        const double now = tick * period;
        while (nextStart <= now) {
            const double jitter = jitterMs * (std::rand() / double(RAND_MAX) - 0.5);
            const double r = nextStart + 1.5 * period + jitter;
            ready.push_back(ready.empty() ? r : std::max(ready.back() + 1, r));
            nextStart += level * period + limiterErrorMs + (lock ? correction : 0);
        }
        size_t newest = shown;
        while (newest < ready.size() && ready[newest] <= now)
            ++newest;
        ++sinceNew;
        if (newest > shown) {
            if (tick > 72 * 5)
                misses += static_cast<int>(newest - shown) - 1 + (sinceNew > level);
            correction = phase.Update(now - ready[newest - 1], period);
            shown = newest;
            sinceNew = 0;
        }
    }
    return misses;
}

void TestPhaseLock()
{
    for (const double start : {0.5, 3.0, 7.0, 10.0, 13.5}) {
        CHECK(PhaseMisses(true, 8, 0, start) == 0);
        CHECK(PhaseMisses(true, 8, 0.05, start) == 0); // limiteur un peu lent : dérive compensée
        CHECK(PhaseMisses(true, 8, -0.05, start) == 0);
        CHECK(PhaseMisses(true, 8, 0.05, start, 2) == 0);
    }
    CHECK(PhaseMisses(false, 8, 0.05, 3.0) > 50); // sans calage : le défaut constaté
    xr::PhaseLock p;
    CHECK(p.Update(7, 0) == 0);
    CHECK(p.Update(1000.0 / 72 * 0.5, 1000.0 / 72) == 0 && p.Locked());
    CHECK(p.Update(12, 1000.0 / 72) > 0); // disponible trop tôt : la suivante est retardée
    CHECK(p.Update(1, 1000.0 / 72) < 0);
}


// Armes à feu : orientation du canon mesurée quand le jeu épaule, reposée sur le rayon de visée
void TestGunGrip()
{
    using engine::Axes;
    using engine::Orientation;
    const auto close = [](const rgl::Vector4& v, float x, float y, float z) {
        return std::fabs(v.x - x) < 1e-3f && std::fabs(v.y - y) < 1e-3f && std::fabs(v.z - z) < 1e-3f;
    };
    // Avant (0, 0, -1) d'un quaternion OpenXR
    const auto forward = [](const Orientation& q) {
        return rgl::Vector4{-2 * (q.x * q.z + q.y * q.w), -2 * (q.y * q.z - q.x * q.w), -(1 - 2 * (q.x * q.x + q.y * q.y)), 0};
    };
    CHECK(close(forward(engine::TurnAim({}, 0, 0)), 0, 0, -1));
    CHECK(close(forward(engine::TurnAim({}, 90, 0)), 0, 1, 0));  // + : vers le haut
    CHECK(close(forward(engine::TurnAim({}, 0, 90)), 1, 0, 0));  // + : vers la droite
    CHECK(close(forward(engine::TurnAim({}, 0, -30)), -0.5f, 0, -0.8660f));
    const Orientation up = engine::TurnAim({}, 40, 0); // dans la main : les angles s'ajoutent
    CHECK(close(forward(engine::TurnAim(up, 20, 0)), 0, 0.8660f, -0.5f));

    // Arme tournée de 90 degrés dans son modèle, regard quelconque : reposée sur un autre axe, même écart
    const Axes look{{0, 1, 0, 0}, {0, 0, 1, 0}, {1, 0, 0, 0}};
    const Axes item{{0, 0, -1, 0}, {-1, 0, 0, 0}, {0, 1, 0, 0}};
    const Axes rel = engine::RelativeAxes(look, item);
    CHECK(engine::Orthonormal(rel));
    CHECK(close(engine::ComposeAxes(look, rel).f, -1, 0, 0) && close(engine::ComposeAxes(look, rel).s, 0, 0, -1));
    CHECK(close(engine::ComposeAxes({}, rel).f, rel.f.x, rel.f.y, rel.f.z));
    CHECK(engine::AngleBetween(look, look) < 0.1f && std::fabs(engine::AngleBetween({}, look) - 120) < 0.1f);

    // Fusil relevé en jeu : canon à 2 degrés du regard, aligné ; pistolet : inchangé
    const Axes rifle{{0.002f, -1.0f, -0.029f, 0}, {0.018f, 0.029f, -0.9994f, 0}, {1.0f, 0.001f, 0.018f, 0}};
    const Axes snapped = engine::SnapBarrel(rifle);
    CHECK(engine::Orthonormal(snapped) && close(snapped.f, 0, 0, -1) && engine::AngleBetween(snapped, rifle) < 2.5f);
    const Axes pistol{{0.078f, -0.612f, -0.787f, 0}, {-0.047f, 0.786f, -0.616f, 0}, {0.996f, 0.085f, 0.033f, 0}};
    const Axes same = engine::SnapBarrel(pistol);
    CHECK(engine::Orthonormal(pistol) && close(same.s, pistol.s.x, pistol.s.y, pistol.s.z) &&
          close(same.f, pistol.f.x, pistol.f.y, pistol.f.z) && close(same.u, pistol.u.x, pistol.u.y, pistol.u.z));

    // Direction du canon lue dans le modèle : longues arêtes parallèles, crosse et arêtes en travers ignorées
    CHECK(close(engine::AlongBarrel(90).f, 0, 0, -1) && close(engine::AlongBarrel(90).s, 0, -1, 0));
    CHECK(close(engine::AlongBarrel(0).s, 0, 0, -1) && close(engine::AlongBarrel(0).f, 0, 1, 0));
    CHECK(engine::Orthonormal(engine::AlongBarrel(40)) && std::fabs(engine::BarrelAngle(engine::AlongBarrel(40)) - 40) < 0.1f);
    CHECK(engine::AngleBetween(engine::AlongBarrel(38), pistol) < 6 && std::fabs(engine::BarrelAngle(pistol) - 38) < 1);
    const auto model = [](float barrel, float stock) {
        engine::BarrelFinder b;
        const auto edge = [&](float deg, float len, float across) {
            b.AddEdge(len * std::cos(deg / 57.29578f), len * std::sin(deg / 57.29578f), across);
        };
        for (int i = 0; i < 12; ++i) {
            edge(barrel + (i % 2 ? 0.8f : -0.8f) + (i % 3 ? 180.0f : 0.0f), 0.5f, 0); // canon un peu conique
            edge(stock + i, 0.2f, 0.01f);
            edge(15.0f * i, 0.05f, 0);
            edge(0, 0.1f, 0.9f); // en travers
        }
        return b;
    };
    float deg = 0;
    for (const float barrel : {90.0f, 40.0f, 9.5f, -1.0f, 134.0f}) {
        const engine::BarrelFinder b = model(barrel, barrel + 50);
        CHECK(b.Best(deg) && std::fabs(deg - barrel) < 0.6f);
        CHECK(b.Near(barrel + 11, deg) && std::fabs(deg - barrel) < 0.6f);
        CHECK(!b.Near(barrel - 90, deg) || std::fabs(deg - barrel) > 60);
    }
    engine::BarrelFinder none, two;
    CHECK(!none.Best(deg) && !none.Near(40, deg));
    for (int i = 0; i < 10; ++i)
        two.AddEdge(1, 0, 0), two.AddEdge(0, 0.9f, 0); // deux directions possibles : l'animation départage
    CHECK(!two.Best(deg) && two.Near(82, deg) && std::fabs(deg - 90) < 0.6f && two.Near(8, deg) && std::fabs(deg) < 0.6f);
    Axes resolved;
    const engine::BarrelFinder luger = model(23, 80); // animation à 38, canon à 23 : le modèle a raison
    CHECK(engine::ResolveGun(&luger, nullptr, resolved) && std::fabs(engine::BarrelAngle(resolved) - 23) < 0.6f);
    CHECK(engine::ResolveGun(&luger, &pistol, resolved) && std::fabs(engine::BarrelAngle(resolved) - 23) < 0.6f);
    CHECK(engine::ResolveGun(nullptr, &pistol, resolved) && close(resolved.s, pistol.s.x, pistol.s.y, pistol.s.z) &&
          close(resolved.f, pistol.f.x, pistol.f.y, pistol.f.z));
    CHECK(!engine::ResolveGun(nullptr, nullptr, resolved) && !engine::ResolveGun(&two, nullptr, resolved));

    // Rafale : le jeu sort de visée une image toutes les 0,15 s ; une seule visée. Pause ou rechargement : nouvelle visée
    engine::ReadyTimer timer;
    unsigned long long ready = 0;
    for (unsigned long long t = 0; t <= 1500; t += 14) {
        ready = timer.Update((t / 14) % 12 != 5, false, 5000 + t);
        CHECK((ready == 0) == ((t / 14) % 12 == 5));
    }
    CHECK(ready > 1300 && timer.Update(true, false, 6900) == 1);
    CHECK(timer.Update(true, false, 7100) == 200 && timer.Update(true, true, 7114) == 0 && timer.Update(true, false, 7128) == 1);

    engine::GunGrips grips;
    Axes got;
    CHECK(!grips.Get(5, got));
    const auto hold = [&](int kind, const Axes& a, unsigned long long from, unsigned long long to) {
        bool kept = false;
        for (unsigned long long t = from; t <= to; t += 14)
            kept |= grips.Sample(kind, a, t, 10000 + t);
        return kept;
    };
    CHECK(!hold(5, rel, 1, engine::GunGrips::kSettleMs)); // mouvement d'épauler en cours
    CHECK(hold(5, rel, 1, 1700) && grips.Get(5, got) && engine::AngleBetween(got, rel) < 0.1f);
    CHECK(!hold(5, look, 1, 3000) && grips.Get(5, got) && engine::AngleBetween(got, rel) < 0.1f); // gardée
    CHECK(!grips.Get(6, got) && hold(6, look, 1, 1700) && grips.Get(6, got));                       // par arme
    bool kept = false; // arme qui bouge encore : jamais retenue
    for (unsigned long long t = 1300; t < 2500; t += 14)
        kept |= grips.Sample(7, (t / 14) % 2 ? rel : look, t, t);
    CHECK(!kept);
    Axes bad = rel;
    bad.f.x += 0.5f;
    CHECK(!hold(8, bad, 1, 3000) && !hold(-1, rel, 1, 3000));
}

} // namespace

int main(int argc, char** argv)
{
    if (argc == 3 && !strcmp(argv[1], "--panneau"))
        return DrawPanels(argv[2]);
    TestConfigTable();
    TestConfigValues();
    TestPresets();
    TestPointerFilter();
    TestEyeOrder();
    TestBindingDefaults();
    TestBindingRules();
    TestBindingFiles();
    TestButtonMachine();
    TestMappingView();
    TestLevelControl();
    TestPhaseLock();
    TestGunGrip();
    std::printf("%d verifications, %d echec(s)\n", g_checked, g_failed);
    return g_failed;
}
