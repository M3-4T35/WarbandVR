// WarbandVR - stereo_check : une paire d'images (œil gauche, œil droit) est-elle dans le bon ordre ?
// Outil autonome (cible stereo_check du CMake, build\Release\stereo_check.exe) pour les captures des
// deux yeux (capture_N_oeil_gauche.png / capture_N_oeil_droit.png : réglage debug_capture ou F11),
// appelé par tools\smoke_test.ps1 après chaque essai avec captures.
//
// Usage : stereo_check <image gauche> <image droite> [recherche max en % de la largeur, 8 par défaut]
// Code de sortie : 0 = ordre correct, 2 = yeux inversés, 3 = indéterminé, 1 = erreur.
//
// Principe : un objet à distance finie est vu plus à droite par l'œil gauche que par l'œil droit.
// Disparité d = x dans l'image gauche - x dans l'image droite : d > 0 pour les objets proches,
// d ~ 0 pour les lointains (ciel, nuages), presque jamais d < 0 dans une paire correcte.
// Les patchs texturés d'une grille de l'image gauche sont cherchés horizontalement dans l'image
// droite (corrélation croisée normalisée centrée, tolérance verticale ±2 px) ; seuls les
// appariements nets comptent (corrélation > 0,8, tout autre pic nettement plus bas).
// Casque à champ de vue asymétrique (Quest, Frame...) : le lointain a déjà une disparité positive
// (≈ 16 % de la largeur sur le Frame, champ de vue g=-59 d=50 degrés) : élargir la recherche (25).
//
// Compilation seule possible (invite de commandes développeur de Visual Studio) :
//   cl /nologo /std:c++20 /O2 /EHsc /utf-8 /W4 stereo_check.cpp
#define NOMINMAX
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <vector>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowscodecs.lib")

using Microsoft::WRL::ComPtr;

namespace {

constexpr int kMaxWidth = 1200;        // au-delà, image de travail réduite de moitié
constexpr int kPatch = 24;             // côté d'un patch (pixels de l'image de travail)
constexpr int kStep = 32;              // pas de la grille des patchs
constexpr int kTolV = 2;               // tolérance verticale de la recherche (image de travail)
constexpr double kDefaultSearch = 8;   // recherche horizontale max par défaut, % de la largeur
constexpr float kMinStd = 4.f;         // écart type minimal d'un patch (luminance 0..255) : assez texturé
constexpr float kMinNcc = 0.8f;        // corrélation minimale d'un appariement net
constexpr int kPeakGap = 3;            // tout autre pic à 3 px ou plus du meilleur...
constexpr float kPeakMargin = 0.1f;    // ... doit être plus bas d'au moins cela
constexpr float kSignif = 2.f;         // |d| significatif (pixels de l'image d'origine)
constexpr int kMinCount = 20;          // disparités significatives nécessaires pour conclure
constexpr int kRatio = 5;              // rapport minimal entre les deux signes

// Image en luminance (0..255)
struct Image {
    int w = 0, h = 0;
    std::vector<float> px;
    const float* Row(int y) const { return &px[size_t(y) * w]; }
};

// Lecture par WIC (PNG, BMP...), convertie en BGRA 32 bits puis en luminance
bool Load(IWICImagingFactory* wic, const wchar_t* path, Image& img)
{
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> bgra;
    UINT w = 0, h = 0;
    std::vector<BYTE> buf;
    HRESULT hr = wic->CreateDecoderFromFilename(path, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                                &decoder);
    if (SUCCEEDED(hr))
        hr = decoder->GetFrame(0, &frame);
    if (SUCCEEDED(hr))
        hr = wic->CreateFormatConverter(&bgra);
    if (SUCCEEDED(hr))
        hr = bgra->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                              WICBitmapPaletteTypeCustom);
    if (SUCCEEDED(hr))
        hr = bgra->GetSize(&w, &h);
    if (SUCCEEDED(hr)) {
        buf.resize(size_t(w) * h * 4);
        hr = bgra->CopyPixels(nullptr, w * 4, UINT(buf.size()), buf.data());
    }
    if (FAILED(hr)) {
        fprintf(stderr, "erreur : lecture impossible de %ls (0x%08lX)\n", path, static_cast<unsigned long>(hr));
        return false;
    }
    img.w = int(w);
    img.h = int(h);
    img.px.resize(size_t(w) * h);
    for (size_t i = 0; i < img.px.size(); ++i)
        img.px[i] = 0.114f * buf[4 * i] + 0.587f * buf[4 * i + 1] + 0.299f * buf[4 * i + 2];
    return true;
}

// Réduction de moitié (moyenne de 2x2 pixels)
Image Half(const Image& s)
{
    Image d{s.w / 2, s.h / 2, {}};
    d.px.resize(size_t(d.w) * d.h);
    for (int y = 0; y < d.h; ++y) {
        const float* a = s.Row(2 * y);
        const float* b = s.Row(2 * y + 1);
        for (int x = 0; x < d.w; ++x)
            d.px[size_t(y) * d.w + x] = 0.25f * (a[2 * x] + a[2 * x + 1] + b[2 * x] + b[2 * x + 1]);
    }
    return d;
}

