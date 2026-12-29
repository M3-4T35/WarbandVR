// WarbandVR - vr_view : ce que le casque affiche vraiment, sans casque.
// Outil autonome (cible vr_view du CMake) pour les essais sur casque simulé (SteamVR, pilote null) :
// lit l'image envoyée à l'écran du casque (fenêtre « Headset Window » du compositeur : tous les calques,
// APRÈS la reprojection vers la pose réelle de la tête, sans distorsion avec ce pilote), au lieu de
// l'image rendue par le jeu (debug_capture). La texture miroir d'OpenVR ne convient pas : elle est
// prise avant la reprojection.
////   vr_view capture <log de la DLL> <dossier> <durée max en s>
//       attend les lignes « vue <nom> ... » du script d'entrées (commande view) et enregistre à chacune
//       vue_<nom>_gauche.png et vue_<nom>_droite.png ; champ de vue du casque dans vues.txt.
//   vr_view check <log de la DLL> <dossier>
//       pour chaque vue, d'après la pose de tête imposée par le script (commande head) :
//       - roulis affiché : la dernière vue « ref... » est reprojetée à la pose de la vue, avec un roulis en
//         plus de -90 à 90 degrés ; le meilleur donne l'erreur (0 = le monde reste droit quand la
//         tête se penche) ;
//       - écart vertical entre les yeux (doit rester proche de 0 : un écart vertical fatigue les yeux et
//         empêche la fusion).
//
//   vr_view marks <attente max en s> <mesure en s>
//       numéro de paire dessiné par la DLL dans chaque œil (WARBANDVR_TEST_MARKS), relu en continu dans l'image
//       affichée : les deux yeux doivent toujours montrer la même paire, et avancer au même rythme.
//   vr_view jitter <log de la DLL> <attente max en s> <mesure en s>
//       après la commande sweep du script (tête simulée qui balaie) : écart entre les yeux constant ?
//
// Code de sortie : 0 = bon, 1 = erreur, 2 = vue fausse (roulis ou écart vertical) en mode de roulis « jeu ».
// Les deux modes « compositeur » sont mesurés et signalés, sans faire échouer l'essai : ils sont faux par
// construction (mesures du 2026-12-22 : erreur égale au roulis de la tête, ou écart vertical entre les yeux).
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")

using Microsoft::WRL::ComPtr;

namespace {

constexpr float kDeg = 3.14159265f / 180.0f;
constexpr double kMaxRoll = 1.5;       // degrés : erreur de roulis tolérée (pas de la recherche : 0,5)
constexpr double kMaxVertical = 0.25;  // degrés : écart vertical médian toléré entre les yeux
constexpr double kMinNcc = 0.5;        // ressemblance minimale à la référence pour conclure

// --- OpenVR (interface C, chargée depuis SteamVR : pas de dépendance à la compilation) --------------
// Numéro de la fonction dans la table IVRSystem_026 (openvr_capi.h de Valve ; SteamVR garde les
// anciennes versions des interfaces).
constexpr int kGetProjectionRaw = 2;
constexpr int kApplicationBackground = 3;
using InitInternal = intptr_t(__cdecl*)(int* error, int type);
using GetInterface = intptr_t(__cdecl*)(const char* version, int* error);
using Shutdown = void(__cdecl*)();
using ProjectionRaw = void(__stdcall*)(int eye, float* l, float* r, float* t, float* b);

// Dossier de SteamVR : premier « runtime » de %LOCALAPPDATA%\openvr\openvrpaths.vrpath
std::wstring SteamVrDir()
{
    wchar_t base[MAX_PATH]{};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, base)))
        return {};
    FILE* f = nullptr;
    if (_wfopen_s(&f, (std::wstring(base) + L"\\openvr\\openvrpaths.vrpath").c_str(), L"rb") || !f)
        return {};
    std::string text;
    char buf[1024];
    for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;)
        text.append(buf, n);
    fclose(f);
    size_t p = text.find("\"runtime\"");
    p = p == std::string::npos ? p : text.find('[', p);
    p = p == std::string::npos ? p : text.find('"', p);
    if (p == std::string::npos)
        return {};
    std::string dir;
    for (++p; p < text.size() && text[p] != '"'; ++p) {
        if (text[p] == '\\' && p + 1 < text.size())
            ++p;
        dir += text[p];
    }
    std::wstring wide(MultiByteToWideChar(CP_UTF8, 0, dir.c_str(), -1, nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, dir.c_str(), -1, wide.data(), int(wide.size()));
    wide.resize(wide.empty() ? 0 : wide.size() - 1);
    return wide;
}

