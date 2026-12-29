// Session OpenXR (runtime Meta via Quest Link) sur un device D3D11 dédié.
//
// Hors mission, l'image du jeu est affichée sur un quad (écran virtuel) fixe dans l'espace
// LOCAL, à 2 m devant la position de la tête au démarrage. En mission, le jeu rend
// alternativement l'œil gauche et l'œil droit (rendu alterné) : chaque œil a sa swapchain
// et est soumis dans un calque de projection avec la pose et le champ de vue de son rendu.
// Tout tourne dans un thread à part : xrWaitFrame cadence ce thread au rythme du casque
// sans ralentir le jeu. Il publie aussi la pose de la tête pour le rendu du jeu.
// Avant tout en-tête OpenXR (xr_hands.h l'inclut aussi) : API D3D11 et extensions Windows
#define XR_USE_GRAPHICS_API_D3D11
#define XR_USE_PLATFORM_WIN32
#include "xr/xr_session.h"
#include "render/d3d9_hook.h"
#include "render/frame_share.h"
#include "render/game_window.h"
#include "input/dinput_hook.h"
#include "input/pointer.h"
#include "input/sim_hands.h"
#include "util/config.h"
#include "util/log.h"
#include "util/test_env.h"
#include "xr/eye_check.h"
#include "xr/xr_hands.h"
#include "xr/xr_controls.h"
#include "xr/xr_keyboard.h"
#include "xr/xr_mapping.h"
#include "xr/xr_radial.h"
#include "engine/escape_menu.h"
#include "engine/text_input.h"
#include "engine/audio_route.h"
#include "engine/frame_pacing.h"
#include "render/frame_cost.h"
#include "render/frame_profile.h"
#include "xr/pacing.h"
#include "engine/true_stereo.h"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <tlhelp32.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define LOG_XR(...) ::vrlog::Write("[xr]", __VA_ARGS__)

namespace xr {

// Applique les réglages à l'état partagé (au démarrage : aussi la source du réticule)
void ApplyConfigToState(bool startup);

namespace {

// Écran virtuel : largeur en mètres et distance devant l'utilisateur
float ScreenWidth() { return config::Get(config::Id::ScreenWidth); }
float ScreenDistance() { return config::Get(config::Id::ScreenDistance); }
// Interface (HUD) pendant la stéréo : écran lié à la tête, largeur et distance en mètres.
// Assez loin pour que les éléments placés sur les soldats (noms) restent proches de leur
// profondeur : un HUD proche paraît dédoublé quand on fixe la scène au loin. Même taille
// apparente qu'un écran de 1,3 m à 1,5 m (~47 degrés).
float HudDistance() { return config::Get(config::Id::HudDistance); }
float HudWidth() { return 2 * HudDistance() * std::tan(config::Get(config::Id::HudAngle) * 3.14159265f / 360.0f); }
constexpr ULONGLONG kStatsIntervalMs = 10000;
// Point du curseur des menus : taille en pixels de sa texture et en mètres sur l'écran
constexpr UINT kCursorPixels = 64;
constexpr float kCursorSize = 0.03f;

std::atomic<bool> g_stop{false};

// Pose de la tête publiée par le thread XR, lue par le thread de rendu du jeu
std::mutex g_headMutex;
HeadPose g_head;
bool g_headValid = false;

// Essais sans casque (tools\smoke_test.ps1 -Fov) : champ de vue imposé, comme celui d'un casque réel
// (variable WARBANDVR_TEST_FOV = "gauche,droite,haut,bas" de l'œil gauche en degrés, l'œil droit en
// miroir). Le pilote null de SteamVR donne un champ de vue symétrique ; les casques réels, non.
bool TestFov(XrFovf out[2])
{
    struct Parsed {
        bool ok = false;
        float f[4]{};
    };
    static const Parsed parsed = [] {
        Parsed p;
        char buf[96]{};
        const DWORD n = GetEnvironmentVariableA("WARBANDVR_TEST_FOV", buf, sizeof(buf));
        p.ok = n > 0 && n < sizeof(buf) && sscanf_s(buf, "%f,%f,%f,%f", &p.f[0], &p.f[1], &p.f[2], &p.f[3]) == 4 &&
               p.f[0] < p.f[1] && p.f[3] < p.f[2];
        return p;
    }();
    if (!parsed.ok)
        return false;
    constexpr float k = 3.14159265f / 180.0f;
    const float* f = parsed.f;
    out[0] = {f[0] * k, f[1] * k, f[2] * k, f[3] * k};
    out[1] = {-f[1] * k, -f[0] * k, f[2] * k, f[3] * k};
    return true;
}

void ApplyTestFov(XrView views[2])
{
    XrFovf fov[2];
    if (TestFov(fov))
        views[0].fov = fov[0], views[1].fov = fov[1];
    // Script d'essai (commande cant) : écrans inclinés, chaque œil tourné vers l'extérieur
    const float cant = input::sim::Head().cant * 3.14159265f / 180.0f;
    if (cant == 0)
        return;
    for (int e = 0; e < 2; ++e) {
        XrQuaternionf& q = views[e].pose.orientation;
        const float s = std::sin((e ? -cant : cant) / 2), c = std::cos(cant / 2);
        q = {q.x * c - q.z * s, q.w * s + q.y * c, q.z * c + q.x * s, q.w * c - q.y * s}; // q * rotation(y)
    }
}

void PublishHead(const XrPosef* head, const XrView* views)
{
    std::lock_guard lock(g_headMutex);
    g_headValid = head != nullptr;
    if (!head)
        return;
    g_head.qx = head->orientation.x, g_head.qy = head->orientation.y, g_head.qz = head->orientation.z,
    g_head.qw = head->orientation.w;
    g_head.px = head->position.x, g_head.py = head->position.y, g_head.pz = head->position.z;
    for (int e = 0; e < 2; ++e) {
        const XrView& v = views[e];
        g_head.eyes[e] = {v.pose.orientation.x, v.pose.orientation.y, v.pose.orientation.z, v.pose.orientation.w,
                          v.pose.position.x,    v.pose.position.y,    v.pose.position.z,
                          v.fov.angleLeft,      v.fov.angleRight,     v.fov.angleUp,
                          v.fov.angleDown};
    }
}

// --- Chien de garde : signale un appel bloquant qui ne rend pas la main -------------

constexpr ULONGLONG kStuckMs = 3000;
std::atomic<const char*> g_phase{nullptr}; // appel en cours dans le thread XR
std::atomic<ULONGLONG> g_phaseSince{0};

struct Phase {
    explicit Phase(const char* name)
    {
        g_phaseSince = GetTickCount64();
        g_phase = name;
    }
    ~Phase() { g_phase = nullptr; }
};

void Watchdog()
{
    const char* stuckIn = nullptr;
    while (!g_stop) {
        Sleep(1000);
        const char* phase = g_phase;
        const ULONGLONG since = g_phaseSince;
        if (phase && GetTickCount64() - since > kStuckMs) {
            if (stuckIn != phase)
                LOG_XR("ALERTE : thread XR bloque dans %s depuis %llu ms", phase, GetTickCount64() - since);
            stuckIn = phase;
        } else if (stuckIn) {
            LOG_XR("thread XR debloque (etait dans %s)", stuckIn);
            stuckIn = nullptr;
        }
    }
}

const char* StateName(XrSessionState s)
{
    switch (s) {
    case XR_SESSION_STATE_IDLE: return "IDLE";
    case XR_SESSION_STATE_READY: return "READY";
    case XR_SESSION_STATE_SYNCHRONIZED: return "SYNCHRONIZED";
    case XR_SESSION_STATE_VISIBLE: return "VISIBLE";
    case XR_SESSION_STATE_FOCUSED: return "FOCUSED";
    case XR_SESSION_STATE_STOPPING: return "STOPPING";
    case XR_SESSION_STATE_LOSS_PENDING: return "LOSS_PENDING";
    case XR_SESSION_STATE_EXITING: return "EXITING";
    default: return "UNKNOWN";
    }
}

class XrApp {
public:
    ~XrApp() { Shutdown(); }
    void Run();
    bool Lost() const { return lost_; }
    bool Started() const { return started_; }
    bool SteamVR() const { return steamVR_; }

private:
    struct EyeChain;
    bool Check(XrResult r, const char* what);
    void ResultName(XrResult r, char (&name)[XR_MAX_RESULT_STRING_SIZE]) const;
    struct NamedLayer {
        const void* layer;
        const char* name;
    };
    void LogLayers(const XrCompositionLayerBaseHeader* const* layers, uint32_t count,
                   std::initializer_list<NamedLayer> names, bool hudMissing);
    bool CreateInstance();
    bool WaitForSystem();
    bool CreateDevice();
    bool CreateSession();
    bool EnsureSwapchains(UINT w, UINT h);
    void DestroySwapchains();
    void PollEvents();
    void RenderFrame();
    bool CopyLatest(int eye, int target);
    bool CopyGameFrame(const render::SharedFrame& frame, int eye, int target, bool hold = false);
    bool CopyPair(const render::SharedFrame (&pair)[2], bool hold);
    ID3D11Texture2D* OpenShared(const render::SharedFrame& frame);
    bool AcquireImage(XrSwapchain swapchain, uint32_t& index);
    void MarkCopy(EyeChain& chain);
    void ShowHeldPair();
    bool EnsureCursor();
    void Shutdown();

    XrInstance instance_ = XR_NULL_HANDLE;
    XrSystemId system_ = XR_NULL_SYSTEM_ID;
    XrSession session_ = XR_NULL_HANDLE;
    XrSpace baseSpace_ = XR_NULL_HANDLE;  // LOCAL du runtime
    XrSpace localSpace_ = XR_NULL_HANDLE; // LOCAL recentré (référence de tout le reste)
    void Recenter(XrTime time);
    void ApplyTestHead(XrTime time); // script d'essai (commande head)
    unsigned testHead_ = 0;
    XrSpace viewSpace_ = XR_NULL_HANDLE;
    XrSessionState state_ = XR_SESSION_STATE_UNKNOWN;
    bool running_ = false;
    bool exitRequested_ = false;
    bool lost_ = false;    // session perdue (et non quittée) : à recommencer
    bool started_ = false;
    static constexpr ULONGLONG kFailureGapMs = 1000, kFailureMaxMs = 5000;
    ULONGLONG failureSince_ = 0, failureAt_ = 0, failureLoggedAt_ = 0;
    void NoteFailure(XrResult r, const char* what);
    bool recentered_ = false;  // localSpace_ décalé par notre recentrage
    bool recenterPending_ = false; // fait au début de l'image suivante : celle en cours utilise encore l'ancien repère
    XrTime spaceResetAt_ = 0;  // recentrage du système : décalage à abandonner à cette date
    void ResetRecenter();

    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    ID3D11Query* copyDone_ = nullptr;

    // Une swapchain par œil (celle de l'œil gauche sert aussi à l'image plate), plus une
    // pour l'interface
    struct EyeChain {
        XrSwapchain swapchain = XR_NULL_HANDLE;
        std::vector<XrSwapchainImageD3D11KHR> images;
        bool hasContent = false;
        render::RenderView view; // vue de l'image actuellement dans la swapchain
        uint64_t copiedSeq = 0;  // numéro de la dernière image copiée
        // Œil dont la copie n'est peut-être pas finie : image de la swapchain gardée (pas encore rendue au
        // casque, qui continue de montrer la précédente), et sa vue (ShowHeldPair)
        bool held = false;
        render::RenderView heldView;
        ID3D11Query* done = nullptr; // fin de la dernière copie côté GPU
        bool copying = false;
        unsigned long long unfinished = 0; // copies pas finies à xrEndFrame (journal)
    };
    static constexpr int kUiChain = 2;
    EyeChain chains_[3];
    // Les deux yeux côte à côte dans une seule texture (swapchain de l'œil gauche, deux fois plus large ;
    // chains_[1] ne garde que l'état de l'œil droit). Avec une swapchain par œil, l'œil droit saccadait au
    // Steam Frame en streaming quand la cadence chutait, alors que l'image du jeu et celle composée par SteamVR
    // étaient synchrones ; il ne saccadait plus dès que les deux yeux montraient la même swapchain (diagnostic
    // image gauche dans les deux yeux). Même texture pour les deux : rien ne peut plus les traiter à part.
    bool eyesTogether_ = false;
    static constexpr UINT kEyeGap = 16; // bande noire entre les deux (filtrage au bord)
    uint32_t maxSwapchainWidth_ = 0;
    UINT EyeX(int e) const { return eyesTogether_ && e == 1 ? scWidth_ + kEyeGap : 0; }
    // Écran virtuel dessiné dans le calque des manettes (réglage screen_in_hands_layer, auto sous
    // SteamVR, qui affiche les calques quad par-dessus les calques de projection) : copies lisibles par
    // shader de l'image plate (0) et de l'interface (1), avec mipmaps
    struct PanelCopy {
        ID3D11Texture2D* texture = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
        UINT width = 0, height = 0;
        bool hasContent = false;
    };
    PanelCopy panels_[2];
    EyeCheck eyeCheck_; // ordre des yeux vérifié d'après les images (vraie stéréo, journal seulement)
    bool steamVR_ = false;
    int panelModeLogged_ = -1;
    bool panelFailed_ = false;
    bool ScreenInHandsLayer();
    void CopyPanel(PanelCopy& p, ID3D11Texture2D* src, UINT w, UINT h);
    void DestroyPanels();
    bool hudLogged_ = false;
    // Diagnostic : calques soumis (une ligne quand la liste change) et échecs de xrEndFrame
    std::string layersLogged_ = "-";
    ULONGLONG layersLoggedAt_ = 0;
    uint64_t endFrameErrors_ = 0;
    ULONGLONG endFrameErrorAt_ = 0;
    int64_t format_ = 0;
    UINT scWidth_ = 0;
    UINT scHeight_ = 0;
    bool copyWarned_ = false;
    ULONGLONG openFailedAt_ = 0;
    bool stereoLogged_ = false;
    // Résolution recommandée par œil (réglages Quest Link) : taille donnée à la fenêtre du jeu
    uint32_t recommendedWidth_ = 0;
    uint32_t recommendedHeight_ = 0;
    bool windowResized_ = false;
    bool windowWaitLogged_ = false;
    float windowScale_ = 0; // échelle de rendu appliquée à la fenêtre
    // Une fois par partie : la fenêtre du jeu prend la résolution d'un œil. Retenté à chaque
    // frame tant que le jeu n'a pas encore présenté d'image (fenêtre inconnue) : la session
    // peut démarrer avant lui.
    void ResizeWindowOnce();

