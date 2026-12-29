#pragma once
// Orientation des armes à feu et arbalètes tenues à la manette (logique pure, unit_tests).
//
// La balle part dans la direction visée par le jeu (rayon de visée de la manette), mais le canon n'a pas d'axe
// commun à tous les modules : chaque arme a son modèle et son animation. On le mesure donc : quand le jeu épaule
// l'arme, son animation dirige le canon là où regarde le personnage. L'orientation de l'arme par rapport au regard, à
// ce moment, est relevée pour chaque sorte d'arme, puis appliquée au rayon de visée de la manette : canon et balle
// ont la même direction, quel que soit le module.
#include "engine/rgl.h"

#include <mutex>
#include <string>
#include <unordered_map>

namespace engine {

// Repère orthonormé : droite, haut du canon (f) et arrière selon l'usage ; origine et w ignorés
struct Axes {
    rgl::Vector4 s{1, 0, 0, 0}, f{0, 1, 0, 0}, u{0, 0, 1, 0};
};
Axes RelativeAxes(const Axes& base, const Axes& a); // a vu depuis base
Axes ComposeAxes(const Axes& base, const Axes& rel); // rel posé dans base
bool Orthonormal(const Axes& a);
float AngleBetween(const Axes& a, const Axes& b); // degrés

// Quaternion d'orientation tourné sur place de pitch (vers le haut) puis yaw (vers la droite), en degrés
struct Orientation {
    float x = 0, y = 0, z = 0, w = 1;
};
Orientation TurnAim(const Orientation& q, float pitch, float yaw);

// Le canon est souvent un axe de l'objet (f dans Native, un autre selon les modules), mais l'animation du jeu le tient à
// quelques degrés du regard (1,5 m d'écart à 50 m pour 2 degrés). Aligné exactement sur le regard si l'un des axes en
// est à moins de kSnapDegrees ; sinon (pistolets de Native) inchangé.
Axes SnapBarrel(const Axes& itemInLook);
constexpr float kSnapDegrees = 15.0f; // certaines animations suivent mal la hauteur du regard (10 degrés mesurés)

// Durée de la visée en cours. Tir automatique (scripts de module) : le jeu sort de visée à chaque balle, le temps
// d'une image ; une rafale est une seule visée.
class ReadyTimer {
public:
    // Durée (0 : pas en visée à cet instant). ready : phase de visée ; reset : autre arme, rechargement
    unsigned long long Update(bool ready, bool reset, unsigned long long nowMs);

    static constexpr unsigned long long kGapMs = 300;

private:
    unsigned long long sinceMs_ = 0, lastMs_ = 0;
};

// Mesures en texte (gardées d'une partie à l'autre) ; Parse : faux si illisible ou non orthonormé
std::string FormatAxes(const Axes& a);
bool ParseAxes(const char* text, Axes& a);
// Nom du module dans la ligne de commande du jeu ("--module Viking Conquest --no-intro") ; vide si absent
std::wstring ModuleOf(const std::wstring& commandLine);

class GunGrips {
public:
    enum class Result { None, First, Final };
    // Arme épaulée par le jeu (animation d'origine), vue depuis le regard. type : type d'objet (arbalète,
    // pistolet, mousquet). readyMs : durée de la visée en cours. Retenue par SnapBarrel dès qu'elle est stable
    // (First), puis affinée une fois (Final) : la fin du mouvement d'épauler est lente.
    Result Sample(int kind, int type, const Axes& itemInLook, unsigned long long readyMs, unsigned long long nowMs);
    // Mesure de cette arme, sinon de la dernière du même type (même animation dans un module)
    bool Get(int kind, int type, Axes& itemInLook) const;
    void Remember(int type, const Axes& itemInLook); // mesure d'une partie précédente

    static constexpr unsigned long long kSettleMs = 700; // fin du mouvement d'épauler
    static constexpr unsigned long long kFinalMs = 2000;
    static constexpr unsigned long long kSteadyMs = 200; // immobile par rapport au regard pendant ce temps
    static constexpr float kSteadyDegrees = 1.5f;

private:
    mutable std::mutex mutex_;
    struct Known {
        Axes axes;
        bool final = false;
    };
    std::unordered_map<int, Known> known_;
    std::unordered_map<int, Axes> byType_;
    int kind_ = -1; // mesure en cours
    Axes reference_;
    unsigned long long sinceMs_ = 0;
};

} // namespace engine
