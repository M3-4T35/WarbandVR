// Caméra : rendu stéréo alterné de la scène principale.
//
// rglScene::render(ctx) remplit le contexte de rendu et fait le culling avec ctx->camera ;
// on y place la caméra sur l'œil rendu à cette frame (gauche et droit en alternance) :
// orientation du casque (on garde le cap du jeu), origine décalée de la position de l'œil,
// champ de vue asymétrique de l'œil, puis on recalcule le frustum. Seul le contexte de rendu est modifié, jamais
// l'état du jeu : pas de dérive, et la logique du jeu (visée, IA) n'est pas touchée.
// rglRenderer::renderContext rend ensuite une copie de ce contexte (pool du moteur, champ
// source) : on y retrouve la vue préparée par l'orientation exacte de la caméra et on la
// publie pour que le thread XR affiche l'image avec la bonne orientation.
#include "engine/camera_hook.h"
#include "engine/combat_hook.h"
#include "engine/gun_grip.h"
#include "engine/rgl.h"
#include "engine/true_stereo.h"
#include "input/dinput_hook.h"
#include "render/d3d9_hook.h"
#include "render/frame_cost.h"
#include "render/frame_profile.h"
#include "render/frame_share.h"
#include "render/game_window.h"
#include "render/msaa_resolve.h"
#include "render/ui_redirect.h"
#include "util/config.h"
#include "util/log.h"
#include "util/test_env.h"
#include "util/pattern.h"
#include "xr/xr_session.h"

#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <utility>
#include <mutex>
#include <string>

#define LOG_ENGINE(...) ::vrlog::Write("[engine]", __VA_ARGS__)

