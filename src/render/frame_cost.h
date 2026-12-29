#pragma once
// Temps de rendu d'une image du jeu, mesuré par la carte graphique (timestamps D3D9) du premier contexte de
// l'image au Present : l'attente du limiteur n'y est pas. Sert à savoir, à cadence réduite, si la machine
// tiendrait la cadence supérieure sans l'essayer (xr/pacing).

struct IDirect3DDevice9;

namespace render::cost {

// Thread de rendu du jeu
void BeginContext();                          // avant chaque contexte ; seul le premier de l'image compte
void BeforePresent(IDirect3DDevice9* device); // avant le Present d'origine
void ReleaseForReset();                       // avant IDirect3DDevice9::Reset

// Tout thread : moyenne glissante en ms, 0 = inconnu
float FrameMs();

} // namespace render::cost
