#pragma once
// Fenêtre du jeu : WSE2 tourne en fenêtré et rend à la taille de la zone cliente. Pour la VR
// on la redimensionne à la résolution recommandée par le casque (presque carrée), ce qui
// fait refaire au jeu son rendu à cette taille (Reset du device).
#include <windows.h>

namespace render {

// Fenêtre de rendu du jeu (hDeviceWindow), renseignée au premier Present
void SetGameWindow(HWND window);
HWND GameWindow();

// Redimensionne la zone cliente de la fenêtre du jeu (appelable depuis n'importe quel
// thread). Lève la limite de taille de Windows (taille de l'écran) si nécessaire.
// Renvoie false si la fenêtre du jeu n'est pas encore connue (à retenter).
bool ResizeGameWindow(UINT clientWidth, UINT clientHeight);

// Met la fenêtre du jeu au premier plan : DirectInput ne donne la souris au jeu que s'il a
// le focus. Renvoie true si le jeu est au premier plan.
bool BringGameToFront();
bool GameInFront(); // la fenêtre du jeu est au premier plan (ou inconnue)

// Rotation à la souris : la fenêtre du jeu dépasse l'écran (résolution du casque) et le jeu
// recentre le curseur en son milieu, souvent hors de l'écran : le curseur bute sur le bord et les
// clics partent vers le bureau. Pendant le combat (signalé par le rendu de la scène), le curseur
// est confiné à la partie visible de la zone cliente.
void RequestCursorConfine();      // thread du jeu : scène de combat rendue cette image
// Thread XR, à chaque tour : pose / lève le confinement ; always = aussi hors combat (mode classique)
void MaintainCursorConfine(bool enabled, bool always);
void ReleaseCursorConfine();

// Déchargement de la DLL : rend à la fenêtre sa procédure d'origine
void RestoreGameWindow();

} // namespace render