    // Pointeur des menus (manettes) et son point de curseur
    XrControls controls_;
    HandRenderer hands_;
    VirtualKeyboard keyboard_;
    MappingPanel mapping_;
    RadialMenu radial_;
    bool keyboardLogged_ = false;
    bool mappingLogged_ = false;
    bool mapLogged_ = false; // carte du monde immersive affichée (journal)
    XrSwapchain cursorSwapchain_ = XR_NULL_HANDLE;
    bool cursorReady_ = false;
    bool cursorFailed_ = false;
    bool eyesLogged_ = false;
    bool hasAudioGuid_ = false;
    PFN_xrGetAudioOutputDeviceGuidOculus getAudioGuid_ = nullptr; // trouvée une fois
    bool audioGuidLooked_ = false;
    float predictionLogged_ = 0; // prédiction de la tête en plus, écrite dans le log
    // Fréquence d'affichage du casque choisie par le réglage refresh_rate (XR_FB_display_refresh_rate,
    // optionnelle : sans elle, le runtime décide seul)
    bool hasRefreshRate_ = false;
    PFN_xrRequestDisplayRefreshRateFB requestRate_ = nullptr;
    std::vector<float> refreshRates_; // fréquences proposées par le runtime
    float refreshWanted_ = -1;        // dernier réglage appliqué (-1 = aucun)
    void InitRefreshRates();
    void ApplyRefreshRate();
    void UpdateAudio();
    // Cadence du jeu calée sur le casque (xr/pacing) : mission et carte du monde, dont le coût n'a rien à voir,
    // ont chacune leur niveau
    void UpdatePacing(XrDuration period, bool stereo);
    void ApplyPacing();
    struct Pacer {
        LevelControl level;
        int perPair = 0; // images du jeu par paire (2 rendu alterné, 1 vraie stéréo) ; 0 : jamais servi
    };
    Pacer pacers_[2];
    int pacer_ = 0;               // 0 mission, 1 carte du monde
    double refreshHz_ = 0;        // fréquence d'affichage du casque (la plus haute annoncée)
    float pacingScale_ = 0;       // échelle de rendu pour laquelle les niveaux ont été choisis
    float pacingManual_ = -1;     // limite manuelle (réglage), 0 = automatique
    bool pairIsMap_ = false, pairBoth_ = false; // dernière paire prise
    PhaseLock phase_;
    double phaseAt_ = 0;          // dernière correction
    double ageSum_ = 0, ageMax_ = 0; // attente des paires avant d'être prises (journal)
    unsigned long long unlockedPairs_ = 0;
    void NotePair(const render::SharedFrame (&pair)[2]);
    // Slots du jeu copiés vers le casque : rendus au jeu quand la copie GPU est finie
    void SubmitCopies();
    void FinishCopies(bool wait);
    std::vector<int> copySlots_;    // copiés à cette frame
    std::vector<int> pendingSlots_; // copies soumises, en attente du GPU
    int pendingFrames_ = 0;
    static constexpr int kMaxPendingFrames = 20;
    bool stereoShown_ = false;       // stéréo affichée (sinon image plate)
    uint64_t shownPair_ = 0;         // dernière paire affichée
    // Statistiques : paires nouvelles, sautées (jamais affichées), frames sans nouvelle paire
    unsigned long long newPairs_ = 0, skippedPairs_ = 0, repeatFrames_ = 0;
    unsigned long long heldFrames_ = 0; // paire montrée à la frame suivante, copie GPU pas finie
    unsigned long long blockedFrames_ = 0; // paire disponible, mais copie précédente pas finie : frame manquée
    double copyAt_ = 0, copySum_ = 0, copyMax_ = 0; // durée des copies vers le casque, vue par les frames (ms)
    unsigned long long copyCount_ = 0;

    // Textures partagées du jeu ouvertes côté D3D11, par slot
    ID3D11Texture2D* shared_[render::kSharedSlots]{};
    uint64_t sharedGeneration_ = 0;

    unsigned long long framesSubmitted_ = 0;
    unsigned long long framesCopied_ = 0;
    ULONGLONG lastStats_ = 0;
};

bool XrApp::Check(XrResult r, const char* what)
{
    if (XR_SUCCEEDED(r))
        return true;
    char name[XR_MAX_RESULT_STRING_SIZE]{};
    ResultName(r, name);
    LOG_XR("ERREUR : %s -> %s", what, name);
    return false;
}

// Calques soumis au casque : une ligne quand la liste change (au plus une par seconde ; le point
// du curseur, qui apparaît et disparaît sans cesse, n'est pas compté)
void XrApp::LogLayers(const XrCompositionLayerBaseHeader* const* layers, uint32_t count,
                      std::initializer_list<NamedLayer> names, bool hudMissing)
{
    std::string desc;
    for (uint32_t i = 0; i < count; ++i)
        for (const NamedLayer& n : names)
            if (n.layer == layers[i]) {
                if (!desc.empty())
                    desc += " + ";
                desc += n.name;
            }
    if (desc.empty())
        desc = "aucun";
    if (hudMissing)
        desc += " (pas d'image d'interface recue)";
    const ULONGLONG now = GetTickCount64();
    if (desc == layersLogged_ || now - layersLoggedAt_ < 1000)
        return;
    LOG_XR("calques soumis : %s", desc.c_str());
    layersLogged_ = desc;
    layersLoggedAt_ = now;
}

void XrApp::ResultName(XrResult r, char (&name)[XR_MAX_RESULT_STRING_SIZE]) const
{
    if (instance_ == XR_NULL_HANDLE || XR_FAILED(xrResultToString(instance_, r, name)))
        snprintf(name, sizeof(name), "%d", static_cast<int>(r));
}

bool XrApp::CreateInstance()
{
    uint32_t count = 0;
    if (!Check(xrEnumerateInstanceExtensionProperties(nullptr, 0, &count, nullptr), "enumeration des extensions"))
        return false;
    std::vector<XrExtensionProperties> exts(count, {XR_TYPE_EXTENSION_PROPERTIES});
    xrEnumerateInstanceExtensionProperties(nullptr, count, &count, exts.data());
    bool hasD3D11 = false;
    for (const auto& e : exts) {
        hasD3D11 |= strcmp(e.extensionName, XR_KHR_D3D11_ENABLE_EXTENSION_NAME) == 0;
        hasAudioGuid_ |= strcmp(e.extensionName, XR_OCULUS_AUDIO_DEVICE_GUID_EXTENSION_NAME) == 0;
        hasRefreshRate_ |= strcmp(e.extensionName, XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME) == 0;
    }
    if (!hasD3D11) {
        LOG_XR("ERREUR : le runtime ne propose pas %s", XR_KHR_D3D11_ENABLE_EXTENSION_NAME);
        return false;
    }

    // Extensions optionnelles : sortie audio du casque (runtime Meta ; sinon sortie par défaut),
    // choix de la fréquence d'affichage
    std::vector<const char*> enabled{XR_KHR_D3D11_ENABLE_EXTENSION_NAME};
    if (hasAudioGuid_)
        enabled.push_back(XR_OCULUS_AUDIO_DEVICE_GUID_EXTENSION_NAME);
    if (hasRefreshRate_)
        enabled.push_back(XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
    XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
    strcpy_s(ci.applicationInfo.applicationName, "WarbandVR");
    strcpy_s(ci.applicationInfo.engineName, "WSE2");
    ci.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    ci.enabledExtensionCount = static_cast<uint32_t>(enabled.size());
    ci.enabledExtensionNames = enabled.data();
    if (!Check(xrCreateInstance(&ci, &instance_), "xrCreateInstance"))
        return false;

    XrInstanceProperties props{XR_TYPE_INSTANCE_PROPERTIES};
    xrGetInstanceProperties(instance_, &props);
    LOG_XR("runtime : %s %u.%u.%u", props.runtimeName, XR_VERSION_MAJOR(props.runtimeVersion),
           XR_VERSION_MINOR(props.runtimeVersion), XR_VERSION_PATCH(props.runtimeVersion));
    steamVR_ = strstr(props.runtimeName, "SteamVR") != nullptr;
    LOG_XR("sortie audio du casque : %s", hasAudioGuid_ ? "donnee par le runtime (XR_OCULUS_audio_device_guid)"
                                                         : "sortie Windows par defaut");
    return true;
}

// Le casque peut ne pas être encore branché / Link inactif : on réessaie
bool XrApp::WaitForSystem()
{
    XrSystemGetInfo gi{XR_TYPE_SYSTEM_GET_INFO};
    gi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    bool warned = false;
    while (!g_stop) {
        XrResult r = xrGetSystem(instance_, &gi, &system_);
        if (XR_SUCCEEDED(r))
            break;
        if (r != XR_ERROR_FORM_FACTOR_UNAVAILABLE)
            return Check(r, "xrGetSystem");
        if (!warned) {
            LOG_XR("casque non disponible (Quest Link actif ?), nouvel essai toutes les 2 s");
            warned = true;
        }
        Sleep(2000);
    }
    if (g_stop)
        return false;

    XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES};
    xrGetSystemProperties(instance_, system_, &sp);
    maxSwapchainWidth_ = sp.graphicsProperties.maxSwapchainImageWidth;
    LOG_XR("casque : %s (vendor 0x%X), %u calques max", sp.systemName, sp.vendorId,
           sp.graphicsProperties.maxLayerCount);
    return true;
}

bool XrApp::CreateDevice()
{
    auto getReqs = PFN_xrGetD3D11GraphicsRequirementsKHR{};
    if (!Check(xrGetInstanceProcAddr(instance_, "xrGetD3D11GraphicsRequirementsKHR",
                                     reinterpret_cast<PFN_xrVoidFunction*>(&getReqs)),
               "xrGetInstanceProcAddr(xrGetD3D11GraphicsRequirementsKHR)"))
        return false;
    XrGraphicsRequirementsD3D11KHR reqs{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR};
    if (!Check(getReqs(instance_, system_, &reqs), "xrGetD3D11GraphicsRequirementsKHR"))
        return false;

    // Le device D3D11 doit être sur l'adaptateur imposé par le runtime
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) {
        LOG_XR("ERREUR : CreateDXGIFactory1");
        return false;
    }
    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d{};
        adapter->GetDesc1(&d);
        if (memcmp(&d.AdapterLuid, &reqs.adapterLuid, sizeof(LUID)) == 0) {
            char name[128]{};
            WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, name, sizeof(name), nullptr, nullptr);
            LOG_XR("adaptateur du casque : %s", name);
            break;
        }
        adapter->Release();
        adapter = nullptr;
    }
    factory->Release();
    if (!adapter) {
        LOG_XR("ERREUR : adaptateur demande par le runtime introuvable");
        return false;
    }

    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1};
    D3D_FEATURE_LEVEL got{};
    HRESULT hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                   levels, static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION, &device_,
                                   &got, &context_);
    adapter->Release();
    if (FAILED(hr) || got < reqs.minFeatureLevel) {
        LOG_XR("ERREUR : D3D11CreateDevice 0x%08lX (niveau 0x%X, minimum 0x%X)", static_cast<unsigned long>(hr),
               got, reqs.minFeatureLevel);
        return false;
    }
    D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT, 0};
    device_->CreateQuery(&qd, &copyDone_);
    LOG_XR("device D3D11 cree (niveau 0x%X)", got);
    return true;
}

