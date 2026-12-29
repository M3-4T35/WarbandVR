#pragma once
// Orientation des armes à feu et arbalètes tenues à la manette (logique pure, unit_tests).
//
// La balle part dans la direction visée par le jeu (rayon de visée de la manette), mais le canon n'a pas d'axe commun à
// tous les modules : chaque auteur tourne ses modèles à sa façon, et l'animation qui les épaule est la même pour tous.
// On lit donc la direction du canon dans le modèle : un canon (ou une culasse) est fait de longues arêtes parallèles, le
// pic de l'histogramme des directions d'arêtes. Vérifié sur 290 armes de 8 modules : canon à 40 degrés de l'axe s
// pour la plupart des pistolets, 90 (axe f) pour les fusils et arbalètes, 10 ou 23 ailleurs. Dans tous, l'axe u de l'objet
// est à droite. Secours : l'orientation que le jeu donne à l'arme quand il l'épaule, le canon près du regard.
#include "engine/rgl.h"

#include <mutex>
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

// Direction du canon dans le plan (s, f) de l'objet, en degrés de s vers f, entre -45 et 135
class BarrelFinder {
public:
    void AddEdge(float s, float f, float u); // arête du modèle, repère de l'objet
    // Pic le plus haut, s'il domine nettement les autres directions
    bool Best(float& degrees) const;
    // Pic dominant à moins de kNearDegrees de around (direction donnée par l'animation)
    bool Near(float around, float& degrees) const;

    static constexpr float kDominance = 1.5f;
    static constexpr float kNearDegrees = 20.0f;

private:
    static constexpr int kPerDegree = 2, kBins = 180 * kPerDegree;
    float Smooth(int bin) const;
    bool Peak(int from, int count, float& degrees) const;
    float bins_[kBins]{};
};
Axes AlongBarrel(float degrees);          // canon sur le regard (-z), axe u à droite
float BarrelAngle(const Axes& itemInLook); // direction du regard dans le plan (s, f) de l'objet
// Orientation retenue : modèle (barrel) et animation (measured), l'un ou l'autre peut manquer (nullptr)
bool ResolveGun(const BarrelFinder* barrel, const Axes* measured, Axes& itemInLook);

// Secours sans modèle lisible : l'animation tient le canon à 1 ou 2 degrés du regard. Aligné exactement si l'axe f de
// l'objet en est à moins de kSnapDegrees ; sinon (pistolets) inchangé.
Axes SnapBarrel(const Axes& itemInLook);
constexpr float kSnapDegrees = 5.0f;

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

class GunGrips {
public:
    // Arme épaulée par le jeu (animation d'origine), vue depuis le regard. readyMs : durée de la visée en
    // cours. Vrai quand la mesure de cette arme vient d'être retenue.
    bool Sample(int kind, const Axes& itemInLook, unsigned long long readyMs, unsigned long long nowMs);
    bool Get(int kind, Axes& itemInLook) const;

    static constexpr unsigned long long kSettleMs = 1200; // fin du mouvement d'épauler, lente
    static constexpr unsigned long long kSteadyMs = 200; // immobile par rapport au regard pendant ce temps
    static constexpr float kSteadyDegrees = 1.5f;

private:
    mutable std::mutex mutex_;
    std::unordered_map<int, Axes> known_;
    int kind_ = -1; // mesure en cours
    Axes reference_;
    unsigned long long sinceMs_ = 0;
};

} // namespace engine
