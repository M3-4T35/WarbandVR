#include "render/msaa_resolve.h"
#include "util/log.h"
#include "util/test_env.h"

#include <atomic>
#include <mutex>

namespace render::msaa {
namespace {

// Résolution notée : surfaces tenues (AddRef) jusqu'à son usage
struct Resolve {
    StretchRectFn original = nullptr;
    IDirect3DDevice9* device = nullptr;
    IDirect3DSurface9* src = nullptr;
    IDirect3DSurface9* dst = nullptr;
    D3DTEXTUREFILTERTYPE filter = D3DTEXF_NONE;

    explicit operator bool() const { return src != nullptr; }
    void Release()
    {
        if (src)
            src->Release();
        if (dst)
            dst->Release();
        *this = Resolve{};
    }
    // Transfert des références
    Resolve Take()
    {
        Resolve r = *this;
        *this = Resolve{};
        return r;
    }
};

// Le device du jeu n'est utilisé que par son thread de rendu, mais Reset peut venir d'un autre
// thread : état commun protégé. Pile : un renderContext imbriqué ne prend pas la résolution du
// contexte qui l'englobe.
constexpr int kDepth = 4;
std::mutex g_mutex;
Resolve g_noted;         // dernière résolution du moteur, pas encore rattachée à un contexte
Resolve g_stack[kDepth]; // résolution à refaire à la fin de chaque renderContext en cours
int g_depth = 0;
thread_local int t_ignore = 0; // nos propres copies

std::atomic<bool> g_loggedFix{false};
std::atomic<bool> g_loggedMismatch{false};
std::atomic<bool> g_loggedFail{false};

// Cible 0 actuelle du device == surface ?
bool IsCurrentTarget(IDirect3DDevice9* device, IDirect3DSurface9* surface)
{
    IDirect3DSurface9* rt = nullptr;
    const bool same = SUCCEEDED(device->GetRenderTarget(0, &rt)) && rt == surface;
    if (rt)
        rt->Release();
    return same;
}

} // namespace

IgnoreScope::IgnoreScope()
{
    ++t_ignore;
}

IgnoreScope::~IgnoreScope()
{
    --t_ignore;
}

void NoteStretchRect(StretchRectFn original, IDirect3DDevice9* device, IDirect3DSurface9* src, const RECT* srcRect,
                     IDirect3DSurface9* dst, const RECT* dstRect, D3DTEXTUREFILTERTYPE filter)
{
    if (t_ignore || !original || !device || !src || !dst || srcRect || dstRect)
        return;
    // Résolution : source multi-échantillonnée entière vers une cible simple de même taille
    D3DSURFACE_DESC sd{}, dd{};
    if (FAILED(src->GetDesc(&sd)) || sd.MultiSampleType == D3DMULTISAMPLE_NONE)
        return;
    if (FAILED(dst->GetDesc(&dd)) || dd.MultiSampleType != D3DMULTISAMPLE_NONE || dd.Width != sd.Width ||
        dd.Height != sd.Height)
        return;
    src->AddRef();
    dst->AddRef();
    Resolve old;
    {
        const std::lock_guard lock(g_mutex);
        old = g_noted.Take();
        g_noted = {original, device, src, dst, filter};
    }
    old.Release();
}

void BeginContext(bool postFx)
{
    Resolve r;
    {
        const std::lock_guard lock(g_mutex);
        r = g_noted.Take();
    }
    if (r && testenv::Disabled("msaa_resolve")) // essai comparatif : comportement du moteur seul
        r.Release();
    // Le moteur ne résout que pour un contexte à post-effets, juste avant de le dessiner dans la
    // source de la résolution (cible déjà en place)
    if (r && (!postFx || !IsCurrentTarget(r.device, r.src))) {
        if (postFx && !g_loggedMismatch.exchange(true))
            LOG_RENDER("MSAA : resolution du moteur notee, mais le contexte suivant ne dessine pas dans sa source "
                       "(non refaite)");
        r.Release();
    }
    Resolve stale;
    {
        const std::lock_guard lock(g_mutex);
        if (g_depth < kDepth) {
            stale = g_stack[g_depth].Take();
            g_stack[g_depth] = r.Take();
        }
        ++g_depth;
    }
    stale.Release();
    r.Release(); // pile pleine (imbrication anormale) : non refaite
}

void EndContext()
{
    Resolve r;
    {
        const std::lock_guard lock(g_mutex);
        if (g_depth > 0 && --g_depth < kDepth)
            r = g_stack[g_depth].Take();
    }
    if (!r)
        return;
    // renderContext a pu changer de cible (passe de profondeur) : il remet celle du moteur
    if (IsCurrentTarget(r.device, r.src)) {
        const HRESULT hr = r.original(r.device, r.src, nullptr, r.dst, nullptr, r.filter);
        if (SUCCEEDED(hr)) {
            if (!g_loggedFix.exchange(true)) {
                D3DSURFACE_DESC d{};
                r.src->GetDesc(&d);
                LOG_RENDER("MSAA x%d avec post-effets : scene resolue apres son dessin (%ux%u) : chaque contexte "
                           "(chaque oeil) a ses propres post-effets",
                           static_cast<int>(d.MultiSampleType), d.Width, d.Height);
            }
        } else if (!g_loggedFail.exchange(true)) {
            LOG_RENDER("ERREUR : MSAA : resolution apres le dessin en echec (0x%08lX)", static_cast<unsigned long>(hr));
        }
    }
    r.Release();
}

void EndFrame()
{
    Resolve r;
    {
        const std::lock_guard lock(g_mutex);
        r = g_noted.Take();
    }
    r.Release();
}

void ReleaseForReset()
{
    Resolve held[kDepth + 1];
    {
        const std::lock_guard lock(g_mutex);
        held[0] = g_noted.Take();
        for (int i = 0; i < kDepth; ++i)
            held[i + 1] = g_stack[i].Take();
    }
    for (Resolve& r : held)
        r.Release();
}

} // namespace render::msaa