bool XrApp::CreateSession()
{
    XrGraphicsBindingD3D11KHR binding{XR_TYPE_GRAPHICS_BINDING_D3D11_KHR};
    binding.device = device_;
    XrSessionCreateInfo ci{XR_TYPE_SESSION_CREATE_INFO};
    ci.next = &binding;
    ci.systemId = system_;
    if (!Check(xrCreateSession(instance_, &ci, &session_), "xrCreateSession"))
        return false;

    XrReferenceSpaceCreateInfo si{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    si.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    si.poseInReferenceSpace.orientation.w = 1.0f;
    if (!Check(xrCreateReferenceSpace(session_, &si, &baseSpace_), "xrCreateReferenceSpace(LOCAL)") ||
        !Check(xrCreateReferenceSpace(session_, &si, &localSpace_), "xrCreateReferenceSpace(LOCAL)"))
        return false;
    si.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    if (!Check(xrCreateReferenceSpace(session_, &si, &viewSpace_), "xrCreateReferenceSpace(VIEW)"))
        return false;

    // Format : sRGB en priorité, car le jeu écrit des valeurs déjà encodées en sRGB
    uint32_t count = 0;
    xrEnumerateSwapchainFormats(session_, 0, &count, nullptr);
    std::vector<int64_t> formats(count);
    xrEnumerateSwapchainFormats(session_, count, &count, formats.data());
    std::string list;
    for (int64_t f : formats)
        list += (list.empty() ? "" : " ") + std::to_string(f);
    LOG_XR("formats de swapchain proposes par le runtime (DXGI) : %s", list.empty() ? "aucun" : list.c_str());
    for (int64_t wanted : {DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8A8_UNORM}) {
        for (int64_t f : formats)
            if (f == wanted && !format_)
                format_ = f;
    }
    if (!format_) {
        LOG_XR("ERREUR : aucun format BGRA propose par le runtime (%u formats)", count);
        return false;
    }
    // Résolution recommandée par œil
    uint32_t viewCount = 0;
    xrEnumerateViewConfigurationViews(instance_, system_, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &viewCount,
                                      nullptr);
    std::vector<XrViewConfigurationView> configViews(viewCount, {XR_TYPE_VIEW_CONFIGURATION_VIEW});
    if (viewCount && XR_SUCCEEDED(xrEnumerateViewConfigurationViews(instance_, system_,
                                                                    XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                                                    viewCount, &viewCount, configViews.data()))) {
        recommendedWidth_ = configViews[0].recommendedImageRectWidth;
        recommendedHeight_ = configViews[0].recommendedImageRectHeight;
        LOG_XR("resolution par oeil : recommandee %ux%u, maximale %ux%u", recommendedWidth_, recommendedHeight_,
               configViews[0].maxImageRectWidth, configViews[0].maxImageRectHeight);
    }
    LOG_XR("session creee, format de swapchain %lld%s", format_,
           format_ == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ? " (BGRA sRGB)" : " (BGRA, couleurs possiblement fausses)");
    InitRefreshRates();
    return true;
}

// Fréquences d'affichage proposées par le casque (extension optionnelle)
void XrApp::InitRefreshRates()
{
    refreshRates_.clear();
    requestRate_ = nullptr;
    refreshWanted_ = -1;
    if (!hasRefreshRate_)
        return;
    PFN_xrEnumerateDisplayRefreshRatesFB enumerate = nullptr;
    if (XR_FAILED(xrGetInstanceProcAddr(instance_, "xrEnumerateDisplayRefreshRatesFB",
                                        reinterpret_cast<PFN_xrVoidFunction*>(&enumerate))) ||
        XR_FAILED(xrGetInstanceProcAddr(instance_, "xrRequestDisplayRefreshRateFB",
                                        reinterpret_cast<PFN_xrVoidFunction*>(&requestRate_))) ||
        !enumerate || !requestRate_) {
        requestRate_ = nullptr;
        return;
    }
    uint32_t count = 0;
    if (XR_FAILED(enumerate(session_, 0, &count, nullptr)) || !count)
        return;
    refreshRates_.resize(count);
    if (XR_FAILED(enumerate(session_, count, &count, refreshRates_.data()))) {
        refreshRates_.clear();
        return;
    }
    refreshRates_.resize(count);
    char list[128]{};
    for (float r : refreshRates_)
        snprintf(list + strlen(list), sizeof(list) - strlen(list), " %.0f", r);
    LOG_XR("frequences d'affichage proposees par le casque (Hz) :%s", list);
    ApplyRefreshRate();
}

// Réglage refresh_rate : 0 = le runtime choisit, sinon la fréquence proposée la plus proche.
// Appelé à la création de la session puis à chaque relecture des réglages.
void XrApp::ApplyRefreshRate()
{
    const float wanted = config::Get(config::Id::RefreshRate);
    if (!requestRate_ || refreshRates_.empty() || session_ == XR_NULL_HANDLE || wanted == refreshWanted_)
        return;
    const bool first = refreshWanted_ < 0;
    refreshWanted_ = wanted;
    float best = 0; // 0 = sans préférence : le runtime reprend la main
    if (wanted > 0) {
        best = refreshRates_[0];
        for (float r : refreshRates_)
            if (std::fabs(r - wanted) < std::fabs(best - wanted))
                best = r;
    } else if (first) {
        return; // rien n'a été imposé
    }
    const XrResult r = requestRate_(session_, best);
    char name[XR_MAX_RESULT_STRING_SIZE]{};
    ResultName(r, name);
    if (best > 0)
        LOG_XR("frequence d'affichage demandee : %.0f Hz (reglage %.0f) -> %s", best, wanted, name);
    else
        LOG_XR("frequence d'affichage rendue au runtime -> %s", name);
}

// Recentrage : l'espace de référence prend la position actuelle de la tête et sa direction
// horizontale (le haut reste vertical). Écran virtuel, corps en combat et hauteur suivent.
void XrApp::Recenter(XrTime time)
{
    XrSpaceLocation l{XR_TYPE_SPACE_LOCATION};
    const XrSpaceLocationFlags needed = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
    if (XR_FAILED(xrLocateSpace(viewSpace_, baseSpace_, time, &l)) || (l.locationFlags & needed) != needed) {
        LOG_XR("recentrage impossible : pose de la tete inconnue");
        return;
    }
    const XrQuaternionf& q = l.pose.orientation;
    const float fx = -2 * (q.x * q.z + q.y * q.w); // direction du regard (-Z de la tête)
    const float fz = -(1 - 2 * (q.x * q.x + q.y * q.y));
    const float yaw = std::atan2(-fx, -fz);
    XrReferenceSpaceCreateInfo si{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    si.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    si.poseInReferenceSpace.orientation = {0.0f, std::sin(yaw / 2), 0.0f, std::cos(yaw / 2)};
    si.poseInReferenceSpace.position = l.pose.position;
    XrSpace space = XR_NULL_HANDLE;
    if (!Check(xrCreateReferenceSpace(session_, &si, &space), "xrCreateReferenceSpace (recentrage)"))
        return;
    if (localSpace_ != XR_NULL_HANDLE)
        xrDestroySpace(localSpace_);
    localSpace_ = space;
    recentered_ = true;
    LOG_XR("recentrage : direction %.0f degres, tete a (%.2f, %.2f, %.2f) m", yaw * 57.29578f, l.pose.position.x,
           l.pose.position.y, l.pose.position.z);
}

// Après un recentrage du système : notre décalage est abandonné
void XrApp::ResetRecenter()
{
    spaceResetAt_ = 0;
    XrReferenceSpaceCreateInfo si{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    si.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    si.poseInReferenceSpace.orientation.w = 1.0f;
    XrSpace space = XR_NULL_HANDLE;
    if (!Check(xrCreateReferenceSpace(session_, &si, &space), "xrCreateReferenceSpace (repere du systeme)"))
        return;
    if (localSpace_ != XR_NULL_HANDLE)
        xrDestroySpace(localSpace_);
    localSpace_ = space;
    recentered_ = false;
    LOG_XR("recentrage du systeme : repris a la place de celui du jeu");
}

// Script d'essai (casque simulé, tête immobile) : la pose voulue est obtenue en tournant l'espace de
// référence autour de la tête. Le runtime reste cohérent jusqu'au bout (poses, calques, compositeur) :
// son image finale est celle d'une tête réellement penchée.
void XrApp::ApplyTestHead(XrTime time)
{
    input::sim::HeadTest h = input::sim::Head();
    float amplitude = 0, period = 0;
    const bool sweep = input::sim::Sweep(amplitude, period);
    if (sweep) // cap à l'instant de l'affichage : mouvement régulier, comme une vraie tête
        h.yaw = amplitude * static_cast<float>(std::sin(6.283185307 * std::fmod(static_cast<double>(time) * 1e-6, period) / period));
    else if (h.version == testHead_)
        return;
    testHead_ = h.version;
    XrSpaceLocation l{XR_TYPE_SPACE_LOCATION};
    if (XR_FAILED(xrLocateSpace(viewSpace_, baseSpace_, time, &l)) ||
        !(l.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT))
        return;
    constexpr float k = 3.14159265f / 360.0f;
    const float sy = std::sin(h.yaw * k), cy = std::cos(h.yaw * k), sx = std::sin(h.pitch * k),
                cx = std::cos(h.pitch * k), sz = std::sin(h.roll * k), cz = std::cos(h.roll * k);
    // Pose voulue q = cap (y) * tangage (x) * roulis (z) ; espace = inverse de q, autour de la tête
    const XrQuaternionf q{cy * sx * cz + sy * cx * sz, sy * cx * cz - cy * sx * sz, cy * cx * sz - sy * sx * cz,
                          cy * cx * cz + sy * sx * sz};
    const XrQuaternionf inv{-q.x, -q.y, -q.z, q.w};
    const XrVector3f& p = l.pose.position;
    // inv * p * q
    const float tx = 2 * (inv.y * p.z - inv.z * p.y), ty = 2 * (inv.z * p.x - inv.x * p.z),
                tz = 2 * (inv.x * p.y - inv.y * p.x);
    const XrVector3f r{p.x + inv.w * tx + inv.y * tz - inv.z * ty, p.y + inv.w * ty + inv.z * tx - inv.x * tz,
                       p.z + inv.w * tz + inv.x * ty - inv.y * tx};
    XrReferenceSpaceCreateInfo si{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    si.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    si.poseInReferenceSpace.orientation = inv;
    si.poseInReferenceSpace.position = {p.x - r.x, p.y - r.y, p.z - r.z};
    XrSpace space = XR_NULL_HANDLE;
    if (!Check(xrCreateReferenceSpace(session_, &si, &space), "xrCreateReferenceSpace (tete simulee)"))
        return;
    if (localSpace_ != XR_NULL_HANDLE)
        xrDestroySpace(localSpace_);
    localSpace_ = space;
    XrSpaceLocation now{XR_TYPE_SPACE_LOCATION};
    if (!sweep && XR_SUCCEEDED(xrLocateSpace(viewSpace_, localSpace_, time, &now)))
        LOG_XR("tete simulee : roulis %.0f, tangage %.0f, cap %.0f degres (pose %.3f %.3f %.3f %.3f, position %.2f %.2f "
               "%.2f), ecrans %.0f",
               h.roll, h.pitch, h.yaw, now.pose.orientation.x, now.pose.orientation.y, now.pose.orientation.z,
               now.pose.orientation.w, now.pose.position.x, now.pose.position.y, now.pose.position.z, h.cant);
}

// Paire prise pour le casque : son attente depuis qu'elle est disponible corrige la phase du jeu
void XrApp::NotePair(const render::SharedFrame (&pair)[2])
{
    pairIsMap_ = pair[0].view.map;
    pairBoth_ = pair[0].view.both;
    const double now = render::profile::NowMs();
    const double age = now - std::max(pair[0].readyMs, pair[1].readyMs);
    ageSum_ += age;
    ageMax_ = std::max(ageMax_, age);
    if (refreshHz_ > 0) {
        phase_.Update(age, 1000.0 / refreshHz_);
        phaseAt_ = now;
        unlockedPairs_ += !phase_.Locked();
    }
}

// Limite du jeu pour la scène et le niveau en cours
void XrApp::ApplyPacing()
{
    const Pacer& p = pacers_[pacer_];
    phase_.Reset();
    engine::SetGameMaxFps(p.perPair * refreshHz_ / p.level.Level());
}

// Cadence : en rendu alterné, chaque image du jeu ne sert qu'un œil ; le casque affiche des
// paires (gauche + droite). La cadence doit être RÉGULIÈRE : le limiteur du jeu vise une paire
// toutes les 1, 2 ou 3 frames du casque (niveau), le plus rapide que la machine tient en
// permanence, et les paires arrivent au milieu d'une frame du casque (phase).
// Fréquence de référence : la plus haute annoncée par le runtime.
void XrApp::UpdatePacing(XrDuration period, bool stereo)
{
    if (period <= 0)
        return;
    const double now = render::profile::NowMs();
    // Plus de paire depuis un moment (blocage, menu) : l'ancienne correction n'a plus de sens
    if (!stereo || now - phaseAt_ > 500)
        phase_.Reset();
    const float manual = config::Get(config::Id::GameFpsLimit);
    engine::SetGameFrameOffset(manual > 0 || testenv::Disabled("phase_lock")
                                   ? 0
                                   : phase_.Correction() / 1000.0 / std::max(1, pacers_[pacer_].perPair));
    engine::EnforceGameMaxFps(); // options du jeu : sa limite d'images ne doit pas écraser la nôtre
    const double hz = 1e9 / static_cast<double>(period);
    const uint64_t frames = render::PresentCount();
    // Nouvelle échelle de rendu : la machine tient peut-être une cadence plus haute, on repart du haut
    if (manual != pacingManual_ || hz > refreshHz_ + 1.0 || windowScale_ != pacingScale_) {
        pacingManual_ = manual;
        pacingScale_ = windowScale_;
        refreshHz_ = std::max(refreshHz_, hz);
        for (Pacer& p : pacers_)
            p = Pacer{};
        if (manual > 0) {
            LOG_XR("casque a %.1f Hz, limite manuelle du jeu : %.0f images/s", refreshHz_, manual);
            engine::SetGameMaxFps(manual);
        }
    }
    if (manual > 0)
        return;
    // Hors stéréo, la cadence de la dernière scène reste
    const int wanted = stereo ? (pairIsMap_ ? 1 : 0) : pacer_;
    // Images du jeu par paire : 1 en vraie stéréo ; 2 en rendu alterné, et toujours sur la carte du monde
    const int perPair = stereo ? (pairBoth_ ? 1 : 2) : engine::stereo::Enabled() ? 1 : 2;
    Pacer& p = pacers_[wanted];
    const bool fresh = !p.perPair || (stereo && p.perPair != perPair);
    if (fresh) {
        p.perPair = perPair;
        p.level.Reset(now, frames);
        LOG_XR("casque a %.1f Hz : une paire d'images (gauche + droite) par frame du casque (%s, %s)", refreshHz_,
               perPair == 1 ? "vraie stereo" : "rendu alterne", wanted ? "carte du monde" : "mission");
    }
    if (fresh || wanted != pacer_) {
        pacer_ = wanted;
        p.level.Pause(now, frames);
        ApplyPacing();
    }
    if (!stereo) {
        p.level.Pause(now, frames);
        return;
    }
    const double full = p.perPair * refreshHz_;
    const double cost = render::cost::FrameMs();
    const LevelControl::Event event = p.level.Update(now, frames, full, cost);
    if (event == LevelControl::Event::None)
        return;
    const int level = p.level.Level();
    const double fps = p.level.MeasuredFps(), target = full / level, next = p.level.NextProbeMs() / 1000;
    switch (event) {
    case LevelControl::Event::Down:
        LOG_XR("le jeu ne tient pas %.0f images/s (%.0f mesurees, rendu %.1f ms) : une paire toutes les %d frames du "
               "casque (%.0f images/s), nouvel essai dans %.0f s", full / (level - 1), fps, cost, level, target, next);
        break;
    case LevelControl::Event::ProbeStart:
        LOG_XR("essai de la cadence superieure : %.0f images/s (rendu %.1f ms)", target, cost);
        break;
    case LevelControl::Event::ProbeKept:
        LOG_XR("le jeu tient de nouveau %.0f images/s (%.0f mesurees) : cadence remontee", target, fps);
        return; // limite déjà en place
    case LevelControl::Event::ProbeFailed:
        LOG_XR("essai a %.0f images/s echoue (%.0f mesurees, rendu %.1f ms) : retour a %.0f, prochain essai dans %.0f s",
               full / (level - 1), fps, cost, target, next);
        break;
    default:
        break;
    }
    ApplyPacing();
}

// Copies vers le casque soumises au GPU : un seul point de synchronisation par frame. Aucune n'est commencée
// tant que les précédentes ne sont pas finies (RenderFrame) : FinishCopies n'attend donc jamais ici.
void XrApp::SubmitCopies()
{
    if (copySlots_.empty())
        return;
    if (!pendingSlots_.empty())
        FinishCopies(true); // la précédente doit être finie (une seule requête GPU)
    context_->End(copyDone_);
    context_->Flush();
    copyAt_ = render::profile::NowMs();
    pendingSlots_.swap(copySlots_);
    copySlots_.clear();
    pendingFrames_ = 0;
}

// Rend au jeu les textures dont la copie GPU est finie. wait : attendre (200 ms au plus)
void XrApp::FinishCopies(bool wait)
{
    if (pendingSlots_.empty())
        return;
    HRESULT hr = context_->GetData(copyDone_, nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
    // Au-delà, quelque chose est bloqué : on attend, puis on rend les textures au jeu
    if (hr == S_FALSE && (wait || ++pendingFrames_ > kMaxPendingFrames)) {
        Phase p("attente fin de copie D3D11");
        const ULONGLONG deadline = GetTickCount64() + 200;
        const bool yield = config::GetBool(config::Id::CopyWaitYield);
        while ((hr = context_->GetData(copyDone_, nullptr, 0, 0)) == S_FALSE && GetTickCount64() < deadline) {
            if (yield)
                SwitchToThread(); // laisse le processeur aux threads du jeu
            else
                YieldProcessor();
        }
        if (hr != S_OK && !copyWarned_) {
            LOG_XR("ALERTE : copie D3D11 non terminee (0x%08lX)", static_cast<unsigned long>(hr));
            copyWarned_ = true;
        }
        hr = S_OK; // textures rendues quand même : le jeu ne doit pas manquer de slots
    }
    if (hr != S_OK)
        return;
    const double took = render::profile::NowMs() - copyAt_;
    copySum_ += took;
    copyMax_ = std::max(copyMax_, took);
    ++copyCount_;
    for (int slot : pendingSlots_)
        render::ReleaseFrame(slot);
    pendingSlots_.clear();
}

// Son : FMOD (chargé par le jeu) basculé sur la sortie audio du casque
void XrApp::UpdateAudio()
{
    if (!engine::InstallAudioRoute())
        return; // FMOD pas encore chargé
    wchar_t id[XR_MAX_AUDIO_DEVICE_STR_SIZE_OCULUS]{};
    if (hasAudioGuid_ && instance_ != XR_NULL_HANDLE) {
        if (!audioGuidLooked_) {
            audioGuidLooked_ = true;
            if (XR_FAILED(xrGetInstanceProcAddr(instance_, "xrGetAudioOutputDeviceGuidOculus",
                                                reinterpret_cast<PFN_xrVoidFunction*>(&getAudioGuid_))))
                getAudioGuid_ = nullptr;
        }
        if (getAudioGuid_ && XR_FAILED(getAudioGuid_(instance_, id)))
            id[0] = 0;
    }
    engine::SetHeadsetAudioDevice(id);
}

bool XrApp::EnsureSwapchains(UINT w, UINT h)
{
    if (chains_[0].swapchain != XR_NULL_HANDLE && w == scWidth_ && h == scHeight_)
        return true;
    DestroySwapchains();

    XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
    ci.format = format_;
    ci.sampleCount = 1;
    ci.width = w;
    ci.height = h;
    ci.faceCount = 1;
    ci.arraySize = 1;
    ci.mipCount = 1;
    const uint32_t both = 2 * w + kEyeGap;
    eyesTogether_ = !testenv::Disabled("eyes_together") && both <= std::min(maxSwapchainWidth_, 16384u);
    for (int i = 0; i < 3; ++i) {
        EyeChain& c = chains_[i];
        if (i == 1 && eyesTogether_)
            continue; // œil droit dans la swapchain 0
        ci.width = i == 0 && eyesTogether_ ? both : w;
        bool ok = Check(xrCreateSwapchain(session_, &ci, &c.swapchain), "xrCreateSwapchain");
        if (!ok && i == 0 && eyesTogether_) { // trop grande pour le runtime : une swapchain par œil
            eyesTogether_ = false;
            ci.width = w;
            ok = Check(xrCreateSwapchain(session_, &ci, &c.swapchain), "xrCreateSwapchain");
        }
        if (!ok) {
            DestroySwapchains();
            return false;
        }
        uint32_t count = 0;
        xrEnumerateSwapchainImages(c.swapchain, 0, &count, nullptr);
        c.images.assign(count, {XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
        xrEnumerateSwapchainImages(c.swapchain, count, &count,
                                   reinterpret_cast<XrSwapchainImageBaseHeader*>(c.images.data()));
    }
    scWidth_ = w;
    scHeight_ = h;
    LOG_XR("swapchains %ux%u creees (%zu images chacune), %s", w, h, chains_[0].images.size(),
           eyesTogether_ ? "les deux yeux dans une seule texture" : "une texture par oeil");
    return true;
}

void XrApp::DestroySwapchains()
{
    for (EyeChain& c : chains_) {
        if (c.swapchain != XR_NULL_HANDLE)
            xrDestroySwapchain(c.swapchain);
        if (c.done)
            c.done->Release();
        c = EyeChain{}; // une image gardée (held) part avec sa swapchain
    }
    scWidth_ = scHeight_ = 0;
}

bool XrApp::ScreenInHandsLayer()
{
    const int mode = config::GetInt(config::Id::ScreenInHandsLayer);
    const bool on = !panelFailed_ && (mode == 1 || (mode == 0 && steamVR_));
    if (mode != panelModeLogged_) {
        LOG_XR("ecran virtuel et interface de la carte %s", on ? "dessines dans le calque des manettes (manettes devant)"
                                                               : "dans des calques separes");
        panelModeLogged_ = mode;
    }
    return on;
}

void XrApp::CopyPanel(PanelCopy& p, ID3D11Texture2D* src, UINT w, UINT h)
{
    if (!p.texture || p.width != w || p.height != h) {
        if (p.srv)
            p.srv->Release();
        if (p.texture)
            p.texture->Release();
        p = PanelCopy{};
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 0; // chaîne complète : l'écran est réduit dans le calque des manettes
        td.ArraySize = 1;
        td.Format = static_cast<DXGI_FORMAT>(format_);
        td.SampleDesc.Count = 1;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        HRESULT hr = device_->CreateTexture2D(&td, nullptr, &p.texture);
        if (SUCCEEDED(hr))
            hr = device_->CreateShaderResourceView(p.texture, nullptr, &p.srv);
        if (FAILED(hr)) {
            LOG_XR("ERREUR : copie de l'ecran pour le calque des manettes (0x%08lX) : calques separes",
                   static_cast<unsigned long>(hr));
            if (p.texture)
                p.texture->Release();
            p = PanelCopy{};
            panelFailed_ = true;
            return;
        }
        p.width = w;
        p.height = h;
    }
    context_->CopySubresourceRegion(p.texture, 0, 0, 0, 0, src, 0, nullptr);
    context_->GenerateMips(p.srv);
    p.hasContent = true;
}

void XrApp::DestroyPanels()
{
    for (PanelCopy& p : panels_) {
        if (p.srv)
            p.srv->Release();
        if (p.texture)
            p.texture->Release();
        p = PanelCopy{};
    }
}

// Swapchain du point de curseur : disque blanc cerclé de sombre, alpha prémultiplié,
// rempli une fois (le calque réutilise la dernière image libérée)
bool XrApp::EnsureCursor()
{
    if (cursorReady_ || cursorFailed_)
        return cursorReady_;
    cursorFailed_ = true; // en cas d'échec, on n'insiste pas

    XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
    ci.format = format_;
    ci.sampleCount = 1;
    ci.width = kCursorPixels;
    ci.height = kCursorPixels;
    ci.faceCount = 1;
    ci.arraySize = 1;
    ci.mipCount = 1;
    if (!Check(xrCreateSwapchain(session_, &ci, &cursorSwapchain_), "xrCreateSwapchain (curseur)"))
        return false;
    uint32_t count = 0;
    xrEnumerateSwapchainImages(cursorSwapchain_, 0, &count, nullptr);
    std::vector<XrSwapchainImageD3D11KHR> images(count, {XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
    xrEnumerateSwapchainImages(cursorSwapchain_, count, &count,
                               reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data()));

    // Pixels BGRA prémultipliés
    std::vector<uint32_t> pixels(kCursorPixels * kCursorPixels);
    const float c = (kCursorPixels - 1) / 2.0f;
    for (UINT y = 0; y < kCursorPixels; ++y)
        for (UINT x = 0; x < kCursorPixels; ++x) {
            const float d = std::sqrt((x - c) * (x - c) + (y - c) * (y - c)) / c;
            uint32_t px = 0;
            if (d <= 0.7f)
                px = 0xFFFFFFFF; // blanc opaque
            else if (d <= 1.0f)
                px = 0xE0000000; // contour sombre
            pixels[y * kCursorPixels + x] = px;
        }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = kCursorPixels;
    td.MipLevels = td.ArraySize = 1;
    td.Format = static_cast<DXGI_FORMAT>(format_);
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{pixels.data(), kCursorPixels * 4, 0};
    ID3D11Texture2D* src = nullptr;
    if (FAILED(device_->CreateTexture2D(&td, &init, &src))) {
        LOG_XR("ERREUR : texture du curseur non creee");
        return false;
    }
    uint32_t index = 0;
    XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wi.timeout = XR_INFINITE_DURATION;
    XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    const bool ok = Check(xrAcquireSwapchainImage(cursorSwapchain_, &ai, &index), "xrAcquireSwapchainImage (curseur)") &&
                    Check(xrWaitSwapchainImage(cursorSwapchain_, &wi), "xrWaitSwapchainImage (curseur)");
    if (ok) {
        context_->CopyResource(images[index].texture, src);
        xrReleaseSwapchainImage(cursorSwapchain_, &ri);
    }
    src->Release();
    cursorReady_ = ok;
    cursorFailed_ = !ok;
    return ok;
}

void XrApp::PollEvents()
{
    XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
    XrResult polled = XR_SUCCESS;
    while ((polled = xrPollEvent(instance_, &ev)) == XR_SUCCESS) {
        switch (ev.type) {
        case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED: {
            const auto& e = reinterpret_cast<const XrEventDataSessionStateChanged&>(ev);
            state_ = e.state;
            LOG_XR("etat de session : %s", StateName(state_));
            if (state_ == XR_SESSION_STATE_READY) {
                XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};
                bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                running_ = Check(xrBeginSession(session_, &bi), "xrBeginSession");
                if (running_)
                    LOG_XR("session demarree");
                ResizeWindowOnce();
                // Casque mis : le jeu doit avoir le focus pour recevoir la souris (pointeur)
                if (running_)
                    render::BringGameToFront();
            } else if (state_ == XR_SESSION_STATE_STOPPING) {
                xrEndSession(session_);
                running_ = false;
                PublishHead(nullptr, nullptr);
                LOG_XR("session arretee");
            } else if (state_ == XR_SESSION_STATE_EXITING || state_ == XR_SESSION_STATE_LOSS_PENDING) {
                exitRequested_ = true;
                lost_ = state_ == XR_SESSION_STATE_LOSS_PENDING;
            }
            break;
        }
        case XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING: {
            // Recentrage du système (bouton du casque) : il remplace le nôtre, dont le décalage s'ajoutait
            // au nouveau repère (écran virtuel sur le côté)
            const auto& e = reinterpret_cast<const XrEventDataReferenceSpaceChangePending&>(ev);
            const XrPosef& p = e.poseInPreviousSpace;
            const float moved = std::sqrt(p.position.x * p.position.x + p.position.y * p.position.y +
                                          p.position.z * p.position.z);
            const float turned = 2 * std::acos(std::min(1.0f, std::fabs(p.orientation.w))) * 57.29578f;
            const bool same = e.poseValid && moved < 0.02f && turned < 1.0f;
            LOG_XR("repere %d du runtime change (%.2f m, %.0f degres%s)", static_cast<int>(e.referenceSpaceType), moved,
                   turned, e.poseValid ? "" : ", inconnu");
            if (e.referenceSpaceType == XR_REFERENCE_SPACE_TYPE_LOCAL && !same && recentered_)
                spaceResetAt_ = std::max<XrTime>(e.changeTime, 1);
            break;
        }
        case XR_TYPE_EVENT_DATA_DISPLAY_REFRESH_RATE_CHANGED_FB: {
            const auto& e = reinterpret_cast<const XrEventDataDisplayRefreshRateChangedFB&>(ev);
            LOG_XR("frequence d'affichage du casque : %.0f -> %.0f Hz", e.fromDisplayRefreshRate, e.toDisplayRefreshRate);
            refreshHz_ = 0; // la cadence du jeu repart de la nouvelle fréquence
            break;
        }
        case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING:
            LOG_XR("perte de l'instance OpenXR annoncee");
            exitRequested_ = lost_ = true;
            break;
        default:
            break;
        }
        ev = {XR_TYPE_EVENT_DATA_BUFFER};
    }
    if (XR_FAILED(polled))
        NoteFailure(polled, "xrPollEvent");
}

// Appel de la boucle en échec : session ou instance perdue sans prévenir (runtime arrêté brutalement), ou
// échec qui dure. Sans cela, le thread tournait à vide et le jeu restait en stéréo, tête figée.
void XrApp::NoteFailure(XrResult r, const char* what)
{
    const ULONGLONG now = GetTickCount64();
    if (now - failureAt_ > kFailureGapMs)
        failureSince_ = now; // premier échec, ou le précédent est ancien
    failureAt_ = now;
    if (!failureLoggedAt_ || now - failureLoggedAt_ > 5000) {
        failureLoggedAt_ = now;
        Check(r, what);
    }
    if (r == XR_ERROR_SESSION_LOST || r == XR_ERROR_INSTANCE_LOST || now - failureSince_ > kFailureMaxMs) {
        LOG_XR("session OpenXR perdue (%s)", what);
        exitRequested_ = lost_ = true;
        return;
    }
    Sleep(10);
}

// Copie la dernière image de la catégorie eye (-1 plate, 2 interface) vers chains_[target], si elle est
// plus récente que ce qui y est déjà
bool XrApp::CopyLatest(int eye, int target)
{
    const EyeChain& chain = chains_[target];
    render::SharedFrame frame;
    return render::AcquireLatestFrame(eye, chain.view.eye == eye ? chain.copiedSeq : 0, frame) &&
           CopyGameFrame(frame, eye, target);
}

// Texture partagée du jeu (slot de frame) ouverte dans notre device D3D11, ou nullptr
ID3D11Texture2D* XrApp::OpenShared(const render::SharedFrame& frame)
{
    if (frame.generation != sharedGeneration_) {
        for (auto*& t : shared_)
            if (t) {
                t->Release();
                t = nullptr;
            }
        sharedGeneration_ = frame.generation;
    }
    ID3D11Texture2D*& src = shared_[frame.slot];
    if (!src) {
        HRESULT hr = device_->OpenSharedResource(frame.handle, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&src));
        if (FAILED(hr)) {
            // Réessayé à chaque frame du casque : une ligne toutes les 10 s
            const ULONGLONG now = GetTickCount64();
            if (!openFailedAt_ || now - openFailedAt_ > 10000) {
                openFailedAt_ = now;
                LOG_XR("ERREUR : OpenSharedResource slot %d : 0x%08lX. Image du jeu illisible pour le casque : sur un "
                       "ordinateur a deux cartes graphiques, mettre mb_warband_wse2_x64.exe en « Hautes performances » "
                       "(Parametres Windows, Affichage, Graphiques)", frame.slot, static_cast<unsigned long>(hr));
            }
            src = nullptr;
        }
    }
    return src;
}

// Image de la swapchain prête à être remplie
bool XrApp::AcquireImage(XrSwapchain swapchain, uint32_t& index)
{
    XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wi.timeout = XR_INFINITE_DURATION;
    {
        Phase p("xrAcquireSwapchainImage");
        if (!Check(xrAcquireSwapchainImage(swapchain, &ai, &index), "xrAcquireSwapchainImage"))
            return false;
    }
    Phase p("xrWaitSwapchainImage");
    if (Check(xrWaitSwapchainImage(swapchain, &wi), "xrWaitSwapchainImage"))
        return true;
    XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    xrReleaseSwapchainImage(swapchain, &ri);
    return false;
}

// Fin de la copie qui vient d'être demandée, à suivre côté GPU
void XrApp::MarkCopy(EyeChain& chain)
{
    if (!chain.done) {
        const D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT, 0};
        device_->CreateQuery(&qd, &chain.done);
    }
    if (chain.done) {
        context_->End(chain.done);
        chain.copying = true;
    }
}

// Copie une image réservée du jeu dans la swapchain target. Renvoie true si une image a été copiée.
// hold : image gardée jusqu'à la fin de sa copie (ShowHeldPair) au lieu d'être rendue aussitôt au casque.
bool XrApp::CopyGameFrame(const render::SharedFrame& frame, int eye, int target, bool hold)
{
    EyeChain& chain = chains_[target];
    bool copied = false;
    ID3D11Texture2D* src = OpenShared(frame);
    uint32_t index = 0;
    // Recréer les swapchains remet chain à zéro
    if (src && EnsureSwapchains(frame.width, frame.height) && AcquireImage(chain.swapchain, index)) {
        context_->CopySubresourceRegion(chain.images[index].texture, 0, 0, 0, 0, src, 0, nullptr);
        // La texture du jeu ne lui est rendue qu'une fois la copie GPU finie
        // (FinishCopies) : pas d'attente ici, qui retarderait la frame du casque
        MarkCopy(chain);
        copied = true;
        chain.copiedSeq = frame.seq;
        render::RenderView view = frame.view;
        view.eye = eye;
        if (hold) {
            chain.held = true;
            chain.heldView = view;
        } else {
            chain.hasContent = true;
            chain.view = view;
        }
        if (eye == 0 || eye == 1)
            eyeCheck_.OnEyeCopied(device_, src, view);
        if ((eye == render::kEyeFlat || eye == render::kEyeUi) && ScreenInHandsLayer())
            CopyPanel(panels_[eye == render::kEyeUi ? 1 : 0], src, frame.width, frame.height);
        if (!chain.held) {
            XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
            Phase p("xrReleaseSwapchainImage");
            xrReleaseSwapchainImage(chain.swapchain, &ri);
        }
    }
    if (copied)
        copySlots_.push_back(frame.slot);
    else
        render::ReleaseFrame(frame.slot);
    return copied;
}

// Copie une paire réservée du jeu : dans la même image de la swapchain commune (eyesTogether_), sinon œil par
// œil. Renvoie true si les deux yeux ont été copiés.
bool XrApp::CopyPair(const render::SharedFrame (&pair)[2], bool hold)
{
    if (!EnsureSwapchains(pair[0].width, pair[0].height)) {
        for (const render::SharedFrame& f : pair)
            render::ReleaseFrame(f.slot);
        return false;
    }
    if (!eyesTogether_) {
        const bool left = CopyGameFrame(pair[0], 0, 0, hold), right = CopyGameFrame(pair[1], 1, 1, hold);
        if (chains_[0].held != chains_[1].held)
            ShowHeldPair(); // un œil en échec : l'autre n'est pas retenu
        return left && right;
    }
    ID3D11Texture2D* src[2] = {OpenShared(pair[0]), OpenShared(pair[1])};
    uint32_t index = 0;
    if (!src[0] || !src[1] || !AcquireImage(chains_[0].swapchain, index)) {
        for (const render::SharedFrame& f : pair)
            render::ReleaseFrame(f.slot);
        return false;
    }
    for (int e = 0; e < 2; ++e) {
        context_->CopySubresourceRegion(chains_[0].images[index].texture, 0, EyeX(e), 0, 0, src[e], 0, nullptr);
        MarkCopy(chains_[e]);
        chains_[e].copiedSeq = pair[e].seq;
        chains_[e].held = true;
        chains_[e].heldView = pair[e].view;
        chains_[e].heldView.eye = e;
        eyeCheck_.OnEyeCopied(device_, src[e], chains_[e].heldView);
        copySlots_.push_back(pair[e].slot);
    }
    if (!hold)
        ShowHeldPair();
    return true;
}

// Les deux yeux gardés (CopyGameFrame, hold) sont rendus ensemble au casque, avec leurs vues
void XrApp::ShowHeldPair()
{
    for (int e = 0; e < 2; ++e) {
        EyeChain& chain = chains_[e];
        if (!chain.held)
            continue;
        if (chain.swapchain != XR_NULL_HANDLE) { // œil droit dans la swapchain commune : déjà rendue
            XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
            Phase p("xrReleaseSwapchainImage");
            xrReleaseSwapchainImage(chain.swapchain, &ri);
        }
        chain.held = false;
        chain.hasContent = true;
        chain.view = chain.heldView;
    }
}

void XrApp::ResizeWindowOnce()
{
    // Échelle de rendu modifiée en cours de partie : nouveau redimensionnement
    const float scale = config::Get(config::Id::RenderScale);
    if (windowResized_ && scale != windowScale_)
        windowResized_ = false;
    if (!running_ || windowResized_ || !recommendedWidth_ || !recommendedHeight_ ||
        !config::GetBool(config::Id::ResizeWindow))
        return;
    // Dimensions paires, au moins 256
    const auto scaled = [scale](uint32_t v) {
        return std::max<UINT>(256, static_cast<UINT>(v * scale / 2.0f + 0.5f) * 2);
    };
    const UINT w = scaled(recommendedWidth_), h = scaled(recommendedHeight_);
    if (render::ResizeGameWindow(w, h)) {
        windowResized_ = true;
        windowScale_ = scale;
        LOG_XR("resolution de rendu par oeil : %ux%u (echelle %.2f de la resolution recommandee)", w, h, scale);
    } else if (!windowWaitLogged_) {
        LOG_XR("fenetre du jeu pas encore connue : redimensionnement au premier Present");
        windowWaitLogged_ = true;
    }
}

void XrApp::RenderFrame()
{
    ResizeWindowOnce();
    XrFrameWaitInfo wi{XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState fs{XR_TYPE_FRAME_STATE};
    {
        Phase p("xrWaitFrame");
        const XrResult r = xrWaitFrame(session_, &wi, &fs);
        if (XR_FAILED(r))
            return NoteFailure(r, "xrWaitFrame");
    }
    XrFrameBeginInfo bi{XR_TYPE_FRAME_BEGIN_INFO};
    {
        Phase p("xrBeginFrame");
        const XrResult r = xrBeginFrame(session_, &bi);
        if (XR_FAILED(r))
            return NoteFailure(r, "xrBeginFrame");
    }
    if (spaceResetAt_ && fs.predictedDisplayTime >= spaceResetAt_)
        ResetRecenter();
    if (recenterPending_) {
        recenterPending_ = false;
        Recenter(fs.predictedDisplayTime);
    }

    ApplyTestHead(fs.predictedDisplayTime);
    // Poses de la tête et des yeux prédites pour cet affichage : le jeu les utilisera pour
    // ses prochaines images
    XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
    const XrSpaceLocationFlags needed = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
    XrViewLocateInfo vli{XR_TYPE_VIEW_LOCATE_INFO};
    vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    vli.displayTime = fs.predictedDisplayTime;
    vli.space = localSpace_;
    XrViewState vs{XR_TYPE_VIEW_STATE};
    XrView eyeViews[2]{{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
    uint32_t viewCount = 0;
    const bool eyesValid = XR_SUCCEEDED(xrLocateSpace(viewSpace_, localSpace_, fs.predictedDisplayTime, &loc)) &&
                           (loc.locationFlags & needed) == needed &&
                           XR_SUCCEEDED(xrLocateViews(session_, &vli, &vs, 2, &viewCount, eyeViews)) &&
                           viewCount == 2 && (vs.viewStateFlags & needed) == needed;
    if (eyesValid) {
        ApplyTestFov(eyeViews);
        // Pose donnée au jeu : prédite plus loin si demandé (son image s'affiche plus tard que cette
        // frame). Les manettes de cette frame gardent la pose de son affichage (loc, eyeViews).
        const float extraMs = config::Get(config::Id::HeadPredictionMs);
        XrSpaceLocation gameLoc = loc;
        XrView gameViews[2] = {eyeViews[0], eyeViews[1]};
        if (extraMs > 0) {
            XrViewLocateInfo gvli = vli;
            gvli.displayTime = fs.predictedDisplayTime + static_cast<XrTime>(extraMs * 1e6f);
            XrSpaceLocation l{XR_TYPE_SPACE_LOCATION};
            XrViewState gvs{XR_TYPE_VIEW_STATE};
            XrView gv[2]{{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
            uint32_t n = 0;
            if (XR_SUCCEEDED(xrLocateSpace(viewSpace_, localSpace_, gvli.displayTime, &l)) &&
                (l.locationFlags & needed) == needed &&
                XR_SUCCEEDED(xrLocateViews(session_, &gvli, &gvs, 2, &n, gv)) && n == 2 &&
                (gvs.viewStateFlags & needed) == needed) {
                ApplyTestFov(gv);
                gameLoc = l;
                gameViews[0] = gv[0], gameViews[1] = gv[1];
            }
            if (extraMs != predictionLogged_) {
                LOG_XR("prediction de la tete pour le jeu : +%.1f ms", extraMs);
                predictionLogged_ = extraMs;
            }
        }
        PublishHead(&gameLoc.pose, gameViews);
        if (!eyesLogged_) {
            constexpr float kDeg = 57.29578f;
            const float dx = eyeViews[1].pose.position.x - eyeViews[0].pose.position.x;
            const float dy = eyeViews[1].pose.position.y - eyeViews[0].pose.position.y;
            const float dz = eyeViews[1].pose.position.z - eyeViews[0].pose.position.z;
            LOG_XR("yeux : ecart %.1f mm", std::sqrt(dx * dx + dy * dy + dz * dz) * 1000.0f);
            XrFovf testFov[2];
            if (TestFov(testFov))
                LOG_XR("  essai : champ de vue impose par WARBANDVR_TEST_FOV (au lieu de celui du runtime)");
            for (int e = 0; e < 2; ++e)
                LOG_XR("  oeil %s : champ de vue g=%.1f d=%.1f h=%.1f b=%.1f degres", e ? "droit" : "gauche",
                       eyeViews[e].fov.angleLeft * kDeg, eyeViews[e].fov.angleRight * kDeg,
                       eyeViews[e].fov.angleUp * kDeg, eyeViews[e].fov.angleDown * kDeg);
            eyesLogged_ = true;
        }
    }

    // Mode plat (quad) si l'image plate est la plus récente, sinon stéréo (projection). Passage en
    // stéréo à la première paire complète seulement : l'image plate reste affichée jusque-là (sinon
    // une image du casque sans rien, noire, à l'entrée d'une mission et au retour sur la carte).
    uint64_t seqs[render::kCategories]{};
    render::LatestSeqs(seqs);
    stereoShown_ = std::max(seqs[1], seqs[2]) > seqs[0] && (stereoShown_ || render::LatestCompletePair(seqs[0]) != 0);
    // Copies de la frame précédente finies : textures rendues au jeu, paire gardée montrée.
    // Carte graphique chargée (chute de la cadence), les copies durent une bonne partie de la frame et
    // n'étaient finies pour aucun œil à xrEndFrame : un compositeur qui n'attend pas leur fin lit un œil avant
    // sa copie, donc l'image précédente avec la pose de la nouvelle. L'œil droit, copié en second, y est le plus
    // exposé (saccades signalées au Steam Frame ; non reproduites avec SteamVR simulé). Une paire n'est donc
    // rendue au casque qu'une fois ses DEUX copies finies, sans attendre : la précédente reste affichée, avec
    // sa propre pose. Coût : une frame de retard quand la carte est occupée.
    const bool hold = !testenv::Disabled("eye_hold");
    FinishCopies(false);
    if (pendingSlots_.empty())
        ShowHeldPair();
    const bool canCopy = pendingSlots_.empty() || !hold; // une seule série de copies à la fois
    // Stéréo : les deux yeux viennent toujours de la même paire (même pose de tête, images
    // consécutives du jeu), la plus récente dont les DEUX images sont finies. Prendre la
    // dernière image de chaque œil séparément mélangeait des paires : l'œil droit montrait
    // un autre instant que le gauche et tremblait.
    // Les deux yeux sont réservés d'un seul tenant (AcquirePair) : le jeu ne peut pas réécrire le second
    // pendant la copie du premier.
    if (!stereoShown_)
        shownPair_ = 0; // pas de paires sautées comptées au retour en stéréo
    if (fs.shouldRender && stereoShown_) {
        render::SharedFrame pair[2];
        if (canCopy && render::AcquirePair(shownPair_, pair)) {
            const uint64_t id = pair[0].view.pair;
            NotePair(pair);
            ++newPairs_;
            if (shownPair_ > 0)
                skippedPairs_ += id - shownPair_ - 1;
            shownPair_ = id;
            // Témoin des essais (smoke_test -Disable right_eye_pose -Jitter) : œil droit déclaré avec la pose de
            // la paire précédente, défaut que la mesure doit voir
            if (testenv::Disabled("right_eye_pose")) {
                static render::RenderView last;
                std::swap(last, pair[1].view);
                pair[1].view.eye = 1, pair[1].view.pair = id, pair[1].view.valid = true;
            }
            framesCopied_ += 2 * CopyPair(pair, hold);
        } else {
            ++repeatFrames_;
            blockedFrames_ += !canCopy && render::LatestCompletePair(0) > shownPair_;
        }
        if (canCopy)
            CopyLatest(render::kEyeUi, kUiChain);
    } else if (fs.shouldRender && canCopy) {
        framesCopied_ += CopyLatest(render::kEyeFlat, 0);
    }
    eyeCheck_.Flush(context_); // ses copies avant SubmitCopies : images du jeu protégées jusqu'à leur fin
    SubmitCopies();
    eyeCheck_.Update(context_); // ordre des yeux vérifié d'après les images (journal)

    // Carte graphique libre : copie finie presque aussitôt, montrée dès cette frame
    if (chains_[0].held && !pendingSlots_.empty()) {
        LARGE_INTEGER freq{}, from{}, t{};
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&from);
        do {
            if (context_->GetData(copyDone_, nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_FALSE) {
                FinishCopies(false);
                ShowHeldPair();
                break;
            }
            SwitchToThread();
            QueryPerformanceCounter(&t);
        } while (t.QuadPart - from.QuadPart < freq.QuadPart / 1000); // 1 ms au plus
        heldFrames_ += chains_[0].held;
    }

    const double testHz = testenv::HeadsetHz();
    UpdatePacing(testHz > 0 ? static_cast<XrDuration>(1e9 / testHz) : fs.predictedDisplayPeriod, stereoShown_);

    XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
    XrCompositionLayerProjection proj{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    XrCompositionLayerProjectionView views[2]{};
    XrCompositionLayerQuad hud{XR_TYPE_COMPOSITION_LAYER_QUAD};
    XrCompositionLayerQuad cursor{XR_TYPE_COMPOSITION_LAYER_QUAD};
    XrCompositionLayerProjection handsLayer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    XrCompositionLayerProjectionView handViews[2]{};
    XrCompositionLayerQuad keyboardLayer{XR_TYPE_COMPOSITION_LAYER_QUAD};
    XrCompositionLayerQuad mappingLayer{XR_TYPE_COMPOSITION_LAYER_QUAD};
    XrCompositionLayerQuad radialLayer{XR_TYPE_COMPOSITION_LAYER_QUAD};
    const XrCompositionLayerBaseHeader* layers[8]{};
    uint32_t layerCount = 0;
    const XrRect2Di fullRect{{0, 0}, {static_cast<int32_t>(scWidth_), static_cast<int32_t>(scHeight_)}};

    const bool eyesReady = chains_[0].hasContent && chains_[1].hasContent && chains_[0].view.eye == 0 &&
                           chains_[1].view.eye == 1 && chains_[0].view.valid && chains_[1].view.valid;
    // Ce que le casque montre vraiment : au passage d'un mode à l'autre, le précédent reste affiché jusqu'à la fin
    // de la première copie du nouveau
    const bool stereo = eyesReady;
    // Carte du monde immersive : la scène en stéréo, son interface posée dans l'espace LOCAL à la place de
    // l'image du jeu (pointée comme l'écran virtuel)
    const bool mapView = fs.shouldRender && stereo && eyesReady && chains_[0].view.map;
    const render::RenderView& mapCam = chains_[0].view;
    const float mapDistance = config::Get(config::Id::MapDistance);
    const float mapWidth = mapDistance * (mapCam.mapTanRight - mapCam.mapTanLeft);
    const float mapHeight = mapDistance * (mapCam.mapTanUp - mapCam.mapTanDown);
    // Pose de l'interface : celle de la vue d'où cette image de l'interface a été calculée (identité, ou la tête
    // au rendu : réglage map_ui_follow), la seule où un point de l'interface tombe sur le même point de la carte
    XrControls::Screen mapScreen{mapDistance, mapWidth, mapHeight};
    if (mapView) {
        const render::RenderView& v = chains_[kUiChain].view.map ? chains_[kUiChain].view : mapCam;
        mapScreen.pose = {{v.uiQx, v.uiQy, v.uiQz, v.uiQw}, {v.uiPx, v.uiPy, v.uiPz}};
    }
    // Écran virtuel / interface de la carte dans le calque des manettes plutôt qu'en calque quad
    const bool inHands = ScreenInHandsLayer();
    bool hudInHands = false;
    if (fs.shouldRender && stereo && eyesReady) {
        // Chaque œil : sa dernière image, avec la pose et le champ de vue de son rendu (le
        // runtime corrige l'écart avec la pose réelle au moment de l'affichage)
        // Diagnostics : l'image (et la vue) de l'œil gauche, ou du droit, pour les deux yeux
        const bool leftOnly = config::GetBool(config::Id::DebugLeftImageBothEyes);
        const bool rightOnly = !leftOnly && config::GetBool(config::Id::DebugRightImageBothEyes);
        for (int e = 0; e < 2; ++e) {
            const int src = leftOnly ? 0 : rightOnly ? 1 : e;
            const render::RenderView& v = chains_[src].view;
            views[e] = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
            views[e].pose.orientation = {v.qx, v.qy, v.qz, v.qw};
            views[e].pose.position = {v.px, v.py, v.pz};
            views[e].fov = {v.angleLeft, v.angleRight, v.angleUp, v.angleDown};
            views[e].subImage = {chains_[eyesTogether_ ? 0 : src].swapchain, fullRect, 0};
            views[e].subImage.imageRect.offset.x = static_cast<int32_t>(EyeX(src));
        }
        static bool loggedLeftOnly = false;
        if (leftOnly != loggedLeftOnly) {
            LOG_XR("diagnostic : image gauche dans les deux yeux %s", leftOnly ? "ACTIVE" : "desactive");
            loggedLeftOnly = leftOnly;
        }
        static bool loggedRightOnly = false;
        if (rightOnly != loggedRightOnly) {
            LOG_XR("diagnostic : image droite dans les deux yeux %s", rightOnly ? "ACTIVE" : "desactive");
            loggedRightOnly = rightOnly;
        }
        proj.space = localSpace_;
        proj.viewCount = 2;
        proj.views = views;
        layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&proj);

        // Interface par-dessus, sur un écran lié à la tête. Elle a été dessinée sur un fond
        // transparent noir : couleurs prémultipliées par l'alpha.
        const EyeChain& ui = chains_[kUiChain];
        if (ui.hasContent && ui.view.eye == render::kEyeUi) {
            hud.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            hud.space = mapView ? localSpace_ : viewSpace_;
            hud.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            hud.subImage = {ui.swapchain, fullRect, 0};
            hud.pose.orientation.w = 1.0f;
            hud.pose.position = {0.0f, 0.0f, -HudDistance()};
            if (mapView)
                hud.pose = {mapScreen.pose.orientation, mapScreen.ToSpace({0.0f, 0.0f, -mapDistance})};
            hud.size = mapView ? XrExtent2Df{mapWidth, mapHeight} : XrExtent2Df{HudWidth(), HudWidth() * scHeight_ / scWidth_};
            if (mapView != mapLogged_) {
                LOG_XR("carte du monde immersive %s (interface %.2f x %.2f m a %.1f m)", mapView ? "affichee" : "quittee",
                       mapWidth, mapHeight, mapDistance);
                mapLogged_ = mapView;
            }
            hudInHands = mapView && inHands && panels_[1].hasContent;
            if (!hudInHands)
                layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&hud);
            if (!hudLogged_) {
                LOG_XR("interface affichee dans un calque separe (%.1f m a %.1f m)", HudWidth(), HudDistance());
                hudLogged_ = true;
            }
        }
        if (!stereoLogged_) {
            LOG_XR("premiere image stereo soumise (rendu alterne)");
            stereoLogged_ = true;
        }
    }

    // Écran virtuel (menus) : l'image plate, pilotée par le pointeur des manettes
    const bool screenActive =
        fs.shouldRender && !stereo && chains_[0].hasContent && chains_[0].view.eye == render::kEyeFlat;
    // Écran pointé par les manettes ou la souris : l'écran virtuel, ou l'interface de la carte
    const bool pointerScreen = screenActive || mapView;
    XrControls::Screen screen{ScreenDistance(), ScreenWidth(),
                              scWidth_ ? ScreenWidth() * scHeight_ / scWidth_ : 0.0f};
    if (mapView)
        screen = mapScreen;
    // Clavier virtuel sous l'écran quand un champ de texte du jeu a le focus
    screen.keyboard = screenActive && engine::TextInputActive();
    if (screen.keyboard) {
        screen.keyboardWidth = screen.width * 0.8f;
        screen.keyboardHeight = VirtualKeyboard::HeightFor(screen.keyboardWidth);
        screen.keyboardY = -screen.height / 2 - screen.keyboardHeight / 2 - 0.03f;
    }
    // Touches des manettes à droite de l'écran, tant que le menu Échap du jeu est ouvert
    screen.mapping = screenActive && engine::EscapeMenuOpen();
    if (screen.mapping) {
        const MappingPanel::Place place = MappingPanel::PlaceFor(screen.distance, screen.width);
        screen.mappingPose = place.pose, screen.mappingWidth = place.width, screen.mappingHeight = place.height;
    }
    if (screen.mapping != mappingLogged_) {
        LOG_XR("menu Echap %s : panneau des touches %s", screen.mapping ? "ouvert" : "ferme",
               screen.mapping ? "affiche" : "masque");
        mappingLogged_ = screen.mapping;
        if (!screen.mapping)
            mapping_.Hidden();
    }
    if (screen.keyboard != keyboardLogged_) {
        LOG_XR("champ de texte %s : clavier virtuel %s", screen.keyboard ? "actif" : "inactif",
               screen.keyboard ? "affiche" : "masque");
        keyboardLogged_ = screen.keyboard;
    }
    XrVector3f hit{};
    const bool pointing = controls_.Update(session_, localSpace_, fs.predictedDisplayTime,
                                           eyesValid ? &loc.pose : nullptr, state_ == XR_SESSION_STATE_FOCUSED,
                                           stereo && eyesReady && !mapView, pointerScreen, screen, hit);
    if (testenv::Active() && mapView && pointing) { // direction du curseur vue de la tête, à comparer à la visée du jeu
        static ULONGLONG last = 0;
        const XrVector3f& o = screen.pose.position;
        if (const ULONGLONG t = GetTickCount64(); t - last >= 1000 && hit.z < o.z) {
            last = t;
            LOG_XR("essai : point affiche sur la carte %.3f %.3f", (hit.x - o.x) / (o.z - hit.z), (hit.y - o.y) / (o.z - hit.z));
        }
    }
    // Menu radial des ordres (combat), devant les yeux, par-dessus l'interface
    if (fs.shouldRender && stereo && eyesReady && controls_.GetRadial().open &&
        radial_.Layer(viewSpace_, controls_.GetRadial(), radialLayer))
        layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&radialLayer);
    else if (fs.shouldRender && stereo && eyesReady && controls_.Hint() &&
             radial_.HintLayer(viewSpace_, controls_.Hint(), radialLayer))
        layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&radialLayer);
    recenterPending_ |= controls_.TakeRecenterRequest();
    // Mode classique : curseur des menus déplacé par la vraie souris, sur l'écran virtuel ou la carte
    float mouseU = 0, mouseV = 0;
    const bool mouseCursor = pointerScreen && input::GetMouseCursor(mouseU, mouseV);
    if (mouseCursor)
        hit = screen.ToSpace({(mouseU - 0.5f) * screen.width, (0.5f - mouseV) * screen.height, -screen.distance});
    float kbU = 0, kbV = 0;
    const bool onKeyboard = screen.keyboard && controls_.KeyboardHover(kbU, kbV);
    if (screen.keyboard)
        keyboard_.Update(onKeyboard, kbU, kbV, onKeyboard && controls_.KeyboardClick());
    float mapU = 0, mapV = 0;
    const bool onMapping = screen.mapping && controls_.MappingHover(mapU, mapV);
    if (screen.mapping && mapping_.Update(controls_.Family(), controls_.Language(), onMapping, mapU, mapV,
                                          onMapping && controls_.MappingClick()))
        LOG_XR("touches des manettes modifiees dans le casque");
    const bool screenInHands = screenActive && inHands && panels_[0].hasContent;
    if (screenActive) {
        quad.space = localSpace_;
        quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        quad.subImage = {chains_[0].swapchain, fullRect, 0};
        quad.pose.orientation.w = 1.0f;
        quad.pose.position = {0.0f, 0.0f, -ScreenDistance()};
        quad.size = {screen.width, screen.height};
        if (!screenInHands)
            layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad);
        if (screen.keyboard &&
            keyboard_.Layer(localSpace_, {0.0f, screen.keyboardY, -screen.distance}, screen.keyboardWidth, keyboardLayer))
            layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&keyboardLayer);
        if (screen.mapping &&
            mapping_.Layer(localSpace_, {screen.mappingPose, screen.mappingWidth, screen.mappingHeight}, mappingLayer))
            layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&mappingLayer);
    }
    if (pointerScreen) {
        // Manettes 3D et rayon (devant l'écran s'il est dans le même calque), puis le point du curseur
        // par-dessus
        HandRenderer::Panel panel;
        if (screenInHands)
            panel = {panels_[0].srv, {0.0f, 0.0f, -screen.distance}, screen.width, screen.height, true};
        else if (hudInHands)
            panel = {panels_[1].srv, hud.pose.position, mapWidth, mapHeight, false, hud.pose.orientation};
        const bool withPanel = screenInHands || hudInHands;
        if (eyesValid &&
            hands_.Render(eyeViews, controls_, localSpace_, handsLayer, handViews, withPanel ? &panel : nullptr))
            layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&handsLayer);
        else if (screenInHands) // repli : calque quad
            layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad);
        else if (hudInHands)
            layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&hud);
        if ((pointing || onKeyboard || onMapping || mouseCursor) && EnsureCursor()) {
            cursor.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            cursor.space = localSpace_;
            cursor.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
            cursor.subImage = {cursorSwapchain_, {{0, 0}, {kCursorPixels, kCursorPixels}}, 0};
            // À plat sur l'écran, un peu devant
            const XrVector3f base = screen.ToSpace({0, 0, 0}), front = screen.ToSpace({0, 0, 0.005f});
            cursor.pose.orientation = screen.pose.orientation;
            cursor.pose.position = {hit.x + front.x - base.x, hit.y + front.y - base.y, hit.z + front.z - base.z};
            if (onMapping) // à plat sur le panneau, qui est tourné vers le joueur
                cursor.pose.orientation = screen.mappingPose.orientation;
            cursor.size = {kCursorSize, kCursorSize};
            layers[layerCount++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&cursor);
        }
    }

    XrFrameEndInfo ei{XR_TYPE_FRAME_END_INFO};
    ei.displayTime = fs.predictedDisplayTime;
    ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    ei.layerCount = layerCount;
    ei.layers = layers;
    LogLayers(layers, layerCount, {{&proj, "projection"}, {&hud, "interface"}, {&radialLayer, "menu radial"},
                                   {&quad, "ecran"}, {&keyboardLayer, "clavier"}, {&mappingLayer, "touches"}, {&handsLayer, "manettes"}},
              stereo && !chains_[kUiChain].hasContent);
    for (EyeChain& c : chains_)
        if (c.copying) {
            c.copying = context_->GetData(c.done, nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_FALSE;
            c.unfinished += c.copying && !c.held; // montrée au casque avant d'être finie
        }
    {
        Phase p("xrEndFrame");
        const XrResult r = xrEndFrame(session_, &ei);
        if (XR_FAILED(r)) {
            // Chaque échec compte, une ligne au plus toutes les 5 s
            ++endFrameErrors_;
            const ULONGLONG now = GetTickCount64();
            if (endFrameErrors_ == 1 || now - endFrameErrorAt_ >= 5000) {
                char name[XR_MAX_RESULT_STRING_SIZE]{};
                ResultName(r, name);
                LOG_XR("ERREUR : xrEndFrame -> %s (%u calques, %llu echecs au total)", name, layerCount,
                       static_cast<unsigned long long>(endFrameErrors_));
                endFrameErrorAt_ = now;
            }
            return;
        }
    }
    // Hors affichage (SYNCHRONIZED), certains runtimes ne cadencent pas xrWaitFrame :
    // on évite de tourner à vide
    if (!fs.shouldRender)
        Sleep(5);

    ++framesSubmitted_;
    const ULONGLONG now = GetTickCount64();
    if (framesSubmitted_ == 1) {
        LOG_XR("premiere frame soumise au casque");
        lastStats_ = now;
    } else if (now - lastStats_ >= kStatsIntervalMs) {
        const render::GpuLag lag = render::TakeGpuLag();
        LOG_XR("frames casque : %llu soumises, %llu images du jeu copiees ; paires stereo : %llu nouvelles, "
               "%llu sautees, %llu frames sans nouvelle paire ; %llu images du jeu perdues ; copies en cours a l'envoi : gauche %llu, droite %llu ; paires retenues : %llu ; "
               "attente des paires %.1f ms (max %.1f), %llu hors phase ; rendu %.1f ms ; copie vers le casque %.1f ms (max %.1f), %llu frames manquees a cause d'elle ; retard de la carte graphique %.1f ms (max %.1f)",
               framesSubmitted_, framesCopied_, newPairs_, skippedPairs_, repeatFrames_,
               static_cast<unsigned long long>(render::TakeLostImages()), chains_[0].unfinished, chains_[1].unfinished, heldFrames_,
               newPairs_ ? ageSum_ / static_cast<double>(newPairs_) : 0.0, ageMax_, unlockedPairs_, render::cost::FrameMs(),
               copyCount_ ? copySum_ / static_cast<double>(copyCount_) : 0.0, copyMax_, blockedFrames_, lag.average, lag.max);
        copySum_ = copyMax_ = 0;
        copyCount_ = blockedFrames_ = 0;
        chains_[0].unfinished = chains_[1].unfinished = 0;
        newPairs_ = skippedPairs_ = repeatFrames_ = heldFrames_ = unlockedPairs_ = 0;
        ageSum_ = ageMax_ = 0;
        lastStats_ = now;
    }
}

void XrApp::Shutdown()
{
    // Textures du jeu encore retenues : sinon elles resteraient « en lecture » pour la session suivante
    for (std::vector<int>* slots : {&pendingSlots_, &copySlots_}) {
        for (int slot : *slots)
            render::ReleaseFrame(slot);
        slots->clear();
    }
    DestroySwapchains();
    if (cursorSwapchain_ != XR_NULL_HANDLE)
        xrDestroySwapchain(cursorSwapchain_);
    cursorSwapchain_ = XR_NULL_HANDLE;
    cursorReady_ = false;
    hands_.Shutdown();
    DestroyPanels();
    eyeCheck_.Release();
    keyboard_.Shutdown();
    mapping_.Shutdown();
    radial_.Shutdown();
    controls_.Shutdown();
    for (auto*& t : shared_)
        if (t) {
            t->Release();
            t = nullptr;
        }
    PublishHead(nullptr, nullptr);
    if (viewSpace_ != XR_NULL_HANDLE)
        xrDestroySpace(viewSpace_);
    viewSpace_ = XR_NULL_HANDLE;
    if (localSpace_ != XR_NULL_HANDLE)
        xrDestroySpace(localSpace_);
    if (baseSpace_ != XR_NULL_HANDLE)
        xrDestroySpace(baseSpace_);
    baseSpace_ = XR_NULL_HANDLE;
    if (session_ != XR_NULL_HANDLE)
        xrDestroySession(session_);
    if (instance_ != XR_NULL_HANDLE)
        xrDestroyInstance(instance_);
    localSpace_ = XR_NULL_HANDLE;
    session_ = XR_NULL_HANDLE;
    instance_ = XR_NULL_HANDLE;
    getAudioGuid_ = nullptr; // propre à l'instance
    audioGuidLooked_ = false;
    if (copyDone_)
        copyDone_->Release();
    if (context_)
        context_->Release();
    if (device_)
        device_->Release();
    copyDone_ = nullptr;
    context_ = nullptr;
    device_ = nullptr;
}

void XrApp::Run()
{
    // Runtime pas encore prêt (casque sans fil pas encore connecté, SteamVR qui démarre...) :
    // on réessaie au lieu d'abandonner la VR pour toute la partie
    bool warned = false;
    while (!g_stop && !CreateInstance()) {
        if (!warned) {
            LOG_XR("runtime OpenXR pas pret (casque connecte ?), nouvel essai toutes les 3 s");
            warned = true;
        }
        Sleep(3000);
    }
    if (g_stop || !WaitForSystem() || !CreateDevice() || !CreateSession()) {
        LOG_XR("OpenXR indisponible : le jeu continue sans VR");
        lost_ = true; // échec peut-être passager
        return;
    }
    started_ = true;
    controls_.Init(instance_, session_);
    // Manettes : géométrie simple, une résolution modérée suffit ; pleine résolution si l'écran virtuel
    // est dessiné dans leur calque (texte des menus)
    const uint32_t handSize =
        ScreenInHandsLayer()
            ? std::clamp<uint32_t>(recommendedWidth_ ? recommendedWidth_ : 2048, 512, 2560)
            : std::clamp<uint32_t>(recommendedWidth_ ? recommendedWidth_ * 6 / 10 : 1024, 512, 1536);
    hands_.Init(session_, device_, context_, format_, handSize);
    keyboard_.Init(session_, device_, context_, format_);
    mapping_.Init(session_, device_, context_, format_);
    radial_.Init(session_, device_, context_, format_);
    LOG_XR("en attente de l'etat READY (mettre le casque)");
    ULONGLONG lastConfigCheck = 0;
    while (!g_stop && !exitRequested_) {
        {
            Phase p("xrPollEvent");
            PollEvents();
        }
        // Réglages modifiés (outil de configuration ou à la main) : relus à chaud ; sortie
        // audio du casque suivie
        if (GetTickCount64() - lastConfigCheck > 1000) {
            lastConfigCheck = GetTickCount64();
            UpdateAudio();
            if (config::ReloadIfChanged()) {
                ApplyConfigToState(false);
                ApplyRefreshRate();
                LOG_XR("reglages recharges (warband_vr.ini)");
            }
        }
        render::MaintainCursorConfine(config::GetBool(config::Id::MouseTurning), input::ClassicMode());
        if (running_)
            RenderFrame();
        else
            Sleep(50);
    }
    render::ReleaseCursorConfine();
    if (running_ && !lost_)
        xrEndSession(session_);
    running_ = false;
    PublishHead(nullptr, nullptr);
    LOG_XR("fin de la session OpenXR");
}

// Le service du runtime tourne-t-il ? xrCreateInstance lancerait SteamVR s'il est fermé
bool SteamVRRunning()
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return false;
    PROCESSENTRY32W pe{sizeof(pe)};
    bool found = false;
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !found; ok = Process32NextW(snap, &pe))
        found = _wcsicmp(pe.szExeFile, L"vrserver.exe") == 0;
    CloseHandle(snap);
    return found;
}

