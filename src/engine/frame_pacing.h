#pragma once

namespace engine {

// Cadence du jeu. Le moteur limite ses images avec un temps minimal par image
// (CD3DApplication::SetMinFrameTime, réglé d'après iMaxFrameRate au démarrage). En rendu
// alterné, chaque image ne sert qu'un œil : pour une cadence régulière, le jeu doit produire
// un multiple exact de la fréquence du casque. Trouvé par signature ; sans effet sinon.
bool InitFramePacing();
// Images par seconde maximales du jeu (tout thread)
bool SetGameMaxFps(double fps);
// Écart (secondes, quelques %) ajouté à la durée des prochaines images : cale le jeu entre deux frames du casque
// (xr/pacing, PhaseLock). Sans trace dans le log ; remis à 0 par SetGameMaxFps. Appliqué par EnforceGameMaxFps.
void SetGameFrameOffset(double seconds);
// À appeler régulièrement (à chaque frame du casque) : applique l'écart et rétablit notre limite si le jeu a remis la sienne (options du jeu,
// redimensionnement de la fenêtre)
void EnforceGameMaxFps();

} // namespace engine
