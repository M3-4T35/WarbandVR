#pragma once
// Casque et manettes simulés pour les essais sans matériel (idée reprise de sr2-vr) : le script
// d'essai (input/test_script) impose la tête, la pose de chaque main (gestes compris) et l'état des
// boutons d'une manette Touch. xr_controls les lit à la place des vraies manettes, par les
// associations du profil Touch : mêmes chemins que pour un joueur.

namespace input::sim {

// Main 0 (gauche) ou 1 (droite). Direction en degrés depuis l'avant de la tête (yaw : vers la
// droite, pitch : vers le haut) ; position en mètres dans le repère de la tête (x droite, y haut,
// z arrière). ms > 0 : mouvement régulier depuis la pose actuelle (geste).
struct HandTest {
    float yaw = 0, pitch = 0, x = 0, y = 0, z = 0;
};
HandTest DefaultHand(int hand); // à hauteur de poitrine, un peu devant et sur le côté
void SetHand(int hand, bool active, const HandTest& target = {}, unsigned ms = 0);
bool Hand(int hand, HandTest& out); // pose à cet instant
// Écart entre la poignée et le rayon de visée (degrés, poignée vers le haut), comme sur les vraies manettes
void SetGripTilt(float degrees);
float GripTilt();

// Manette pointée sur un point (0..1, 0..1) de l'écran virtuel ou de la carte, dans les menus
// panel : point du panneau des touches, à droite de l'écran
void SetPoint(int hand, bool active, float u = 0, float v = 0, bool panel = false);
bool Point(int hand, float& u, float& v, bool& panel);

// Commande de la manette, par son chemin OpenXR relatif à la main (« input/trigger/value »,
// « input/thumbstick/x »...) : 0..1, sticks -1..1
void SetControl(int hand, const char* path, float value);
float Control(int hand, const char* path);
bool AnyControl(); // au moins une commande non nulle

// Profil simulé : partie du nom OpenXR (« touch_controller » par défaut, « vive_controller »...)
void SetProfile(const char* name);
const char* Profile();

void Reset(); // tout relâché, mains rendues aux manettes

// Tête simulée : pose imposée (degrés ; roulis > 0 = tête penchée à gauche, tangage > 0 = vers le haut,
// cap > 0 = vers la gauche) et écrans inclinés (chaque œil tourné vers l'extérieur, comme les Pimax)
struct HeadTest {
    float roll = 0, pitch = 0, yaw = 0, cant = 0;
    unsigned version = 0; // change à chaque commande ; 0 = jamais imposée
};
void SetHead(float roll, float pitch, float yaw);
void SetCant(float degrees);
// Tête qui balaie en continu : cap = amplitude * sin, une période par period ms (0 : arrêt)
void SetSweep(float amplitude, float periodMs);
bool Sweep(float& amplitude, float& periodMs);
HeadTest Head();

} // namespace input::sim