// Entre deux sessions. Renvoie false s'il ne faut pas recommencer.
// - Session perdue (câble, Wi-Fi, runtime arrêté) : nouvel essai toutes les 5 s, sans jamais relancer
//   SteamVR nous-mêmes.
// - Session quittée (menu du casque, SteamVR fermé) : le joueur l'a voulu ; elle ne reprend que si SteamVR
//   est fermé puis rouvert.
bool WaitForRuntime(bool lost, bool steamVR)
{
    if (!lost && !steamVR)
        return false;
    LOG_XR("VR arretee, le jeu continue a l'ecran : %s", lost ? "reprise des que le casque revient"
                                                              : "reprise si SteamVR est rouvert");
    bool closed = lost;
    for (int waited = 0; !g_stop; waited += 1000) {
        Sleep(1000);
        const bool runtime = !steamVR || SteamVRRunning();
        closed |= !runtime;
        if (closed && runtime && waited >= 4000)
            return true;
    }
    return false;
}

} // namespace

void Start()
{
    ApplyConfigToState(true);
    std::thread(Watchdog).detach();
    std::thread([] {
        int failures = 0; // sessions jamais démarrées de suite
        while (!g_stop) {
            bool lost = false, steamVR = false;
            {
                XrApp app;
                app.Run();
                lost = app.Lost(), steamVR = app.SteamVR();
                failures = app.Started() ? 0 : failures + 1;
            }
            if (failures >= 10 || !WaitForRuntime(lost, steamVR))
                break;
            ApplyConfigToState(false);
            LOG_XR("nouvelle session OpenXR");
        }
    }).detach();
}

