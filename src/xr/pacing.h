#pragma once
// Cadence du jeu calée sur le casque : logique pure (ni OpenXR ni moteur), essayée par tests/unit_tests.cpp.
//
// LevelControl choisit une paire d'images (gauche + droite) toutes les 1, 2 ou 3 frames du casque, le niveau le
// plus rapide que la machine tient. PhaseLock cale l'arrivée des paires entre deux frames du casque : à la bonne
// cadence mais sans phase fixe, une paire arrivait tantôt juste avant, tantôt juste après la frame qui devait la
// prendre, d'où une paire sautée puis une répétée, même sur une machine assez rapide.
#include <cstdint>

namespace xr {

class LevelControl {
public:
    static constexpr int kMaxLevel = 3;
    enum class Event { None, Down, ProbeStart, ProbeKept, ProbeFailed };

    // Repart du niveau le plus rapide
    void Reset(double nowMs, uint64_t frames);
    // Mesure interrompue (menu, chargement, autre scène) : niveau gardé, fenêtre à refaire
    void Pause(double nowMs, uint64_t frames);
    // À chaque frame du casque. frames : images du jeu depuis le début ; fullFps : images par seconde du jeu au
    // niveau 1 ; costMs : temps de rendu mesuré d'une image (0 = inconnu)
    Event Update(double nowMs, uint64_t frames, double fullFps, double costMs);

    int Level() const { return level_; }
    double MeasuredFps() const { return measuredFps_; } // dernière mesure, à l'origine de l'événement
    double NextProbeMs() const { return backoffMs_; }

private:
    static constexpr double kFreezeMs = 250; // sans image plus longtemps : blocage (disque...), pas un manque de puissance
    static constexpr double kGraceMs = 2000; // début de scène : apparition des soldats, chargements
    static constexpr double kWindowMs = 1500;
    static constexpr double kHolds = 0.90;   // 68 images/s au lieu de 72 valent mieux que 36
    static constexpr double kSevere = 0.75;  // loin du compte : baisse après 6 s au lieu de 10
    static constexpr int kSevereWindows = 4, kLowWindows = 7;
    static constexpr double kProbeSettleMs = 500, kProbeEarlyMs = 1500, kProbeMs = 4500;
    static constexpr double kProbeHolds = 0.95, kProbeEarly = 0.80;
    static constexpr double kFirstProbeMs = 20000, kMaxProbeMs = 300000;
    static constexpr double kProvenMs = 60000; // remontée tenue moins longtemps : comptée comme un échec
    static constexpr double kCostRoom = 0.85;  // rendu plus long que cette part du temps disponible : essai inutile
    static constexpr double kBlindProbeMs = 120000; // essai quand même au bout de ce temps (la mesure se trompe peut-être)

    void StartWindow(double nowMs, uint64_t frames);
    void Lower(double nowMs, uint64_t frames);

    int level_ = 1;
    int low_ = 0, severe_ = 0;
    bool probing_ = false;
    double measuredFps_ = 0;
    double windowAt_ = 0, seenAt_ = 0, frozenMs_ = 0;
    uint64_t windowFrames_ = 0, seenFrames_ = 0;
    double raisedAt_ = -1e12;
    double probeAt_ = 0, blindAt_ = 0, blindMs_ = kBlindProbeMs;
    double backoffMs_ = kFirstProbeMs;
};

class PhaseLock {
public:
    void Reset() { correction_ = 0, locked_ = false; }
    // Une paire vient d'être prise, ageMs après être devenue disponible : correction (ms) à ajouter à la durée
    // de la paire suivante pour que les prochaines arrivent au milieu de la frame du casque
    double Update(double ageMs, double periodMs);
    double Correction() const { return correction_; }
    bool Locked() const { return locked_; } // à moins d'un quart de frame de la cible

private:
    static constexpr double kTarget = 0.5; // part de la frame : autant de marge pour une paire en avance ou en retard
    // L'effet d'une correction se voit deux ou trois paires plus tard : gain sans dépassement
    static constexpr double kGain = 0.10;
    static constexpr double kMaxStep = 0.08; // part de la frame, par paire
    double correction_ = 0;
    bool locked_ = false;
};

} // namespace xr
