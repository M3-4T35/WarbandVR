#include "util/bindings.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iterator>

namespace bindings {
namespace {

using C = Control;
using F = Function;
using config::Lang;

enum : unsigned { kInCombat = 1, kInMenus = 2, kHeldKey = 4, kContinuous = 8 };

struct FunctionDef {
    const char* key;
    const wchar_t* en;
    const wchar_t* fr;
    int dik; // touche par défaut du jeu (mbGameKeyManager::reset)
    unsigned flags;
};
// Même ordre que l'enum Function. key est écrit dans les fichiers partagés : ne jamais le renommer.
constexpr FunctionDef kFunctionDefs[] = {
    {"default", L"Default", L"Par défaut", 0, kInCombat | kInMenus},
    {"none", L"Nothing", L"Rien", 0, kInCombat | kInMenus},
    {"escape", L"Escape (game menu)", L"Échap (menu du jeu)", 0x01, kInCombat | kInMenus},
    {"recenter", L"Recenter the view", L"Recentrer la vue", 0, kInCombat | kInMenus},
    {"tab", L"Tab (leave, results)", L"Tab (quitter, bilan)", 0x0F, kInCombat | kInMenus | kHeldKey},
    {"block", L"Block", L"Parer", 0, kInCombat | kContinuous},
    {"main_hand", L"Aim, draw, two hands", L"Viser, bander, deux mains", 0,
     kInCombat | kContinuous},
    {"attack", L"Attack", L"Attaquer", 0, kInCombat | kContinuous},
    {"use", L"Use, talk, mount", L"Utiliser, parler, monter", 0x21, kInCombat | kHeldKey},
    {"jump", L"Jump", L"Sauter", 0x39, kInCombat | kHeldKey},
    {"kick", L"Kick", L"Coup de pied", 0x12, kInCombat},
    {"view", L"First / third person", L"Vue 1re / 3e personne", 0x13, kInCombat},
    {"next_weapon", L"Next weapon", L"Arme suivante", 0, kInCombat},
    {"weapon_mode", L"Weapon mode", L"Mode de l'arme", 0x2D, kInCombat},
    {"shield", L"Shield on / off", L"Prendre / ranger le bouclier", 0, kInCombat},
    {"orders", L"Order menu", L"Menu des ordres", 0, kInCombat},
    {"order_map", L"Order map", L"Carte des ordres", 0, kInCombat},
    {"aim_source", L"Crosshair source", L"Source du réticule", 0, kInCombat},
    {"crouch", L"Crouch", L"S'accroupir", 0x2C, kInCombat | kHeldKey},
    {"zoom", L"Zoom", L"Zoom", 0x2A, kInCombat | kHeldKey},
    {"drop_weapon", L"Drop weapon", L"Lâcher l'arme", 0x22, kInCombat},
    {"sheathe", L"Sheathe weapon", L"Rengainer l'arme", 0x2B, kInCombat},
    {"rear_horse", L"Rear the horse", L"Cabrer le cheval", 0x24, kInCombat},
    {"walk", L"Walk slowly", L"Marcher lentement", 0x1D, kInCombat | kHeldKey},
    {"right_click", L"Right click", L"Clic droit", 0, kInMenus},
    {"ctrl", L"Ctrl", L"Ctrl", 0x1D, kInMenus | kHeldKey},
    {"character", L"Character", L"Personnage", 0x2E, kInMenus},
    {"inventory", L"Inventory", L"Inventaire", 0x17, kInMenus},
    {"party", L"Party", L"Groupe", 0x19, kInMenus},
    {"quests", L"Quests", L"Quêtes", 0x10, kInMenus},
    {"game_log", L"Message log", L"Journal des messages", 0x26, kInCombat | kInMenus},
    {"wait", L"Wait (map)", L"Attendre (carte)", 0x39, kInMenus | kHeldKey},
    {"quick_save", L"Quick save", L"Sauvegarde rapide", 0x58, kInMenus},
};
static_assert(std::size(kFunctionDefs) == kFunctions);

const FunctionDef& Def(F f)
{
    return kFunctionDefs[static_cast<int>(f)];
}

constexpr const char* kControlKeys[kControls] = {"left_trigger",  "left_grip",       "left_stick",  "left_primary",
                                                 "left_secondary", "right_trigger",   "right_grip",  "right_stick",
                                                 "right_primary", "right_secondary", "right_stick_up",
                                                 "right_stick_down"};

std::atomic<int> g_choices[kControls * 3]; // F::Default partout au départ

bool IsPrimaryOrSecondary(C c)
{
    return c == C::LeftPrimary || c == C::LeftSecondary || c == C::RightPrimary || c == C::RightSecondary;
}

F Parse(const char* text)
{
    for (int i = 0; i < kFunctions; ++i)
        if (!_stricmp(text, kFunctionDefs[i].key))
            return static_cast<F>(i);
    return F::Default;
}

constexpr char kSection[] = "Buttons";

std::vector<F> ReadChoices(const std::string& path)
{
    std::vector<F> out;
    for (const Slot& s : Slots()) {
        char buf[64]{};
        GetPrivateProfileStringA(kSection, s.key.c_str(), "", buf, sizeof(buf), path.c_str());
        const F f = Parse(buf);
        out.push_back(Allowed(f, s.layer) ? f : F::Default);
    }
    return out;
}

} // namespace

const std::vector<Slot>& Slots()
{
    static const std::vector<Slot> slots = [] {
        std::vector<Slot> s;
        for (int c = 0; c < kControls; ++c)
            s.push_back({Layer::Press, static_cast<C>(c), kControlKeys[c]});
        for (int c = 0; c < kButtons; ++c)
            s.push_back({Layer::Hold, static_cast<C>(c), std::string(kControlKeys[c]) + "_hold"});
        // Dans les menus, la gâchette clique et les sticks font défiler : jamais réglables
        for (int c = 0; c < kButtons; ++c)
            if (static_cast<C>(c) != C::LeftTrigger && static_cast<C>(c) != C::RightTrigger)
                s.push_back({Layer::Menu, static_cast<C>(c), std::string(kControlKeys[c]) + "_menu"});
        return s;
    }();
    return slots;
}

int SlotIndex(Layer layer, Control control)
{
    const std::vector<Slot>& s = Slots();
    for (size_t i = 0; i < s.size(); ++i)
        if (s[i].layer == layer && s[i].control == control)
            return static_cast<int>(i);
    return -1;
}

Function Get(int slot)
{
    return static_cast<F>(g_choices[slot].load(std::memory_order_relaxed));
}

void Set(int slot, Function f)
{
    g_choices[slot] = static_cast<int>(Allowed(f, Slots()[slot].layer) ? f : F::Default);
}

void ResetAll()
{
    for (auto& c : g_choices)
        c = static_cast<int>(F::Default);
}

bool Allowed(Function f, Layer layer)
{
    if (layer == Layer::Hold && Continuous(f))
        return false; // parer ou attaquer après une demi-seconde d'appui n'a pas de sens
    return (Def(f).flags & (layer == Layer::Menu ? kInMenus : kInCombat)) != 0;
}

bool HasControl(Family family, Control control)
{
    switch (family) {
    case Family::Vive: return !IsPrimaryOrSecondary(control) || control == C::RightPrimary; // bouton menu droit
    case Family::Wmr:
        return !IsPrimaryOrSecondary(control) || control == C::RightPrimary || control == C::LeftSecondary; // pavés
    case Family::Simple: return control == C::LeftTrigger || control == C::RightTrigger;
    default: return true;
    }
}

Function DefaultOf(Family family, int slot)
{
    const Slot& s = Slots()[slot];
    if (!HasControl(family, s.control))
        return F::None;
    // Vive et WMR n'ont pas de bouton libre pour les ordres : clic gauche, qui choisit aussi le réticule
    const bool few = family == Family::Vive || family == Family::Wmr;
    if (s.layer == Layer::Press)
        switch (s.control) {
        case C::LeftTrigger: return F::Block;
        case C::LeftGrip: return F::Use;
        case C::LeftStick: return F::Orders;
        case C::LeftPrimary: return F::Escape;
        case C::LeftSecondary: return F::Tab;
        case C::RightTrigger: return F::MainHand;
        case C::RightGrip: return F::Attack;
        case C::RightStick: return F::Kick;
        case C::RightPrimary: return F::NextWeapon;
        case C::RightSecondary: return F::Shield;
        case C::RightStickUp: return F::Jump;
        default: return F::None;
        }
    if (s.layer == Layer::Hold)
        switch (s.control) {
        case C::LeftStick: return few ? F::AimSource : F::None;
        case C::LeftPrimary: return F::AimSource;
        case C::RightStick: return F::View;
        case C::RightPrimary: return F::WeaponMode;
        default: return F::None;
        }
    switch (s.control) {
    case C::LeftGrip:
    case C::RightGrip: return few ? F::RightClick : F::Ctrl;
    case C::LeftPrimary: return F::Escape;
    case C::LeftSecondary: return few ? F::None : F::RightClick;
    case C::RightSecondary: return F::RightClick;
    default: return F::None;
    }
}

Function Map::At(int slot) const
{
    const Slot& s = Slots()[slot];
    const int c = static_cast<int>(s.control);
    return s.layer == Layer::Press ? press[c] : s.layer == Layer::Hold ? hold[c] : menu[c];
}

Map Effective(Family family)
{
    Map m;
    for (auto* list : {m.press, m.hold, m.menu})
        std::fill(list, list + kControls, F::None);
    bool combat = false, menus = false, defaultEscape = false; // Échap accessible ?
    const std::vector<Slot>& slots = Slots();
    for (int i = 0; i < static_cast<int>(slots.size()); ++i) {
        const Slot& s = slots[i];
        const int c = static_cast<int>(s.control);
        if (!HasControl(family, s.control))
            continue;
        const F standard = DefaultOf(family, i), chosen = Get(i);
        F f = chosen == F::Default ? standard : chosen;
        if (s.layer == Layer::Hold && Continuous(m.press[c])) // les appuis courts viennent avant
            f = F::None;
        (s.layer == Layer::Press ? m.press : s.layer == Layer::Hold ? m.hold : m.menu)[c] = f;
        defaultEscape |= standard == F::Escape;
        if (f == F::Escape)
            (s.layer == Layer::Menu ? menus : combat) = true;
    }
    const int x = static_cast<int>(C::LeftPrimary);
    if (defaultEscape && !combat)
        m.press[x] = F::Escape, m.escapeForced = true;
    if (defaultEscape && !menus)
        m.menu[x] = F::Escape, m.escapeForced = true;
    return m;
}

bool Continuous(Function f)
{
    return (Def(f).flags & kContinuous) != 0;
}

int KeyOf(Function f)
{
    return Def(f).dik;
}

bool KeyIsHeld(Function f)
{
    return (Def(f).flags & kHeldKey) != 0;
}

unsigned HoldMs(Function f)
{
    return f == F::View || f == F::AimSource ? 1000 : f == F::Recenter ? 800 : 600;
}

const wchar_t* FunctionName(Function f, Lang lang)
{
    return lang == Lang::French ? Def(f).fr : Def(f).en;
}

const char* FunctionKey(Function f)
{
    return Def(f).key;
}

std::wstring ControlName(Control control, Family family, Lang lang)
{
    const bool fr = lang == Lang::French;
    const bool index = family == Family::Index, pad = family == Family::Vive;
    const wchar_t* click = pad ? (fr ? L"Clic du pavé" : L"Trackpad click") : (fr ? L"Clic du stick" : L"Stick click");
    const wchar_t *left = fr ? L" gauche" : L"Left ", *right = fr ? L" droite" : L"Right ";
    const auto side = [&](const wchar_t* side, const wchar_t* what, bool masculine = false) {
        std::wstring s = fr ? std::wstring(what) + side : side + std::wstring(what);
        if (fr && masculine && side == right)
            s.pop_back(); // « droit »
        return s;
    };
    const wchar_t* trigger = fr ? L"Gâchette" : L"trigger";
    const wchar_t* grip = fr ? L"Poignée" : L"grip";
    switch (control) {
    case C::LeftTrigger: return side(left, trigger);
    case C::RightTrigger: return side(right, trigger);
    case C::LeftGrip: return side(left, grip);
    case C::RightGrip: return side(right, grip);
    case C::LeftStick: return side(left, fr ? click : (pad ? L"trackpad click" : L"stick click"), true);
    case C::RightStick: return side(right, fr ? click : (pad ? L"trackpad click" : L"stick click"), true);
    case C::LeftPrimary: return index ? (fr ? L"A gauche" : L"Left A") : L"X";
    case C::LeftSecondary:
        return family == Family::Wmr ? (fr ? L"Pavé gauche" : L"Left trackpad") : index ? (fr ? L"B gauche" : L"Left B") : L"Y";
    case C::RightPrimary:
        return family == Family::Wmr ? (fr ? L"Pavé droit" : L"Right trackpad")
               : pad                 ? (fr ? L"Bouton menu droit" : L"Right menu button")
               : index               ? (fr ? L"A droit" : L"Right A")
                                     : L"A";
    case C::RightSecondary: return index ? (fr ? L"B droit" : L"Right B") : L"B";
    case C::RightStickUp: return fr ? L"Stick droit vers le haut" : L"Right stick up";
    case C::RightStickDown: return fr ? L"Stick droit vers le bas" : L"Right stick down";
    default: return {};
    }
}

void Read(const std::string& path)
{
    const std::vector<F> choices = ReadChoices(path);
    for (size_t i = 0; i < choices.size(); ++i)
        Set(static_cast<int>(i), choices[i]);
}

void Write(FILE* f)
{
    fprintf(f, "\n[%s]\n; Controller buttons. xxx: press, xxx_hold: long press, xxx_menu: menus and campaign map.\n", kSection);
    fprintf(f, "; left_primary = X, left_secondary = Y, right_primary = A, right_secondary = B. Values:\n;");
    for (int i = 0; i < kFunctions; ++i)
        fprintf(f, "%s %s", i ? "," : "", kFunctionDefs[i].key);
    fprintf(f, "\n");
    const std::vector<Slot>& slots = Slots();
    for (size_t i = 0; i < slots.size(); ++i)
        fprintf(f, "%s=%s\n", slots[i].key.c_str(), FunctionKey(Get(static_cast<int>(i))));
}

bool SaveChoices(const std::string& path)
{
    const std::vector<Slot>& slots = Slots();
    bool ok = true;
    for (size_t i = 0; i < slots.size(); ++i) {
        const char* value = FunctionKey(Get(static_cast<int>(i)));
        char old[64]{};
        GetPrivateProfileStringA(kSection, slots[i].key.c_str(), "default", old, sizeof(old), path.c_str());
        if (_stricmp(old, value) != 0)
            ok = WritePrivateProfileStringA(kSection, slots[i].key.c_str(), value, path.c_str()) && ok;
    }
    return ok;
}

bool Export(const std::string& path)
{
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "w") != 0 || !f)
        return false;
    fprintf(f, "; WarbandVR controller mapping, to share. Put it in the warband_vr_mappings folder and import it from\n");
    fprintf(f, "; the panel next to the game's Escape menu, or from warband_vr_config.exe (Buttons tab).\n");
    Write(f);
    const bool ok = !ferror(f);
    return fclose(f) == 0 && ok;
}