// Sommes cumulées des valeurs et de leurs carrés : dispersion d'un patch en temps constant
struct Integral {
    int w1;
    std::vector<double> s, s2;

    explicit Integral(const Image& img) : w1(img.w + 1), s(size_t(w1) * (img.h + 1)), s2(s.size())
    {
        for (int y = 0; y < img.h; ++y) {
            double row = 0, row2 = 0;
            for (int x = 0; x < img.w; ++x) {
                const double v = img.Row(y)[x];
                row += v;
                row2 += v * v;
                s[At(x + 1, y + 1)] = s[At(x + 1, y)] + row;
                s2[At(x + 1, y + 1)] = s2[At(x + 1, y)] + row2;
            }
        }
    }
    size_t At(int x, int y) const { return size_t(y) * w1 + x; }
    // Somme des carrés des écarts à la moyenne sur le patch de côté n en (x, y)
    double Spread(int x, int y, int n) const
    {
        const auto box = [&](const std::vector<double>& t) {
            return t[At(x + n, y + n)] - t[At(x, y + n)] - t[At(x + n, y)] + t[At(x, y)];
        };
        const double sum = box(s);
        return box(s2) - sum * sum / (n * n);
    }
};

// Cherche le patch (x0, y0) de l'image gauche dans l'image droite. Renvoie la disparité (pixels de
// l'image de travail, au sous-pixel) si l'appariement est net.
std::optional<float> Match(const Image& L, const Image& R, const Integral& rSum, int x0, int y0, int maxShift)
{
    // Patch gauche centré et normalisé
    constexpr int n = kPatch * kPatch;
    float a[n];
    double mean = 0, norm = 0;
    for (int r = 0; r < kPatch; ++r) {
        for (int k = 0; k < kPatch; ++k) {
            a[r * kPatch + k] = L.Row(y0 + r)[x0 + k];
            mean += a[r * kPatch + k];
        }
    }
    mean /= n;
    for (float& v : a) {
        v = float(v - mean);
        norm += double(v) * v;
    }
    for (float& v : a)
        v = float(v / std::sqrt(norm));

    // Positions candidates x = x0 - d dans l'image droite, patch entièrement dans l'image.
    // corr[j] : meilleure corrélation (sur la tolérance verticale) du patch droit en x = xLo + j
    const int xLo = std::max(x0 - maxShift, 0);
    const int xHi = std::min(x0 + maxShift, R.w - kPatch);
    const int nx = xHi - xLo + 1;
    std::vector<float> corr(nx, -1.f), dot(nx);
    for (int dy = -kTolV; dy <= kTolV; ++dy) {
        const int y = y0 + dy;
        if (y < 0 || y + kPatch > R.h)
            continue;
        // Produits scalaires avec toutes les positions à la fois : boucle interne contiguë, vectorisée
        std::fill(dot.begin(), dot.end(), 0.f);
        for (int r = 0; r < kPatch; ++r) {
            const float* row = R.Row(y + r) + xLo;
            for (int k = 0; k < kPatch; ++k) {
                const float av = a[r * kPatch + k];
                for (int j = 0; j < nx; ++j)
                    dot[j] += av * row[k + j];
            }
        }
        // somme(a * (R - moyenne R)) = somme(a * R) puisque somme(a) = 0
        for (int j = 0; j < nx; ++j) {
            const double spread = rSum.Spread(xLo + j, y, kPatch);
            if (spread > 1e-3)
                corr[j] = std::max(corr[j], float(dot[j] / std::sqrt(spread)));
        }
    }

    // Net : meilleur pic assez haut, pas au bord de la recherche (le vrai pic peut être au-delà), et
    // tout autre pic éloigné nettement plus bas (textures répétitives, zones floues)
    const int jb = int(std::max_element(corr.begin(), corr.end()) - corr.begin());
    const float best = corr[jb];
    if (best <= kMinNcc || jb == 0 || jb == nx - 1)
        return std::nullopt;
    for (int j = 0; j < nx; ++j) {
        const bool peak = (j == 0 || corr[j] >= corr[j - 1]) && (j == nx - 1 || corr[j] >= corr[j + 1]);
        if (peak && std::abs(j - jb) >= kPeakGap && corr[j] > best - kPeakMargin)
            return std::nullopt;
    }
    // Sous-pixel : sommet de la parabole passant par le pic et ses deux voisins
    const float cm = corr[jb - 1], cp = corr[jb + 1], den = cm - 2 * best + cp;
    const float sub = den < 0 ? std::clamp(0.5f * (cm - cp) / den, -0.5f, 0.5f) : 0.f;
    return float(x0 - (xLo + jb)) - sub;
}

