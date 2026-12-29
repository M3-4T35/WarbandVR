#include "render/game_window.h"
#include "util/log.h"

#include <algorithm>
#include <atomic>

namespace render {
namespace {

std::atomic<HWND> g_window{nullptr};
WNDPROC g_originalProc = nullptr;
std::atomic<LONG> g_maxWidth{0}; // taille de fenêtre maximale autorisée (0 = défaut Windows)
std::atomic<LONG> g_maxHeight{0};
// Fenêtre d'avant la VR, rendue au jeu à sa fermeture
RECT g_savedRect{};
bool g_savedMaximized = false;
std::atomic<bool> g_haveSavedRect{false};

// Sous-classement : par défaut Windows limite une fenêtre à la taille de l'écran
LRESULT CALLBACK SubclassProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    // Fermeture : le jeu enregistre la taille de sa fenêtre dans rgl_config.ini en traitant WM_CLOSE. On
    // lui rend celle d'avant la VR, sinon il s'ouvre ensuite sans VR dans une fenêtre démesurée.
    if (msg == WM_CLOSE && g_haveSavedRect) {
        g_haveSavedRect = false;
        LOG_RENDER("fermeture du jeu : fenetre d'avant la VR remise");
        if (g_savedMaximized)
            ShowWindow(hwnd, SW_MAXIMIZE);
        else
            SetWindowPos(hwnd, nullptr, g_savedRect.left, g_savedRect.top, g_savedRect.right - g_savedRect.left,
                         g_savedRect.bottom - g_savedRect.top, SWP_NOZORDER | SWP_NOACTIVATE);
        CallWindowProcW(g_originalProc, hwnd, WM_ENTERSIZEMOVE, 0, 0);
        CallWindowProcW(g_originalProc, hwnd, WM_EXITSIZEMOVE, 0, 0);
    }
    const LRESULT result = CallWindowProcW(g_originalProc, hwnd, msg, wp, lp);
    if (msg == WM_GETMINMAXINFO && g_maxWidth > 0) {
        auto* info = reinterpret_cast<MINMAXINFO*>(lp);
        info->ptMaxTrackSize.x = std::max<LONG>(info->ptMaxTrackSize.x, g_maxWidth);
        info->ptMaxTrackSize.y = std::max<LONG>(info->ptMaxTrackSize.y, g_maxHeight);
        info->ptMaxSize.x = std::max<LONG>(info->ptMaxSize.x, g_maxWidth);
        info->ptMaxSize.y = std::max<LONG>(info->ptMaxSize.y, g_maxHeight);
    }
    return result;
}

} // namespace

void SetGameWindow(HWND window)
{
    if (window)
        g_window = window;
}

HWND GameWindow()
{
    return g_window;
}

bool ResizeGameWindow(UINT clientWidth, UINT clientHeight)
{
    HWND hwnd = g_window;
    if (!hwnd || !IsWindow(hwnd))
        return false;
    RECT client{};
    GetClientRect(hwnd, &client);
    if (static_cast<UINT>(client.right) == clientWidth && static_cast<UINT>(client.bottom) == clientHeight)
        return true;
    if (!g_haveSavedRect) {
        g_savedMaximized = IsZoomed(hwnd);
        GetWindowRect(hwnd, &g_savedRect);
        g_haveSavedRect = true;
    }
    if (IsZoomed(hwnd)) {
        // Le jeu rouvre maximisée une fenêtre qui l'était : sans cela, chaque œil restait à la taille de
        // l'écran, étirée dans le casque
        LOG_RENDER("fenetre du jeu maximisee : retablie pour prendre la taille du casque");
        ShowWindow(hwnd, SW_RESTORE);
    }

    const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE));
    const DWORD exStyle = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE));
    RECT r{0, 0, static_cast<LONG>(clientWidth), static_cast<LONG>(clientHeight)};
    AdjustWindowRectEx(&r, style, GetMenu(hwnd) != nullptr, exStyle);
    const LONG w = r.right - r.left, h = r.bottom - r.top;

    g_maxWidth = w;
    g_maxHeight = h;
    if (!g_originalProc) {
        g_originalProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&SubclassProc)));
    }
    LOG_RENDER("fenetre du jeu : %ldx%ld -> zone cliente %ux%u", client.right, client.bottom, clientWidth,
               clientHeight);
    SetWindowPos(hwnd, nullptr, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    GetClientRect(hwnd, &client);
    LOG_RENDER("fenetre du jeu redimensionnee : zone cliente %ldx%ld", client.right, client.bottom);

    // Le jeu (framework DirectX CD3DApplication) ignore un WM_SIZE fenêtré et n'adapte son
    // rendu qu'à la fin d'un redimensionnement à la souris (WM_EXITSIZEMOVE) : on le simule.
    // Messages postés : le thread XR n'attend pas le Reset du device.
    PostMessageW(hwnd, WM_ENTERSIZEMOVE, 0, 0);
    PostMessageW(hwnd, WM_EXITSIZEMOVE, 0, 0);
    return true;
}

