#include "input/sim_hands.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <string>

namespace input::sim {
namespace {

struct Motion {
    bool active = false;
    HandTest from, to;
    double start = 0, ms = 0;
};
struct Target {
    bool active = false;
    float u = 0, v = 0;
    bool panel = false;
};

std::mutex g_mutex;
Motion g_hands[2];
Target g_points[2];
std::map<std::string, float> g_controls[2];
std::atomic<int> g_pressed{0}; // commandes non nulles : rien à chercher en jeu normal
HeadTest g_head;
std::atomic<float> g_gripTilt{0};
std::atomic<const char*> g_profile{"touch_controller"};

bool Valid(int hand)
{
    return hand == 0 || hand == 1;
}

double NowMs()
{
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return t.QuadPart * 1000.0 / f.QuadPart;
}

HandTest At(const Motion& m, double now)
{
    const float k = m.ms > 0 ? static_cast<float>(std::clamp((now - m.start) / m.ms, 0.0, 1.0)) : 1.0f;
    const auto mix = [k](float a, float b) { return a + (b - a) * k; };
    return {mix(m.from.yaw, m.to.yaw), mix(m.from.pitch, m.to.pitch), mix(m.from.x, m.to.x), mix(m.from.y, m.to.y),
            mix(m.from.z, m.to.z)};
}

} // namespace

void SetGripTilt(float degrees)
{
    g_gripTilt = degrees;
}

float GripTilt()
{
    return g_gripTilt;
}

HandTest DefaultHand(int hand)
{
    return {0, 0, hand == 0 ? -0.18f : 0.18f, -0.35f, -0.30f};
}

void SetHand(int hand, bool active, const HandTest& target, unsigned ms)
{
    if (!Valid(hand))
        return;
    std::lock_guard lock(g_mutex);
    Motion& m = g_hands[hand];
    const double now = NowMs();
    m.from = m.active ? At(m, now) : target;
    m.to = target;
    m.start = now;
    m.ms = m.active ? ms : 0;
    m.active = active;
}

bool Hand(int hand, HandTest& out)
{
    if (!Valid(hand))
        return false;
    std::lock_guard lock(g_mutex);
    if (!g_hands[hand].active)
        return false;
    out = At(g_hands[hand], NowMs());
    return true;
}

void SetPoint(int hand, bool active, float u, float v, bool panel)
{
    if (!Valid(hand))
        return;
    std::lock_guard lock(g_mutex);
    g_points[hand] = {active, u, v, panel};
}

bool Point(int hand, float& u, float& v, bool& panel)
{
    if (!Valid(hand))
        return false;
    std::lock_guard lock(g_mutex);
    u = g_points[hand].u, v = g_points[hand].v, panel = g_points[hand].panel;
    return g_points[hand].active;
}

void SetControl(int hand, const char* path, float value)
{
    if (!Valid(hand))
        return;
    std::lock_guard lock(g_mutex);
    float& v = g_controls[hand][path];
    g_pressed += (value != 0) - (v != 0);
    v = value;
}

float Control(int hand, const char* path)
{
    if (!Valid(hand) || !AnyControl())
        return 0;
    std::lock_guard lock(g_mutex);
    const auto it = g_controls[hand].find(path);
    return it == g_controls[hand].end() ? 0 : it->second;
}

bool AnyControl()
{
    return g_pressed.load(std::memory_order_relaxed) > 0;
}

void SetProfile(const char* name)
{
    static const char* const kNames[] = {"touch_controller", "vive_controller", "index_controller", "motion_controller"};
    for (const char* n : kNames)
        if (strstr(n, name) == n)
            g_profile = n;
}

const char* Profile()
{
    return g_profile;
}

void Reset()
{
    std::lock_guard lock(g_mutex);
    for (int hand = 0; hand < 2; ++hand) {
        g_hands[hand].active = g_points[hand].active = false;
        g_controls[hand].clear();
    }
    g_pressed = 0;
}

void SetHead(float roll, float pitch, float yaw)
{
    std::lock_guard lock(g_mutex);
    g_head.roll = roll, g_head.pitch = pitch, g_head.yaw = yaw;
    ++g_head.version;
}

std::atomic<float> g_sweepAmplitude{0}, g_sweepPeriod{0};

void SetSweep(float amplitude, float periodMs)
{
    g_sweepAmplitude = amplitude;
    g_sweepPeriod = periodMs;
}

bool Sweep(float& amplitude, float& periodMs)
{
    amplitude = g_sweepAmplitude, periodMs = g_sweepPeriod;
    return periodMs > 0;
}

void SetCant(float degrees)
{
    std::lock_guard lock(g_mutex);
    g_head.cant = degrees;
    ++g_head.version;
}

HeadTest Head()
{
    std::lock_guard lock(g_mutex);
    return g_head;
}

} // namespace input::sim