// Médiane arrondie au dixième (sans « -0.0 » à l'affichage)
float Median(std::vector<float> v)
{
    if (v.empty())
        return 0.f;
    const auto mid = v.begin() + v.size() / 2;
    std::nth_element(v.begin(), mid, v.end());
    return std::round(*mid * 10.f) / 10.f + 0.f;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc < 3 || argc > 4) {
        fprintf(stderr,
                "usage : stereo_check <image gauche> <image droite> [recherche max en %% de la largeur, %g par "
                "defaut]\nsortie : 0 = ordre correct, 2 = yeux inverses, 3 = indetermine, 1 = erreur\n",
                kDefaultSearch);
        return 1;
    }
    const double searchPct = argc > 3 ? _wtof(argv[3]) : kDefaultSearch;
    if (!(searchPct > 0 && searchPct <= 50)) {
        fprintf(stderr, "erreur : recherche max invalide (%ls), attendu un pourcentage entre 0 et 50\n", argv[3]);
        return 1;
    }

    Image L, R;
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
        fprintf(stderr, "erreur : COM indisponible\n");
        return 1;
    }
    {
        ComPtr<IWICImagingFactory> wic;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
            fprintf(stderr, "erreur : WIC indisponible\n");
            return 1;
        }
        if (!Load(wic.Get(), argv[1], L) || !Load(wic.Get(), argv[2], R))
            return 1;
    }
    CoUninitialize();
    if (L.w != R.w || L.h != R.h) {
        fprintf(stderr, "erreur : tailles differentes (%dx%d et %dx%d)\n", L.w, L.h, R.w, R.h);
        return 1;
    }
    const int fullW = L.w, fullH = L.h;
    const int scale = L.w > kMaxWidth ? 2 : 1;
    if (scale == 2) {
        L = Half(L);
        R = Half(R);
    }
    if (L.w < 2 * kPatch || L.h < kPatch + 2 * kTolV) {
        fprintf(stderr, "erreur : images trop petites (%dx%d)\n", fullW, fullH);
        return 1;
    }
    const int maxShift = std::max(2, int(L.w * searchPct / 100 + 0.5));

    // Disparités nettes, en pixels de l'image d'origine (toute l'image, tiers haut, tiers bas)
    const Integral lSum(L), rSum(R);
    int grid = 0, textured = 0;
    std::vector<float> all, top, bottom;
    for (int y0 = kTolV; y0 + kPatch + kTolV <= L.h; y0 += kStep) {
        for (int x0 = 0; x0 + kPatch <= L.w; x0 += kStep) {
            ++grid;
            if (lSum.Spread(x0, y0, kPatch) < kMinStd * kMinStd * kPatch * kPatch)
                continue;
            ++textured;
            const std::optional<float> d = Match(L, R, rSum, x0, y0, maxShift);
            if (!d)
                continue;
            const float df = *d * float(scale);
            all.push_back(df);
            const int cy = y0 + kPatch / 2;
            if (3 * cy < L.h)
                top.push_back(df);
            else if (3 * cy >= 2 * L.h)
                bottom.push_back(df);
        }
    }
    const auto count = [&](auto pred) { return int(std::count_if(all.begin(), all.end(), pred)); };
    const int pos = count([](float d) { return d >= kSignif; });
    const int neg = count([](float d) { return d <= -kSignif; });

    printf("images %dx%d, analyse en %dx%d : recherche +/-%d px, tolerance verticale +/-%d px "
           "(pixels de l'image d'origine)\n",
           fullW, fullH, L.w, L.h, maxShift * scale, kTolV * scale);
    printf("patchs : %d sur la grille, %d assez textures, %d appariements nets\n", grid, textured, int(all.size()));
    printf("disparite mediane : %+.1f px (tiers haut : %+.1f px sur %d patchs, tiers bas : %+.1f px sur %d "
           "patchs)\n",
           Median(all), Median(top), int(top.size()), Median(bottom), int(bottom.size()));
    printf("disparites : %d >= +%.0f px, %d <= -%.0f px, %d entre les deux\n", pos, kSignif, neg, kSignif,
           int(all.size()) - pos - neg);
    if (pos >= kMinCount && pos >= kRatio * neg) {
        printf("verdict : ORDRE CORRECT\n");
        return 0;
    }
    if (neg >= kMinCount && neg >= kRatio * pos) {
        printf("verdict : YEUX INVERSES\n");
        return 2;
    }
    const char* why = "disparites des deux signes";
    if (textured < kMinCount)
        why = "trop peu de texture";
    else if (int(all.size()) < textured / 4)
        why = "peu d'appariements nets : images trop differentes, ou recherche trop etroite (champ de vue "
              "asymetrique : essayer 25)";
    else if (std::max(pos, neg) < kMinCount)
        why = "disparites quasi nulles : images identiques ou sans relief ?";
    printf("verdict : INDETERMINE (%s)\n", why);
    return 3;
}