namespace engine {
namespace {

// rglScene::render : prologue différent selon la version de WSE2 (registres sauvegardés)
constexpr char kSceneRenderSigJul2026[] =
    "44 88 44 24 18 55 53 56 41 54 41 55 41 56 41 57 48 8D 6C 24 ?? 48 81 EC ?? ?? 00 00";
constexpr char kSceneRenderSigSep2026[] =
    "44 88 44 24 18 55 53 41 54 41 55 41 56 41 57 48 8D 6C 24 ?? 48 81 EC ?? ?? 00 00 8B 05";
constexpr char kRenderContextSig[] = "48 8B C4 44 88 40 18 55 41 57 48 8D A8 ?? ?? ?? ?? 48 81 EC ?? ?? ?? ?? "
                                     "48 89 58 E8 48 89 70 E0 48 89 78 D8 4C 89 60 D0 4C 89 68 C8 4C 89 70 C0";
constexpr char kComputePlanesSig[] =
    "40 55 48 8B EC 48 83 EC 50 80 39 00 0F 29 7C 24 30 4C 8B D1 C7 41 04 06 00 00 00 0F 85";

// mbMapWindow::updateCamera(float) : caméra de la carte du monde, à chaque image où la carte est active
constexpr char kMapUpdateCameraSig[] = "48 8B C4 55 48 8D 68 ?? 48 81 EC ?? ?? 00 00 F3 0F 10 1D ?? ?? ?? ?? 48 89 58 18";

// Valeurs de retour transmises telles quelles (rax), quel que soit leur type réel
using SceneRenderFn = uintptr_t(__fastcall*)(void* scene, rgl::RenderContext* ctx, bool arg);
using RenderContextFn = uintptr_t(__fastcall*)(void* renderer, rgl::RenderContext* ctx, bool arg);
using ComputePlanesFn = void(__fastcall*)(rgl::Camera* camera);

SceneRenderFn g_sceneRender = nullptr;
RenderContextFn g_renderContext = nullptr;
ComputePlanesFn g_computePlanes = nullptr;
void* g_sceneRenderTarget = nullptr;
void* g_renderContextTarget = nullptr;

// --- Carte du monde immersive ------------------------------------------------------------
// mbMapWindow::updateCamera est appelé à chaque image où la carte est affichée : on y relève la
// fenêtre. Sa scène est rendue par son widget de scène (m_sceneWidget, +0x70), dont le contexte de
// rendu est rglSceneWidget::m_renderContext (+0x280).
using MapUpdateCameraFn = void(__fastcall*)(void* window, float dt);
MapUpdateCameraFn g_mapUpdateCamera = nullptr;
void* g_mapUpdateCameraTarget = nullptr;
constexpr size_t kMapSceneWidget = 0x70;     // mbMapWindow::m_sceneWidget
constexpr size_t kMapCameraZoom = 0x2D0;     // mbMapWindow::m_cameraZoom (distance au point visé)
constexpr size_t kWidgetRenderContext = 0x280; // rglSceneWidget::m_renderContext
// La carte est active tant que updateCamera est appelé : compté en rendus de sa scène, pas en temps
// (un traitement long de la campagne entre les deux faisait clignoter l'écran virtuel). Relevé dans
// updateCamera, sans relire la fenêtre ensuite : elle peut avoir été détruite.
constexpr int kMapActiveRenders = 8;
constexpr ULONGLONG kMapActiveMs = 3000;
std::atomic<char*> g_mapWidget{nullptr};
std::atomic<float> g_mapZoom{0};
std::atomic<int> g_mapRenders{0};
std::atomic<ULONGLONG> g_mapFrameMs{0};
bool g_loggedMap = false;

void PlaceMapInterfaceEarly(void* widget);

void __fastcall HkMapUpdateCamera(void* window, float dt)
{
    g_mapUpdateCamera(window, dt);
    g_mapWidget = *reinterpret_cast<char**>(static_cast<char*>(window) + kMapSceneWidget);
    g_mapZoom = *reinterpret_cast<float*>(static_cast<char*>(window) + kMapCameraZoom);
    g_mapRenders = 0;
    g_mapFrameMs = GetTickCount64();
    PlaceMapInterfaceEarly(g_mapWidget);
    NoteMapShown(); // prochaine mission : vérifier de nouveau la vue 1re personne
}

// Contexte du widget de scène de la carte (carte affichée ou non)
bool IsMapWidgetContext(const rgl::RenderContext* ctx)
{
    const char* widget = g_mapWidget;
    return widget && reinterpret_cast<const char*>(ctx) == widget + kWidgetRenderContext;
}

// Même contexte, carte active et réglage actif. Appelé une fois par rendu de scène principale.
bool IsMapContext(const rgl::RenderContext* ctx)
{
    return IsMapWidgetContext(ctx) && g_mapRenders++ < kMapActiveRenders &&
           GetTickCount64() - g_mapFrameMs <= kMapActiveMs && config::GetBool(config::Id::ImmersiveMap);
}

// Seul updateCamera remet la caméra du jeu dans le contexte du widget, et le jeu ne l'appelle plus
// quand une boîte de dialogue s'ouvre sur la carte, toujours rendue dessous : on y retrouvait la
// caméra du dernier œil (pose de la tête appliquée de nouveau à chaque image, puis image figée dans
// le casque). On garde celle du jeu pour la remettre.
rgl::Camera g_mapRawCamera{};   // caméra du jeu, avant notre champ de vue élargi
rgl::Transform g_mapEye{};      // dernier œil écrit dans le contexte
bool g_mapEyeWritten = false;

// Le jeu lit la caméra du contexte de son widget pour viser au curseur (getCursorRay : clic sur la
// carte, infobulles) et pour placer ses libellés à l'écran (getScreenProjection). Ce contexte garde
// la caméra du dernier œil rendu : le temps de ces appels, on lui remet celle du jeu.
using CursorRayFn = uintptr_t(__fastcall*)(void* widget, void* nearPoint, void* farPoint);
using ScreenProjectionFn = uintptr_t(__fastcall*)(void* widget, void* out, void* point);
constexpr char kCursorRaySig[] = "48 8B C4 48 83 EC 58 80 B9 08 03 00 00 00 F3 0F 10 0D";
constexpr char kScreenProjectionSig[] = "48 83 EC 18 80 B9 08 03 00 00 00 F3 41 0F 10 18";
CursorRayFn g_cursorRay = nullptr;
ScreenProjectionFn g_screenProjection = nullptr;
void* g_cursorRayTarget = nullptr;
void* g_screenProjectionTarget = nullptr;
std::mutex g_mapCameraMutex;
rgl::Camera g_mapGameCamera{}; // caméra d'où l'interface de la carte est calculée (PlaceMapInterface)
bool g_haveMapCamera = false;
int g_loggedMapSwaps = 0;

class MapCameraSwap {
public:
    explicit MapCameraSwap(void* widget, const char* what)
    {
        if (!widget || g_mapWidget != widget)
            return;
        std::lock_guard lock(g_mapCameraMutex);
        if (!g_haveMapCamera)
            return;
        cam_ = &reinterpret_cast<rgl::RenderContext*>(static_cast<char*>(widget) + kWidgetRenderContext)->camera;
        saved_ = *cam_;
        *cam_ = g_mapGameCamera;
        if (g_loggedMapSwaps < 2) {
            ++g_loggedMapSwaps;
            LOG_ENGINE("carte immersive : %s calcule avec la camera du jeu", what);
        }
    }
    ~MapCameraSwap()
    {
        if (cam_)
            *cam_ = saved_;
    }
    MapCameraSwap(const MapCameraSwap&) = delete;
    MapCameraSwap& operator=(const MapCameraSwap&) = delete;

private:
    rgl::Camera* cam_ = nullptr;
    rgl::Camera saved_{};
};

// Essai : direction visée par le jeu (tangentes dans l'espace LOCAL), à comparer au point affiché ([xr] point affiche)
rgl::Camera g_mapUiRaw{}; // caméra du jeu d'après laquelle l'interface a été placée
void LogTestAim(const rgl::Vector4& a, const rgl::Vector4& b)
{
    static ULONGLONG last = 0;
    const ULONGLONG now = GetTickCount64();
    if (now - last < 1000)
        return;
    last = now;
    const rgl::Transform& t = g_mapUiRaw.transform;
    const float x = b.x - a.x, y = b.y - a.y, z = b.z - a.z;
    const float depth = -(x * t.u.x + y * t.u.y + z * t.u.z);
    if (depth != 0)
        LOG_ENGINE("essai : visee du jeu sur la carte %.3f %.3f", (x * t.s.x + y * t.s.y + z * t.s.z) / depth,
                   (x * t.f.x + y * t.f.y + z * t.f.z) / depth);
}

uintptr_t __fastcall HkCursorRay(void* widget, void* nearPoint, void* farPoint)
{
    MapCameraSwap swap(widget, "rayon du curseur");
    const uintptr_t result = g_cursorRay(widget, nearPoint, farPoint);
    if (testenv::Active() && widget && g_mapWidget == widget && nearPoint && farPoint)
        LogTestAim(*static_cast<const rgl::Vector4*>(nearPoint), *static_cast<const rgl::Vector4*>(farPoint));
    return result;
}

uintptr_t __fastcall HkScreenProjection(void* widget, void* out, void* point)
{
    MapCameraSwap swap(widget, "projection a l'ecran");
    return g_screenProjection(widget, out, point);
}

float MapZoom()
{
    const float zoom = g_mapZoom;
    return zoom > 0.1f && zoom < 10000.0f ? zoom : 30.0f;
}

// Unités de la carte par mètre
float MapScale()
{
    return MapZoom() / config::Get(config::Id::MapDistance);
}

// Vue (espace LOCAL) d'où l'interface de l'image en cours est calculée : identité (interface fixe, droit
// devant), ou pose de la tête (interface qui suit le casque). Thread du jeu.
struct MapUiPose {
    float qx = 0, qy = 0, qz = 0, qw = 1, px = 0, py = 0, pz = 0;
};
MapUiPose g_mapUiPose;
bool g_mapUiPlaced = false; // déjà faite pour cette image, dans updateCamera
void PlaceMapInterface(const rgl::Camera& raw);

// Dans updateCamera, qui vient d'écrire la caméra du jeu : le jeu vise au curseur juste après, avant de rendre la
// scène (ordre relevé en jeu). Placée au rendu seulement, l'interface avait une image de retard sur la visée.
void PlaceMapInterfaceEarly(void* widget)
{
    if (!widget || !g_haveMapCamera || !config::GetBool(config::Id::ImmersiveMap))
        return;
    g_mapUiRaw = reinterpret_cast<rgl::RenderContext*>(static_cast<char*>(widget) + kWidgetRenderContext)->camera;
    PlaceMapInterface(g_mapUiRaw);
    g_mapUiPlaced = true;
}

// Dernières vues préparées par rglScene::render, retrouvées au rendu par l'orientation de
// la caméra (le thread de jeu peut avoir une frame d'avance sur le thread de rendu)
struct Prepared {
    rgl::Vector4 s{}, f{}, o{};
    render::RenderView view;
};
constexpr int kPrepared = 8; // deux images par image du jeu en vraie stéréo, une image d'avance
std::mutex g_mutex;
Prepared g_prepared[kPrepared];
int g_preparedNext = 0;

// Rendu alterné, décidé ici seulement (thread du jeu) : chaque paire = deux images
// consécutives de la scène, un œil chacune, avec la même pose de tête. Le numéro de paire
// suit l'image jusqu'au casque, qui n'affiche que des paires complètes.
int g_indexInPair = 0;    // rang de la prochaine image dans sa paire (0 ou 1)
uint64_t g_pairId = 0;    // paire en cours
xr::HeadPose g_pairHead;  // pose de tête de la paire en cours

bool SameAxis(const rgl::Vector4& a, const rgl::Vector4& b)
{
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

// Rend chaque caméra préparée reconnaissable au rendu : tête et caméra du jeu immobiles, deux paires
// successives avaient des caméras identiques et étaient confondues (paires sautées ou dépareillées).
// Écart propre à la place dans g_prepared, au plus 2e-6 rad : invisible. Thread du jeu.
void TagCamera(rgl::Transform& t)
{
    const float ax = std::fabs(t.s.x), ay = std::fabs(t.s.y), az = std::fabs(t.s.z);
    float& c = ax >= ay && ax >= az ? t.s.x : ay >= az ? t.s.y : t.s.z;
    c += static_cast<float>(g_preparedNext) * (1.0f / (1 << 22));
}

std::atomic<void*> g_renderer{nullptr}; // rglRenderer, vu par le hook de renderContext
bool g_loggedApply = false; // stéréo appliquée au moins une fois
bool g_loggedOverwrite = false;
bool g_loggedPublish = false;

// --- Gestion du roulis (touche F9) -------------------------------------------------
// L'orientation du casque est décomposée en cap/tangage et roulis (autour de l'axe de
// visée). Le cap et le tangage sont toujours rendus par le jeu ; pour le roulis :
//  - compositeur inversé (défaut, choisi au test casque) : image rendue sans roulis,
//    pose déclarée avec le roulis inversé ;
//  - compositeur : image rendue sans roulis, pose déclarée sans roulis, le casque tourne
//    l'image pour compenser ;
//  - jeu : roulis rendu par le jeu et pose réelle déclarée.
enum RollMode { kRollCompositorInverted, kRollCompositor, kRollGame, kRollModes };
const char* const kRollModeName[] = {"compositeur inverse", "compositeur", "jeu"};
std::atomic<int> g_rollMode{kRollGame};
bool g_f9Down = false;

bool g_f11Down = false;

void PollDebugKeys()
{
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    const bool focused = pid == GetCurrentProcessId();
    const bool down = focused && (GetAsyncKeyState(VK_F9) & 0x8000);
    if (down && !g_f9Down) {
        const int mode = (g_rollMode + 1) % kRollModes;
        g_rollMode = mode;
        LOG_ENGINE("F9 : roulis en mode %s", kRollModeName[mode]);
    }
    g_f9Down = down;
    const bool down11 = focused && (GetAsyncKeyState(VK_F11) & 0x8000);
    if (down11 && !g_f11Down) {
        LOG_ENGINE("F11 : capture PNG demandee");
        render::RequestDump();
    }
    g_f11Down = down11;
}

struct Quat {
    float x, y, z, w;
};

Quat Mul(const Quat& a, const Quat& b)
{
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

Quat Conj(const Quat& q)
{
    return {-q.x, -q.y, -q.z, q.w};
}

// Décompose q = cap/tangage * roulis (roulis autour de l'axe de visée)
void SplitRoll(const Quat& q, Quat& yawPitch, Quat& roll)
{
    // Direction de visée = q * (0, 0, -1)
    const float fx = -2 * (q.x * q.z + q.y * q.w);
    const float fy = -2 * (q.y * q.z - q.x * q.w);
    const float fz = -(1 - 2 * (q.x * q.x + q.y * q.y));
    const float yaw = std::atan2(-fx, -fz);
    const float pitch = std::asin(fy < -1 ? -1 : fy > 1 ? 1 : fy);
    const Quat qy{0, std::sin(yaw / 2), 0, std::cos(yaw / 2)};
    const Quat qx{std::sin(pitch / 2), 0, 0, std::cos(pitch / 2)};
    yawPitch = Mul(qy, qx);
    roll = Mul(Conj(yawPitch), q);
}

bool IsMainScene(const rgl::RenderContext* ctx)
{
    return ctx->camera.isPerspective && ctx->isFinalRender && ctx->scene;
}

// Interface (HUD, menus) : contextes du gestionnaire de fenêtres, sans scène, drapeau
// 0x1000. La plupart sont orthographiques, mais celui des éléments 3D de l'interface
// (cadres d'infobulle, comme le nom de la cible) est en perspective.
constexpr uint32_t kUiContextFlag = 0x1000;
// rglRenderContext::activate, juste avant le dessin du contexte : 0x100 efface la couleur de la cible,
// 0x200 la profondeur (Clear du device, sans le stencil)
constexpr uint32_t kClearDepthFlag = 0x200;

bool IsUiContext(const rgl::RenderContext* ctx)
{
    return !ctx->scene && (ctx->flags & kUiContextFlag);
}

rgl::Vector4 Combine(float a, const rgl::Vector4& x, float b, const rgl::Vector4& y, float c, const rgl::Vector4& z,
                     float w)
{
    return {a * x.x + b * y.x + c * z.x, a * x.y + b * y.y + c * z.y, a * x.z + b * y.z + c * z.z, w};
}

// Remplace l'orientation de la caméra : cap du corps + orientation complète du casque.
// Repère caméra (s droite, f haut, u arrière) = repère OpenXR (x, y, z). (bx, by) : arrière
// horizontal unitaire du corps.
// Orientation q (espace LOCAL) appliquée sur un repère de base (s0, f0, u0) = axes LOCAL x, y, z
// dans le monde
void ApplyOrientation(rgl::Camera& cam, float x, float y, float z, float w, const rgl::Vector4& s0,
                      const rgl::Vector4& f0, const rgl::Vector4& u0)
{
    rgl::Transform& t = cam.transform;
    // Matrice de rotation du quaternion : colonne j = axe j tourné
    const float r00 = 1 - 2 * (y * y + z * z), r01 = 2 * (x * y - z * w), r02 = 2 * (x * z + y * w);
    const float r10 = 2 * (x * y + z * w), r11 = 1 - 2 * (x * x + z * z), r12 = 2 * (y * z - x * w);
    const float r20 = 2 * (x * z - y * w), r21 = 2 * (y * z + x * w), r22 = 1 - 2 * (x * x + y * y);

    t.s = Combine(r00, s0, r10, f0, r20, u0, t.s.w);
    t.f = Combine(r01, s0, r11, f0, r21, u0, t.f.w);
    t.u = Combine(r02, s0, r12, f0, r22, u0, t.u.w);
}

void ApplyHead(rgl::Camera& cam, const xr::HeadPose& h, float bx, float by)
{
    ApplyOrientation(cam, h.qx, h.qy, h.qz, h.qw, {-by, bx, 0, 0}, {0, 0, 1, 0}, {bx, by, 0, 0});
}

// Un menu attend la souris (Tab, inventaire, dialogue...) : le jeu affiche son curseur.
// On suit ce qu'il demande à Direct3D (ShowCursor) ; le curseur Windows n'est fiable que si
// le vrai curseur est sur la fenêtre, ce qui n'est plus le cas quand elle dépasse l'écran.
bool g_cursorWasShown = false;

bool MenuOpen()
{
    bool shown;
    const int game = render::GameCursorState();
    if (game >= 0) {
        shown = game == 1;
    } else {
        CURSORINFO ci{sizeof(ci)};
        shown = GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) && ci.hCursor;
    }
    if (shown != g_cursorWasShown) {
        LOG_ENGINE("curseur %s : %s", shown ? "visible" : "masque", shown ? "ecran virtuel" : "stereo");
        g_cursorWasShown = shown;
    }
    return shown;
}

// Caméra du jeu avant nos modifications (pour situer le joueur, bras VR)
std::mutex g_gameCameraMutex;
rgl::Transform g_gameCamera{};
bool g_haveGameCamera = false;
// Position de cette caméra lisible sans verrou (filtre des squelettes, appelé pour chaque personnage)
std::atomic<float> g_gameCameraX{0}, g_gameCameraY{0}, g_gameCameraZ{0};
std::atomic<bool> g_gameCameraPublished{false};

// --- Cap du corps et visée à la main gauche ----------------------------------------------
// En stéréo, la vue VR suit un cap du corps qui nous appartient (tourné au stick) ; la
// caméra du jeu, qui porte la visée (coups, arc) et la direction de marche, est asservie
// à la direction de la manette gauche par des mouvements de souris injectés. Le rapport
// souris -> angle dépend de la sensibilité du jeu : il est mesuré en continu.
constexpr float kPi = 3.14159265f;
float AimGain() { return config::Get(config::Id::AimGain); } // part de l'écart corrigée par frame
constexpr int kAimMaxStep = 300;        // mouvement de souris maximal par frame
constexpr float kAimDeadzone = 0.004f;  // radians : écart ignoré (pas de tremblement)

bool g_bodyActive = false;
float g_bodyYaw = 0;                    // cap du corps (angle du vecteur avant, monde Z haut)
// Position de la caméra du jeu à la dernière image stéréo : au même endroit après un menu, le cap est gardé
float g_bodyPlaceX = 0, g_bodyPlaceY = 0, g_bodyPlaceZ = 0;
bool g_haveBodyPlace = false;
constexpr float kSamePlace = 5.0f; // mètres
float g_kYaw = -0.003f, g_kPitch = -0.003f; // radians par unité de souris (mesurés)
int g_lastDx = 0, g_lastDy = 0;         // mouvement injecté à la frame précédente
// Vraie souris depuis la dernière correction de visée (le jeu l'a déjà appliquée à sa caméra) :
// comptée dans la mesure du rapport souris -> angle
int g_realSinceAimDx = 0, g_realSinceAimDy = 0;
float g_lastGameYaw = 0, g_lastGamePitch = 0;
bool g_loggedAim = false;
// Mode clavier souris : hauteur de la vue ajoutée par la souris (radians, positif = vers le haut),
// autour de l'axe horizontal du regard. Rendu seulement : la pose déclarée au casque ne change pas
// (comme la rotation du corps). Remise à 0 hors mode classique.
std::atomic<float> g_mousePitch{0};
constexpr float kMousePitchMax = 1.2f; // ~70°

// Orientation de la tête (espace LOCAL) relevée / baissée de g_mousePitch : rotation autour de l'axe
// droit horizontal de la tête h (lacet seul), pour ne pas créer de roulis quand la tête est tournée.
// h est la tête et non l'œil : avec des écrans inclinés, deux lacets différents tourneraient les yeux
// l'un par rapport à l'autre
Quat ApplyMousePitch(const Quat& q, const Quat& h)
{
    const float pitch = g_mousePitch.load(std::memory_order_relaxed);
    if (pitch == 0)
        return q;
    // Avant de la tête : h * (0, 0, -1)
    const float fx = -2 * (h.x * h.z + h.y * h.w), fz = -(1 - 2 * (h.x * h.x + h.y * h.y));
    const float yaw = std::atan2(-fx, -fz);
    const Quat y{0, std::sin(yaw / 2), 0, std::cos(yaw / 2)};
    const Quat p{std::sin(pitch / 2), 0, 0, std::cos(pitch / 2)};
    return Mul(Mul(Mul(y, p), Conj(y)), q);
}
std::mutex g_bodyMutex;
float g_bodyBackX = 0, g_bodyBackY = 0;
bool g_haveBody = false;

float WrapAngle(float a)
{
    while (a > kPi)
        a -= 2 * kPi;
    while (a < -kPi)
        a += 2 * kPi;
    return a;
}

// Mesure du rapport souris -> angle d'après la réponse au mouvement précédent. Une mesure très loin du
// rapport connu n'est crue que répétée : après la mort du personnage, la caméra ne suit presque plus la
// souris, le rapport tombait à 1/30 et la visée partait dans tous les sens à la mission suivante.
struct Outliers {
    float last = 0;
    int count = 0;
};
Outliers g_outYaw, g_outPitch;

void Calibrate(float& k, Outliers& out, int injected, float observed)
{
    if (std::abs(injected) < 4)
        return;
    const float measured = observed / injected;
    // Valeurs aberrantes ignorées (autre cause de rotation, saut d'angle)
    if (measured * k <= 0 || std::fabs(measured) > 0.05f || std::fabs(measured) < 1e-5f)
        return;
    const float ratio = measured / k;
    if (ratio < 0.4f || ratio > 2.5f) {
        const float again = out.count ? measured / out.last : 0;
        out.count = again > 0.8f && again < 1.25f ? out.count + 1 : 1;
        out.last = measured;
        if (out.count < 15)
            return;
        k = measured;
    }
    out.count = 0;
    k = 0.8f * k + 0.2f * measured;
}

// Asservit la caméra du jeu sur la manette droite. forward : direction voulue (monde).
void AimAtHand(const rgl::Transform& game, float bx, float by)
{
    xr::HandPose hands[2];
    xr::GetHands(hands);
    const rgl::Vector4 fwd{-game.u.x, -game.u.y, -game.u.z, 0};
    const float gameYaw = std::atan2(fwd.y, fwd.x);
    const float gamePitch = std::asin(std::clamp(fwd.z, -1.0f, 1.0f));

    const int realDx = g_realSinceAimDx, realDy = g_realSinceAimDy;
    g_realSinceAimDx = g_realSinceAimDy = 0;
    Calibrate(g_kYaw, g_outYaw, g_lastDx + realDx, WrapAngle(gameYaw - g_lastGameYaw));
    if (realDy == 0) // la vraie souris peut buter sur la limite de hauteur du jeu : mesure fausse
        Calibrate(g_kPitch, g_outPitch, g_lastDy, gamePitch - g_lastGamePitch);
    g_lastDx = g_lastDy = 0;
    g_lastGameYaw = gameYaw, g_lastGamePitch = gamePitch;

    if (xr::IsSwingBusy())
        return;
    // Direction voulue (espace LOCAL) : arc bandé (et 1 s après le tir) -> axe de la flèche
    // (main droite vers main gauche) ; sinon selon la source choisie (clic du stick gauche) : regard (centre de la
    // vue), main gauche ou main droite
    float dx, dy, dz;
    const bool classic = input::ClassicMode(); // souris et clavier : visée au regard
    const bool bow = !classic && xr::IsBowMode();
    if (bow && xr::IsBowAiming() && hands[0].valid && hands[1].valid) {
        dx = hands[0].px - hands[1].px, dy = hands[0].py - hands[1].py, dz = hands[0].pz - hands[1].pz;
        const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (len < 0.05f)
            return;
        dx /= len, dy /= len, dz /= len;
    } else {
        float x, y, z, w;
        const xr::AimSource source = classic ? xr::AimSource::Head : xr::GetAimSource();
        if (source == xr::AimSource::Head) {
            xr::HeadPose head;
            if (!xr::GetHeadPose(head))
                return;
            const Quat h{head.qx, head.qy, head.qz, head.qw};
            const Quat q = ApplyMousePitch(h, h);
            x = q.x, y = q.y, z = q.z, w = q.w;
        } else {
            const xr::HandPose& aim = hands[source == xr::AimSource::LeftHand ? 0 : 1];
            if (!aim.aimValid)
                return;
            Orientation q{aim.aqx, aim.aqy, aim.aqz, aim.aqw};
            // Arme à feu : angle choisi par le joueur dans sa main, le même que pour l'arme (skeleton_hook)
            if (source == xr::AimSource::RightHand && PlayerGun().kind >= 0)
                q = TurnAim(q, config::Get(config::Id::GunPitch), config::Get(config::Id::GunYaw));
            x = q.x, y = q.y, z = q.z, w = q.w;
        }
        dx = -2 * (x * z + y * w), dy = -2 * (y * z - x * w), dz = -(1 - 2 * (x * x + y * y));
    }
    // Axes monde : droite (-by, bx, 0), haut (0, 0, 1), arrière (bx, by, 0)
    const float wx = dx * -by + dz * bx, wy = dx * bx + dz * by, wz = dy;
    const float wantYaw = std::atan2(wy, wx);
    const float wantPitch = std::asin(std::clamp(wz, -1.0f, 1.0f));

    const float errYaw = WrapAngle(wantYaw - gameYaw), errPitch = wantPitch - gamePitch;
    int mx = 0, my = 0;
    if (std::fabs(errYaw) > kAimDeadzone)
        mx = std::clamp(static_cast<int>(std::lround(AimGain() * errYaw / g_kYaw)), -kAimMaxStep, kAimMaxStep);
    if (std::fabs(errPitch) > kAimDeadzone)
        my = std::clamp(static_cast<int>(std::lround(AimGain() * errPitch / g_kPitch)), -kAimMaxStep, kAimMaxStep);
    if (mx || my)
        input::InjectMouseMove(mx, my);
    g_lastDx = mx, g_lastDy = my;
    static unsigned long long lastLog = 0;
    const unsigned long long now = GetTickCount64();
    if (now - lastLog > 10000) {
        LOG_ENGINE("visee : ecart %.1f / %.1f degres (cap / hauteur), souris %.5f / %.5f rad par unite",
                   errYaw * 180 / kPi, errPitch * 180 / kPi, g_kYaw, g_kPitch);
        lastLog = now;
    }
    if (!g_loggedAim) {
        LOG_ENGINE("visee a la main gauche active (souris : %.5f rad/unite en cap, %.5f en hauteur)", g_kYaw,
                   g_kPitch);
        g_loggedAim = true;
    }
}

// Place la caméra cam sur un œil : orientation du casque sur le cap du corps (bx, by), origine
// de la caméra du jeu (game) décalée de la position de l'œil, champ de vue asymétrique de
// l'œil, frustum recalculé. La vue est enregistrée pour être retrouvée au rendu.
void PrepareEye(rgl::Camera& cam, const rgl::Transform& game, const xr::HeadPose& head, int eyeIndex, float bx,
                float by, bool both, const rgl::RenderContext* ctx)
{
    const xr::EyeView& eye = head.eyes[eyeIndex];

    // renderHead : orientation appliquée à la caméra ; declaredQ : pose déclarée au casque,
    // selon le mode de roulis
    const Quat eyeQ{eye.qx, eye.qy, eye.qz, eye.qw};
    Quat renderQ = eyeQ, declaredQ = eyeQ;
    int mode = g_rollMode;
    // Écrans inclinés (yeux non parallèles) : le roulis séparé œil par œil prendrait des signes opposés
    // dès qu'on baisse la tête (image impossible à fusionner) ; roulis réel rendu et déclaré
    const xr::EyeView &e0 = head.eyes[0], &e1 = head.eyes[1];
    const float cosHalf = std::fabs(e0.qx * e1.qx + e0.qy * e1.qy + e0.qz * e1.qz + e0.qw * e1.qw);
    if (mode != kRollGame && cosHalf < 0.99999f) { // plus de 0,5 degré
        mode = kRollGame;
        static bool logged = false;
        if (!logged) {
            LOG_ENGINE("ecrans inclines (%.1f degres entre les yeux) : roulis en mode %s",
                       2 * std::acos(std::min(1.0f, cosHalf)) * 180 / kPi, kRollModeName[mode]);
            logged = true;
        }
    }
    if (mode != kRollGame) {
        Quat yawPitch, roll;
        SplitRoll(eyeQ, yawPitch, roll);
        renderQ = yawPitch;
        declaredQ = mode == kRollCompositor ? yawPitch : Mul(yawPitch, Conj(roll));
    }
    // Mode clavier souris : hauteur de la vue à la souris, même rotation pour les deux yeux
    renderQ = ApplyMousePitch(renderQ, {head.qx, head.qy, head.qz, head.qw});
    xr::HeadPose renderHead = head;
    renderHead.qx = renderQ.x, renderHead.qy = renderQ.y, renderHead.qz = renderQ.z, renderHead.qw = renderQ.w;

    cam.transform = game;
    ApplyHead(cam, renderHead, bx, by);
    TagCamera(cam.transform);

    // Position de l'œil par rapport au centre de la tête, dans le repère de la tête,
    // reportée sur les axes de la caméra (1 unité du jeu = 1 m)
    const Quat headQ{head.qx, head.qy, head.qz, head.qw};
    const Quat d{eye.px - head.px, eye.py - head.py, eye.pz - head.pz, 0};
    const Quat local = Mul(Mul(Conj(headQ), d), headQ);
    rgl::Transform& t = cam.transform;
    t.o.x += local.x * t.s.x + local.y * t.f.x + local.z * t.u.x;
    t.o.y += local.x * t.s.y + local.y * t.f.y + local.z * t.u.y;
    t.o.z += local.x * t.s.z + local.y * t.f.z + local.z * t.u.z;

    // Champ de vue asymétrique de l'œil (le jeu construit sa projection avec
    // D3DXMatrixPerspectiveOffCenterRH à partir de ces valeurs). Un champ de vue
    // symétrique englobant a été essayé pour le nom de la cible : vision double au casque.
    if (cam.znear > 0) {
        cam.left = cam.znear * std::tan(eye.angleLeft);
        cam.right = cam.znear * std::tan(eye.angleRight);
        cam.top = cam.znear * std::tan(eye.angleUp);
        cam.bottom = cam.znear * std::tan(eye.angleDown);
    }
    g_computePlanes(&cam);

    render::RenderView view;
    view.valid = cam.znear > 0;
    view.eye = eyeIndex;
    view.pair = g_pairId;
    view.both = both;
    view.qx = declaredQ.x, view.qy = declaredQ.y, view.qz = declaredQ.z, view.qw = declaredQ.w;
    view.rqx = renderQ.x, view.rqy = renderQ.y, view.rqz = renderQ.z, view.rqw = renderQ.w;
    view.px = eye.px, view.py = eye.py, view.pz = eye.pz;
    view.angleLeft = eye.angleLeft;
    view.angleRight = eye.angleRight;
    view.angleUp = eye.angleUp;
    view.angleDown = eye.angleDown;
    {
        std::lock_guard lock(g_mutex);
        g_prepared[g_preparedNext] = {t.s, t.f, t.o, view};
        g_preparedNext = (g_preparedNext + 1) % kPrepared;
    }
    g_loggedApply = true;
    static int loggedMode = -1;
    if (loggedMode != (both ? 1 : 0)) {
        LOG_ENGINE("stereo (%s) appliquee a la scene (contexte %p, viewport %dx%d, near %.3f, decalage oeil %.1f mm, "
                   "thread %lu)",
                   both ? "vraie stereo : deux yeux par image" : "rendu alterne", ctx, ctx->viewport.width,
                   ctx->viewport.height, cam.znear,
                   std::sqrt(local.x * local.x + local.y * local.y + local.z * local.z) * 1000.0f,
                   GetCurrentThreadId());
        loggedMode = both ? 1 : 0;
    }
}

// Champ de vue du jeu élargi (réglage) : l'interface, posée sur ce champ de vue, couvre une plus grande part de la vue
rgl::Camera WidenMapCamera(const rgl::Camera& raw)
{
    rgl::Camera game = raw;
    const float uiScale = config::Get(config::Id::MapUiScale);
    game.left *= uiScale;
    game.right *= uiScale;
    game.top *= uiScale;
    game.bottom *= uiScale;
    return game;
}

// Interface de la carte : le jeu la place (getScreenProjection) et vise (clics, infobulles) avec cette caméra, celle du jeu, ou
// avec le réglage map_ui_follow celle du jeu tournée et déplacée comme la tête. L'interface est affichée à la même
// pose dans le casque : pointer l'interface reste pointer la carte. (Les noms des villes sont dans la scène.)
void PlaceMapInterface(const rgl::Camera& raw)
{
    rgl::Camera game = WidenMapCamera(raw);
    MapUiPose pose;
    xr::HeadPose head;
    if (config::GetBool(config::Id::MapUiFollow) && xr::GetHeadPose(head)) {
        pose = {head.qx, head.qy, head.qz, head.qw, head.px, head.py, head.pz};
        const rgl::Transform g = raw.transform;
        const float scale = MapScale();
        ApplyOrientation(game, pose.qx, pose.qy, pose.qz, pose.qw, g.s, g.f, g.u);
        rgl::Vector4& o = game.transform.o;
        o.x = g.o.x + scale * (pose.px * g.s.x + pose.py * g.f.x + pose.pz * g.u.x);
        o.y = g.o.y + scale * (pose.px * g.s.y + pose.py * g.f.y + pose.pz * g.u.y);
        o.z = g.o.z + scale * (pose.px * g.s.z + pose.py * g.f.z + pose.pz * g.u.z);
    }
    g_computePlanes(&game);
    g_mapUiPose = pose;
    std::lock_guard lock(g_mapCameraMutex);
    g_mapGameCamera = game;
    g_haveMapCamera = true;
}

// Carte du monde : œil placé à la caméra du jeu, orientation du casque autour de celle de la caméra
// (son cap ET son inclinaison : regarder droit devant = la vue du jeu), position de l'œil dans
// l'espace LOCAL multipliée par l'échelle de la carte (unités par mètre) : relief de maquette, et se
// pencher rapproche. Roulis rendu tel quel (repère rigide, pas de compensation).
void PrepareMapEye(rgl::Camera& cam, const rgl::Camera& game, const xr::HeadPose& head, int eyeIndex, float scale,
                   bool both)
{
    const xr::EyeView& eye = head.eyes[eyeIndex];
    const rgl::Transform& g = game.transform;
    cam.transform = g;
    ApplyOrientation(cam, eye.qx, eye.qy, eye.qz, eye.qw, g.s, g.f, g.u);
    TagCamera(cam.transform);
    rgl::Transform& t = cam.transform;
    t.o.x = g.o.x + scale * (eye.px * g.s.x + eye.py * g.f.x + eye.pz * g.u.x);
    t.o.y = g.o.y + scale * (eye.px * g.s.y + eye.py * g.f.y + eye.pz * g.u.y);
    t.o.z = g.o.z + scale * (eye.px * g.s.z + eye.py * g.f.z + eye.pz * g.u.z);
    if (cam.znear > 0) {
        cam.left = cam.znear * std::tan(eye.angleLeft);
        cam.right = cam.znear * std::tan(eye.angleRight);
        cam.top = cam.znear * std::tan(eye.angleUp);
        cam.bottom = cam.znear * std::tan(eye.angleDown);
    }
    g_computePlanes(&cam);

    render::RenderView view;
    view.valid = cam.znear > 0 && game.znear > 0;
    view.eye = eyeIndex;
    view.pair = g_pairId;
    view.both = both;
    view.qx = eye.qx, view.qy = eye.qy, view.qz = eye.qz, view.qw = eye.qw;
    view.rqx = eye.qx, view.rqy = eye.qy, view.rqz = eye.qz, view.rqw = eye.qw;
    view.px = eye.px, view.py = eye.py, view.pz = eye.pz;
    view.angleLeft = eye.angleLeft;
    view.angleRight = eye.angleRight;
    view.angleUp = eye.angleUp;
    view.angleDown = eye.angleDown;
    view.map = true;
    if (game.znear > 0) {
        view.mapTanLeft = game.left / game.znear;
        view.mapTanRight = game.right / game.znear;
        view.mapTanUp = game.top / game.znear;
        view.mapTanDown = game.bottom / game.znear;
    }
    const MapUiPose& ui = g_mapUiPose;
    view.uiQx = ui.qx, view.uiQy = ui.qy, view.uiQz = ui.qz, view.uiQw = ui.qw;
    view.uiPx = ui.px, view.uiPy = ui.py, view.uiPz = ui.pz;
    std::lock_guard lock(g_mutex);
    g_prepared[g_preparedNext] = {t.s, t.f, t.o, view};
    g_preparedNext = (g_preparedNext + 1) % kPrepared;
}

uintptr_t RenderMapStereo(void* scene, rgl::RenderContext* ctx, bool arg, xr::HeadPose head)
{
    PollDebugKeys();
    const double start = render::profile::NowMs();
    rgl::Camera& cam = ctx->camera;
    g_mapRawCamera = cam;
    const rgl::Camera game = WidenMapCamera(cam);
    const bool placed = std::exchange(g_mapUiPlaced, false);
    // Caméra du jeu changée entre updateCamera et le rendu : interface placée ici, avec une image de retard
    const bool changed = placed && !(SameAxis(g_mapUiRaw.transform.o, cam.transform.o) &&
                                     SameAxis(g_mapUiRaw.transform.s, cam.transform.s) && g_mapUiRaw.left == cam.left &&
                                     g_mapUiRaw.right == cam.right && g_mapUiRaw.znear == cam.znear);
    if (!placed || changed)
        PlaceMapInterface(cam);
    static bool loggedChange = false;
    if (changed && !loggedChange) {
        LOG_ENGINE("carte immersive : camera du jeu changee apres updateCamera, interface placee au rendu");
        loggedChange = true;
    }
    const float scale = MapScale();
    if (!g_loggedMap) {
        LOG_ENGINE("carte du monde immersive (contexte %p) : distance de la camera %.1f, echelle %.1f unites par "
                   "metre, champ de vue %.0f degres (jeu x %.2f)",
                   ctx, MapZoom(), scale,
                   game.znear > 0 ? 2 * std::atan(game.right / game.znear) * 180 / kPi : 0.0f,
                   config::Get(config::Id::MapUiScale));
        g_loggedMap = true;
    }
    // Toujours en rendu alterné, même en vraie stéréo : le jeu ajoute le terrain et les icônes de la
    // carte au contexte du widget après rglScene::render, jamais au second contexte (œil droit noir
    // sur le Frame)
    const int inPair = g_indexInPair;
    g_indexInPair ^= 1;
    const int eyeIndex = inPair ^ (config::GetBool(config::Id::EyeOrderSwap) ? 1 : 0);
    if (inPair == 0) {
        ++g_pairId;
        g_pairHead = head;
    } else {
        head = g_pairHead;
    }
    PrepareMapEye(cam, game, head, eyeIndex, scale, false);
    g_mapEye = cam.transform;
    g_mapEyeWritten = true;
    const uintptr_t result = g_sceneRender(scene, ctx, arg);
    g_loggedApply = true;
    render::profile::SceneFill(render::profile::NowMs() - start);
    return result;
}

uintptr_t __fastcall HkSceneRender(void* scene, rgl::RenderContext* ctx, bool arg)
{
    // Carte sous une boîte de dialogue : la caméra du dernier œil est restée dans le contexte
    if (ctx && g_mapEyeWritten && IsMapWidgetContext(ctx) && IsMainScene(ctx)) {
        const rgl::Transform& t = ctx->camera.transform;
        if (SameAxis(t.s, g_mapEye.s) && SameAxis(t.f, g_mapEye.f) && SameAxis(t.o, g_mapEye.o)) {
            ctx->camera = g_mapRawCamera;
            static bool logged = false;
            if (!logged) {
                LOG_ENGINE("carte immersive : camera du jeu remise (carte sous une fenetre)");
                logged = true;
            }
        }
        g_mapEyeWritten = false;
    }
    if (ctx && IsMainScene(ctx)) {
        {
            std::lock_guard lock(g_gameCameraMutex);
            g_gameCamera = ctx->camera.transform;
            g_haveGameCamera = true;
        }
        g_gameCameraX.store(ctx->camera.transform.o.x, std::memory_order_relaxed);
        g_gameCameraY.store(ctx->camera.transform.o.y, std::memory_order_relaxed);
        g_gameCameraZ.store(ctx->camera.transform.o.z, std::memory_order_relaxed);
        g_gameCameraPublished.store(true, std::memory_order_relaxed);
        UpdatePlayerWeapon();
    }
    // Mode de roulis : réglage (F9 le change le temps de la session)
    static int configRoll = -1;
    if (config::GetInt(config::Id::RollMode) != configRoll) {
        configRoll = config::GetInt(config::Id::RollMode);
        g_rollMode = configRoll;
    }
    // Vraie souris lue par le jeu pour cette image (déjà appliquée à sa caméra)
    int realDx = 0, realDy = 0;
    if (ctx && IsMainScene(ctx)) {
        input::TakeRealMouseMotion(realDx, realDy);
        // Réglage expérimental désactivé : vraie souris ignorée, calibration de la visée comme
        // avant (sur le Frame, des mouvements de souris parasites faussaient la calibration)
        if (!config::GetBool(config::Id::MouseTurning))
            realDx = realDy = 0;
    }
    xr::HeadPose head;
    // Carte du monde immersive : en stéréo bien que le curseur soit affiché
    const bool map = ctx && IsMainScene(ctx) && IsMapContext(ctx);
    const bool stereoScene = ctx && IsMainScene(ctx) && xr::GetHeadPose(head) && (map || !MenuOpen());
    if (ctx && IsMainScene(ctx) && (!stereoScene || map)) {
        g_bodyActive = false;
        if (map)
            g_haveBodyPlace = false; // autre mission ensuite
        if (!stereoScene)
            g_indexInPair = 0; // la stéréo reprendra sur une paire neuve
        std::lock_guard lock(g_bodyMutex);
        g_haveBody = false;
    }
    if (ctx && IsMainScene(ctx) && !(stereoScene && map)) {
        std::lock_guard lock(g_mapCameraMutex);
        g_haveMapCamera = false;
    }
    if (stereoScene && map)
        return RenderMapStereo(scene, ctx, arg, head);
    if (!stereoScene) {
        if (ctx && IsMainScene(ctx)) {
            const double start = render::profile::NowMs();
            const uintptr_t result = g_sceneRender(scene, ctx, arg);
            render::profile::SceneFill(render::profile::NowMs() - start);
            return result;
        }
        return g_sceneRender(scene, ctx, arg);
    }

    PollDebugKeys();
    const double start = render::profile::NowMs();
    rgl::Camera& cam = ctx->camera;
    const rgl::Transform game = cam.transform;

    // Cap du corps : initialisé sur celui du jeu, puis tourné au stick et à la souris
    if (!g_bodyActive) {
        // Retour d'un menu ou d'un dialogue au même endroit : cap gardé. La caméra du jeu, elle, est
        // asservie au regard : repartir d'elle ajoutait la rotation de la tête à chaque menu fermé.
        const float ox = game.o.x - g_bodyPlaceX, oy = game.o.y - g_bodyPlaceY, oz = game.o.z - g_bodyPlaceZ;
        const bool samePlace = g_haveBodyPlace && ox * ox + oy * oy + oz * oz < kSamePlace * kSamePlace;
        const float gameYaw = std::atan2(-game.u.y, -game.u.x);
        LOG_ENGINE("cap du corps : %s (cap du jeu %.0f, du corps %.0f degres)", samePlace ? "garde" : "celui du jeu",
                   gameYaw * 180 / kPi, (samePlace ? g_bodyYaw : gameYaw) * 180 / kPi);
        if (!samePlace)
            g_bodyYaw = gameYaw;
        g_bodyActive = true;
        g_lastDx = g_lastDy = 0;
        g_realSinceAimDx = g_realSinceAimDy = 0;
        realDx = realDy = 0;
    }
    g_bodyPlaceX = game.o.x, g_bodyPlaceY = game.o.y, g_bodyPlaceZ = game.o.z;
    g_haveBodyPlace = true;
    g_realSinceAimDx += realDx, g_realSinceAimDy += realDy;
    // Rotation à la souris : le corps tourne de ce que la souris a fait tourner à la caméra du jeu
    // (vitesse 1), la visée reste ainsi sur le regard. La hauteur reste celle de la tête.
    if (config::GetBool(config::Id::MouseTurning)) {
        render::RequestCursorConfine(); // combat : curseur gardé dans la partie visible du jeu
        if (realDx)
            g_bodyYaw += g_kYaw * realDx * config::Get(config::Id::MouseTurnSpeed);
    }
    // Mode clavier souris : la souris monte / descend aussi la vue (même rapport que le jeu)
    if (input::ClassicMode()) {
        if (realDy)
            g_mousePitch = std::clamp(g_mousePitch + g_kPitch * realDy * config::Get(config::Id::MouseTurnSpeed),
                                      -kMousePitchMax, kMousePitchMax);
    } else {
        g_mousePitch = 0;
    }
    g_bodyYaw = WrapAngle(g_bodyYaw + xr::TakeTurn());
    const float bx = -std::cos(g_bodyYaw), by = -std::sin(g_bodyYaw);
    {
        std::lock_guard lock(g_bodyMutex);
        g_bodyBackX = bx, g_bodyBackY = by;
        g_haveBody = true;
    }

    // Vraie stéréo : les deux yeux à chaque image, même pose de tête, une paire par image.
    // Second contexte reconfiguré avant le remplissage de celui du widget (voir true_stereo).
    rgl::RenderContext* second = stereo::Enabled() ? stereo::PrepareSecond(ctx) : nullptr;
    if (second) {
        g_indexInPair = 0;
        ++g_pairId;
        AimAtHand(game, bx, by); // appliquée par le jeu à l'image suivante, pour les deux yeux
        PrepareEye(cam, game, head, 0, bx, by, true, ctx);
        const uintptr_t result = g_sceneRender(scene, ctx, arg);
        const stereo::SceneShadowState shadows = stereo::SaveSceneShadows(scene);
        PrepareEye(second->camera, game, head, 1, bx, by, true, second);
        g_sceneRender(scene, second, arg);
        stereo::RestoreSceneShadows(scene, shadows);
        stereo::OrderContexts(g_renderer.load(std::memory_order_relaxed));
        render::profile::SceneFill(render::profile::NowMs() - start);
        return result;
    }

    // Rendu alterné : un œil par image, ordre fixe dans la paire (réglage eye_order_swap).
    // Pose de tête figée pour la paire : le second œil réutilise celle du premier, les deux
    // images déclarent ainsi le même instant au compositeur.
    const int inPair = g_indexInPair;
    g_indexInPair ^= 1;
    const bool swap = config::GetBool(config::Id::EyeOrderSwap);
    const int eyeIndex = inPair ^ (swap ? 1 : 0);
    if (inPair == 0) {
        ++g_pairId;
        g_pairHead = head;
    } else {
        head = g_pairHead;
    }
    static int loggedOrder = -1;
    if ((swap ? 1 : 0) != loggedOrder) {
        loggedOrder = swap ? 1 : 0;
        LOG_ENGINE("ordre des yeux dans la paire : %s d'abord", swap ? "droit" : "gauche");
    }
    // Une correction de visée par paire, envoyée sur la DERNIÈRE image de la paire : le jeu
    // l'applique à l'image suivante, donc au début de la paire suivante, pour les deux yeux
    // à la fois (sinon petit saut de la caméra du jeu entre les deux yeux d'une paire).
    if (inPair == 1)
        AimAtHand(game, bx, by);
    PrepareEye(cam, game, head, eyeIndex, bx, by, false, ctx);
    const uintptr_t result = g_sceneRender(scene, ctx, arg);
    stereo::OrderContexts(g_renderer.load(std::memory_order_relaxed));
    render::profile::SceneFill(render::profile::NowMs() - start);
    return result;
}

// --- Recensement des contextes rendus (diagnostic) ------------------------------------
// Thread de rendu : sorte de chaque contexte de l'image en cours. Écrit dans le log quand la
// composition change (au plus toutes les 2 s) et à chaque capture de diagnostic : on y voit ce
// que les réglages graphiques ajoutent (reflets, ombres, post-effets) et l'ordre des yeux.
std::string g_frameContexts, g_lastContexts;
std::string g_lastToken;
int g_tokenRepeat = 0;
ULONGLONG g_lastContextsLogMs = 0;

void FlushToken()
{
    if (g_lastToken.empty())
        return;
    if (!g_frameContexts.empty())
        g_frameContexts += ' ';
    g_frameContexts += g_lastToken;
    if (g_tokenRepeat > 1)
        g_frameContexts += " x" + std::to_string(g_tokenRepeat);
    g_lastToken.clear();
    g_tokenRepeat = 0;
}

void NoteContext(const rgl::RenderContext* ctx, const render::RenderView* view)
{
    if (!ctx)
        return;
    char token[96];
    const bool scene = ctx->scene != nullptr, persp = ctx->camera.isPerspective;
    if (view)
        snprintf(token, sizeof(token), "scene-%s(paire %llu, %dx%d, pfx %s/%zu)", view->eye ? "D" : "G",
                 static_cast<unsigned long long>(view->pair), ctx->viewport.width, ctx->viewport.height,
                 ctx->postFxEnabled ? "oui" : "non",
                 (static_cast<char*>(ctx->postFxNodes[1]) - static_cast<char*>(ctx->postFxNodes[0])) / sizeof(void*));
    else if (IsUiContext(ctx))
        snprintf(token, sizeof(token), "ui");
    else if (scene && persp && ctx->isFinalRender)
        snprintf(token, sizeof(token), "scene-sans-vue(%dx%d)", ctx->viewport.width, ctx->viewport.height);
    else if (scene && persp)
        snprintf(token, sizeof(token), "perspective(%dx%d, drapeaux 0x%X)", ctx->viewport.width,
                 ctx->viewport.height, ctx->flags);
    else if (scene)
        snprintf(token, sizeof(token), "ortho(%dx%d)", ctx->viewport.width, ctx->viewport.height);
    else
        snprintf(token, sizeof(token), "%s(%dx%d)", persp ? "autre-persp" : "autre-ortho", ctx->viewport.width,
                 ctx->viewport.height);
    // Paire et taille changent à chaque image : la comparaison ne garde que la structure
    if (token == g_lastToken) {
        ++g_tokenRepeat;
        return;
    }
    FlushToken();
    g_lastToken = token;
    g_tokenRepeat = 1;
}

uintptr_t __fastcall HkRenderContext(void* renderer, rgl::RenderContext* ctx, bool arg)
{
    g_renderer.store(renderer, std::memory_order_relaxed);
    bool noted = false;
    if (ctx && IsMainScene(ctx)) {
        bool found = false;
        render::RenderView view;
        {
            std::lock_guard lock(g_mutex);
            for (const Prepared& p : g_prepared) {
                if (p.view.valid && SameAxis(p.s, ctx->camera.transform.s) && SameAxis(p.f, ctx->camera.transform.f) &&
                    SameAxis(p.o, ctx->camera.transform.o)) {
                    view = p.view;
                    found = true;
                    break;
                }
            }
        }
        NoteContext(ctx, found ? &view : nullptr);
        noted = true;
        if (found) {
            // Vraie stéréo : à la seconde scène de l'image, le back buffer contient l'image finale
            // de la première, copiée pour son œil
            render::BeginMainScene(view);
            render::SetPendingView(view);
            render::MarkStereoFrame();
            if (view.both)
                stereo::BeforeEyeScene(renderer);
        }
        if (found && !g_loggedPublish) {
            LOG_ENGINE("vue du casque retrouvee au rendu (contexte %p, thread %lu)", ctx,
                       GetCurrentThreadId());
            g_loggedPublish = true;
        } else if (!found && g_loggedApply && !g_loggedOverwrite && !g_cursorWasShown) {
            LOG_ENGINE("ALERTE : scene rendue avec une camera sans vue du casque correspondante");
            g_loggedOverwrite = true;
        }
    }
    if (!noted)
        NoteContext(ctx, nullptr);
    using render::profile::Ctx;
    const Ctx kind = ctx && IsMainScene(ctx) ? Ctx::Scene : ctx && IsUiContext(ctx) ? Ctx::Ui : Ctx::Other;
    render::profile::BeginContext(kind);
    render::cost::BeginContext();
    // MSAA + post-effets : la résolution faite par le moteur avant ce dessin est refaite après
    // (render/msaa_resolve), sinon les post-effets montrent le contexte précédent (l'autre œil)
    render::msaa::BeginContext(ctx && ctx->postFxEnabled);
    uintptr_t result;
    if (ctx && IsUiContext(ctx) && render::BeginUiRedirect((ctx->flags & kClearDepthFlag) != 0)) {
        result = g_renderContext(renderer, ctx, arg);
        render::EndUiRedirect();
    } else {
        result = g_renderContext(renderer, ctx, arg);
    }
    render::msaa::EndContext();
    render::profile::EndContext(kind);
    return result;
}

bool Hook(void* target, void* detour, void** original, const char* name)
{
    MH_STATUS st = MH_CreateHook(target, detour, original);
    if (st == MH_OK)
        st = MH_EnableHook(target);
    if (st != MH_OK) {
        LOG_ENGINE("ERREUR : hook %s : %s", name, MH_StatusToString(st));
        MH_RemoveHook(target);
        return false;
    }
    LOG_ENGINE("%s detourne", name);
    return true;
}

} // namespace

void EndContextFrame(bool force)
{
    FlushToken();
    const ULONGLONG now = GetTickCount64();
    // Rien à écrire avant 2 s depuis la dernière ligne : pas de comparaison (chaque image)
    if (g_frameContexts.empty() || (!force && now - g_lastContextsLogMs < 2000)) {
        g_frameContexts.clear();
        return;
    }
    // Structure de l'image sans les numéros de paire (qui changent à chaque image)
    std::string structure;
    structure.reserve(g_frameContexts.size());
    for (size_t i = 0; i < g_frameContexts.size(); ++i) {
        if (g_frameContexts.compare(i, 7, "(paire ") == 0) {
            const size_t comma = g_frameContexts.find(',', i);
            if (comma != std::string::npos) {
                structure += '(';
                i = comma;
                continue;
            }
        }
        structure += g_frameContexts[i];
    }
    if (force || structure != g_lastContexts) {
        LOG_ENGINE("contextes de l'image : %s", g_frameContexts.c_str());
        g_lastContexts = structure;
        g_lastContextsLogMs = now;
    }
    g_frameContexts.clear();
}

bool InstallCameraHook()
{
    stereo::Init();
    void* sceneRender = pattern::FindFirst("rglScene::render", {kSceneRenderSigJul2026, kSceneRenderSigSep2026});
    void* renderContext = pattern::Find("rglRenderer::renderContext", kRenderContextSig);
    g_computePlanes = reinterpret_cast<ComputePlanesFn>(pattern::Find("rglCamera::computePlanes", kComputePlanesSig));
    if (!sceneRender || !renderContext || !g_computePlanes) {
        LOG_ENGINE("suivi de la tete desactive (signature manquante)");
        return false;
    }
    MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) {
        LOG_ENGINE("ERREUR : MH_Initialize : %s", MH_StatusToString(st));
        return false;
    }
    // renderContext d'abord : il ne fait rien tant que rglScene::render n'a rien préparé
    if (!Hook(renderContext, &HkRenderContext, reinterpret_cast<void**>(&g_renderContext),
              "rglRenderer::renderContext"))
        return false;
    g_renderContextTarget = renderContext;
    if (!Hook(sceneRender, &HkSceneRender, reinterpret_cast<void**>(&g_sceneRender), "rglScene::render")) {
        RemoveCameraHook();
        return false;
    }
    g_sceneRenderTarget = sceneRender;