// --- Images ----------------------------------------------------------------------------------------
bool SavePng(IWICImagingFactory* wic, const std::wstring& path, UINT w, UINT h, std::vector<BYTE>& bgra)
{
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    return SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
           SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
           SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
           SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) &&
           SUCCEEDED(frame->SetSize(w, h)) && SUCCEEDED(frame->SetPixelFormat(&format)) &&
           SUCCEEDED(frame->WritePixels(h, w * 4, UINT(bgra.size()), bgra.data())) && SUCCEEDED(frame->Commit()) &&
           SUCCEEDED(encoder->Commit());
}

struct Image {
    int w = 0, h = 0;
    std::vector<float> px; // luminance
    float At(int x, int y) const { return px[size_t(y) * w + x]; }
    // Bilinéaire ; false hors de l'image
    bool Sample(float x, float y, float& out) const
    {
        const int ix = int(std::floor(x)), iy = int(std::floor(y));
        if (ix < 0 || iy < 0 || ix + 1 >= w || iy + 1 >= h)
            return false;
        const float fx = x - ix, fy = y - iy;
        out = (1 - fy) * ((1 - fx) * At(ix, iy) + fx * At(ix + 1, iy)) +
              fy * ((1 - fx) * At(ix, iy + 1) + fx * At(ix + 1, iy + 1));
        return true;
    }
};

bool Load(IWICImagingFactory* wic, const std::wstring& path, Image& img)
{
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> bgra;
    UINT w = 0, h = 0;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                              &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(wic->CreateFormatConverter(&bgra)) ||
        FAILED(bgra->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                WICBitmapPaletteTypeCustom)) ||
        FAILED(bgra->GetSize(&w, &h)))
        return false;
    std::vector<BYTE> buf(size_t(w) * h * 4);
    if (FAILED(bgra->CopyPixels(nullptr, w * 4, UINT(buf.size()), buf.data())))
        return false;
    img.w = int(w), img.h = int(h);
    img.px.resize(size_t(w) * h);
    for (size_t i = 0; i < img.px.size(); ++i)
        img.px[i] = 0.114f * buf[4 * i] + 0.587f * buf[4 * i + 1] + 0.299f * buf[4 * i + 2];
    return true;
}

Image Reduce(const Image& s, int k)
{
    Image d{s.w / k, s.h / k, {}};
    d.px.resize(size_t(d.w) * d.h);
    for (int y = 0; y < d.h; ++y)
        for (int x = 0; x < d.w; ++x) {
            float sum = 0;
            for (int j = 0; j < k; ++j)
                for (int i = 0; i < k; ++i)
                    sum += s.At(x * k + i, y * k + j);
            d.px[size_t(y) * d.w + x] = sum / (k * k);
        }
    return d;
}

// --- Vues du script --------------------------------------------------------------------------------
struct View {
    std::string name;
    float roll = 0, pitch = 0, yaw = 0, cant = 0;
    int mode = 0;
};

bool ReadText(const std::wstring& path, std::string& text)
{
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return false;
    text.clear();
    char buf[8192];
    for (DWORD n = 0; ReadFile(f, buf, sizeof(buf), &n, nullptr) && n;)
        text.append(buf, n);
    CloseHandle(f);
    return true;
}

// Lignes complètes « [test] vue <nom> tete <roulis> <tangage> <cap> ecrans <angle> roulis <mode> »
std::vector<View> ParseViews(const std::string& text, bool* ended = nullptr)
{
    std::vector<View> views;
    for (size_t a = 0, b; (b = text.find('\n', a)) != std::string::npos; a = b + 1) {
        const std::string line = text.substr(a, b - a);
        const size_t tag = line.find("[test]");
        if (tag == std::string::npos)
            continue;
        if (ended && line.find("script d'entrees termine") != std::string::npos)
            *ended = true;
        View v;
        char name[64]{};
        if (sscanf_s(line.c_str() + tag + 6, " vue %63s tete %f %f %f ecrans %f roulis %d", name, 64u, &v.roll, &v.pitch,
                     &v.yaw, &v.cant, &v.mode) == 6) {
            v.name = name;
            views.push_back(v);
        }
    }
    return views;
}