namespace {
std::mutex g_handsMutex;
HandPose g_hands[2];
float g_turn = 0;
std::atomic<bool> g_swingBusy{false};
std::atomic<unsigned long long> g_swingStartMs{0};
std::atomic<bool> g_bowMode{false};
std::atomic<bool> g_triggerAttackMode{false};
std::atomic<bool> g_firstPersonRequest{false};
std::atomic<bool> g_manualViewToggle{false};
std::atomic<bool> g_drawing{false};
std::atomic<bool> g_twoHandGrip{false};
std::atomic<ULONGLONG> g_drawReleasedMs{0};
constexpr ULONGLONG kBowAimAfterShotMs = 1000;
std::atomic<int> g_aimSource{0};
std::atomic<float> g_bladeSpeed{0};
std::atomic<bool> g_alwaysActive{true}; // réglages : ApplyConfigToState
} // namespace

void AddTurn(float radians)
{
    std::lock_guard lock(g_handsMutex);
    g_turn += radians;
}

float TakeTurn()
{
    std::lock_guard lock(g_handsMutex);
    const float t = g_turn;
    g_turn = 0;
    return t;
}

void SetSwingBusy(bool busy)
{
    if (busy && !g_swingBusy.exchange(busy))
        g_swingStartMs = GetTickCount64();
    g_swingBusy = busy;
}

