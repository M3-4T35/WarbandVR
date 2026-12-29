#include "xr/eye_order.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace xr::eyeorder {
namespace {

constexpr int kSize = 320;           // côté de l'image rectifiée (pixels)
constexpr float kFovShare = 0.9f;    // part du plus petit demi-champ de vue gardée (bords exclus)
constexpr int kPatch = 12;           // côté d'un patch
constexpr int kStep = 12;            // pas de la grille des patchs
constexpr int kSearch = 24;          // recherche horizontale +/- (pixels rectifiés)
constexpr int kTolV = 1;             // tolérance verticale (pixels rectifiés)
constexpr float kMinStd = 3.0f;      // écart type minimal d'un patch (luminance 0..255) : assez texturé
constexpr float kMinNcc = 0.85f;     // corrélation minimale d'un appariement net
constexpr int kPeakGap = 3;          // tout autre pic à plus de 3 px du meilleur...
constexpr float kPeakMargin = 0.08f; // ... doit être plus bas d'au moins cela
constexpr float kSignif = 0.75f;     // disparité nette (pixels rectifiés)
constexpr int kMinCount = 12;        // disparités nettes nécessaires pour conclure
constexpr int kRatio = 4;            // rapport minimal entre positives et négatives
constexpr int kMinZero = 8;          // lointain recalé (disparité nulle) nécessaire
constexpr int kMinHalf = 6;          // appariements par moitié d'image pour comparer haut et bas
constexpr float kGroundTol = 1.0f;   // bas plus lointain que le haut de plus que cela : écarté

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

Quat Normalize(const Quat& q)
{
    const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (!(n > 1e-6f))
        return {0, 0, 0, 1};
    return {q.x / n, q.y / n, q.z / n, q.w / n};
}

Quat Orientation(const View& v)
{
    return Normalize({v.qx, v.qy, v.qz, v.qw});
}

// Image rectifiée (kSize x kSize) : le pixel (i, j) est la direction (x, y, -1) du repère commun,
// x et y entre -tanHalf et tanHalf, échantillonnée dans src rendue avec la vue v. -1 : hors de src
std::vector<float> Rectify(const Image& src, const View& v, const Quat& common, float tanHalf)
{
    std::vector<float> out(size_t(kSize) * kSize, -1.0f);
    if (src.width < 2 || src.height < 2 || src.luma.size() < size_t(src.width) * src.height)
        return out;
    const float tl = std::tan(v.angleLeft), tr = std::tan(v.angleRight);
    const float tu = std::tan(v.angleUp), td = std::tan(v.angleDown);
    if (!(tr > tl) || !(tu > td))
        return out;
    // Repère commun -> repère de l'œil, en matrice
    const Quat q = Mul(Conj(Orientation(v)), common);
    const float m00 = 1 - 2 * (q.y * q.y + q.z * q.z), m01 = 2 * (q.x * q.y - q.z * q.w),
                m02 = 2 * (q.x * q.z + q.y * q.w);
    const float m10 = 2 * (q.x * q.y + q.z * q.w), m11 = 1 - 2 * (q.x * q.x + q.z * q.z),
                m12 = 2 * (q.y * q.z - q.x * q.w);
    const float m20 = 2 * (q.x * q.z - q.y * q.w), m21 = 2 * (q.y * q.z + q.x * q.w),
                m22 = 1 - 2 * (q.x * q.x + q.y * q.y);
    const float sx = src.width / (tr - tl), sy = src.height / (tu - td);
    for (int j = 0; j < kSize; ++j) {
        const float y = tanHalf * (1.0f - 2.0f * (j + 0.5f) / kSize);
        for (int i = 0; i < kSize; ++i) {
            const float x = tanHalf * (2.0f * (i + 0.5f) / kSize - 1.0f);
            const float ex = m00 * x + m01 * y - m02;
            const float ey = m10 * x + m11 * y - m12;
            const float ez = m20 * x + m21 * y - m22;
            if (ez > -1e-4f)
                continue; // derrière l'œil
            const float tx = ex / -ez, ty = ey / -ez;
            const float u = (tx - tl) * sx - 0.5f, w = (tu - ty) * sy - 0.5f;
            if (!(u >= 0) || !(w >= 0) || u > src.width - 1.001f || w > src.height - 1.001f)
                continue;
            const int u0 = static_cast<int>(u), w0 = static_cast<int>(w);
            const float fu = u - u0, fw = w - w0;
            const float* r0 = &src.luma[size_t(w0) * src.width + u0];
            const float* r1 = r0 + src.width;
            out[size_t(j) * kSize + i] =
                (r0[0] * (1 - fu) + r0[1] * fu) * (1 - fw) + (r1[0] * (1 - fu) + r1[1] * fu) * fw;
        }
    }
    return out;
}

// Patchs texturés de l'image gauche cherchés horizontalement dans la droite (corrélation croisée
// normalisée centrée) ; disparité = x gauche - x droite, attendue positive
Score Match(const std::vector<float>& left, const std::vector<float>& right)
{
    Score s;
    constexpr int n = kPatch * kPatch;
    float a[n];
    std::vector<float> corr;
    std::vector<char> known;
    for (int y0 = kTolV; y0 + kPatch + kTolV <= kSize; y0 += kStep) {
        for (int x0 = 0; x0 + kPatch <= kSize; x0 += kStep) {
            // Fenêtre de corrélation (deux fois la recherche, voir plus bas) entièrement dans l'image :
            // rognée par le bord, elle pourrait cacher le vrai pic et laisser passer un alias
            const int xLo = x0 - 2 * kSearch, xHi = x0 + 2 * kSearch;
            if (xLo < 0 || xHi > kSize - kPatch)
                continue;
            // Patch gauche entièrement dans l'image, assez texturé : centré et normalisé
            double mean = 0;
            bool inside = true;
            for (int r = 0; r < kPatch && inside; ++r) {
                const float* row = &left[size_t(y0 + r) * kSize + x0];
                for (int k = 0; k < kPatch; ++k) {
                    if (row[k] < 0) {
                        inside = false;
                        break;
                    }
                    a[r * kPatch + k] = row[k];
                    mean += row[k];
                }
            }
            if (!inside)
                continue;
            mean /= n;
            double norm = 0;
            for (float& v : a) {
                v = static_cast<float>(v - mean);
                norm += double(v) * v;
            }
            if (norm < double(kMinStd) * kMinStd * n)
                continue;
            ++s.textured;
            const float inv = static_cast<float>(1.0 / std::sqrt(norm));
            for (float& v : a)
                v *= inv;

            // corr[j] : meilleure corrélation (sur la tolérance verticale) en x = xLo + j, sur deux fois
            // la recherche : un pic au-delà (vraie disparité plus grande sur une texture répétitive :
            // grille, barrière) rend non net le pic de la recherche, qui n'en est qu'un alias.
            // known[j] : position comparée (pas hors de l'image source de l'œil droit)
            const int nx = xHi - xLo + 1;
            corr.assign(nx, -1.0f);
            known.assign(nx, 0);
            for (int dy = -kTolV; dy <= kTolV; ++dy) {
                const int y = y0 + dy;
                for (int j = 0; j < nx; ++j) {
                    double sum = 0, sum2 = 0, dot = 0;
                    bool ok = true;
                    for (int r = 0; r < kPatch && ok; ++r) {
                        const float* row = &right[size_t(y + r) * kSize + xLo + j];
                        for (int k = 0; k < kPatch; ++k) {
                            const float v = row[k];
                            if (v < 0) {
                                ok = false;
                                break;
                            }
                            sum += v;
                            sum2 += double(v) * v;
                            dot += double(a[r * kPatch + k]) * v;
                        }
                    }
                    const double var = sum2 - sum * sum / n;
                    if (ok)
                        known[j] = 1;
                    // somme(a * (v - moyenne)) = somme(a * v) puisque somme(a) = 0
                    if (ok && var > 1e-3)
                        corr[j] = std::max(corr[j], static_cast<float>(dot / std::sqrt(var)));
                }
            }
            // Une partie de la fenêtre hors de l'image source : le vrai pic pourrait y être
            if (std::find(known.begin(), known.end(), 0) != known.end())
                continue;

            // Net : meilleur pic assez haut, dans la recherche et pas au bord de la fenêtre, tout autre
            // pic éloigné nettement plus bas (textures répétitives, zones floues)
            const int jb = static_cast<int>(std::max_element(corr.begin(), corr.end()) - corr.begin());
            const float best = corr[jb];
            if (best < kMinNcc || jb == 0 || jb == nx - 1 || std::abs(x0 - (xLo + jb)) > kSearch)
                continue;
            bool unique = true;
            for (int j = 0; j < nx && unique; ++j) {
                const bool peak = (j == 0 || corr[j] >= corr[j - 1]) && (j == nx - 1 || corr[j] >= corr[j + 1]);
                if (peak && std::abs(j - jb) >= kPeakGap && corr[j] > best - kPeakMargin)
                    unique = false;
            }
            if (!unique)
                continue;
            // Sous-pixel : sommet de la parabole passant par le pic et ses deux voisins
            const float cm = corr[jb - 1], cp = corr[jb + 1], den = cm - 2 * best + cp;
            const float sub = den < 0 ? std::clamp(0.5f * (cm - cp) / den, -0.5f, 0.5f) : 0.0f;
            const float d = static_cast<float>(x0 - (xLo + jb)) - sub;
            ++s.matched;
            if (d >= kSignif)
                ++s.positive;
            else if (d <= -kSignif)
                ++s.negative;
            else
                ++s.zero;
            if (y0 + kPatch / 2 < kSize / 2) {
                ++s.topCount;
                s.topMean += d;
            } else {
                ++s.bottomCount;
                s.bottomMean += d;
            }
        }
    }
    if (s.topCount)
        s.topMean /= static_cast<float>(s.topCount);
    if (s.bottomCount)
        s.bottomMean /= static_cast<float>(s.bottomCount);
    // Sol proche en bas : écarté si le bas est nettement plus lointain que le haut
    const bool groundOk =
        s.topCount < kMinHalf || s.bottomCount < kMinHalf || s.bottomMean + kGroundTol >= s.topMean;
    s.consistent = s.positive >= kMinCount && s.positive >= kRatio * s.negative && s.zero >= kMinZero && groundOk;
    return s;
}

} // namespace

