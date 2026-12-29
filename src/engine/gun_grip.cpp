#include "engine/gun_grip.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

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

Axes SnapBarrel(const Axes& a)
{
    for (const rgl::Vector4* axis : {&a.f, &a.s, &a.u}) {
        if (std::fabs(axis->z) < std::cos(kSnapDegrees / 57.29578f)) // regard = -z
            continue;
        // Plus petite rotation qui amène l'axe (ou son opposé) sur le regard : autour de r = axe x (-z)
        const float sign = axis->z < 0 ? 1.0f : -1.0f;
        const rgl::Vector4 v{axis->x * sign, axis->y * sign, axis->z * sign, 0};
        const float rx = -v.y, ry = v.x, c = -v.z;
        const auto turn = [&](const rgl::Vector4& p) { // Rodrigues, r non normé (longueur = sinus), r.z = 0
            const float d = (rx * p.x + ry * p.y) / (1 + c);
            return rgl::Vector4{p.x * c + ry * p.z + rx * d, p.y * c - rx * p.z + ry * d, p.z * c + rx * p.y - ry * p.x, 0};
        };
        return {turn(a.s), turn(a.f), turn(a.u)};
    }
    return a;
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

std::string FormatAxes(const Axes& a)
{
    char text[160];
    std::snprintf(text, sizeof text, "%.5f %.5f %.5f %.5f %.5f %.5f %.5f %.5f %.5f", a.s.x, a.s.y, a.s.z, a.f.x, a.f.y,
                  a.f.z, a.u.x, a.u.y, a.u.z);
    return text;
}

bool ParseAxes(const char* text, Axes& a)
{
    Axes r;
    if (std::sscanf(text, "%f %f %f %f %f %f %f %f %f", &r.s.x, &r.s.y, &r.s.z, &r.f.x, &r.f.y, &r.f.z, &r.u.x, &r.u.y,
                    &r.u.z) != 9 || !Orthonormal(r))
        return false;
    a = r;
    return true;
}

std::wstring ModuleOf(const std::wstring& commandLine)
{
    const std::wstring key = L"--module ";
    const size_t at = commandLine.find(key);
    if (at == std::wstring::npos)
        return {};
    std::wstring name = commandLine.substr(at + key.size());
    name = name.substr(0, name.find(L" --")); // un nom peut contenir des espaces
    const wchar_t* const kTrim = L" \t\"";
    const size_t first = name.find_first_not_of(kTrim);
    return first == std::wstring::npos ? std::wstring{} : name.substr(first, name.find_last_not_of(kTrim) - first + 1);
}

GunGrips::Result GunGrips::Sample(int kind, int type, const Axes& itemInLook, unsigned long long readyMs,
                                  unsigned long long nowMs)
{
    if (kind < 0 || !Orthonormal(itemInLook))
        return Result::None;
    std::lock_guard lock(mutex_);
    const auto known = known_.find(kind);
    if (known != known_.end() && known->second.final)
        return Result::None;
    if (readyMs < kSettleMs || kind != kind_ || AngleBetween(reference_, itemInLook) > kSteadyDegrees) {
        kind_ = kind, reference_ = itemInLook, sinceMs_ = nowMs;
        return Result::None;
    }
    const bool final = readyMs >= kFinalMs;
    if (nowMs - sinceMs_ < kSteadyMs || (known != known_.end() && !final))
        return Result::None;
    const Axes snapped = SnapBarrel(itemInLook);
    known_[kind] = {snapped, final};
    byType_[type] = snapped;
    kind_ = -1;
    return final ? Result::Final : Result::First;
}

bool GunGrips::Get(int kind, int type, Axes& itemInLook) const
{
    std::lock_guard lock(mutex_);
    if (const auto it = known_.find(kind); it != known_.end()) {
        itemInLook = it->second.axes;
        return true;
    }
    const auto it = byType_.find(type);
    if (it == byType_.end())
        return false;
    itemInLook = it->second;
    return true;
}

void GunGrips::Remember(int type, const Axes& itemInLook)
{
    std::lock_guard lock(mutex_);
    byType_[type] = itemInLook;
}

} // namespace engine
