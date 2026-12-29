#pragma once
// Panneau des touches des manettes, à droite de l'écran virtuel quand le menu Échap du jeu est ouvert
// (bataille, ville, carte de campagne) : voir, modifier, remettre par défaut, exporter et importer.
#include "xr/gdi_layer.h"
#include "xr/mapping_view.h"

namespace xr {

class MappingPanel {
public:
    void Init(XrSession session, ID3D11Device* device, ID3D11DeviceContext* context, int64_t format);
    void Shutdown();

    // Position : bord gauche contre le bord droit de l'écran virtuel, tourné vers le joueur
    struct Place {
        XrPosef pose{};
        float width = 0, height = 0;
    };
    static Place PlaceFor(float screenDistance, float screenWidth);

    // Par frame, panneau affiché. hover : pointeur sur le panneau en (u, v) ; click : nouvel appui.
    // true : l'affectation a changé.
    bool Update(bindings::Family family, config::Lang lang, bool hover, float u, float v, bool click);
    void Hidden();
    bool Layer(XrSpace space, const Place& place, XrCompositionLayerQuad& layer);

private:
    GdiLayer layer_;
    MappingView view_;
    bool dirty_ = true;
};

} // namespace xr