unsigned long long LastSwingStart()
{
    return g_swingStartMs;
}

bool IsSwingBusy()
{
    return g_swingBusy;
}

void SetBowMode(bool bow)
{
    g_bowMode = bow;
}

void RequestFirstPersonView()
{
    g_firstPersonRequest = true;
}

bool TakeFirstPersonViewRequest()
{
    return g_firstPersonRequest.exchange(false);
}

void NoteManualViewToggle()
{
    g_manualViewToggle = true;
}

bool TakeManualViewToggle()
{
    return g_manualViewToggle.exchange(false);
}

void SetTriggerAttackMode(bool on)
{
    g_triggerAttackMode = on;
}

bool IsTriggerAttackMode()
{
    return g_triggerAttackMode;
}

bool IsBowMode()
{
    return g_bowMode;
}

void SetDrawing(bool drawing)
{
    if (g_drawing && !drawing)
        g_drawReleasedMs = GetTickCount64();
    g_drawing = drawing;
}

bool IsDrawing()
{
    return g_drawing;
}

void SetTwoHandGrip(bool held)
{
    g_twoHandGrip = held;
}

bool IsTwoHandGrip()
{
    return g_twoHandGrip;
}

bool IsBowAiming()
{
    return g_drawing || GetTickCount64() - g_drawReleasedMs < kBowAimAfterShotMs;
}