bool Import(const std::string& path)
{
    // Au moins une touche connue : sinon ce n'est pas une affectation (préréglage, autre fichier)
    bool known = false;
    for (const Slot& s : Slots()) {
        char buf[64]{};
        GetPrivateProfileStringA(kSection, s.key.c_str(), "", buf, sizeof(buf), path.c_str());
        known |= buf[0] && (Parse(buf) != F::Default || !_stricmp(buf, "default"));
    }
    if (!known)
        return false;
    Read(path);
    return true;
}

std::string ShareDir(const std::string& settingsPath)
{
    return settingsPath.substr(0, settingsPath.find_last_of('\\') + 1) + "warband_vr_mappings";
}

std::vector<std::string> SharedFiles(const std::string& settingsPath)
{
    std::vector<std::string> out;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((ShareDir(settingsPath) + "\\*.ini").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE)
        return out;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            out.push_back(fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) { return _stricmp(a.c_str(), b.c_str()) < 0; });
    return out;
}

void ButtonMachine::Reset()
{
    *this = {};
}

void ButtonMachine::Update(const bool (&down)[kControls], const Function* press, const Function* hold,
                           unsigned long long now)
{
    std::fill(std::begin(held_), std::end(held_), false);
    std::fill(std::begin(tapped_), std::end(tapped_), false);
    any_ = false;
    for (int c = 0; c < kControls; ++c) {
        const F p = press[c], h = hold ? hold[c] : F::None;
        const bool begins = down[c] && !was_[c], ends = !down[c] && was_[c];
        edge_[c] = begins;
        any_ |= down[c];
        was_[c] = down[c];
        if (begins)
            since_[c] = now, fired_[c] = false, taken_[c] = c == static_cast<int>(capture_);
        if (taken_[c])
            continue;
        if (h == F::None) {
            if (down[c])
                held_[static_cast<int>(p)] = true;
            if (begins && !KeyIsHeld(p) && !Continuous(p))
                tapped_[static_cast<int>(p)] = true;
            continue;
        }
        // Appui long possible : l'appui court n'est connu qu'au relâchement
        if (down[c] && !fired_[c] && now - since_[c] >= HoldMs(h)) {
            fired_[c] = true;
            if (!KeyIsHeld(h))
                tapped_[static_cast<int>(h)] = true;
        }
        if (down[c] && fired_[c])
            held_[static_cast<int>(h)] = true;
        if (ends && !fired_[c])
            tapped_[static_cast<int>(p)] = true;
    }
    held_[static_cast<int>(F::None)] = tapped_[static_cast<int>(F::None)] = false;
}

} // namespace bindings
