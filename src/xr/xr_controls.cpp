#include "xr/xr_controls.h"
#include "engine/orders.h"
#include "input/dinput_hook.h"
#include "input/pointer.h"
#include "input/sim_hands.h"
#include "render/game_window.h"
#include "util/config.h"
#include "util/log.h"
#include "xr/xr_session.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#define LOG_XR(...) ::vrlog::Write("[xr]", __VA_ARGS__)

namespace xr {
namespace {

// Menus
constexpr ULONGLONG kScrollRepeatMs = 150; // un cran de molette toutes les 150 ms, stick poussé
constexpr float kScrollThreshold = 0.5f;

// Combat
constexpr float kMoveThreshold = 0.4f;    // stick -> touche de déplacement
float TurnDeadzone() { return config::Get(config::Id::TurnDeadzone); }
float TurnRate() { return config::Get(config::Id::TurnSpeed) * 3.14159265f / 180.0f; } // radians par seconde
constexpr float kActionThreshold = 0.5f;  // gâchettes / poignées analogiques
constexpr float kTriggerRelease = 0.3f;   // gâchette droite déjà tenue : relâchée en deçà (hystérésis)
float JumpThreshold() { return config::Get(config::Id::JumpThreshold); } // stick droit vers le haut -> saut

// Attaque au geste (manette droite), vitesses en m/s
float SwingStartSpeed() { return config::Get(config::Id::SwingSpeed); } // au-delà : un coup commence
float ThrustDominance() { return config::Get(config::Id::ThrustDominance); } // une taille avance aussi
constexpr ULONGLONG kSwingHoldMs = 40;      // relâché aussitôt : le coup part dès que le jeu l'a armé
constexpr ULONGLONG kSwingCooldownMs = 250;
constexpr ULONGLONG kSwingReadMaxMs = 200; // attente maximale d'une lecture de la souris par le jeu
constexpr ULONGLONG kHandLostMs = 100;     // manette non suivie depuis plus longtemps : geste abandonné
// Le jeu ignore un cran de molette moins de 0,5 s après le précédent (réglage fMouseScrollTime)
constexpr ULONGLONG kWheelGapMs = 520;
constexpr size_t kWheelMax = 4;
constexpr ULONGLONG kFrontRetryMs = 1000, kFrontRetryMaxMs = 30000;
constexpr int kSwingMouse = 30;           // mouvement de souris qui donne la direction au jeu
ULONGLONG SwingWindowMs() { return static_cast<ULONGLONG>(config::Get(config::Id::SwingWindowMs)); } // mesure de la trajectoire
float SwingMinDistance() { return config::Get(config::Id::SwingMinDistance); } // déplacement minimal (m)

// Touches par défaut du jeu (codes DIK de dinput.h)
constexpr int kKeyW = 0x11, kKeyA = 0x1E, kKeyS = 0x1F, kKeyD = 0x20;
constexpr int kKeyTab = 0x0F, kKeyEscape = 0x01;
constexpr int kKeyR = 0x13;  // vue 1re / 3e personne
constexpr int kKeyNum1 = 0x4F, kKeyNum3 = 0x51; // pavé numérique : rotation de la caméra de la carte du monde
// Menu radial : F1-F8 (ordres), 0 (toutes les troupes), 1-3 (infanterie, archers, cavalerie)
constexpr int kOrderKeys[8] = {0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42};
constexpr int kKeyGroupAll = 0x0B, kKeyGroup1 = 0x02, kKeyGroup2 = 0x03, kKeyGroup3 = 0x04;
constexpr float kBladeProbe = 0.4f;     // point de la lame (m depuis la poignée) dont on mesure la vitesse
constexpr float kRadialSelect = 0.6f;  // stick poussé au-delà : entrée visée
constexpr float kRadialRelease = 0.3f; // retour en deçà : entrée validée
constexpr ULONGLONG kTapMs = 80;       // durée d'appui d'une touche envoyée par le menu
constexpr int kHoldFlag = 0x10000;     // dans la file : touche à maintenir (et non à taper)
constexpr ULONGLONG kGapMs = 80;
constexpr ULONGLONG kRecenterHoldMs = 800; // bouton menu tenu : recentrage (sinon Échap)
constexpr float kSnapPush = 0.7f, kSnapRelease = 0.3f; // rotation par crans       // pause entre deux touches d'une séquence
constexpr ULONGLONG kSettleMs = 200;   // après la dernière touche : le menu du jeu est à jour
constexpr ULONGLONG kGiveUpMs = 800;   // sans réponse du jeu : on abandonne l'attente
constexpr int kKeyBack = 0x0E; // Retour arrière : écran d'ordres (carte de la bataille, ViewOrders)

XrPath Path(XrInstance instance, const char* s)
{
    XrPath p = XR_NULL_PATH;
    xrStringToPath(instance, s, &p);
    return p;
}

// Associations d'un profil ; nullptr = pas d'association sur ce profil.
// Les chemins sont relatifs à /user/hand/left/ (L) ou /user/hand/right/ (R).
struct Profile {
    const char* name;
    bindings::Family family;
    const char* stick; // stick ou pavé tactile des deux mains
    const char* trigger;
    const char* grip;
    const char* click; // clic du stick
    const char* primaryL;
    const char* secondaryL;
    const char* primaryR;
    const char* secondaryR;
    const char* menuL; // Échap / recentrage (SteamVR le garde pour son tableau de bord)
};

const Profile kProfiles[] = {
    {"/interaction_profiles/khr/simple_controller", bindings::Family::Simple, nullptr, "input/select/click", nullptr,
     nullptr, nullptr, nullptr, nullptr, nullptr, "input/menu/click"},
    {"/interaction_profiles/oculus/touch_controller", bindings::Family::Touch, "input/thumbstick", "input/trigger/value",
     "input/squeeze/value", "input/thumbstick/click", "input/x/click", "input/y/click", "input/a/click",
     "input/b/click", "input/menu/click"},
    {"/interaction_profiles/valve/index_controller", bindings::Family::Index, "input/thumbstick", "input/trigger/click",
     "input/squeeze/force", "input/thumbstick/click", "input/a/click", "input/b/click", "input/a/click",
     "input/b/click", nullptr},
    {"/interaction_profiles/htc/vive_controller", bindings::Family::Vive, "input/trackpad", "input/trigger/click",
     "input/squeeze/click", "input/trackpad/click", nullptr, nullptr, "input/menu/click", nullptr, "input/menu/click"},
    {"/interaction_profiles/microsoft/motion_controller", bindings::Family::Wmr, "input/thumbstick",
     "input/trigger/value", "input/squeeze/click", "input/thumbstick/click", nullptr, "input/trackpad/click",
     "input/trackpad/click", nullptr, "input/menu/click"},
};

// Manette simulée par le script d'essai (input/sim_hands) : associations du profil Touch, relevées à
// la création des actions. Rien à lire (test d'un entier) en jeu normal.
struct SimBinding {
    XrAction action;
    int hand;
    std::string path;
    const char* profile;
};
std::vector<SimBinding> g_simBindings;
XrPath g_simHands[2]{};

float SimValue(XrAction action, XrPath hand, const char* suffix = "")
{
    if (!input::sim::AnyControl())
        return 0;
    float best = 0;
    for (const SimBinding& b : g_simBindings)
        if (b.action == action && (hand == XR_NULL_PATH || hand == g_simHands[b.hand]) &&
            strstr(b.profile, input::sim::Profile())) {
            const float v = input::sim::Control(b.hand, (b.path + suffix).c_str());
            if (std::fabs(v) > std::fabs(best))
                best = v;
        }
    return best;
}

// Changement de mode (combat / menus) ou retour du focus : une commande déjà tenue est ignorée jusqu'à
// son relâchement. Sinon la gâchette d'une parade cliquait dans le menu qui s'ouvre, et celle du clic
// sur « commencer » armait un coup ou tirait à l'arc à l'entrée en mission.
struct HeldControl {
    XrAction action;
    XrPath hand;
    unsigned mode;
    bool ignored;
};
std::vector<HeldControl> g_heldControls;
unsigned g_controlMode = 0;

bool Ignored(XrAction action, XrPath hand, bool pressed)
{
    for (HeldControl& c : g_heldControls)
        if (c.action == action && c.hand == hand) {
            if (c.mode != g_controlMode)
                c.mode = g_controlMode, c.ignored = pressed;
            else if (!pressed)
                c.ignored = false;
            return c.ignored;
        }
    g_heldControls.push_back({action, hand, g_controlMode, pressed});
    return pressed;
}

bool ReadBool(XrSession session, XrAction action, XrPath hand)
{
    if (SimValue(action, hand) > 0.5f)
        return true;
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
    gi.action = action;
    gi.subactionPath = hand;
    XrActionStateBoolean b{XR_TYPE_ACTION_STATE_BOOLEAN};
    return XR_SUCCEEDED(xrGetActionStateBoolean(session, &gi, &b)) && b.isActive && b.currentState;
}

bool GetBool(XrSession session, XrAction action, XrPath hand = XR_NULL_PATH)
{
    const bool pressed = ReadBool(session, action, hand);
    return !Ignored(action, hand, pressed) && pressed;
}

float ReadFloat(XrSession session, XrAction action, XrPath hand)
{
    if (const float sim = SimValue(action, hand))
        return sim;
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
    gi.action = action;
    gi.subactionPath = hand;
    XrActionStateFloat f{XR_TYPE_ACTION_STATE_FLOAT};
    return XR_SUCCEEDED(xrGetActionStateFloat(session, &gi, &f)) && f.isActive ? f.currentState : 0.0f;
}

float GetFloat(XrSession session, XrAction action, XrPath hand)
{
    const float v = ReadFloat(session, action, hand);
    return Ignored(action, hand, std::fabs(v) > 0.3f) ? 0.0f : v;
}

XrVector2f GetVector(XrSession session, XrAction action)
{
    const XrVector2f sim{SimValue(action, XR_NULL_PATH, "/x"), SimValue(action, XR_NULL_PATH, "/y")};
    if (sim.x != 0 || sim.y != 0)
        return sim;
    XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
    gi.action = action;
    XrActionStateVector2f v{XR_TYPE_ACTION_STATE_VECTOR2F};
    return XR_SUCCEEDED(xrGetActionStateVector2f(session, &gi, &v)) && v.isActive ? v.currentState : XrVector2f{};
}

// Produit de deux quaternions (x, y, z, w)
XrQuaternionf Multiply(const XrQuaternionf& a, const XrQuaternionf& b)
{
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

// Vecteur tourné par un quaternion
XrVector3f Rotate(const XrQuaternionf& q, const XrVector3f& v)
{
    const XrQuaternionf r = Multiply(Multiply(q, {v.x, v.y, v.z, 0.0f}), {-q.x, -q.y, -q.z, q.w});
    return {r.x, r.y, r.z};
}

// Main simulée par le script d'essai (input/sim_hands, repris de sr2-vr) : pose donnée dans le repère
// de la tête. Même orientation pour la poignée (lame selon -z) et la visée.
XrPosef SimulatedPose(const XrPosef& head, const input::sim::HandTest& t)
{
    constexpr float kDegrees = 3.14159265f / 180.0f;
    // Axes OpenXR : l'avant est -z ; tourner vers la droite = rotation négative autour de +y
    const float yaw = -t.yaw * kDegrees * 0.5f, pitch = t.pitch * kDegrees * 0.5f;
    const XrQuaternionf qYaw{0.0f, std::sin(yaw), 0.0f, std::cos(yaw)};
    const XrQuaternionf qPitch{std::sin(pitch), 0.0f, 0.0f, std::cos(pitch)};
    XrPosef pose{};
    pose.orientation = Multiply(head.orientation, Multiply(qYaw, qPitch));
    const XrVector3f offset = Rotate(head.orientation, {t.x, t.y, t.z});
    pose.position = {head.position.x + offset.x, head.position.y + offset.y, head.position.z + offset.z};
    return pose;
}

// Langue du jeu : language.txt, un code seul (mbLanguageManager::readLanguageCode)
bool GameInFrench()
{
    char dir[MAX_PATH]{}, code[8]{};
    if (!GetEnvironmentVariableA("APPDATA", dir, MAX_PATH))
        return false;
    FILE* f = nullptr;
    if (fopen_s(&f, (std::string(dir) + "\\Mount&Blade Warband WSE2\\language.txt").c_str(), "r") != 0 || !f)
        return false;
    const bool french = fgets(code, sizeof(code), f) && !strncmp(code, "fr", 2);
    fclose(f);
    return french;
}

} // namespace

bool XrControls::Init(XrInstance instance, XrSession session)
{
    instance_ = instance;
    // Langue des libellés à nous (choix des troupes, touches) : français si l'outil de configuration ou le jeu
    // l'est (l'outil démarre en anglais, beaucoup ne le changent pas)
    french_ = config::LoadLanguage(config::DefaultPath()) == config::Lang::French || GameInFrench();
    hands_[0] = Path(instance, "/user/hand/left");
    hands_[1] = Path(instance, "/user/hand/right");

    auto makeSet = [&](XrActionSet& set, const char* name, const char* label, uint32_t priority) {
        XrActionSetCreateInfo si{XR_TYPE_ACTION_SET_CREATE_INFO};
        strcpy_s(si.actionSetName, name);
        strcpy_s(si.localizedActionSetName, label);
        si.priority = priority;
        return XR_SUCCEEDED(xrCreateActionSet(instance, &si, &set));
    };
    auto makeAction = [&](XrActionSet set, XrAction& a, XrActionType type, const char* name, const char* label,
                          bool perHand) {
        XrActionCreateInfo ci{XR_TYPE_ACTION_CREATE_INFO};
        ci.actionType = type;
        strcpy_s(ci.actionName, name);
        strcpy_s(ci.localizedActionName, label);
        if (perHand) {
            ci.countSubactionPaths = 2;
            ci.subactionPaths = hands_;
        }
        return XR_SUCCEEDED(xrCreateAction(set, &ci, &a));
    };
    // Boutons bruts, dans les deux jeux (un seul est actif à la fois)
    static const struct {
        const char* name;
        const char* label;
    } kButtonActions[bindings::kButtons] = {
        {"left_trigger", "Gachette gauche"},   {"left_grip", "Poignee gauche"},
        {"left_stick", "Clic du stick gauche"}, {"left_primary", "X"},
        {"left_secondary", "Y"},                {"right_trigger", "Gachette droite"},
        {"right_grip", "Poignee droite"},       {"right_stick", "Clic du stick droit"},
        {"right_primary", "A"},                 {"right_secondary", "B"}};
    const auto makeButtons = [&](XrActionSet set, int s, const char* prefix) {
        bool ok = makeAction(set, menuButton_[s], XR_ACTION_TYPE_BOOLEAN_INPUT,
                             (std::string(prefix) + "menu_button").c_str(), "Bouton menu", false);
        for (int c = 0; ok && c < bindings::kButtons; ++c)
            ok = makeAction(set, buttons_[s][c], XR_ACTION_TYPE_FLOAT_INPUT,
                            (std::string(prefix) + kButtonActions[c].name).c_str(), kButtonActions[c].label, false);
        return ok;
    };
    const bool created =
        makeSet(menuSet_, "menu", "Menus", 0) && makeSet(combatSet_, "combat", "Combat", 0) &&
        makeButtons(menuSet_, 0, "menu_") && makeButtons(combatSet_, 1, "") &&
        makeAction(menuSet_, aim_, XR_ACTION_TYPE_POSE_INPUT, "aim", "Viser", true) &&
        makeAction(menuSet_, scroll_, XR_ACTION_TYPE_FLOAT_INPUT, "scroll", "Defiler", true) &&
        makeAction(menuSet_, rotate_, XR_ACTION_TYPE_FLOAT_INPUT, "rotate", "Tourner la carte", true) &&
        makeAction(combatSet_, move_, XR_ACTION_TYPE_VECTOR2F_INPUT, "move", "Se deplacer", false) &&
        makeAction(combatSet_, turn_, XR_ACTION_TYPE_VECTOR2F_INPUT, "turn", "Tourner", false) &&
        makeAction(combatSet_, handPose_, XR_ACTION_TYPE_POSE_INPUT, "hand_pose", "Mains", true) &&
        makeAction(combatSet_, combatAim_, XR_ACTION_TYPE_POSE_INPUT, "aim_pose", "Viser (combat)", true) &&
        makeAction(combatSet_, haptic_, XR_ACTION_TYPE_VIBRATION_OUTPUT, "haptic", "Vibration", true);
    if (!created) {
        LOG_XR("ERREUR : creation des actions, manettes desactivees");
        return false;
    }

    // Associations : une suggestion par profil, avec les actions des deux jeux
    int suggested = 0;
    g_simHands[0] = hands_[0], g_simHands[1] = hands_[1];
    g_simBindings.clear();
    for (const Profile& p : kProfiles) {
        std::vector<XrActionSuggestedBinding> b;
        auto add = [&](XrAction a, bool right, const char* rel) {
            if (rel)
                g_simBindings.push_back({a, right ? 1 : 0, rel, p.name});
            if (rel)
                b.push_back({a, Path(instance, (std::string(right ? "/user/hand/right/" : "/user/hand/left/") + rel)
                                                   .c_str())});
        };
        for (int h = 0; h < 2; ++h) {
            add(aim_, h, "input/aim/pose");
            add(handPose_, h, "input/grip/pose"); // pose de préhension : axe d'un objet tenu
            add(combatAim_, h, "input/aim/pose");
            add(haptic_, h, "output/haptic"); // présent sur tous les profils gérés
            if (p.stick) {
                add(scroll_, h, (std::string(p.stick) + "/y").c_str());
                add(rotate_, h, (std::string(p.stick) + "/x").c_str());
            }
        }
        add(move_, false, p.stick);
        add(turn_, true, p.stick);
        const char* const paths[bindings::kButtons] = {p.trigger, p.grip, p.click, p.primaryL, p.secondaryL,
                                                       p.trigger, p.grip, p.click, p.primaryR, p.secondaryR};
        for (int s = 0; s < 2; ++s) {
            add(menuButton_[s], false, p.menuL);
            for (int c = 0; c < bindings::kButtons; ++c)
                add(buttons_[s][c], c >= static_cast<int>(bindings::Control::RightTrigger), paths[c]);
        }

        XrInteractionProfileSuggestedBinding sb{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
        sb.interactionProfile = Path(instance, p.name);
        sb.countSuggestedBindings = static_cast<uint32_t>(b.size());
        sb.suggestedBindings = b.data();
        const XrResult r = xrSuggestInteractionProfileBindings(instance, &sb);
        if (XR_SUCCEEDED(r))
            ++suggested;
        else
            LOG_XR("associations refusees pour %s (%d)", p.name, static_cast<int>(r));
    }

    XrActionSet sets[] = {menuSet_, combatSet_};
    XrSessionActionSetsAttachInfo ai{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    ai.countActionSets = 2;
    ai.actionSets = sets;
    if (XR_FAILED(xrAttachSessionActionSets(session, &ai))) {
        LOG_XR("ERREUR : xrAttachSessionActionSets, manettes desactivees");
        return false;
    }
    for (int h = 0; h < 2; ++h) {
        XrActionSpaceCreateInfo ci{XR_TYPE_ACTION_SPACE_CREATE_INFO};
        ci.action = aim_;
        ci.subactionPath = hands_[h];
        ci.poseInActionSpace.orientation.w = 1.0f;
        xrCreateActionSpace(session, &ci, &aimSpaces_[h]);
        ci.action = handPose_;
        xrCreateActionSpace(session, &ci, &combatHandSpaces_[h]);
        ci.action = combatAim_;
        xrCreateActionSpace(session, &ci, &combatAimSpaces_[h]);
    }
    ready_ = true;
    LOG_XR("manettes pretes : menus et combat (%d profils de manettes)", suggested);
    return true;
}

void XrControls::Shutdown()
{
    ReleaseAll();
    for (XrSpace* spaces : {aimSpaces_, combatHandSpaces_, combatAimSpaces_})
        for (int h = 0; h < 2; ++h) {
            if (spaces[h] != XR_NULL_HANDLE)
                xrDestroySpace(spaces[h]);
            spaces[h] = XR_NULL_HANDLE;
        }
    for (XrActionSet* set : {&menuSet_, &combatSet_}) {
        if (*set != XR_NULL_HANDLE)
            xrDestroyActionSet(*set); // détruit aussi les actions
        *set = XR_NULL_HANDLE;
    }
    ready_ = false;
}

void XrControls::ReleaseAll()
{
    ++g_controlMode; // commandes encore tenues : à relâcher avant de compter
    const HandPose none[2]{};
    PublishHands(none);
    input::SetPointerTarget(false, 0, 0);
    input::ReleaseAllInjected();
    tapKey_ = 0;
    EndFlagPlacement();
    menuButtonDown_ = menuButtonLong_ = false;
    machine_.Reset();
    std::fill(std::begin(buttonDown_), std::end(buttonDown_), false);
    snapLatched_ = false;
    keyQueue_.clear();
    pending_ = false;
    path_.clear();
    radial_.open = false;
    radial_.highlight = -1;
    radialArmed_ = false;
    leftButtonHeld_ = rightButtonHeld_ = false;
    swing_ = Swing::Idle;
    haveLastHand_ = false;
    SetSwingBusy(false);
    SetBladeSpeed(0);
    drawing_ = false;
    triggerHeld_ = throwReady_ = false;
    wheelQueue_.clear();
    SetDrawing(false);
}

void XrControls::QueueWheel(int notch)
{
    if (wheelQueue_.size() < kWheelMax)
        wheelQueue_.push_back(notch);
}

XrVector3f XrControls::Screen::ToSpace(const XrVector3f& p) const
{
    const XrVector3f r = Rotate(pose.orientation, p);
    return {r.x + pose.position.x, r.y + pose.position.y, r.z + pose.position.z};
}

bool XrControls::Update(XrSession session, XrSpace space, XrTime time, const XrPosef* head, bool focused,
                        bool combat, bool screenActive, const Screen& screen, XrVector3f& hit)
{
    if (!ready_)
        return false;

    // Changement de mode : rien ne doit rester appuyé d'un mode à l'autre
    if (combat != combatMode_) {
        ReleaseAll();
        if (combat)
            ordersOpen_ = closeHeld_ = false; // retour au combat : la vue stratégique est fermée
        else
            closeDown_ = true; // bouton encore tenu à l'ouverture : il faut le relâcher avant de refermer
        combatMode_ = combat;
        LOG_XR("manettes en mode %s", combat ? "combat" : "menus");
    }
    if (!focused) {
        ReleaseAll();
        handState_[0].valid = handState_[1].valid = false;
        rayLength_ = 0;
        return false;
    }

    XrActiveActionSet active{combat ? combatSet_ : menuSet_, XR_NULL_PATH};
    XrActionsSyncInfo sync{XR_TYPE_ACTIONS_SYNC_INFO};
    sync.countActiveActionSets = 1;
    sync.activeActionSets = &active;
    xrSyncActions(session, &sync);
    ProcessKeyQueue();

    if (input::sim::AnyControl())
        SetProfile(input::sim::Profile());
    // Profil de manette réellement utilisé par le runtime (une fois)
    if (!loggedProfile_) {
        for (int h = 0; h < 2; ++h) {
            XrInteractionProfileState ps{XR_TYPE_INTERACTION_PROFILE_STATE};
            char name[XR_MAX_PATH_LENGTH]{};
            uint32_t len = 0;
            if (XR_SUCCEEDED(xrGetCurrentInteractionProfile(session, hands_[h], &ps)) &&
                ps.interactionProfile != XR_NULL_PATH &&
                XR_SUCCEEDED(xrPathToString(instance_, ps.interactionProfile, sizeof(name), &len, name))) {
                LOG_XR("manette %s : profil %s", h ? "droite" : "gauche", name);
                loggedProfile_ = true;
                SetProfile(name);
            }
        }
    }

    // Affectation relue à chaque fois : modifiable à tout moment (panneau, outil de configuration)
    map_ = bindings::Effective(family_);
    bool onScreen = false;
    if (combat) {
        handState_[0].valid = handState_[1].valid = false; // pas de manettes affichées en combat
        rayLength_ = 0;
        UpdateCombat(session, space, time, head);
    } else {
        UpdateMenu(session, space, time, head, screenActive, screen, hit, onScreen);
    }
    return onScreen;
}

void XrControls::SetProfile(const char* name)
{
    for (const Profile& p : kProfiles)
        if ((strstr(p.name, name) || strstr(name, p.name)) && p.family != family_) {
            family_ = p.family;
            LOG_XR("manettes : touches du profil %s", p.name);
        }
}

// État des boutons, avec hystérésis (une gâchette qui oscille autour du seuil relâchait la parade ou l'arc)
void XrControls::ReadButtons(XrSession session, bool (&down)[bindings::kControls])
{
    for (int c = 0; c < bindings::kButtons; ++c) {
        const float v = GetFloat(session, buttons_[combatMode_ ? 1 : 0][c], XR_NULL_PATH);
        down[c] = buttonDown_[c] = v > (buttonDown_[c] ? kTriggerRelease : kActionThreshold);
    }
}

// Commandes qui sont de simples touches du jeu : tenues avec le bouton, ou tapées. enabled = false :
// touches relâchées, rien d'envoyé.
void XrControls::ApplyKeys(bindings::Layer layer, bool enabled)
{
    using bindings::Function;
    for (int i = 0; i < bindings::kFunctions; ++i) {
        const auto f = static_cast<Function>(i);
        const int key = bindings::KeyOf(f);
        if (!key || !bindings::Allowed(f, layer))
            continue;
        // Échap dans les menus : traité comme le bouton menu (tenu = recentrage), par UpdateMenuButton
        const bool menuButton = f == Function::Escape && layer == bindings::Layer::Menu;
        if (enabled && !menuButton && machine_.Tapped(f)) {
            SendKeys({key});
            if (f == Function::View)
                NoteManualViewToggle();
            LOG_XR("commande : %s (touche 0x%02X)", bindings::FunctionKey(f), key);
        }
        if (bindings::KeyIsHeld(f))
            input::InjectKey(key, (enabled && machine_.Held(f)) || tapKey_ == key);
    }
    if (machine_.Tapped(Function::Recenter)) {
        recenterRequest_ = true;
        haveLastHand_ = false; // les poses vont sauter : pas de faux geste d'attaque
        LOG_XR("commande : recentrage");
    }
}

// Bouton qui donne cette commande en combat (vide si aucun)
std::wstring XrControls::ButtonFor(bindings::Function f) const
{
    for (const auto* list : {map_.press, map_.hold})
        for (int c = 0; c < bindings::kControls; ++c)
            if (list[c] == f)
                return bindings::ControlName(static_cast<bindings::Control>(c), family_, Language());
    return {};
}

void XrControls::UpdateMenu(XrSession session, XrSpace space, XrTime time, const XrPosef* head, bool screenActive,
                            const Screen& screen, XrVector3f& hit, bool& onScreen)
{
    using bindings::Control;
    using bindings::Function;
    bool down[bindings::kControls]{};
    ReadButtons(session, down);
    // Vue stratégique ouverte par nos commandes : le même bouton la referme (Retour arrière). Dans les
    // autres menus il n'envoie rien (Retour arrière effacerait du texte).
    bool close = false;
    for (int c = 0; c < bindings::kButtons; ++c)
        for (Function f : {map_.press[c], map_.hold[c]})
            if (down[c] && (ordersOpen_ || closeHeld_) && (f == Function::Orders || f == Function::OrderMap)) {
                close = true;
                down[c] = false; // sa commande des menus n'est pas donnée
            }
    machine_.Update(down, map_.menu, nullptr, GetTickCount64());
    UpdateMenuButton(GetBool(session, menuButton_[0]) || machine_.Held(Function::Escape));
    if (ordersOpen_ && close && !closeDown_) {
        LOG_XR("fermeture de la vue strategique");
        input::InjectKey(0x0E, true);
        closeHeld_ = true;
    } else if (closeHeld_ && !close) {
        input::InjectKey(0x0E, false);
        closeHeld_ = false;
        ordersOpen_ = false;
    }
    closeDown_ = close;

    // Touches choisies par le joueur (Ctrl, inventaire...) : pas pendant la saisie d'un texte
    ApplyKeys(bindings::Layer::Menu, !screen.keyboard);
    // Rotation de la carte : stick horizontal, s'il domine le vertical qui fait défiler
    float rot = 0;
    for (int h = 0; h < 2; ++h) {
        const float x = GetFloat(session, rotate_, hands_[h]);
        const float y = GetFloat(session, scroll_, hands_[h]);
        if (std::fabs(x) > kScrollThreshold && std::fabs(x) > std::fabs(y))
            rot = x;
    }
    input::InjectKey(kKeyNum1, rot > 0); // sens validé au casque
    input::InjectKey(kKeyNum3, rot < 0);

    const bool select[2] = {down[static_cast<int>(Control::LeftTrigger)], down[static_cast<int>(Control::RightTrigger)]};
    float scroll[2]{};
    for (int h = 0; h < 2; ++h)
        scroll[h] = GetFloat(session, scroll_, hands_[h]);

    // La main qui clique devient la main qui pointe
    bool pressed[2]{};
    for (int h = 0; h < 2; ++h) {
        pressed[h] = select[h] && !selectDown_[h];
        if (pressed[h]) {
            activeHand_ = h;
            if (loggedPresses_ < 10) {
                LOG_XR("gachette main %s appuyee (ecran virtuel %s)", h ? "droite" : "gauche",
                       screenActive ? "affiche" : "absent");
                ++loggedPresses_;
            }
        }
        selectDown_[h] = select[h];
        // Bouton ou molette d'une manette : fin du mode classique (souris)
        if (machine_.Any() || std::fabs(scroll[h]) > 0.5f)
            input::NoteControllerActivity();
    }

    // Poses de visée des deux mains (pointeur et affichage des manettes)
    const XrSpaceLocationFlags needed = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
    for (int h = 0; h < 2; ++h) {
        XrSpaceLocation l{XR_TYPE_SPACE_LOCATION};
        handState_[h].valid = aimSpaces_[h] != XR_NULL_HANDLE &&
                              XR_SUCCEEDED(xrLocateSpace(aimSpaces_[h], space, time, &l)) &&
                              (l.locationFlags & needed) == needed;
        if (handState_[h].valid)
            handState_[h].pose = l.pose;
        // Essais sans casque : main du script, ou manette pointée sur un point de l'écran
        input::sim::HandTest t = input::sim::DefaultHand(h);
        float pu = 0, pv = 0;
        bool onPanel = false; // point du panneau des touches plutôt que de l'écran
        const bool point = input::sim::Point(h, pu, pv, onPanel) && (!onPanel || screen.mapping);
        if (head && (input::sim::Hand(h, t) || point)) {
            XrPosef p = SimulatedPose(*head, t);
            if (point) {
                XrVector3f target = screen.ToSpace({(pu - 0.5f) * screen.width, (0.5f - pv) * screen.height, -screen.distance});
                if (onPanel) {
                    const XrVector3f o = Rotate(screen.mappingPose.orientation, {(pu - 0.5f) * screen.mappingWidth, (0.5f - pv) * screen.mappingHeight, 0});
                    target = {screen.mappingPose.position.x + o.x, screen.mappingPose.position.y + o.y, screen.mappingPose.position.z + o.z};
                }
                const float x = target.x - p.position.x, y = target.y - p.position.y, z = target.z - p.position.z;
                const float yaw = std::atan2(-x, -z) / 2, pitch = std::atan2(y, std::sqrt(x * x + z * z)) / 2;
                p.orientation = Multiply({0, std::sin(yaw), 0, std::cos(yaw)}, {std::sin(pitch), 0, 0, std::cos(pitch)});
            }
            handState_[h].pose = p;
            handState_[h].valid = true;
        }
    }

    // Rayon de la main active -> plan de l'écran virtuel
    float u = 0, v = 0;
    rayLength_ = 0;
    keyboardHover_ = keyboardClick_ = mappingHover_ = mappingClick_ = false;
    if (screenActive && handState_[activeHand_].valid) {
        const XrQuaternionf& q = handState_[activeHand_].pose.orientation;
        const XrVector3f& p = handState_[activeHand_].pose.position;
        const float dx = -2 * (q.x * q.z + q.y * q.w);
        const float dy = -2 * (q.y * q.z - q.x * q.w);
        const float dz = -(1 - 2 * (q.x * q.x + q.y * q.y));
        // Rayon dans le repère de l'écran
        const XrQuaternionf toScreen{-screen.pose.orientation.x, -screen.pose.orientation.y, -screen.pose.orientation.z,
                                     screen.pose.orientation.w};
        const XrVector3f& so = screen.pose.position;
        const XrVector3f sp = Rotate(toScreen, {p.x - so.x, p.y - so.y, p.z - so.z}), sd = Rotate(toScreen, {dx, dy, dz});
        if (sd.z < -1e-4f) {
            const float t = (-screen.distance - sp.z) / sd.z;
            const float x = sp.x + t * sd.x, y = sp.y + t * sd.y;
            if (t > 0 && std::fabs(x) <= screen.width / 2 && std::fabs(y) <= screen.height / 2) {
                onScreen = true;
                u = x / screen.width + 0.5f;
                v = 0.5f - y / screen.height;
                hit = screen.ToSpace({x, y, -screen.distance});
                rayLength_ = t;
            } else if (t > 0 && screen.keyboard && std::fabs(x) <= screen.keyboardWidth / 2 &&
                       std::fabs(y - screen.keyboardY) <= screen.keyboardHeight / 2) {
                // Clavier virtuel, sous l'écran : les clics vont au clavier, pas au jeu
                keyboardHover_ = true;
                keyboardU_ = x / screen.keyboardWidth + 0.5f;
                keyboardV_ = 0.5f - (y - screen.keyboardY) / screen.keyboardHeight;
                keyboardClick_ = pressed[activeHand_];
                hit = screen.ToSpace({x, y, -screen.distance});
                rayLength_ = t;
            }
        }
        if (screen.mapping && !onScreen && !keyboardHover_) {
            // Panneau des touches, tourné vers le joueur : rayon ramené dans son repère (face à +z)
            const XrQuaternionf& r = screen.mappingPose.orientation;
            const XrQuaternionf inverse{-r.x, -r.y, -r.z, r.w};
            const XrVector3f& c = screen.mappingPose.position;
            const XrVector3f lp = Rotate(inverse, {p.x - c.x, p.y - c.y, p.z - c.z}), ld = Rotate(inverse, {dx, dy, dz});
            const float t = ld.z < -1e-4f ? -lp.z / ld.z : -1.0f;
            const float x = lp.x + t * ld.x, y = lp.y + t * ld.y;
            if (t > 0 && std::fabs(x) <= screen.mappingWidth / 2 && std::fabs(y) <= screen.mappingHeight / 2) {
                mappingHover_ = true;
                keyboardU_ = x / screen.mappingWidth + 0.5f;
                keyboardV_ = 0.5f - y / screen.mappingHeight;
                mappingClick_ = pressed[activeHand_];
                hit = {p.x + t * dx, p.y + t * dy, p.z + t * dz};
                rayLength_ = t;
            }
        }
    }
    input::SetPointerTarget(onScreen, u, v);
    if (onScreen && !loggedHit_) {
        LOG_XR("manette %s pointee sur l'ecran virtuel", activeHand_ ? "droite" : "gauche");
        loggedHit_ = true;
    }

    // Boutons de la main active ; un bouton tenu est toujours relâché
    const bool leftWanted = onScreen && select[activeHand_];
    if (leftWanted != leftButtonHeld_) {
        input::SetPointerButton(true, leftWanted);
        leftButtonHeld_ = leftWanted;
    }
    const bool rightWanted = onScreen && machine_.Held(Function::RightClick);
    if (rightWanted != rightButtonHeld_) {
        input::SetPointerButton(false, rightWanted);
        rightButtonHeld_ = rightWanted;
    }

    // Molette : un cran à l'appui, puis à intervalle régulier tant que le stick est poussé
    const float s = scroll[activeHand_];
    if (onScreen && std::fabs(s) > kScrollThreshold && rot == 0) {
        const ULONGLONG now = GetTickCount64();
        if (now - lastScrollMs_ >= kScrollRepeatMs) {
            input::ScrollPointer(s > 0 ? 1 : -1);
            lastScrollMs_ = now;
        }
    } else {
        lastScrollMs_ = 0;
    }
}

// Attaque au geste de la manette droite. Le jeu choisit la direction d'attaque d'après le
// dernier mouvement de souris (option « direction d'attaque : mouvement de la souris ») :
// on injecte ce mouvement, puis on enfonce le bouton (le personnage arme le coup), puis on
// le relâche aussitôt (le coup part dès que le jeu l'a armé : c'est le plus rapide).
// La direction est lue sur la trajectoire de la main pendant les premières dizaines de
// millisecondes du geste (la vitesse instantanée au début du mouvement est trop imprécise).
bool XrControls::UpdateSwing(XrSpace space, XrTime time, const XrPosef* head)
{
    const ULONGLONG now = GetTickCount64();

    // Position et vitesse de la main droite (vitesse du runtime, sinon par différence)
    XrSpaceVelocity vel{XR_TYPE_SPACE_VELOCITY};
    XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
    loc.next = &vel;
    const XrSpaceLocationFlags needed = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
    input::sim::HandTest sim;
    bool tracked = true;
    if (head && input::sim::Hand(1, sim))
        loc.pose = SimulatedPose(*head, sim); // vitesse par différence
    else
        tracked = head && combatHandSpaces_[1] != XR_NULL_HANDLE &&
                  XR_SUCCEEDED(xrLocateSpace(combatHandSpaces_[1], space, time, &loc)) &&
                  (loc.locationFlags & needed) == needed;
    if (!tracked) {
        // Manette perdue (hors de vue des caméras, éteinte) : une coupure très courte ne change rien,
        // puis plus de lame rapide ni de mesure ; un coup déjà donné au jeu va à son terme
        if (haveLastHand_)
            handLostMs_ = now;
        haveLastHand_ = false;
        if (now - handLostMs_ >= kHandLostMs) {
            SetBladeSpeed(0);
            if (swing_ == Swing::Measuring)
                swing_ = Swing::Idle;
        }
        AdvanceSwing(now);
        return swing_ == Swing::Held;
    }
    const XrVector3f pos = loc.pose.position;
    XrVector3f v{};
    if (vel.velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT) {
        v = vel.linearVelocity;
    } else if (haveLastHand_ && time > lastHandTime_) {
        const float dt = (time - lastHandTime_) / 1e9f;
        v = {(pos.x - lastHandPos_.x) / dt, (pos.y - lastHandPos_.y) / dt, (pos.z - lastHandPos_.z) / dt};
    }
    const XrVector3f previous = lastHandPos_;
    const bool hadPrevious = haveLastHand_;
    lastHandPos_ = pos;
    lastHandTime_ = time;
    haveLastHand_ = true;
    const float speed = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    // Arme toujours active : vitesse d'un point de la lame (main + rotation du poignet : les
    // coups de poignet comptent). Lame selon -Z de la poignée (pose grip)
    XrVector3f blade = v;
    if (vel.velocityFlags & XR_SPACE_VELOCITY_ANGULAR_VALID_BIT) {
        const XrQuaternionf q = loc.pose.orientation;
        // r = q * (0, 0, -kBladeProbe)
        const float x = q.x, y = q.y, z = q.z, w = q.w;
        const float rx = -kBladeProbe * 2 * (x * z + w * y);
        const float ry = -kBladeProbe * 2 * (y * z - w * x);
        const float rz = -kBladeProbe * (1 - 2 * (x * x + y * y));
        const XrVector3f o = vel.angularVelocity;
        blade = {v.x + o.y * rz - o.z * ry, v.y + o.z * rx - o.x * rz, v.z + o.x * ry - o.y * rx};
    }
    SetBladeSpeed(std::sqrt(blade.x * blade.x + blade.y * blade.y + blade.z * blade.z));

    switch (swing_) {
    case Swing::Idle:
        if (speed >= SwingStartSpeed()) {
            // Début du geste : la mesure part de la position précédente
            swingStart_ = hadPrevious ? previous : pos;
            swing_ = Swing::Measuring;
            swingSinceMs_ = now;
        }
        break;

    case Swing::Measuring: {
        if (now - swingSinceMs_ < SwingWindowMs())
            break;
        // Déplacement de la main pendant la fenêtre, dans le repère horizontal du regard
        const XrVector3f d{pos.x - swingStart_.x, pos.y - swingStart_.y, pos.z - swingStart_.z};
        const float dist = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        const XrQuaternionf& q = head->orientation;
        float fx = -2 * (q.x * q.z + q.y * q.w), fz = -(1 - 2 * (q.x * q.x + q.y * q.y));
        const float len = std::sqrt(fx * fx + fz * fz);
        if (dist < SwingMinDistance() || len < 1e-3f) {
            swing_ = Swing::Idle; // geste trop court : pas un coup
            break;
        }
        fx /= len, fz /= len;
        const float forward = d.x * fx + d.z * fz;
        const float right = d.x * -fz + d.z * fx;
        const float up = d.y;
        const float ar = std::fabs(right), au = std::fabs(up), af = std::max(forward, 0.0f);
        const char* kind = nullptr;
        if (up > 0 && au >= 0.5f * std::max(ar, af)) {
            // Main qui monte nettement : armé du coup, pas un coup (on attend la descente)
        } else if (up < 0 && au >= 0.7f * ar && au >= 0.5f * af) {
            // Descente marquée : coup par le haut, même s'il avance beaucoup (testé avant
            // l'estoc, qui le captait)
            kind = "coup par le haut";
            swingDx_ = 0, swingDy_ = -kSwingMouse; // souris vers le haut
        } else if (forward > 0 && forward >= ThrustDominance() * ar && forward >= ThrustDominance() * au) {
            kind = "estoc";
            swingDx_ = 0, swingDy_ = kSwingMouse; // souris vers le bas
        } else if (ar > au) {
            // Sens choisi au test casque : main vers la gauche -> coup qui part de la droite du joueur
            kind = right < 0 ? "taille vers la gauche" : "taille vers la droite";
            swingDx_ = right < 0 ? kSwingMouse : -kSwingMouse, swingDy_ = 0;
        }
        if (!kind) {
            swing_ = Swing::Idle; // main qui monte : préparation, pas un coup
            break;
        }
        input::InjectMouseMove(swingDx_, swingDy_);
        swing_ = Swing::Aiming;
        swingSinceMs_ = now;
        swingReads_ = input::MouseReads();
        if (loggedSwings_ < 300) {
            LOG_XR("geste : %s (%.2f m en %llu ms ; avant %.2f, droite %.2f, haut %.2f)", kind, dist, SwingWindowMs(),
                   forward, right, up);
            ++loggedSwings_;
        }
        break;
    }

    default:
        AdvanceSwing(now);
        break;
    }
    return swing_ == Swing::Held;
}

// Suite d'un geste reconnu. Chaque étape attend que le jeu ait lu la précédente (il peut tourner moins
// vite que le casque) : direction, bouton enfoncé, bouton relâché, puis visée remise en place. Le
// mouvement inverse donné en même temps que le bouton était lu dans la même image et l'emportait :
// coup par le haut et estoc échangés.
void XrControls::AdvanceSwing(unsigned long long now)
{
    const unsigned reads = input::MouseReads() - swingReads_;
    const bool late = now - swingSinceMs_ >= kSwingReadMaxMs; // le jeu ne lit plus : on n'attend pas
    switch (swing_) {
    case Swing::Aiming:
        if (reads < 1 && !late)
            return;
        swing_ = Swing::Held;
        break;
    case Swing::Held:
        if ((reads < 1 && !late) || now - swingSinceMs_ < kSwingHoldMs)
            return;
        swing_ = Swing::Releasing;
        break;
    case Swing::Releasing:
        if (reads < 1 && !late)
            return;
        input::InjectMouseMove(-swingDx_, -swingDy_);
        swing_ = Swing::Cooldown;
        break;
    case Swing::Cooldown:
        if (now - swingSinceMs_ < kSwingCooldownMs)
            return;
        swing_ = Swing::Idle;
        break;
    default:
        return;
    }
    swingSinceMs_ = now;
    swingReads_ = input::MouseReads();
}

namespace {
std::wstring Widen(const std::string& s)
{
    for (UINT cp : {static_cast<UINT>(CP_UTF8), static_cast<UINT>(CP_ACP)}) {
        const DWORD flags = cp == CP_UTF8 ? MB_ERR_INVALID_CHARS : 0;
        const int n = MultiByteToWideChar(cp, flags, s.data(), static_cast<int>(s.size()), nullptr, 0);
        if (n > 0) {
            std::wstring w(n, L'\0');
            MultiByteToWideChar(cp, flags, s.data(), static_cast<int>(s.size()), w.data(), n);
            return w;
        }
    }
    return {};
}
} // namespace

// Menu radial des ordres (X ouvre, X referme). Niveau 0 : choix des troupes (0 = toutes,
// 1-3) et carte des ordres du module (Retour arrière). Niveaux suivants : le menu d'ordres
// du moteur (F1-F8), avec ses libellés tels que le jeu les affiche (langue, module). Le stick
// gauche vise une entrée, le relâcher la valide ; clic du stick = niveau précédent.
// Le menu du jeu se refermant seul après quelques secondes, les libellés de chaque niveau
// sont mémorisés et une sélection rejoue au besoin tout le chemin (groupe, catégorie, ordre).
std::string XrControls::PathKey() const
{
    std::string k;
    for (size_t i = 1; i < path_.size(); ++i)
        k += std::to_string(path_[i]) + ",";
    return k;
}

void XrControls::SendKeys(std::initializer_list<int> keys, const std::vector<int>& prefix)
{
    for (int k : prefix)
        keyQueue_.push_back(k);
    for (int k : keys)
        keyQueue_.push_back(k);
}

void XrControls::CloseRadial(const char* why)
{
    if (radial_.open)
        LOG_XR("menu radial ferme (%s)", why);
    radial_.open = false;
    radial_.highlight = -1;
    radialArmed_ = false;
    pending_ = false;
    path_.clear();
}

// Touches envoyées par le menu radial ou le bouton menu : une à la fois, appui puis pause
void XrControls::ProcessKeyQueue()
{
    const ULONGLONG now = GetTickCount64();
    if (tapKey_ && now >= tapUntil_) {
        input::InjectKey(tapKey_, false);
        tapKey_ = 0;
        gapUntil_ = now + kGapMs;
    } else if (!tapKey_ && !keyQueue_.empty() && now >= gapUntil_) {
        const int next = keyQueue_.front();
        keyQueue_.pop_front();
        lastKeyMs_ = now;
        if (next & kHoldFlag) {
            heldKey_ = next & 0xFF;
            input::InjectKey(heldKey_, true);
            // Le drapeau suit la visée du jeu : réticule sur la main gauche pendant le placement
            flagSavedAim_ = GetAimSource();
            SetAimSource(AimSource::LeftHand);
            const std::wstring button = ButtonFor(bindings::Function::Orders);
            hint_ = (french_ ? L"Placez le drapeau avec la main gauche — pour valider : " : L"Place the flag with your left hand — to confirm: ") + button;
            LOG_XR("tenez cette position : placement du drapeau a la main gauche (bouton des ordres pour valider)");
        } else {
            tapKey_ = next;
            input::InjectKey(tapKey_, true);
            tapUntil_ = now + kTapMs;
        }
    }
}

// Bouton menu (main gauche) : appui court = Échap (au relâchement), appui long = recentrage
// de la vue (direction et hauteur de la tête, écran virtuel), utilisable sur tout casque
void XrControls::UpdateMenuButton(bool pressed)
{
    const ULONGLONG now = GetTickCount64();
    if (pressed && !menuButtonDown_) {
        menuButtonSince_ = now;
        menuButtonLong_ = false;
    } else if (pressed && !menuButtonLong_ && now - menuButtonSince_ >= kRecenterHoldMs) {
        menuButtonLong_ = true;
        recenterRequest_ = true;
        haveLastHand_ = false; // les poses vont sauter : pas de faux geste d'attaque
        LOG_XR("bouton menu tenu : recentrage");
    } else if (!pressed && menuButtonDown_ && !menuButtonLong_) {
        SendKeys({kKeyEscape});
    }
    menuButtonDown_ = pressed;
}

// Fin du placement du drapeau : réticule rendu à sa source d'avant
void XrControls::EndFlagPlacement()
{
    if (!heldKey_)
        return;
    heldKey_ = 0;
    SetAimSource(flagSavedAim_);
}

void XrControls::UpdateRadial(bool toggle, bool back, const XrVector2f& stick)
{
    const ULONGLONG now = GetTickCount64();

    // Placement du drapeau en cours : le bouton des ordres relâche F1, le jeu donne l'ordre à
    // l'endroit visé
    if (toggle && heldKey_) {
        input::InjectKey(heldKey_, false);
        LOG_XR("tenez cette position : ordre donne");
        EndFlagPlacement();
        return;
    }

    if (toggle) {
        if (radial_.open) {
            CloseRadial("bouton des ordres");
        } else {
            radial_.open = true;
            radialCentered_ = false; // stick déjà poussé (marche) : à recentrer avant de viser
            path_.clear();
            pending_ = false;
            LOG_XR("menu radial des ordres");
        }
    }
    if (!radial_.open)
        return;

    const engine::OrderMenu menu = engine::GetOrderMenu();
    std::vector<std::string> live;
    if (menu.open)
        live.assign(menu.labels, menu.labels + menu.count);
    if (menu.open) {
        std::string log;
        for (size_t i = 0; i < live.size(); ++i)
            log += (i ? " | " : "") + live[i];
        if (log != lastMenuLog_) {
            LOG_XR("menu d'ordres du jeu (niveau %d) : %s", menu.type, log.c_str());
            lastMenuLog_ = log;
        }
    }

    // Réponse du jeu à la dernière sélection, une fois toutes les touches envoyées
    const bool quiet = keyQueue_.empty() && !tapKey_ && now - lastKeyMs_ >= kSettleMs;
    if (pending_ && quiet) {
        const bool isGroup = path_.empty();
        if (menu.open && (isGroup || live != labelsBefore_)) {
            path_.push_back(pendingKey_); // nouveau niveau
            labelCache_[PathKey()] = live;
            pending_ = false;
        } else if (!menu.open && !isGroup) {
            pending_ = false;
            CloseRadial("ordre donne");
            return;
        } else if (now - pendingSince_ > kGiveUpMs) {
            pending_ = false;
            if (isGroup)
                path_.push_back(pendingKey_); // libellés mémorisés s'il y en a
            LOG_XR("menu radial : pas de reponse du jeu a la touche 0x%02X", pendingKey_);
        }
    }
    // Menu du jeu ouvert et à jour : rafraîchit les libellés mémorisés de ce niveau
    if (!pending_ && quiet && menu.open && !path_.empty() && labelCache_.count(PathKey()) &&
        live.size() == labelCache_[PathKey()].size())
        labelCache_[PathKey()] = live;

    // Clic du stick : niveau précédent (au niveau 0 : fermer)
    if (back && !pending_) {
        if (path_.empty()) {
            CloseRadial("retour");
            return;
        }
        path_.pop_back();
        radialArmed_ = false;
        radial_.highlight = -1;
    }

    // Entrées du niveau courant
    int n = 0;
    const std::vector<std::string>* labels = nullptr;
    if (path_.empty()) {
        radial_.groups = true;
        const wchar_t* names[] = {french_ ? L"Toutes les troupes" : L"Everyone", french_ ? L"Infanterie" : L"Infantry",
                                  L"Archers", french_ ? L"Cavalerie" : L"Cavalry"};
        const int keys[] = {kKeyGroupAll, kKeyGroup1, kKeyGroup2, kKeyGroup3};
        for (int i = 0; i < 4; ++i, ++n) {
            radial_.labels[n] = names[i];
            radialKeys_[n] = keys[i];
        }
        radial_.labels[n] = french_ ? L"Carte des ordres" : L"Order map";
        radialKeys_[n++] = kKeyBack;
        if (tabInRadial_) {
            radial_.labels[n] = french_ ? L"Quitter (Tab)" : L"Leave (Tab)";
            radialKeys_[n++] = kKeyTab;
        }
    } else {
        radial_.groups = false;
        auto it = labelCache_.find(PathKey());
        if (it != labelCache_.end())
            labels = &it->second;
        if (labels)
            for (size_t i = 0; i < labels->size() && n < 8; ++i, ++n) {
                radial_.labels[n] = Widen((*labels)[i]);
                radialKeys_[n] = kOrderKeys[i];
            }
    }
    radial_.depth = static_cast<int>(path_.size());
    radial_.waiting = pending_;
    if (n != radial_.count) {
        radial_.highlight = -1;
        radialArmed_ = false;
    }
    radial_.count = n;
    if (pending_ || n == 0)
        return; // en attente du jeu : pas de sélection

    // Stick : viser une entrée, le relâcher pour la valider
    const float mag = std::sqrt(stick.x * stick.x + stick.y * stick.y);
    radialCentered_ = radialCentered_ || mag < kRadialRelease;
    if (!radialCentered_)
        return;
    if (mag > kRadialSelect) {
        constexpr float kTwoPi = 6.2831853f; // angle depuis le haut, sens horaire ; entrée 0 en haut
        float a = std::atan2(stick.x, stick.y);
        if (a < 0)
            a += kTwoPi;
        radial_.highlight = static_cast<int>(std::floor(a / (kTwoPi / n) + 0.5f)) % n;
        radialArmed_ = true;
        return;
    }
    if (mag >= kRadialRelease || !radialArmed_)
        return;
    const int k = radial_.highlight;
    radialArmed_ = false;
    radial_.highlight = -1;
    if (k < 0 || k >= n)
        return;
    const int key = radialKeys_[k];
    LOG_XR("menu radial : niveau %d, entree %d (touche 0x%02X)", radial_.depth, k, key);
    if (key == kKeyBack) {
        SendKeys({kKeyBack});
        ordersOpen_ = true; // la carte s'ouvre : X la refermera depuis l'écran virtuel
        CloseRadial("carte des ordres");
        return;
    }
    if (key == kKeyTab) {
        SendKeys({kKeyTab});
        CloseRadial("Tab");
        return;
    }
    // Menu du jeu ouvert sur ce niveau : la touche seule ; sinon tout le chemin
    const bool inSync = menu.open && labels && live == *labels;
    // « Tenez cette position » (F1 du menu de mouvement, F1 de la racine) : le moteur affiche
    // un drapeau à l'endroit visé tant que F1 est tenu et donne l'ordre au relâchement.
    // F1 reste donc enfoncé, menu fermé, jusqu'au prochain appui sur X.
    if (path_.size() == 2 && path_[1] == kOrderKeys[0] && key == kOrderKeys[0]) {
        if (inSync)
            SendKeys({key | kHoldFlag});
        else
            SendKeys({key | kHoldFlag}, path_);
        CloseRadial("placement du drapeau");
        return;
    }
    if (path_.empty() || inSync)
        SendKeys({key});
    else
        SendKeys({key}, path_);
    pending_ = true;
    pendingKey_ = key;
    pendingSince_ = now;
    labelsBefore_ = labels ? *labels : std::vector<std::string>{};
}

void XrControls::UpdateCombat(XrSession session, XrSpace space, XrTime time, const XrPosef* head)
{
    // Poses des deux mains pour les bras du personnage
    HandPose hands[2];
    const XrSpaceLocationFlags needed = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
    for (int h = 0; h < 2; ++h) {
        XrSpaceLocation l{XR_TYPE_SPACE_LOCATION};
        if (combatHandSpaces_[h] != XR_NULL_HANDLE && XR_SUCCEEDED(xrLocateSpace(combatHandSpaces_[h], space, time, &l)) &&
            (l.locationFlags & needed) == needed)
            hands[h] = {true, l.pose.orientation.x, l.pose.orientation.y, l.pose.orientation.z, l.pose.orientation.w,
                        l.pose.position.x, l.pose.position.y, l.pose.position.z};
        XrSpaceLocation a{XR_TYPE_SPACE_LOCATION};
        if (combatAimSpaces_[h] != XR_NULL_HANDLE && XR_SUCCEEDED(xrLocateSpace(combatAimSpaces_[h], space, time, &a)) &&
            (a.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
            hands[h].aimValid = true;
            hands[h].aqx = a.pose.orientation.x, hands[h].aqy = a.pose.orientation.y;
            hands[h].aqz = a.pose.orientation.z, hands[h].aqw = a.pose.orientation.w;
        }
        // Essais sans casque : la main du script remplace la manette
        input::sim::HandTest sim;
        if (head && input::sim::Hand(h, sim)) {
            const XrQuaternionf aim = SimulatedPose(*head, sim).orientation;
            sim.pitch += input::sim::GripTilt();
            const XrPosef p = SimulatedPose(*head, sim);
            hands[h] = {true, p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w,
                        p.position.x, p.position.y, p.position.z, true, aim.x, aim.y, aim.z, aim.w};
            sim.pitch -= input::sim::GripTilt();
            if (!simLogged_[h]) {
                simLogged_[h] = true;
                LOG_XR("manettes : main %s simulee par le script d'essai (%.0f degres a droite, %.0f vers le haut)",
                       h ? "droite" : "gauche", sim.yaw, sim.pitch);
            }
        }
    }
    PublishHands(hands);

    // Vibrations demandées par le combat (coup porté, paré, reçu) ; toujours consommées
    const float hapticGain = input::ClassicMode() ? 0.0f : config::Get(config::Id::Haptics);
    for (int h = 0; h < 2; ++h) {
        float strength = 0;
        int ms = 0;
        if (!TakeHaptic(h, strength, ms) || hapticGain <= 0)
            continue;
        XrHapticVibration v{XR_TYPE_HAPTIC_VIBRATION};
        v.amplitude = std::clamp(strength * hapticGain, 0.0f, 1.0f);
        v.duration = static_cast<XrDuration>(ms) * 1000000;
        v.frequency = XR_FREQUENCY_UNSPECIFIED;
        XrHapticActionInfo hi{XR_TYPE_HAPTIC_ACTION_INFO};
        hi.action = haptic_;
        hi.subactionPath = hands_[h];
        const XrResult r = xrApplyHapticFeedback(session, &hi, reinterpret_cast<const XrHapticBaseHeader*>(&v));
        if (loggedHaptics_ < 10) {
            ++loggedHaptics_;
            LOG_XR("vibration main %s : force %.2f, %d ms (%d)", h ? "droite" : "gauche", v.amplitude, ms,
                   static_cast<int>(r));
        }
    }

    const ULONGLONG now = GetTickCount64();
    const float dt = lastCombatMs_ ? std::min(0.1f, (now - lastCombatMs_) / 1000.0f) : 0.0f;
    lastCombatMs_ = now;

    // Boutons -> commandes choisies par le joueur. Menu radial ouvert : X (ou le clic gauche des manettes
    // qui n'ont pas de X) y fait « retour » au lieu de sa commande.
    using bindings::Control;
    using bindings::Function;
    const XrVector2f move = GetVector(session, move_);
    const XrVector2f turn = GetVector(session, turn_);
    bool down[bindings::kControls]{};
    ReadButtons(session, down);
    down[static_cast<int>(Control::RightStickUp)] = turn.y > JumpThreshold();
    down[static_cast<int>(Control::RightStickDown)] = turn.y < -JumpThreshold();
    const Control backButton =
        bindings::HasControl(family_, Control::LeftPrimary) ? Control::LeftPrimary : Control::LeftStick;
    const bool radialWasOpen = radial_.open;
    machine_.Capture(radialWasOpen ? backButton : Control::Count);
    machine_.Update(down, map_.press, map_.hold, now);
    UpdateMenuButton(GetBool(session, menuButton_[1]));
    tabInRadial_ = ButtonFor(Function::Tab).empty();
    UpdateRadial(machine_.Tapped(Function::Orders), radialWasOpen && machine_.Pressed(backButton), move);
    ApplyKeys(bindings::Layer::Press);

    // Déplacement : stick gauche -> Z/Q/S/D (W/A/S/D du jeu). Menu radial ouvert : le stick gauche le
    // pilote et le personnage s'arrête.
    const bool walk = !radial_.open;
    input::InjectKey(kKeyW, walk && move.y > kMoveThreshold);
    input::InjectKey(kKeyS, walk && move.y < -kMoveThreshold);
    input::InjectKey(kKeyD, walk && move.x > kMoveThreshold);
    input::InjectKey(kKeyA, walk && move.x < -kMoveThreshold);

    // Rotation du corps : stick droit horizontal. La visée (caméra du jeu) suit la main
    // droite et est asservie par le rendu (camera_hook) ; le stick tourne la vue.
    if (config::GetInt(config::Id::TurnMode) == 1) {
        // Par crans : un cran par poussée franche, stick à relâcher avant le suivant
        if (!snapLatched_ && std::fabs(turn.x) > kSnapPush) {
            const float step = config::Get(config::Id::SnapAngle) * 3.14159265f / 180.0f;
            AddTurn(turn.x > 0 ? -step : step); // stick à droite = tourner à droite
            snapLatched_ = true;
        } else if (snapLatched_ && std::fabs(turn.x) < kSnapRelease) {
            snapLatched_ = false;
        }
    } else if (std::fabs(turn.x) > TurnDeadzone()) {
        const float sign = turn.x > 0 ? 1.0f : -1.0f;
        const float amount = (std::fabs(turn.x) - TurnDeadzone()) / (1 - TurnDeadzone());
        AddTurn(-sign * amount * TurnRate() * dt); // stick à droite = tourner à droite
    }

    // Arc : gâchette droite tenue = bander et viser (axe des deux mains, précision selon leur
    // écart : combat_hook), relâchée = tir. Sinon, attaque au geste.
    const bool bow = IsBowMode();
    // « Attaquer » (poignée droite) ; « bander, viser, prise à deux mains » (gâchette droite). Avec l'arc, les
    // deux font de même.
    const bool attackButton = machine_.Held(Function::Attack);
    triggerHeld_ = machine_.Held(Function::MainHand);
    if (triggerHeld_ != triggerLogged_ || attackButton != gripLogged_) {
        LOG_XR("main droite : gachette %s, poignee %s", triggerHeld_ ? "tenue" : "relachee",
               attackButton ? "tenue" : "relachee");
        triggerLogged_ = triggerHeld_;
        gripLogged_ = attackButton;
    }
    const bool useTrigger = triggerHeld_ || (bow && attackButton);
    bool swingHeld = false;
    // Mode classique (souris et clavier) : ni geste, ni arc VR, ni prise à deux mains ; les coups
    // sont ceux de la vraie souris
    const bool classic = input::ClassicMode();
    if (classic) {
        drawing_ = false;
        if (swing_ != Swing::Idle) {
            swing_ = Swing::Idle;
            SetSwingBusy(false);
        }
        SetBladeSpeed(0);
    } else if (bow) {
        SetBladeSpeed(0);
        if (swing_ != Swing::Idle) {
            swing_ = Swing::Idle;
            SetSwingBusy(false);
        }
        if (!drawing_ && useTrigger && !useTriggerDown_) {
            drawing_ = true;
            LOG_XR("arc : corde tiree");
        } else if (drawing_ && !useTrigger) {
            drawing_ = false;
            LOG_XR("arc : tir");
        }
    } else if (IsTriggerAttackMode() || !config::GetBool(config::Id::Gestures)) {
        // Arbalète, arme à feu, arme de jet : pas de geste (évite les tirs accidentels) ;
        // gâchette ou poignée droite tenue = viser, relâchée = tirer / lancer
        drawing_ = false;
        swing_ = Swing::Idle;
        SetSwingBusy(false);
        SetBladeSpeed(0);
    } else {
        drawing_ = false;
        swingHeld = UpdateSwing(space, time, head);
        SetSwingBusy(swing_ == Swing::Measuring || swing_ == Swing::Aiming || swing_ == Swing::Held ||
                     swing_ == Swing::Releasing);
    }
    useTriggerDown_ = useTrigger;
    // Armes de mêlée : gâchette droite tenue = arme tenue à deux mains (axe des deux mains)
    const bool triggerWeapon = IsTriggerAttackMode();
    const bool twoHand = !classic && !bow && !triggerWeapon && triggerHeld_;
    if (twoHand != IsTwoHandGrip())
        LOG_XR("gachette droite : prise a deux mains %s", twoHand ? "oui" : "non");
    SetTwoHandGrip(twoHand);
    SetDrawing(drawing_);
    // Passage à une arme de jet ou de tir pendant que la gâchette tient l'arme à deux mains : il faut
    // l'avoir relâchée avant, sinon la relâcher lançait la hache ou tirait le carreau
    if (!triggerWeapon)
        throwReady_ = false;
    else if (!attackButton && !triggerHeld_)
        throwReady_ = true;
    const bool throwHeld = triggerWeapon && throwReady_ && (attackButton || triggerHeld_);
    const bool attack = swingHeld || drawing_ || throwHeld || (!bow && !triggerWeapon && attackButton);
    const bool block = machine_.Held(Function::Block);
    input::InjectMouseButton(0, attack);
    input::InjectMouseButton(1, block);

    // Arme et bouclier : « suivant » du jeu, un cran de molette vers le haut ou le bas
    if (machine_.Tapped(Function::NextWeapon)) {
        QueueWheel(1);
        LOG_XR("changer d'arme (molette)");
    }
    if (machine_.Tapped(Function::Shield)) {
        QueueWheel(-1);
        LOG_XR("bouclier (molette vers le bas)");
    }
    if (machine_.Tapped(Function::OrderMap)) {
        SendKeys({kKeyBack});
        ordersOpen_ = true;
        LOG_XR("carte des ordres");
    }
    // Source du réticule : regard -> main gauche -> main droite
    if (machine_.Tapped(Function::AimSource)) {
        static const char* const kAimNames[] = {"regard", "main gauche", "main droite"};
        LOG_XR("reticule : %s", kAimNames[static_cast<int>(CycleAimSource())]);
    }
    // Vue 1re personne par défaut : le jeu commence la mission en 3e personne
    if (TakeFirstPersonViewRequest()) {
        SendKeys({kKeyR});
        LOG_XR("vue 1re personne par defaut (touche R)");
    }
    if (!wheelQueue_.empty() && now - lastWheelMs_ >= kWheelGapMs) {
        input::InjectMouseWheel(wheelQueue_.front());
        wheelQueue_.pop_front();
        lastWheelMs_ = now;
    }

    // Une commande des manettes (bouton, gâchette, stick) : retour aux commandes VR
    if (machine_.Any() || std::fabs(move.x) > kMoveThreshold || std::fabs(move.y) > kMoveThreshold ||
        std::fabs(turn.x) > 0.5f || std::fabs(turn.y) > 0.5f) {
        input::NoteControllerActivity();
        // Une autre fenêtre a pris le premier plan : DirectInput ne donne plus rien au jeu, même pas
        // Échap. Les menus la remettent devant au clic ; en combat, à la première commande.
        // Refus de Windows : essais de plus en plus espacés (chacun simule un appui sur Alt).
        if (now - lastFrontMs_ >= frontRetryMs_) {
            lastFrontMs_ = now;
            if (render::GameInFront()) {
                frontRetryMs_ = kFrontRetryMs;
            } else {
                LOG_XR("le jeu n'est plus au premier plan : remis devant");
                frontRetryMs_ = render::BringGameToFront() ? kFrontRetryMs : std::min(frontRetryMs_ * 2, kFrontRetryMaxMs);
            }
        }
    }

    if (!loggedCombat_ && (attack || block || std::fabs(move.x) > kMoveThreshold || std::fabs(move.y) > kMoveThreshold)) {
        LOG_XR("premiere commande de combat (attaque %d, blocage %d, deplacement %.1f %.1f)", attack, block, move.x,
               move.y);
        loggedCombat_ = true;
    }
}

} // namespace xr
