#include "xr/xr_mapping.h"
#include "util/config.h"

#include <cmath>

namespace xr {

void MappingPanel::Init(XrSession session, ID3D11Device* device, ID3D11DeviceContext* context, int64_t format)
{
    layer_.Init(session, device, context, format, MappingView::kWidth, MappingView::kHeight, "touches");
    dirty_ = true;
}

void MappingPanel::Shutdown()
{
    layer_.Shutdown();
}

MappingPanel::Place MappingPanel::PlaceFor(float screenDistance, float screenWidth)
{
    constexpr float kAngle = 0.785f; // 45 degrés
    Place p;
    p.width = 0.85f * screenDistance; // même taille apparente quelle que soit la distance de l'écran
    p.height = p.width * MappingView::kHeight / MappingView::kWidth;
    const float c = std::cos(kAngle), s = std::sin(kAngle);
    p.pose.position = {screenWidth / 2 + 0.03f * screenDistance + p.width / 2 * c, 0.0f, -screenDistance + p.width / 2 * s};
    p.pose.orientation = {0.0f, -std::sin(kAngle / 2), 0.0f, std::cos(kAngle / 2)};
    return p;
}

bool MappingPanel::Update(bindings::Family family, config::Lang lang, bool hover, float u, float v, bool click)
{
    view_.Configure(family, lang, config::DefaultPath());
    dirty_ |= view_.Update(hover, u, v, click);
    return view_.TakeChanged();
}

void MappingPanel::Hidden()
{
    view_.Close();
}

bool MappingPanel::Layer(XrSpace space, const Place& place, XrCompositionLayerQuad& layer)
{
    if (dirty_) {
        if (HDC dc = layer_.BeginDraw()) {
            view_.Draw(dc);
            GdiFlush();
            uint32_t* px = layer_.Pixels(); // GDI n'écrit pas l'alpha : panneau opaque
            for (int i = 0; i < MappingView::kWidth * MappingView::kHeight; ++i)
                px[i] |= 0xFF000000u;
            dirty_ = !layer_.Commit();
        }
        if (!layer_.HasImage())
            return false;
    }
    layer_.Fill(space, place.pose, place.width, layer);
    return true;
}

} // namespace xr