void ApplyConfigToState(bool startup)
{
    g_alwaysActive = config::GetBool(config::Id::AlwaysActive);
    if (startup)
        g_aimSource = config::GetInt(config::Id::AimSource);
}

AimSource CycleAimSource()
{
    const int next = (g_aimSource + 1) % 3;
    g_aimSource = next;
    return static_cast<AimSource>(next);
}

bool ToggleAlwaysActive()
{
    const bool on = !g_alwaysActive;
    g_alwaysActive = on;
    return on;
}

bool IsAlwaysActive()
{
    return g_alwaysActive;
}

void SetBladeSpeed(float speed)
{
    g_bladeSpeed = speed;
}

float GetBladeSpeed()
{
    return g_bladeSpeed;
}

AimSource GetAimSource()
{
    return static_cast<AimSource>(g_aimSource.load());
}

void SetAimSource(AimSource source)
{
    g_aimSource = static_cast<int>(source);
}

void PublishHands(const HandPose hands[2])
{
    std::lock_guard lock(g_handsMutex);
    g_hands[0] = hands[0];
    g_hands[1] = hands[1];
}

void GetHands(HandPose out[2])
{
    std::lock_guard lock(g_handsMutex);
    out[0] = g_hands[0];
    out[1] = g_hands[1];
}

