#pragma once
// Antialiasing MSAA avec post-effets (HDR, profondeur de champ, FXAA).
//
// Le moteur (rglRenderer::render) rend alors la scène dans une cible multi-échantillonnée qu'il
// résout (StretchRect) vers la texture de scène lue par les post-effets... AVANT de dessiner le
// contexte, pas après : les post-effets d'un contexte montrent l'image du contexte rendu juste
// avant. Sur écran : une image de retard, invisible. En stéréo, chaque œil recevait l'image de
// l'autre (vraie stéréo : l'œil droit est rendu avant le gauche, les deux partagent ces cibles ;
// rendu alterné : l'image précédente est celle de l'autre œil).
//
// Correction : la résolution du moteur, notée au passage (hook de StretchRect : source
// multi-échantillonnée vers une cible simple de même taille, juste avant le dessin d'un contexte à
// post-effets qui dessine dans cette source), est refaite à la fin de rglRenderer::renderContext,
// avant les post-effets de ce contexte.
#include <d3d9.h>

namespace render::msaa {

using StretchRectFn = HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*, IDirect3DSurface9*, const RECT*,
                                                  IDirect3DSurface9*, const RECT*, D3DTEXTUREFILTERTYPE);

// Hook de IDirect3DDevice9::StretchRect, après l'appel d'origine réussi (original : la fonction
// d'origine, pour refaire la copie sans repasser par le hook)
void NoteStretchRect(StretchRectFn original, IDirect3DDevice9* device, IDirect3DSurface9* src, const RECT* srcRect,
                     IDirect3DSurface9* dst, const RECT* dstRect, D3DTEXTUREFILTERTYPE filter);

// Thread de rendu, au début et à la fin de rglRenderer::renderContext. postFx : le contexte a ses
// post-effets actifs (seuls ceux-là sont résolus par le moteur)
void BeginContext(bool postFx);
void EndContext();

// Present : résolution notée sans contexte derrière, oubliée
void EndFrame();

// Avant Reset : plus aucune référence sur les surfaces du moteur (D3DPOOL_DEFAULT : un device D3D9
// classique refuse Reset tant qu'il en reste, cas de Proton / DXVK)
void ReleaseForReset();

// Nos propres StretchRect (copies pour le casque) : pas à noter
struct IgnoreScope {
    IgnoreScope();
    ~IgnoreScope();
    IgnoreScope(const IgnoreScope&) = delete;
    IgnoreScope& operator=(const IgnoreScope&) = delete;
};

} // namespace render::msaa
