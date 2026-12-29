#include "render/frame_cost.h"
#include "util/config.h"
#include "util/log.h"

#include <d3d9.h>

#include <atomic>
#include <mutex>

namespace render::cost {
namespace {

constexpr int kRing = 6;
struct Frame {
    IDirect3DQuery9 *disjoint = nullptr, *freq = nullptr, *start = nullptr, *end = nullptr;
    bool issued = false;
};
std::mutex g_mutex; // Reset peut venir d'un autre chemin que Present
Frame g_ring[kRing];
int g_current = 0;
bool g_started = false; // image commencée (premier contexte vu)
bool g_failed = false;
IDirect3DDevice9* g_device = nullptr;
std::atomic<float> g_ms{0};

void Release()
{
    for (Frame& f : g_ring) {
        for (IDirect3DQuery9** q : {&f.disjoint, &f.freq, &f.start, &f.end})
            if (*q) {
                (*q)->Release();
                *q = nullptr;
            }
        f.issued = false;
    }
    g_device = nullptr;
    g_started = false;
}

bool Create(IDirect3DDevice9* device)
{
    for (Frame& f : g_ring)
        if (FAILED(device->CreateQuery(D3DQUERYTYPE_TIMESTAMPDISJOINT, &f.disjoint)) ||
            FAILED(device->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &f.freq)) ||
            FAILED(device->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &f.start)) ||
            FAILED(device->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &f.end))) {
            Release();
            return false;
        }
    g_device = device;
    return true;
}

// Résultats de l'image qui occupait cet emplacement, vieille de kRing images ; pas prêts : ignorés
void Collect(Frame& f)
{
    if (!f.issued)
        return;
    f.issued = false;
    BOOL disjoint = TRUE;
    UINT64 freq = 0, start = 0, end = 0;
    if (f.disjoint->GetData(&disjoint, sizeof(disjoint), 0) != S_OK || f.freq->GetData(&freq, sizeof(freq), 0) != S_OK ||
        f.start->GetData(&start, sizeof(start), 0) != S_OK || f.end->GetData(&end, sizeof(end), 0) != S_OK ||
        disjoint || !freq || end <= start)
        return;
    const float ms = static_cast<float>(static_cast<double>(end - start) * 1000.0 / static_cast<double>(freq));
    if (ms > 250)
        return; // blocage (chargement), pas un temps de rendu
    const float old = g_ms;
    g_ms = old > 0 ? old + (ms - old) * 0.05f : ms;
}

} // namespace

void BeginContext()
{
    std::lock_guard lock(g_mutex);
    // Le diagnostic debug_frame_profile a ses propres requêtes : jamais deux mesures imbriquées
    if (g_started || !g_device || config::GetBool(config::Id::DebugFrameProfile))
        return;
    Frame& f = g_ring[g_current];
    Collect(f);
    f.disjoint->Issue(D3DISSUE_BEGIN);
    f.start->Issue(D3DISSUE_END);
    g_started = true;
}

void BeforePresent(IDirect3DDevice9* device)
{
    std::lock_guard lock(g_mutex);
    if (g_started && device == g_device) {
        Frame& f = g_ring[g_current];
        f.end->Issue(D3DISSUE_END);
        f.freq->Issue(D3DISSUE_END);
        f.disjoint->Issue(D3DISSUE_END);
        f.issued = true;
        g_started = false;
        g_current = (g_current + 1) % kRing;
    }
    if (device && device != g_device && !g_failed) {
        Release();
        if (!Create(device)) {
            g_failed = true;
            ::vrlog::Write("[render]", "temps de rendu non mesurable (timestamps D3D9 absents) : cadence reglee par essais");
        }
    }
}

void ReleaseForReset()
{
    std::lock_guard lock(g_mutex);
    Release();
}

float FrameMs()
{
    return g_ms;
}

} // namespace render::cost