    // Carte du monde immersive (facultative : sans elle, la carte reste sur l'écran virtuel)
    void* mapCamera = pattern::Find("mbMapWindow::updateCamera", kMapUpdateCameraSig);
    void* cursorRay = pattern::Find("rglSceneWidget::getCursorRay", kCursorRaySig);
    void* screenProjection = pattern::Find("rglSceneWidget::getScreenProjection", kScreenProjectionSig);
    if (!mapCamera || !cursorRay || !screenProjection) {
        LOG_ENGINE("carte du monde immersive desactivee (signature manquante)");
        return true;
    }
    if (Hook(cursorRay, &HkCursorRay, reinterpret_cast<void**>(&g_cursorRay), "rglSceneWidget::getCursorRay"))
        g_cursorRayTarget = cursorRay;
    if (Hook(screenProjection, &HkScreenProjection, reinterpret_cast<void**>(&g_screenProjection),
             "rglSceneWidget::getScreenProjection"))
        g_screenProjectionTarget = screenProjection;
    // La carte ne passe en stéréo que si le jeu peut viser et placer ses libellés avec sa caméra
    if (g_cursorRayTarget && g_screenProjectionTarget &&
        Hook(mapCamera, &HkMapUpdateCamera, reinterpret_cast<void**>(&g_mapUpdateCamera), "mbMapWindow::updateCamera"))
        g_mapUpdateCameraTarget = mapCamera;
    return true;
}

bool GetBodyBack(rgl::Vector4& back)
{
    std::lock_guard lock(g_bodyMutex);
    if (g_haveBody)
        back = {g_bodyBackX, g_bodyBackY, 0, 0};
    return g_haveBody;
}

bool GetGameCamera(rgl::Transform& out)
{
    std::lock_guard lock(g_gameCameraMutex);
    if (g_haveGameCamera)
        out = g_gameCamera;
    return g_haveGameCamera;
}

bool GetGameCameraPosition(float& x, float& y, float& z)
{
    x = g_gameCameraX.load(std::memory_order_relaxed);
    y = g_gameCameraY.load(std::memory_order_relaxed);
    z = g_gameCameraZ.load(std::memory_order_relaxed);
    return g_gameCameraPublished.load(std::memory_order_relaxed);
}

void RemoveCameraHook()
{
    for (void** target : {&g_mapUpdateCameraTarget, &g_cursorRayTarget, &g_screenProjectionTarget,
                          &g_sceneRenderTarget, &g_renderContextTarget}) {
        if (*target) {
            MH_DisableHook(*target);
            MH_RemoveHook(*target);
            *target = nullptr;
        }
    }
}

} // namespace engine
