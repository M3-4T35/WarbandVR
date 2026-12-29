#include "xr/pacing.h"

#include <algorithm>
#include <cmath>

namespace xr {

void LevelControl::StartWindow(double nowMs, uint64_t frames)
{
    windowAt_ = seenAt_ = nowMs;
    windowFrames_ = seenFrames_ = frames;
    frozenMs_ = 0;
}

void LevelControl::Reset(double nowMs, uint64_t frames)
{
    *this = LevelControl{};
    Pause(nowMs, frames);
}

void LevelControl::Pause(double nowMs, uint64_t frames)
{
    low_ = severe_ = 0;
    StartWindow(nowMs + kGraceMs, frames);
}

void LevelControl::Lower(double nowMs, uint64_t frames)
{
    ++level_;
    low_ = severe_ = 0;
    probing_ = false;
    probeAt_ = nowMs + backoffMs_;
    blindAt_ = nowMs + std::max(blindMs_, backoffMs_);
    StartWindow(nowMs, frames);
}

LevelControl::Event LevelControl::Update(double nowMs, uint64_t frames, double fullFps, double costMs)
{
    if (nowMs < windowAt_) { // délai du début de scène
        windowFrames_ = seenFrames_ = frames;
        return Event::None;
    }
    // Blocage du jeu (disque, compilation d'un shader, capture) : retiré de la mesure
    if (frames != seenFrames_) {
        if (nowMs - seenAt_ > kFreezeMs)
            frozenMs_ += nowMs - seenAt_;
        seenFrames_ = frames;
        seenAt_ = nowMs;
    }
    if (nowMs - seenAt_ > kFreezeMs)
        return Event::None;
    const double elapsed = nowMs - windowAt_ - frozenMs_;
    const double target = fullFps / level_;

    if (probing_) {
        if (elapsed < kProbeEarlyMs)
            return Event::None;
        measuredFps_ = static_cast<double>(frames - windowFrames_) * 1000.0 / elapsed;
        const double ratio = measuredFps_ / target;
        if (ratio >= kProbeEarly && elapsed < kProbeMs)
            return Event::None;
        if (ratio >= kProbeHolds) {
            probing_ = false;
            raisedAt_ = nowMs;
            blindMs_ = kBlindProbeMs;
            probeAt_ = nowMs + backoffMs_; // niveau suivant, s'il en reste un
            blindAt_ = nowMs + kBlindProbeMs;
            StartWindow(nowMs, frames);
            return Event::ProbeKept;
        }
        backoffMs_ = std::min(backoffMs_ * 2, kMaxProbeMs);
        blindMs_ = std::min(blindMs_ * 2, kMaxProbeMs);
        Lower(nowMs, frames);
        return Event::ProbeFailed;
    }

    if (elapsed < kWindowMs)
        return Event::None;
    measuredFps_ = static_cast<double>(frames - windowFrames_) * 1000.0 / elapsed;
    const double ratio = measuredFps_ / target;
    StartWindow(nowMs, frames);
    if (ratio >= kHolds) {
        low_ = severe_ = 0;
        if (level_ == 1) {
            if (nowMs - raisedAt_ > kProvenMs)
                backoffMs_ = kFirstProbeMs; // tenu longtemps : les échecs passés ne comptent plus
            return Event::None;
        }
        if (nowMs < probeAt_)
            return Event::None;
        // Le temps de rendu mesuré dit déjà si le niveau plus rapide peut tenir : un essai raté se voit
        const double room = 1000.0 * (level_ - 1) / fullFps;
        if (costMs > kCostRoom * room && nowMs < blindAt_)
            return Event::None;
        --level_;
        probing_ = true;
        StartWindow(nowMs + kProbeSettleMs, frames); // images encore à l'ancienne cadence
        return Event::ProbeStart;
    }
    if (level_ >= kMaxLevel)
        return Event::None;
    ++low_;
    severe_ = ratio < kSevere ? severe_ + 1 : 0;
    if (low_ < kLowWindows && severe_ < kSevereWindows)
        return Event::None;
    // Remontée qui n'a pas tenu : la prochaine attendra plus longtemps, sinon la cadence change sans cesse
    backoffMs_ = nowMs - raisedAt_ < kProvenMs ? std::min(backoffMs_ * 2, kMaxProbeMs) : kFirstProbeMs;
    Lower(nowMs, frames);
    return Event::Down;
}

double PhaseLock::Update(double ageMs, double periodMs)
{
    if (periodMs <= 0 || !std::isfinite(ageMs))
        return correction_ = 0;
    // Écart à la cible, ramené à une demi-frame : la frame du casque visée n'a pas d'importance
    double error = std::remainder(ageMs - kTarget * periodMs, periodMs);
    locked_ = std::fabs(error) < 0.25 * periodMs;
    // Paire disponible trop tôt (âge trop grand) : la suivante est retardée
    return correction_ = std::clamp(kGain * error, -kMaxStep * periodMs, kMaxStep * periodMs);
}

} // namespace xr