std::wstring Wide(const std::string& s) { return {s.begin(), s.end()}; } // noms ASCII

// --- Capture ---------------------------------------------------------------------------------------
// Copie de la fenêtre du casque simulé, même recouverte par le jeu ; moitié gauche = œil gauche
bool SaveHeadset(IWICImagingFactory* wic, const std::wstring& base)
{
    const HWND window = FindWindowW(L"Headset Window", nullptr);
    RECT rc{};
    if (!window || !GetClientRect(window, &rc) || rc.right < 200 || rc.bottom < 100) {
        printf("erreur : fenetre du casque simule introuvable\n");
        return false;
    }
    const int w = rc.right, h = rc.bottom, half = w / 2;
    const HDC screen = GetDC(nullptr), dc = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    void* bits = nullptr;
    const HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool ok = false;
    if (bmp && bits) {
        const HGDIOBJ old = SelectObject(dc, bmp);
        ok = PrintWindow(window, dc, PW_CLIENTONLY | 2 /* PW_RENDERFULLCONTENT */) != 0;
        GdiFlush();
        for (int eye = 0; ok && eye < 2; ++eye) {
            std::vector<BYTE> px(size_t(half) * h * 4);
            bool lit = false;
            for (int y = 0; y < h; ++y) {
                BYTE* out = &px[size_t(y) * half * 4];
                memcpy(out, static_cast<const BYTE*>(bits) + (size_t(y) * w + size_t(eye) * half) * 4, size_t(half) * 4);
                for (int x = 0; x < half; ++x) {
                    lit |= out[4 * x + 1] > 30;
                    out[4 * x + 3] = 255;
                }
            }
            if (!lit)
                printf("erreur : image du casque noire (oeil %d)\n", eye);
            ok = lit && SavePng(wic, base + (eye ? L"_droite.png" : L"_gauche.png"), UINT(half), UINT(h), px);
        }
        SelectObject(dc, old);
    }
    if (bmp)
        DeleteObject(bmp);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return ok;
}
// Numéro de paire (modulo 256) lu dans une moitié de la fenêtre ; -1 si illisible
int ReadMark(const BYTE* bits, int w, int h, int eye)
{
    const int half = w / 2;
    int value = 0;
    for (int bit = 0; bit < 8; ++bit) {
        int v[2]{};
        for (int row = 0; row < 2; ++row) {
            const int x = eye * half + int(half * (0.325 + 0.05 * bit)), y = int(h * 0.75 * (0.48 + 0.04 * row)); // image : trois quarts de la fenêtre
            v[row] = bits[(size_t(y) * w + x) * 4 + 1];
        }
        if (std::abs(v[0] - v[1]) < 100)
            return -1;
        value |= (v[0] > v[1]) << bit;
    }
    return value;
}

