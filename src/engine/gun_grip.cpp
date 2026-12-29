#include "engine/gun_grip.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace engine {
namespace {

float Dot(const rgl::Vector4& a, const rgl::Vector4& b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

} // namespace

Axes RelativeAxes(const Axes& base, const Axes& a)
{
    const auto local = [&](const rgl::Vector4& v) { return rgl::Vector4{Dot(v, base.s), Dot(v, base.f), Dot(v, base.u), 0}; };
    return {local(a.s), local(a.f), local(a.u)};
}

Axes ComposeAxes(const Axes& base, const Axes& rel)
{
    const auto world = [&](const rgl::Vector4& v) {
        return rgl::Vector4{base.s.x * v.x + base.f.x * v.y + base.u.x * v.z, base.s.y * v.x + base.f.y * v.y + base.u.y * v.z,
                            base.s.z * v.x + base.f.z * v.y + base.u.z * v.z, 0};
    };
    return {world(rel.s), world(rel.f), world(rel.u)};
}

bool Orthonormal(const Axes& a)
{
    constexpr float kTolerance = 0.02f;
    for (const rgl::Vector4* v : {&a.s, &a.f, &a.u})
        if (!(std::fabs(Dot(*v, *v) - 1) < kTolerance)) // faux aussi pour NaN
            return false;
    return std::fabs(Dot(a.s, a.f)) < kTolerance && std::fabs(Dot(a.s, a.u)) < kTolerance &&
           std::fabs(Dot(a.f, a.u)) < kTolerance;
}

float AngleBetween(const Axes& a, const Axes& b)
{
    const float trace = Dot(a.s, b.s) + Dot(a.f, b.f) + Dot(a.u, b.u);
    return std::acos(std::clamp((trace - 1) / 2, -1.0f, 1.0f)) * 57.29578f;
}

void BarrelFinder::AddEdge(float s, float f, float u)
{
    const float len = std::sqrt(s * s + f * f + u * u);
    if (!(len > 1e-4f && len < 10.0f) || std::fabs(u) > 0.15f * len)
        return;
    float a = std::atan2(f, s) * 57.29578f; // une arête n'a pas de sens : ramenée entre -45 et 135
    if (a < -45)
        a += 180;
    if (a >= 135)
        a -= 180;
    bins_[std::clamp(static_cast<int>((a + 45) * kPerDegree), 0, kBins - 1)] += len;
}

float BarrelFinder::Smooth(int bin) const
{
    float sum = 0;
    for (int k = -3 * kPerDegree; k <= 3 * kPerDegree; ++k) {
        const float d = static_cast<float>(k) / kPerDegree;
        sum += bins_[(bin + k + kBins) % kBins] * std::exp(-d * d / 2);
    }
    return sum;
}

// Pic des count directions à partir de from, comparé aux directions à plus de 12 degrés de lui dans la même plage
bool BarrelFinder::Peak(int from, int count, float& degrees) const
{
    int best = from;
    float top = 0, other = 0;
    for (int i = from; i < from + count; ++i)
        if (const float w = Smooth((i + kBins) % kBins); w > top)
            top = w, best = i;
    for (int i = from; i < from + count; ++i) {
        int d = std::abs(i - best);
        d = std::min(d, kBins - d);
        if (d > 12 * kPerDegree)
            other = std::max(other, Smooth((i + kBins) % kBins));
    }
    if (top <= 0 || top < kDominance * other)
        return false;
    float sum = 0, moment = 0; // centre du pic, plus fin que les cases
    for (int k = -2 * kPerDegree; k <= 2 * kPerDegree; ++k) {
        const float w = bins_[(best + k + kBins) % kBins];
        sum += w, moment += w * k;
    }
    degrees = (best + 0.5f + (sum > 0 ? moment / sum : 0)) / kPerDegree - 45;
    return true;
}

bool BarrelFinder::Best(float& degrees) const
{
    return Peak(0, kBins, degrees);
}

bool BarrelFinder::Near(float around, float& degrees) const
{
    const int half = static_cast<int>(kNearDegrees * kPerDegree);
    return Peak(static_cast<int>((around + 45) * kPerDegree) - half, 2 * half + 1, degrees);
}

Axes AlongBarrel(float degrees)
{
    const float c = std::cos(degrees / 57.29578f), n = std::sin(degrees / 57.29578f);
    return {{0, -n, -c, 0}, {0, c, -n, 0}, {1, 0, 0, 0}};
}

float BarrelAngle(const Axes& a)
{
    return std::atan2(-a.f.z, -a.s.z) * 57.29578f; // regard = -z
}

bool ResolveGun(const BarrelFinder* barrel, const Axes* measured, Axes& out)
{
    float degrees = 0;
    if (measured) {
        if (barrel && measured->u.x > 0.9f && barrel->Near(BarrelAngle(*measured), degrees))
            out = AlongBarrel(degrees);
        else
            out = SnapBarrel(*measured);
        return true;
    }
    if (!barrel || !barrel->Best(degrees))
        return false;
    out = AlongBarrel(degrees);
    return true;
}

Axes SnapBarrel(const Axes& a)
{
    if (-a.f.z < std::cos(kSnapDegrees / 57.29578f)) // regard = -z
        return a;
    const float len = std::sqrt(a.s.x * a.s.x + a.s.y * a.s.y);
    const float x = a.s.x / len, y = a.s.y / len;
    return {{x, y, 0, 0}, {0, 0, -1, 0}, {-y, x, 0, 0}}; // u = s x f
}

Orientation TurnAim(const Orientation& q, float pitch, float yaw)
{
    if (pitch == 0 && yaw == 0)
        return q;
    constexpr float kHalf = 0.5f / 57.29578f;
    // Axes OpenXR : avant -z, haut +y ; vers la droite = rotation négative autour de y. Local : q * cap * hauteur
    const float sy = std::sin(-yaw * kHalf), cy = std::cos(yaw * kHalf), sp = std::sin(pitch * kHalf),
                cp = std::cos(pitch * kHalf);
    const Orientation r{cy * sp, sy * cp, -sy * sp, cy * cp};
    return {q.w * r.x + q.x * r.w + q.y * r.z - q.z * r.y, q.w * r.y - q.x * r.z + q.y * r.w + q.z * r.x,
            q.w * r.z + q.x * r.y - q.y * r.x + q.z * r.w, q.w * r.w - q.x * r.x - q.y * r.y - q.z * r.z};
}

unsigned long long ReadyTimer::Update(bool ready, bool reset, unsigned long long nowMs)
{
    if (reset || (sinceMs_ && nowMs - lastMs_ > kGapMs))
        sinceMs_ = 0;
    if (!ready || reset)
        return 0;
    if (!sinceMs_)
        sinceMs_ = nowMs;
    lastMs_ = nowMs;
    return std::max(1ull, nowMs - sinceMs_);
}

bool GunGrips::Sample(int kind, const Axes& itemInLook, unsigned long long readyMs, unsigned long long nowMs)
{
    if (kind < 0 || !Orthonormal(itemInLook))
        return false;
    std::lock_guard lock(mutex_);
    if (known_.count(kind))
        return false;
    if (readyMs < kSettleMs || kind != kind_ || AngleBetween(reference_, itemInLook) > kSteadyDegrees) {
        kind_ = kind, reference_ = itemInLook, sinceMs_ = nowMs;
        return false;
    }
    if (nowMs - sinceMs_ < kSteadyMs)
        return false;
    known_[kind] = itemInLook;
    kind_ = -1;
    return true;
}

bool GunGrips::Get(int kind, Axes& itemInLook) const
{
    std::lock_guard lock(mutex_);
    const auto it = known_.find(kind);
    if (it == known_.end())
        return false;
    itemInLook = it->second;
    return true;
}

} // namespace engine
