#pragma once
// Injection d'événements souris et clavier dans DirectInput : le jeu lit ses entrées via
// IDirectInputDevice8 (GetDeviceData tamponné / GetDeviceState). Les fonctions sont trouvées sur un
// périphérique souris factice (pas d'adresse en dur) puis détournées ; les événements du
// pointeur VR sont ajoutés à ceux de la vraie souris.
#include <cstdint>
#include <string>

namespace input {

bool InstallDInputHooks();
void RemoveDInputHooks();

// Souris. Bouton : 0 = gauche, 1 = droit. Molette : crans, positif = vers le haut.
// Mouvement : relatif, en unités de souris (comme une vraie souris).
void InjectMouseButton(int button, bool down);
void InjectMouseWheel(int notches);
void InjectMouseMove(int dx, int dy);
// Nombre de lectures de l'état de la souris par le jeu : une injection faite avant est prise en compte
unsigned MouseReads();

// Vraie souris (pas nos injections) : mouvement lu par le jeu en état (combat) depuis le
// dernier appel, déjà appliqué à sa caméra. Consommé par le rendu de la scène.
void TakeRealMouseMotion(int& dx, int& dy);
// Vraie souris lue en événements (menus) depuis le dernier appel : curseur du mode classique
void TakeRealCursorMotion(int& dx, int& dy);

// Mode classique (réglage expérimental « rotation à la souris ») : la vraie souris ou le vrai
// clavier a servi plus récemment que les manettes -> le jeu se joue comme sans VR (animations et
// coups du jeu, visée au regard), seule la tête reste suivie. Une commande des manettes y met fin.
void NoteControllerActivity();
bool ClassicMode();

// Clavier : code DIK_* (dinput.h), appuyé / relâché
void InjectKey(int dik, bool down);
// Script de test : touche tenue jusqu'à son relâchement par le script (les manettes, qui
// relâchent à chaque image les touches de déplacement, ne l'annulent pas)
void HoldScriptKey(int dik, bool down);

// Relâche tout ce qui est tenu (changement de mode, perte de la session)
void ReleaseAllInjected();

// Script de test : boutons et touches injectés encore tenus (« boutons 0 1, touches 0x11 »), chaîne vide
// si aucun ; événements en attente de lecture par le jeu
std::string InjectedHeld(size_t& queued);

} // namespace input