int Marks(IWICImagingFactory* wic, int waitSeconds, int seconds)
{
    const ULONGLONG limit = GetTickCount64() + ULONGLONG(waitSeconds) * 1000;
    HWND window = nullptr;
    HDC dc = nullptr;
    HBITMAP bmp = nullptr;
    void* bits = nullptr;
    int w = 0, h = 0;
    ULONGLONG start = 0;
    int samples = 0, unread = 0, differ = 0, last[2] = {-1, -1}, changes[2]{}, back[2]{}, longest[2]{};
    int gaps[9]{}; // écart droite - gauche, de -4 à +4
    ULONGLONG since[2]{}, savedAt = 0;
    int saved = 0;
    while (GetTickCount64() < limit && (!start || GetTickCount64() - start < ULONGLONG(seconds) * 1000)) {
        if (!window || !IsWindow(window)) {
            window = FindWindowW(L"Headset Window", nullptr);
            RECT rc{};
            if (!window || !GetClientRect(window, &rc) || rc.right < 200) {
                window = nullptr;
                Sleep(500);
                continue;
            }
            w = rc.right, h = rc.bottom;
            const HDC screen = GetDC(nullptr);
            dc = CreateCompatibleDC(screen);
            ReleaseDC(nullptr, screen);
            BITMAPINFO bi{};
            bi.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
            bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
            SelectObject(dc, bmp);
        }
        PrintWindow(window, dc, PW_CLIENTONLY | 2 /* PW_RENDERFULLCONTENT */);
        GdiFlush();
        const int m[2] = {ReadMark(static_cast<BYTE*>(bits), w, h, 0), ReadMark(static_cast<BYTE*>(bits), w, h, 1)};
        const ULONGLONG now = GetTickCount64();
        if (m[0] < 0 || m[1] < 0) {
            // Rien de lisible : ce que montre le casque, toutes les 10 s, pour comprendre
            if (!start && now - savedAt > 10000) {
                savedAt = now;
                std::vector<BYTE> px(static_cast<BYTE*>(bits), static_cast<BYTE*>(bits) + size_t(w) * h * 4);
                for (size_t i = 3; i < px.size(); i += 4)
                    px[i] = 255;
                SavePng(wic, L"build\\smoke\\marques_" + std::to_wstring(saved++) + L".png", UINT(w), UINT(h), px);
            }
            unread += start != 0;
            Sleep(start ? 1 : 200);
            continue;
        }
        if (!start)
            start = now, since[0] = since[1] = now;
        ++samples;
        const int gap = static_cast<signed char>(m[1] - m[0]);
        differ += gap != 0;
        ++gaps[std::clamp(gap, -4, 4) + 4];
        for (int e = 0; e < 2; ++e)
            if (m[e] != last[e]) {
                changes[e] += last[e] >= 0;
                back[e] += last[e] >= 0 && static_cast<signed char>(m[e] - last[e]) < 0;
                longest[e] = std::max(longest[e], int(now - since[e]));
                since[e] = now;
                last[e] = m[e];
            }
        Sleep(1);
    }
    if (!samples) {
        printf("marques : aucune lue (fenetre %dx%d)\n", w, h);
        return 1;
    }
    printf("marques : %d lectures en %d s (%d illisibles), yeux de paires differentes : %d\n", samples, seconds, unread, differ);
    printf("  changements : gauche %d, droite %d ; retours en arriere : %d, %d ; plus longue image : %d, %d ms\n",
           changes[0], changes[1], back[0], back[1], longest[0], longest[1]);
    printf("  ecart droite - gauche (-4..+4) :");
    for (int g : gaps)
        printf(" %d", g);
    printf("\n");
    return differ || back[0] || back[1] ? 2 : 0;
}

// Décalage horizontal (pixels, fraction comprise) de b par rapport à a, bande haute de l'image
float Shift(const Image& a, const Image& b, float& cost)
{
    constexpr int kMax = 24;
    float err[2 * kMax + 1]{};
    int best = 0;
    for (int d = -kMax; d <= kMax; ++d) {
        double sum = 0;
        int n = 0;
        for (int y = a.h / 10; y < a.h * 45 / 100; y += 2)
            for (int x = a.w / 4; x < a.w * 3 / 4; ++x, ++n)
                sum += std::fabs(a.At(x, y) - b.At(x + d, y));
        err[d + kMax] = float(sum / n);
        if (err[d + kMax] < err[best])
            best = d + kMax;
    }
    cost = err[best];
    if (best == 0 || best == 2 * kMax)
        return float(best - kMax);
    const float l = err[best - 1], r = err[best + 1], den = l + r - 2 * err[best];
    return best - kMax + (den > 0 ? 0.5f * (l - r) / den : 0);
}

