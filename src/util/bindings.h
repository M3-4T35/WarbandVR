#pragma once
// Touches des manettes : quelle commande donne chaque bouton, en appui court, en appui long et dans les menus
// ou sur la carte. Partagé par la DLL (xr_controls, panneau dans le casque) et par l'outil de configuration.
// Enregistré dans la section [Buttons] de warband_vr.ini ; une affectation se partage dans un fichier à part
// (dossier warband_vr_mappings), jamais avec un préréglage.
#include "util/config.h"

#include <cstdio>
#include <string>
#include <vector>

namespace bindings {

enum class Control {
    LeftTrigger,
    LeftGrip,
    LeftStick,     // clic du stick (ou du pavé tactile)
    LeftPrimary,   // X (A gauche sur Index)
    LeftSecondary, // Y (B gauche sur Index)
    RightTrigger,
    RightGrip,
    RightStick,
    RightPrimary,   // A
    RightSecondary, // B
    RightStickUp,   // stick poussé vers le haut / le bas
    RightStickDown,
    Count
};
constexpr int kControls = static_cast<int>(Control::Count);
constexpr int kButtons = static_cast<int>(Control::RightStickUp); // boutons (le reste : directions du stick)

enum class Function {
    Default, // celle prévue pour la manette utilisée
    None,
    Escape,
    Recenter,
    Tab,
    Block,
    MainHand, // bander l'arc, viser, prise à deux mains
    Attack,
    Use,
    Jump,
    Kick,
    View,
    NextWeapon,
    WeaponMode,
    Shield,
    Orders,
    OrderMap,
    AimSource,
    Crouch,
    Zoom,
    DropWeapon,
    Sheathe,
    RearHorse,
    Walk,
    RightClick,
    Ctrl,
    Character,
    Inventory,
    Party,
    Quests,
    GameLog,
    Wait,
    QuickSave,
    Count
};
constexpr int kFunctions = static_cast<int>(Function::Count);

enum class Layer { Press, Hold, Menu }; // appui (court), appui long, menus et carte du monde
enum class Family { Touch, Index, Vive, Wmr, Simple };

struct Slot {
    Layer layer;
    Control control;
    std::string key; // clé du fichier .ini
};
const std::vector<Slot>& Slots();
int SlotIndex(Layer layer, Control control); // -1 : pas réglable

// Choix du joueur (Default s'il n'a rien changé)
Function Get(int slot);
void Set(int slot, Function f);
void ResetAll();
bool Allowed(Function f, Layer layer);
bool HasControl(Family family, Control control);
Function DefaultOf(Family family, int slot);

// Affectation complète pour une manette : choix du joueur, sinon défauts. Une commande qui sert tant que le
// bouton est tenu (parer, attaquer, main droite) annule l'appui long du même bouton. Échap doit rester
// accessible : s'il n'est plus sur aucun bouton, il revient sur sa place d'origine (escapeForced).
struct Map {
    Function press[kControls]{};
    Function hold[kControls]{};
    Function menu[kControls]{};
    bool escapeForced = false;
    Function At(int slot) const;
};
Map Effective(Family family);

bool Continuous(Function f);   // sert tant que le bouton est tenu, dès l'appui
int KeyOf(Function f);         // touche du jeu (code DIK), 0 si ce n'est pas une simple touche
bool KeyIsHeld(Function f);    // touche tenue avec le bouton (sinon tapée une fois)
unsigned HoldMs(Function f);   // durée d'appui long

const wchar_t* FunctionName(Function f, config::Lang lang);
std::wstring ControlName(Control control, Family family, config::Lang lang);
const char* FunctionKey(Function f); // nom dans les fichiers

// Fichiers
void Read(const std::string& path);          // section [Buttons] ; clé absente ou inconnue : Default
void Write(FILE* f);                         // section [Buttons] complète, commentée
bool SaveChoices(const std::string& path);   // ne réécrit que les clés [Buttons] de warband_vr.ini
bool Export(const std::string& path);
bool Import(const std::string& path);        // false : fichier illisible ou sans touches (rien n'est changé)
std::string ShareDir(const std::string& settingsPath);
std::vector<std::string> SharedFiles(const std::string& settingsPath); // noms, sans dossier

// Des boutons enfoncés aux commandes : appuis courts et longs. Logique pure (essayée hors jeu).
class ButtonMachine {
public:
    void Reset(); // changement de mode : les boutons repartent de zéro
    void Update(const bool (&down)[kControls], const Function* press, const Function* hold, unsigned long long now);
    // Bouton pris par autre chose (retour du menu radial) : Pressed seulement, sa commande n'est pas donnée.
    // Compte à partir du prochain appui. Control::Count : aucun.
    void Capture(Control c) { capture_ = c; }
    bool Held(Function f) const { return held_[static_cast<int>(f)]; }     // bouton tenu
    bool Tapped(Function f) const { return tapped_[static_cast<int>(f)]; } // commande à donner une fois
    bool Pressed(Control c) const { return edge_[static_cast<int>(c)]; }   // vient d'être enfoncé
    bool Any() const { return any_; }

private:
    bool was_[kControls]{}, fired_[kControls]{}, taken_[kControls]{}, edge_[kControls]{};
    unsigned long long since_[kControls]{};
    bool held_[kFunctions]{}, tapped_[kFunctions]{};
    bool any_ = false;
    Control capture_ = Control::Count;
};

} // namespace bindings