Result Analyze(const Image& a, const Image& b, const View& left, const View& right)
{
    Result res;
    // Repère commun : orientation moyenne des deux vues (même hémisphère)
    const Quat ql = Orientation(left);
    Quat qr = Orientation(right);
    if (ql.x * qr.x + ql.y * qr.y + ql.z * qr.z + ql.w * qr.w < 0)
        qr = {-qr.x, -qr.y, -qr.z, -qr.w};
    const Quat common = Normalize({ql.x + qr.x, ql.y + qr.y, ql.z + qr.z, ql.w + qr.w});
    // Champ de vue symétrique couvert par les deux vues
    float tanHalf = 1e9f;
    for (const View* v : {&left, &right})
        for (float angle : {v->angleLeft, v->angleRight, v->angleUp, v->angleDown})
            tanHalf = std::min(tanHalf, std::fabs(std::tan(angle)));
    tanHalf *= kFovShare;
    if (!(tanHalf > 0.05f) || tanHalf > 20.0f)
        return res;

    res.asLabelled = Match(Rectify(a, left, common, tanHalf), Rectify(b, right, common, tanHalf));
    res.exchanged = Match(Rectify(b, left, common, tanHalf), Rectify(a, right, common, tanHalf));
    if (res.asLabelled.consistent && !res.exchanged.consistent)
        res.verdict = Verdict::Correct;
    else if (res.exchanged.consistent && !res.asLabelled.consistent)
        res.verdict = Verdict::Swapped;
    return res;
}

} // namespace xr::eyeorder