// Tête simulée qui balaie, joueur immobile : l'écart entre les deux yeux (lointain) doit rester constant.
// Un œil dont l'image retarde, ou est déclarée avec une autre pose, s'écarte dans le sens du mouvement.
int Jitter(const std::wstring& log, int waitSeconds, int seconds)
{
    const ULONGLONG limit = GetTickCount64() + ULONGLONG(waitSeconds) * 1000;
    std::string text;
    while (GetTickCount64() < limit && !(ReadText(log, text) && text.find("[test]   sweep") != std::string::npos))
        Sleep(300);
    Sleep(1000);
    const HWND window = FindWindowW(L"Headset Window", nullptr);
    RECT rc{};
    if (!window || !GetClientRect(window, &rc) || rc.right < 200) {
        printf("tremblement : fenetre du casque introuvable\n");
        return 1;
    }
    const int w = rc.right, h = rc.bottom, half = w / 2, ih = h * 3 / 4;
    const HDC screen = GetDC(nullptr), dc = CreateCompatibleDC(screen);
    ReleaseDC(nullptr, screen);
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    void* bits = nullptr;
    const HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    SelectObject(dc, bmp);
    std::vector<float> offset, moveL, moveR;
    Image previous[2];
    const ULONGLONG start = GetTickCount64();
    while (GetTickCount64() - start < ULONGLONG(seconds) * 1000) {
        PrintWindow(window, dc, PW_CLIENTONLY | 2 /* PW_RENDERFULLCONTENT */);
        GdiFlush();
        Image eye[2];
        for (int e = 0; e < 2; ++e) {
            eye[e] = {half, ih, std::vector<float>(size_t(half) * ih)};
            for (int y = 0; y < ih; ++y)
                for (int x = 0; x < half; ++x)
                    eye[e].px[size_t(y) * half + x] = static_cast<BYTE*>(bits)[(size_t(y) * w + e * half + x) * 4 + 1];
        }
        float cost = 0;
        if (!previous[0].w || Shift(previous[0], eye[0], cost) != 0 || cost > 0.01f) {
            if (previous[0].w) {
                moveL.push_back(Shift(previous[0], eye[0], cost));
                moveR.push_back(Shift(previous[1], eye[1], cost));
                offset.push_back(Shift(eye[0], eye[1], cost));
            }
            previous[0] = std::move(eye[0]), previous[1] = std::move(eye[1]);
        }
    }
    DeleteObject(bmp);
    DeleteDC(dc);
    if (offset.size() < 30) {
        printf("tremblement : %zu images seulement\n", offset.size());
        return 1;
    }
    std::vector<float> sorted = offset;
    std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
    const float median = sorted[sorted.size() / 2];
    int off = 0;
    float worst = 0, speed = 0;
    double corr = 0, mm = 0;
    for (size_t i = 0; i < offset.size(); ++i) {
        const float d = offset[i] - median;
        off += std::fabs(d) > 1;
        worst = std::max(worst, std::fabs(d));
        speed = std::max(speed, std::fabs(moveL[i]));
        corr += d * moveL[i], mm += moveL[i] * moveL[i];
    }
    printf("tremblement : %zu images, mouvement jusqu'a %.1f px par image, ecart entre les yeux %.2f px (median)\n",
           offset.size(), speed, median);
    printf("  ecart variable de plus d'un pixel : %d images (pire %.1f px) ; retard de l'oeil droit : %.2f image\n", off,
           worst, mm > 0 ? -corr / mm : 0.0);
    for (size_t i = 0; i < std::min<size_t>(offset.size(), 40); ++i)
        printf("%s%.1f/%.1f/%.1f", i ? " " : "  gauche/droite/ecart : ", moveL[i], moveR[i], offset[i]);
    printf("\n");
    return off > int(offset.size() / 50) ? 2 : 0;
}

int Capture(IWICImagingFactory* wic, const std::wstring& log, const std::wstring& dir, int seconds)
{
    const std::wstring steamvr = SteamVrDir();
    const HMODULE dll = LoadLibraryW((steamvr + L"\\bin\\win64\\openvr_api.dll").c_str());
    if (!dll) {
        printf("erreur : openvr_api.dll introuvable dans SteamVR\n");
        return 1;
    }
    const auto init = reinterpret_cast<InitInternal>(GetProcAddress(dll, "VR_InitInternal"));
    const auto get = reinterpret_cast<GetInterface>(GetProcAddress(dll, "VR_GetGenericInterface"));
    const auto shutdown = reinterpret_cast<Shutdown>(GetProcAddress(dll, "VR_ShutdownInternal"));
    int error = 0;
    if (!init || !get || !shutdown || (init(&error, kApplicationBackground), error)) {
        printf("erreur : SteamVR ne tourne pas (VR_InitInternal -> %d)\n", error);
        return 1;
    }
    void** system = reinterpret_cast<void**>(get("FnTable:IVRSystem_026", &error));
    if (!system || error) {
        printf("erreur : interface OpenVR indisponible (%d)\n", error);
        shutdown();
        return 1;
    }    CreateDirectoryW(dir.c_str(), nullptr);
    FILE* f = nullptr;
    if (!_wfopen_s(&f, (dir + L"\\vues.txt").c_str(), L"w") && f) {
        for (int eye = 0; eye < 2; ++eye) {
            float l = 0, r = 0, t = 0, b = 0;
            reinterpret_cast<ProjectionRaw>(system[kGetProjectionRaw])(eye, &l, &r, &t, &b);
            fprintf(f, "%f %f %f %f\n", l, r, t, b); // tangentes ; haut et bas dans l'ordre d'OpenVR (y vers le bas)
        }
        fclose(f);
    }
    size_t done = 0;
    int failed = 0;
    const ULONGLONG end = GetTickCount64() + ULONGLONG(seconds) * 1000;
    for (bool ended = false; !ended && GetTickCount64() < end; Sleep(150)) {
        std::string text;
        if (!ReadText(log, text))
            continue;
        const std::vector<View> views = ParseViews(text, &ended);
        for (; done < views.size(); ++done) {
            Sleep(500);
            failed += !SaveHeadset(wic, dir + L"\\vue_" + Wide(views[done].name));
        }
    }
    printf("%zu vue(s) du casque enregistree(s), %d en echec\n", done, failed);
    shutdown();
    return failed || !done ? 1 : 0;
}