bool GameInFront()
{
    HWND hwnd = g_window;
    return !hwnd || !IsWindow(hwnd) || GetForegroundWindow() == GetAncestor(hwnd, GA_ROOT);
}

bool BringGameToFront()
{
    HWND hwnd = g_window;
    if (!hwnd || !IsWindow(hwnd))
        return false;
    hwnd = GetAncestor(hwnd, GA_ROOT); // le premier plan concerne la fenêtre racine
    if (GetForegroundWindow() == hwnd)
        return true;
    // Windows refuse le premier plan à un processus qui n'a pas reçu la dernière entrée :
    // un appui simulé sur Alt lève ce verrou. Relâché après la demande : un appui complet avant ouvrait
    // le menu de l'autre fenêtre, et Windows refusait.
    INPUT alt[2]{};
    alt[0].type = alt[1].type = INPUT_KEYBOARD;
    alt[0].ki.wVk = alt[1].ki.wVk = VK_MENU;
    alt[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(1, &alt[0], sizeof(INPUT));
    SetForegroundWindow(hwnd);
    SendInput(1, &alt[1], sizeof(INPUT));
    const bool ok = GetForegroundWindow() == hwnd;
    LOG_RENDER("mise au premier plan du jeu : %s", ok ? "ok" : "refusee par Windows");
    return ok;
}

namespace {
std::atomic<ULONGLONG> g_confineRequestMs{0};
bool g_confined = false;
ULONGLONG g_lastConfineMs = 0;
RECT g_confineRect{};
} // namespace

void RequestCursorConfine()
{
    g_confineRequestMs = GetTickCount64();
}

void MaintainCursorConfine(bool enabled, bool always)
{
    const ULONGLONG now = GetTickCount64();
    if (now - g_lastConfineMs < 200)
        return;
    g_lastConfineMs = now;
    HWND hwnd = g_window;
    RECT rect{};
    bool want = enabled && hwnd && IsWindow(hwnd) && (always || now - g_confineRequestMs < 500) &&
                GetForegroundWindow() == GetAncestor(hwnd, GA_ROOT);
    if (want) {
        // Zone cliente en coordonnées écran ∩ zone de travail de l'écran (sans la barre des tâches,
        // toujours au premier plan : un clic dessus faisait perdre le focus au jeu), réduite à
        // son centre (le jeu recentre le curseur, seul le mouvement relatif compte)
        RECT client{};
        GetClientRect(hwnd, &client);
        POINT tl{client.left, client.top}, br{client.right, client.bottom};
        ClientToScreen(hwnd, &tl);
        ClientToScreen(hwnd, &br);
        const RECT clientScreen{tl.x, tl.y, br.x, br.y};
        MONITORINFO mi{sizeof(mi)};
        want = GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi) &&
               IntersectRect(&rect, &clientScreen, &mi.rcWork) && rect.right - rect.left > 64 &&
               rect.bottom - rect.top > 64;
        if (want) {
            const LONG cx = (rect.left + rect.right) / 2, cy = (rect.top + rect.bottom) / 2;
            const LONG hw = std::min<LONG>(100, (rect.right - rect.left) / 4);
            const LONG hh = std::min<LONG>(100, (rect.bottom - rect.top) / 4);
            rect = {cx - hw, cy - hh, cx + hw, cy + hh};
        }
    }
    if (want) {
        RECT current{};
        GetClipCursor(&current);
        if (!g_confined || !EqualRect(&current, &rect)) {
            ClipCursor(&rect); // Windows le lève à chaque changement de focus : reposé ici
            if (!g_confined || !EqualRect(&g_confineRect, &rect))
                LOG_RENDER("curseur confine a la fenetre du jeu (%ld,%ld)-(%ld,%ld)", rect.left, rect.top,
                           rect.right, rect.bottom);
            g_confineRect = rect;
            g_confined = true;
        }
    } else if (g_confined) {
        ReleaseCursorConfine();
    }
}

void ReleaseCursorConfine()
{
    if (!g_confined)
        return;
    ClipCursor(nullptr);
    g_confined = false;
    LOG_RENDER("curseur libere");
}

void RestoreGameWindow()
{
    HWND hwnd = g_window;
    if (g_originalProc && hwnd && IsWindow(hwnd))
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_originalProc));
    g_originalProc = nullptr;
}

} // namespace render