namespace {
std::atomic<uint32_t> g_haptic[2]{};      // demande en attente : force (0..1000) << 16 | durée en ms, 0 = aucune
std::atomic<ULONGLONG> g_hapticAtMs[2]{}; // dernière demande acceptée
} // namespace

void RequestHaptic(int hand, float strength, int ms)
{
    if (hand < 0 || hand > 1 || strength <= 0 || ms <= 0)
        return;
    const ULONGLONG now = GetTickCount64();
    if (now - g_hapticAtMs[hand].load() < 80)
        return;
    g_hapticAtMs[hand] = now;
    const uint32_t s = static_cast<uint32_t>(std::clamp(strength, 0.0f, 1.0f) * 1000.0f);
    g_haptic[hand] = (std::max(s, 1u) << 16) | static_cast<uint32_t>(std::clamp(ms, 1, 2000));
}

bool TakeHaptic(int hand, float& strength, int& ms)
{
    const uint32_t v = hand >= 0 && hand <= 1 ? g_haptic[hand].exchange(0) : 0;
    if (!v)
        return false;
    strength = (v >> 16) / 1000.0f;
    ms = static_cast<int>(v & 0xFFFF);
    return true;
}

bool GetHeadPose(HeadPose& out)
{
    std::lock_guard lock(g_headMutex);
    if (g_headValid)
        out = g_head;
    return g_headValid;
}

void RequestStop()
{
    g_stop = true;
}

} // namespace xr