// --- Vérification ----------------------------------------------------------------------------------
struct Mat {
    float m[3][3];
};
Mat Mul(const Mat& a, const Mat& b)
{
    Mat r{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            for (int k = 0; k < 3; ++k)
                r.m[i][j] += a.m[i][k] * b.m[k][j];
    return r;
}
Mat Transpose(const Mat& a)
{
    Mat r{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            r.m[i][j] = a.m[j][i];
    return r;
}
// Même composition que la commande head : cap (y) * tangage (x) * roulis (z), repère OpenXR
Mat Pose(float roll, float pitch, float yaw)
{
    const float cy = std::cos(yaw * kDeg), sy = std::sin(yaw * kDeg), cx = std::cos(pitch * kDeg),
                sx = std::sin(pitch * kDeg), cz = std::cos(roll * kDeg), sz = std::sin(roll * kDeg);
    const Mat y{{{cy, 0, sy}, {0, 1, 0}, {-sy, 0, cy}}}, x{{{1, 0, 0}, {0, cx, -sx}, {0, sx, cx}}},
        z{{{cz, -sz, 0}, {sz, cz, 0}, {0, 0, 1}}};
    return Mul(Mul(y, x), z);
}

struct Fov {
    float l = -1, r = 1, up = 1, down = -1; // tangentes, y vers le haut
};

// Ressemblance de la vue à la référence vue sous une rotation relative rel (vue -> référence)
double Compare(const Image& ref, const Image& view, const Fov& fov, const Mat& rel, double* coverage = nullptr)
{
    const float px = (fov.r - fov.l) / view.w, py = (fov.up - fov.down) / view.h;
    double n = 0, sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0, total = 0;
    for (int y = 0; y < view.h; ++y)
        for (int x = 0; x < view.w; ++x) {
            const float tx = fov.l + (x + 0.5f) * px, ty = fov.up - (y + 0.5f) * py;
            // Centre de la vue : l'interface (liée à la tête, donc fixe à l'écran) est autour
            if (tx * tx + ty * ty > 0.6f * 0.6f)
                continue;
            ++total;
            const float d[3] = {tx, ty, -1};
            float v[3]{};
            for (int i = 0; i < 3; ++i)
                v[i] = rel.m[i][0] * d[0] + rel.m[i][1] * d[1] + rel.m[i][2] * d[2];
            if (v[2] > -0.1f)
                continue;
            float a = 0;
            if (!ref.Sample((v[0] / -v[2] - fov.l) / px - 0.5f, (fov.up - v[1] / -v[2]) / py - 0.5f, a))
                continue;
            const float b = view.At(x, y);
            ++n, sa += a, sb += b, saa += double(a) * a, sbb += double(b) * b, sab += double(a) * b;
        }
    if (coverage)
        *coverage = total ? n / total : 0;
    if (n < 500)
        return -1;
    const double va = saa - sa * sa / n, vb = sbb - sb * sb / n;
    return va > 0 && vb > 0 ? (sab - sa * sb / n) / std::sqrt(va * vb) : -1;
}

double Median(std::vector<double> v)
{
    if (v.empty())
        return 0;
    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
    return v[v.size() / 2];
}

// Écarts entre les yeux (degrés, près du centre) : patchs texturés de l'image gauche cherchés en 2D à droite
struct Offsets {
    int count = 0;
    double dx = 0, dy = 0, absDy = 0;
};
Offsets EyeOffsets(const Image& left, const Image& right, const Fov& fl, const Fov& fr)
{
    constexpr int kPatch = 20, kStep = 14, kSx = 40, kSy = 26;
    const float px = (fl.r - fl.l) / left.w, py = (fl.up - fl.down) / left.h;
    // Même direction dans les deux images (champs de vue différents par œil)
    const int baseX = int(std::lround((fl.l - fr.l) / px)), baseY = int(std::lround((fr.up - fl.up) / py));
    std::vector<double> dxs, dys, abs;
    for (int y0 = kSy + std::abs(baseY); y0 + kPatch + kSy + std::abs(baseY) < left.h; y0 += kStep)
        for (int x0 = 0; x0 + kPatch < left.w; x0 += kStep) {
            const float tx = fl.l + (x0 + kPatch / 2) * px, ty = fl.up - (y0 + kPatch / 2) * py;
            const int cx = x0 + baseX;
            if (tx * tx + ty * ty > 0.6f * 0.6f || cx - kSx < 0 || cx + kSx + kPatch >= right.w)
                continue;
            double sa = 0, saa = 0;
            for (int j = 0; j < kPatch; ++j)
                for (int i = 0; i < kPatch; ++i) {
                    const double a = left.At(x0 + i, y0 + j);
                    sa += a, saa += a * a;
                }
            constexpr double n = kPatch * kPatch;
            const double va = saa - sa * sa / n;
            if (va / n < 36)
                continue;
            double best = -1, second = -1;
            int bx = 0, by = 0;
            std::vector<double> score(size_t(2 * kSx + 1) * (2 * kSy + 1));
            for (int dy = -kSy; dy <= kSy; ++dy)
                for (int dx = -kSx; dx <= kSx; ++dx) {
                    double sb = 0, sbb = 0, sab = 0;
                    for (int j = 0; j < kPatch; ++j)
                        for (int i = 0; i < kPatch; ++i) {
                            const double a = left.At(x0 + i, y0 + j), b = right.At(cx + dx + i, y0 + baseY + dy + j);
                            sb += b, sbb += b * b, sab += a * b;
                        }
                    const double vb = sbb - sb * sb / n;
                    const double c = vb > 0 ? (sab - sa * sb / n) / std::sqrt(va * vb) : -1;
                    score[size_t(dy + kSy) * (2 * kSx + 1) + dx + kSx] = c;
                    if (c > best)
                        best = c, bx = dx, by = dy;
                }
            for (int dy = -kSy; dy <= kSy; ++dy)
                for (int dx = -kSx; dx <= kSx; ++dx)
                    if (std::abs(dx - bx) > 3 || std::abs(dy - by) > 3)
                        second = std::max(second, score[size_t(dy + kSy) * (2 * kSx + 1) + dx + kSx]);
            if (best < 0.85 || best - second < 0.08 || std::abs(bx) == kSx || std::abs(by) == kSy)
                continue;
            dxs.push_back(-bx * px / kDeg);
            dys.push_back(-by * py / kDeg);
            abs.push_back(std::fabs(by * py / kDeg));
        }
    return {int(dxs.size()), Median(dxs), Median(dys), Median(abs)};
}

int Check(IWICImagingFactory* wic, const std::wstring& log, const std::wstring& dir)
{
    std::string text;
    Fov fov[2];
    FILE* f = nullptr;
    if (!ReadText(log, text) || _wfopen_s(&f, (dir + L"\\vues.txt").c_str(), L"r") || !f) {
        printf("erreur : log ou vues.txt illisible\n");
        return 1;
    }
    for (Fov& e : fov) {
        float t = 0, b = 0;
        if (fscanf_s(f, "%f %f %f %f", &e.l, &e.r, &t, &b) != 4) {
            fclose(f);
            printf("erreur : vues.txt incomplet\n");
            return 1;
        }
        e.up = std::max(t, b), e.down = std::min(t, b);
    }
    fclose(f);
    const char* const modes[] = {"compositeur inverse", "compositeur", "jeu"};
    Image ref[2];
    View refView;
    bool haveRef = false;
    int wrong = 0, compensated = 0, unknown = 0, views = 0;
    for (const View& v : ParseViews(text)) {
        Image eye[2], half[2];
        const std::wstring base = dir + L"\\vue_" + Wide(v.name);
        if (!Load(wic, base + L"_gauche.png", eye[0]) || !Load(wic, base + L"_droite.png", eye[1])) {
            printf("%-22s image absente\n", v.name.c_str());
            ++wrong;
            continue;
        }
        ++views;
        for (int e = 0; e < 2; ++e) {
            const int k = std::max(1, eye[e].w / 600);
            half[e] = Reduce(eye[e], k);
            eye[e] = Reduce(half[e], 3);
        }
        const Offsets o = EyeOffsets(half[0], half[1], fov[0], fov[1]);
        const bool vertical = o.count >= 15 && o.absDy > kMaxVertical;
        printf("%-22s tete r=%+.0f t=%+.0f c=%+.0f, ecrans %.0f, mode %-19s | yeux : horizontal %+.2f, vertical %+.2f "
               "(|v| median %.2f) deg, %d patchs%s",
               v.name.c_str(), v.roll, v.pitch, v.yaw, v.cant, modes[std::clamp(v.mode, 0, 2)], o.dx, o.dy, o.absDy,
               o.count, vertical ? " <- ECART VERTICAL" : "");
        // Vue non mesurable : pas une vue bonne (image très fausse, vide ou absente du casque)
        bool rollWrong = false, measured = o.count >= 15;
        if (v.name.rfind("ref", 0) == 0) {
            ref[0] = eye[0], ref[1] = eye[1];
            refView = v;
            haveRef = true;
            printf(" | reference\n");
        } else if (haveRef) {
            for (int e = 0; e < 2; ++e) {
                const Mat back = Transpose(Pose(refView.roll, refView.pitch, refView.yaw));
                const Mat here = Pose(v.roll, v.pitch, v.yaw);
                double best = -2, bestDeg = 0, cover = 0;
                for (int i = -180; i <= 180; ++i) {
                    // Le monde affiché penché de d degrés (sens inverse des aiguilles d'une montre) = la
                    // référence vue par une tête penchée de -d en plus
                    const double c = Compare(ref[e], eye[e], fov[e], Mul(back, Mul(here, Pose(-0.5f * i, 0, 0))));
                    if (c > best)
                        best = c, bestDeg = 0.5 * i;
                }
                const double straight = Compare(ref[e], eye[e], fov[e], Mul(back, here), &cover);
                const bool known = best >= kMinNcc;
                const bool bad = known && std::fabs(bestDeg) > kMaxRoll;
                rollWrong |= bad;
                measured &= known;
                printf(" | %s : monde penche de %+.1f deg (ressemblance %.2f, droit %.2f)%s", e ? "droit" : "gauche",
                       bestDeg, best, straight, !known ? " INDETERMINE" : bad ? " <- FAUX" : "");
            }
            printf("\n");
        } else {
            printf(" | pas de reference : roulis non demande\n"); // yeux comparés entre eux seulement
        }
        (v.mode == 2 ? wrong : compensated) += vertical || rollWrong;
        if (v.mode == 2 && !measured && !vertical && !rollWrong)
            ++unknown;
    }
    printf("verdict vues : %d vue(s), %d fausse(s) et %d non mesuree(s) en mode jeu, %d fausse(s) dans les modes compositeur\n", views, wrong,
           unknown, compensated);
    return !views ? 1 : wrong || unknown ? 2 : 0;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) ||
        FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
        printf("erreur : WIC indisponible\n");
        return 1;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    int code = 1;
    if (argc == 5 && !wcscmp(argv[1], L"capture"))
        code = Capture(wic.Get(), argv[2], argv[3], _wtoi(argv[4]));
    else if (argc == 4 && !wcscmp(argv[1], L"check"))
        code = Check(wic.Get(), argv[2], argv[3]);
    else if (argc == 4 && !wcscmp(argv[1], L"marks"))
        code = Marks(wic.Get(), _wtoi(argv[2]), _wtoi(argv[3]));
    else if (argc == 5 && !wcscmp(argv[1], L"jitter"))
        code = Jitter(argv[2], _wtoi(argv[3]), _wtoi(argv[4]));
    else
        printf("usage : vr_view capture <log> <dossier> <secondes> | vr_view check <log> <dossier>\n");
    fflush(stdout);
    wic.Reset();
    return code;
}
