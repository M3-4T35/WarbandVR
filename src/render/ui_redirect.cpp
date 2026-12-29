#include "render/ui_redirect.h"
#include "util/log.h"
#include "util/test_env.h"

#include <d3d9.h>

#include <atomic>

namespace render {
namespace {

std::atomic<IDirect3DDevice9*> g_gameDevice{nullptr};

IDirect3DTexture9* g_uiTexture = nullptr;
IDirect3DSurface9* g_uiSurface = nullptr;
IDirect3DDevice9* g_uiOwner = nullptr;
UINT g_uiWidth = 0;
UINT g_uiHeight = 0;

IDirect3DSurface9* g_savedTarget = nullptr; // cible d'origine pendant la redirection
// Antialiasing MSAA sans post-effets : le back buffer et son tampon de profondeur sont
// multi-échantillonnés, pas notre texture. D3D9 exige le même multi-échantillonnage pour la cible et
// la profondeur, sinon rien ne se dessine : l'interface était absente. Tampon de profondeur simple
// à nous pendant la redirection.
IDirect3DSurface9* g_uiDepth = nullptr;
D3DFORMAT g_uiDepthFormat = D3DFMT_UNKNOWN;
IDirect3DSurface9* g_savedDepth = nullptr; // profondeur d'origine (multi-échantillonnée) remplacée
bool g_depthFailed = false;
bool g_depthLogged = false;
bool g_active = false;
bool g_stereoFrame = false;
bool g_uiRendered = false;
bool g_failed = false;
bool g_logged = false;

void ReleaseUiTarget()
{
    if (g_uiSurface)
        g_uiSurface->Release();
    if (g_uiTexture)
        g_uiTexture->Release();
    if (g_uiDepth)
        g_uiDepth->Release();
    g_uiSurface = nullptr;
    g_uiTexture = nullptr;
    g_uiDepth = nullptr;
    g_uiDepthFormat = D3DFMT_UNKNOWN;
    g_uiOwner = nullptr;
    g_uiWidth = g_uiHeight = 0;
}

// Profondeur simple de la taille de la texture d'interface, au format de celle du jeu
bool EnsureUiDepth(IDirect3DDevice9* device, D3DFORMAT format)
{
    if (g_uiDepth && g_uiDepthFormat == format)
        return true;
    if (g_depthFailed)
        return false;
    if (g_uiDepth)
        g_uiDepth->Release();
    g_uiDepth = nullptr;
    // Sans « discard » : le contenu doit survivre au retour à la profondeur du jeu entre deux contextes
    // d'interface de la même image (ceux qui n'effacent pas la profondeur dessinent sur la précédente)
    const HRESULT hr = device->CreateDepthStencilSurface(g_uiWidth, g_uiHeight, format, D3DMULTISAMPLE_NONE, 0,
                                                         FALSE, &g_uiDepth, nullptr);
    if (FAILED(hr)) {
        LOG_RENDER("ERREUR : profondeur de l'interface %ux%u (format %d) non creee : 0x%08lX", g_uiWidth, g_uiHeight,
                   format, static_cast<unsigned long>(hr));
        g_uiDepth = nullptr;
        g_depthFailed = true;
        return false;
    }
    g_uiDepthFormat = format;
    return true;
}

// Profondeur liée multi-échantillonnée : remplacée par la nôtre le temps de la redirection.
// clearDepth : le contexte demande l'effacement de la profondeur ; le moteur l'a fait avant ce dessin
// (rglRenderContext::activate), donc sur la profondeur du jeu, pas sur la nôtre : on le refait.
void ReplaceDepth(IDirect3DDevice9* device, bool clearDepth)
{
    if (testenv::Disabled("ui_depth"))
        return;
    IDirect3DSurface9* depth = nullptr;
    if (FAILED(device->GetDepthStencilSurface(&depth)) || !depth)
        return;
    D3DSURFACE_DESC desc{};
    depth->GetDesc(&desc);
    if (desc.MultiSampleType == D3DMULTISAMPLE_NONE || !EnsureUiDepth(device, desc.Format)) {
        depth->Release();
        return;
    }
    g_savedDepth = depth; // référence gardée jusqu'à EndUiRedirect
    device->SetDepthStencilSurface(g_uiDepth);
    if (!g_uiRendered || clearDepth) {
        const bool stencil = desc.Format == D3DFMT_D24S8 || desc.Format == D3DFMT_D24FS8 ||
                             desc.Format == D3DFMT_D15S1 || desc.Format == D3DFMT_D24X4S4;
        device->Clear(0, nullptr, D3DCLEAR_ZBUFFER | (stencil ? D3DCLEAR_STENCIL : 0), 0, 1.0f, 0);
    }
    if (!g_depthLogged) {
        LOG_RENDER("interface : profondeur multi-echantillonnee du jeu (MSAA x%d) remplacee par une simple pendant "
                   "son rendu",
                   static_cast<int>(desc.MultiSampleType));
        g_depthLogged = true;
    }
}

// Texture d'interface de la taille de la cible d'origine
bool EnsureUiTarget(IDirect3DDevice9* device, IDirect3DSurface9* like)
{
    D3DSURFACE_DESC desc{};
    like->GetDesc(&desc);
    if (g_uiSurface && device == g_uiOwner && desc.Width == g_uiWidth && desc.Height == g_uiHeight)
        return true;
    ReleaseUiTarget();
    HRESULT hr = device->CreateTexture(desc.Width, desc.Height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8,
                                       D3DPOOL_DEFAULT, &g_uiTexture, nullptr);
    if (FAILED(hr)) {
        LOG_RENDER("ERREUR : texture d'interface %ux%u non creee : 0x%08lX", desc.Width, desc.Height,
                   static_cast<unsigned long>(hr));
        return false;
    }
    g_uiTexture->GetSurfaceLevel(0, &g_uiSurface);
    g_uiOwner = device;
    g_uiWidth = desc.Width;
    g_uiHeight = desc.Height;
    LOG_RENDER("texture d'interface %ux%u creee", desc.Width, desc.Height);
    return true;
}

} // namespace

void ReleaseUiForReset()
{
    if (g_uiTexture)
        LOG_RENDER("Reset : texture d'interface liberee");
    ReleaseUiTarget();
    g_depthFailed = false; // nouvel essai de création après le Reset (taille, format ou mémoire changés)
}

void SetGameDevice(IDirect3DDevice9* device)
{
    g_gameDevice = device;
}

IDirect3DDevice9* GameDevice()
{
    return g_gameDevice;
}

void MarkStereoFrame()
{
    g_stereoFrame = true;
}

bool BeginUiRedirect(bool clearDepth)
{
    IDirect3DDevice9* device = g_gameDevice;
    if (!g_stereoFrame || g_failed || g_active || !device)
        return false;

    IDirect3DSurface9* current = nullptr;
    if (FAILED(device->GetRenderTarget(0, &current)) || !current)
        return false;
    if (!EnsureUiTarget(device, current)) {
        current->Release();
        g_failed = true;
        LOG_RENDER("redirection de l'interface desactivee");
        return false;
    }
    g_savedTarget = current; // garde la référence jusqu'à EndUiRedirect
    device->SetRenderTarget(0, g_uiSurface);
    ReplaceDepth(device, clearDepth);
    // Plusieurs contextes d'interface par frame : on ne vide qu'au premier
    if (!g_uiRendered)
        device->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_ARGB(0, 0, 0, 0), 1.0f, 0);
    g_active = true;
    if (!g_logged) {
        LOG_RENDER("interface redirigee vers la texture d'interface (thread %lu)", GetCurrentThreadId());
        g_logged = true;
    }
    return true;
}

void EndUiRedirect()
{
    if (!g_active)
        return;
    g_active = false;
    if (IDirect3DDevice9* device = g_gameDevice) {
        device->SetRenderTarget(0, g_savedTarget);
        if (g_savedDepth)
            device->SetDepthStencilSurface(g_savedDepth);
    }
    g_savedTarget->Release();
    g_savedTarget = nullptr;
    if (g_savedDepth)
        g_savedDepth->Release();
    g_savedDepth = nullptr;
    g_uiRendered = true;
}

IDirect3DSurface9* FilterRenderTarget(DWORD index, IDirect3DSurface9* surface)
{
    if (g_active && index == 0 && surface == g_savedTarget)
        return g_uiSurface;
    return surface;
}

IDirect3DSurface9* FilterDepthStencil(IDirect3DSurface9* surface)
{
    if (g_active && g_savedDepth && surface == g_savedDepth)
        return g_uiDepth;
    return surface;
}

IDirect3DSurface9* UiSurfaceForFrame()
{
    return g_uiRendered ? g_uiSurface : nullptr;
}

void EndFrame()
{
    g_stereoFrame = false;
    g_uiRendered = false;
}

} // namespace render
