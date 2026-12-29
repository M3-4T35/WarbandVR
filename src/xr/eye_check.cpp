#include "xr/eye_check.h"
#include "util/log.h"

#include <windows.h>
#include <d3d11.h>

#include <algorithm>
#include <cstring>

#define LOG_XR(...) ::vrlog::Write("[xr]", __VA_ARGS__)

namespace xr {
namespace {

constexpr uint64_t kFirstDelayMs = 8000;       // premier échantillon
constexpr uint64_t kIntervalMs = 5000;         // entre deux échantillons
constexpr uint64_t kSettledIntervalMs = 20000; // verdict net confirmé plusieurs fois de suite
constexpr uint64_t kCaptureTimeoutMs = 3000;   // paire complète en vraie stéréo attendue
constexpr uint64_t kReadTimeoutMs = 2000;      // lecture des copies par le processeur
constexpr unsigned kMinSide = 400;             // niveau réduit lu : au moins 400 pixels de côté
constexpr int kConfirm = 2;                    // verdicts nets identiques consécutifs avant de l'écrire

uint64_t NowMs()
{
    return GetTickCount64();
}

// Position du rouge et du bleu dans un pixel de 4 octets ; false : format non lu
bool Layout(unsigned format, int& red, int& blue)
{
    switch (format) {
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        red = 2, blue = 0;
        return true;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        red = 0, blue = 2;
        return true;
    default:
        return false;
    }
}

// Orientation du RENDU (celle de la caméra du jeu), pas celle déclarée au casque : elles diffèrent selon
// le mode de roulis, et la différence ne s'annule entre les yeux que pour des vues parallèles
eyeorder::View ToView(const render::RenderView& v)
{
    eyeorder::View o;
    o.qx = v.rqx, o.qy = v.rqy, o.qz = v.rqz, o.qw = v.rqw;
    o.angleLeft = v.angleLeft, o.angleRight = v.angleRight, o.angleUp = v.angleUp, o.angleDown = v.angleDown;
    return o;
}

// Luminance du niveau lu (thread d'analyse)
eyeorder::Image ToLuma(const std::vector<unsigned char>& raw, unsigned w, unsigned h, unsigned format)
{
    eyeorder::Image img;
    int red = 0, blue = 0;
    if (!Layout(format, red, blue) || raw.size() < size_t(w) * h * 4)
        return img;
    img.width = static_cast<int>(w);
    img.height = static_cast<int>(h);
    img.luma.resize(size_t(w) * h);
    for (size_t i = 0, n = size_t(w) * h; i < n; ++i) {
        const unsigned char* p = &raw[i * 4];
        img.luma[i] = 0.299f * p[red] + 0.587f * p[1] + 0.114f * p[blue];
    }
    return img;
}

template <typename T>
void SafeRelease(T*& p)
{
    if (p)
        p->Release();
    p = nullptr;
}

} // namespace

void EyeCheck::Schedule(uint64_t delayMs)
{
    nextMs_ = NowMs() + delayMs;
}

bool EyeCheck::Ensure(ID3D11Device* device, EyeCopy& c, ID3D11Texture2D* src)
{
    D3D11_TEXTURE2D_DESC sd{};
    src->GetDesc(&sd);
    int red = 0, blue = 0;
    if (!Layout(sd.Format, red, blue) || sd.SampleDesc.Count != 1) {
        LOG_XR("ordre des yeux : image au format %u (%u echantillons) non lue, verification abandonnee",
               static_cast<unsigned>(sd.Format), sd.SampleDesc.Count);
        failed_ = true;
        return false;
    }
    if (c.mips && c.width == sd.Width && c.height == sd.Height && c.format == static_cast<unsigned>(sd.Format))
        return true;
    SafeRelease(c.srv);
    SafeRelease(c.mips);
    SafeRelease(c.staging);
    // Niveau lu : le plus réduit qui garde au moins kMinSide pixels de côté
    unsigned level = 0;
    while ((sd.Width >> (level + 1)) >= kMinSide && (sd.Height >> (level + 1)) >= kMinSide)
        ++level;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = sd.Width;
    td.Height = sd.Height;
    td.MipLevels = level + 1;
    td.ArraySize = 1;
    td.Format = sd.Format;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = level ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0;
    HRESULT hr = device->CreateTexture2D(&td, nullptr, &c.mips);
    if (SUCCEEDED(hr))
        hr = device->CreateShaderResourceView(c.mips, nullptr, &c.srv);
    D3D11_TEXTURE2D_DESC st{};
    st.Width = std::max(1u, sd.Width >> level);
    st.Height = std::max(1u, sd.Height >> level);
    st.MipLevels = 1;
    st.ArraySize = 1;
    st.Format = sd.Format;
    st.SampleDesc.Count = 1;
    st.Usage = D3D11_USAGE_STAGING;
    st.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (SUCCEEDED(hr))
        hr = device->CreateTexture2D(&st, nullptr, &c.staging);
    if (FAILED(hr)) {
        LOG_XR("ordre des yeux : copies %ux%u non creees (0x%08lX), verification abandonnee", sd.Width, sd.Height,
               static_cast<unsigned long>(hr));
        SafeRelease(c.srv);
        SafeRelease(c.mips);
        SafeRelease(c.staging);
        failed_ = true;
        return false;
    }
    c.width = sd.Width;
    c.height = sd.Height;
    c.format = static_cast<unsigned>(sd.Format);
    c.level = level;
    return true;
}

void EyeCheck::OnEyeCopied(ID3D11Device* device, ID3D11Texture2D* src, const render::RenderView& view)
{
    if (failed_ || state_ != State::Capturing || !device || !src)
        return;
    // Vraie stéréo seulement (deux yeux du même instant), hors carte du monde
    if (!view.valid || !view.both || view.map || (view.eye != 0 && view.eye != 1))
        return;
    EyeCopy& c = eyes_[view.eye];
    if (!Ensure(device, c, src)) {
        state_ = State::Idle;
        return;
    }
    SafeRelease(c.pending);
    c.pending = src;
    src->AddRef();
    c.pendingPair = view.pair;
    views_[view.eye] = ToView(view);
}

void EyeCheck::Flush(ID3D11DeviceContext* ctx)
{
    // Images notées à cette frame : copiées maintenant (après la remise des images du casque au runtime,
    // dont la libération n'attend donc pas ces copies), puis références rendues
    for (EyeCopy& c : eyes_) {
        if (!c.pending)
            continue;
        if (state_ == State::Capturing && ctx && c.mips) {
            ctx->CopySubresourceRegion(c.mips, 0, 0, 0, 0, c.pending, 0, nullptr);
            c.copied = true;
            c.copiedPair = c.pendingPair;
        }
        SafeRelease(c.pending);
    }
    if (state_ != State::Capturing || !ctx || !eyes_[0].copied || !eyes_[1].copied ||
        eyes_[0].copiedPair != eyes_[1].copiedPair)
        return; // paire pas encore complète : frame suivante
    if (eyes_[0].width != eyes_[1].width || eyes_[0].height != eyes_[1].height) {
        state_ = State::Idle; // redimensionnement entre les deux yeux : échantillon suivant
        Schedule(kIntervalMs);
        return;
    }
    for (EyeCopy& e : eyes_) {
        if (e.level)
            ctx->GenerateMips(e.srv);
        ctx->CopySubresourceRegion(e.staging, 0, 0, 0, 0, e.mips, e.level, nullptr);
        e.read = false;
    }
    state_ = State::Reading;
    stateMs_ = NowMs();
}

// Niveau réduit recopié tel quel (la conversion en luminance se fait sur le thread d'analyse)
bool EyeCheck::ReadEye(ID3D11DeviceContext* ctx, EyeCopy& c, bool& stillDrawing)
{
    const unsigned w = std::max(1u, c.width >> c.level), h = std::max(1u, c.height >> c.level);
    try {
        c.raw.resize(size_t(w) * h * 4); // avant Map : rien à défaire en cas d'échec
    } catch (...) {
        return false;
    }
    D3D11_MAPPED_SUBRESOURCE m{};
    const HRESULT hr = ctx->Map(c.staging, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
    if (hr == DXGI_ERROR_WAS_STILL_DRAWING) {
        stillDrawing = true;
        return false;
    }
    if (FAILED(hr))
        return false;
    if (m.pData && m.RowPitch >= w * 4) {
        for (unsigned y = 0; y < h; ++y)
            std::memcpy(&c.raw[size_t(y) * w * 4], static_cast<const unsigned char*>(m.pData) + size_t(y) * m.RowPitch,
                        size_t(w) * 4);
    }
    const bool ok = m.pData && m.RowPitch >= w * 4;
    ctx->Unmap(c.staging, 0);
    if (!ok)
        return false;
    c.rawWidth = w;
    c.rawHeight = h;
    c.read = true;
    return true;
}

// Analyse sur un thread à part. Aucune exception ne doit atteindre le thread XR ni le jeu : création
// du thread impossible = échantillon suivant, erreur dans l'analyse = indéterminé.
void EyeCheck::StartAnalysis()
{
    done_.store(false, std::memory_order_relaxed);
    try {
        worker_ = std::thread([this] {
            try {
                const EyeCopy& l = eyes_[0];
                const EyeCopy& r = eyes_[1];
                result_ = eyeorder::Analyze(ToLuma(l.raw, l.rawWidth, l.rawHeight, l.format),
                                            ToLuma(r.raw, r.rawWidth, r.rawHeight, r.format), views_[0], views_[1]);
            } catch (...) {
                result_ = eyeorder::Result{};
            }
            done_.store(true, std::memory_order_release);
        });
    } catch (...) {
        state_ = State::Idle;
        Schedule(kIntervalMs);
        return;
    }
    state_ = State::Analyzing;
}

void EyeCheck::Update(ID3D11DeviceContext* ctx)
{
    const uint64_t now = NowMs();
    switch (state_) {
    case State::Idle:
        if (failed_)
            return;
        if (!nextMs_)
            Schedule(kFirstDelayMs);
        else if (now >= nextMs_) {
            state_ = State::Capturing;
            stateMs_ = now;
            for (EyeCopy& e : eyes_)
                e.copied = false;
        }
        return;
    case State::Capturing:
        // Pas de paire en vraie stéréo (menus, rendu alterné, chargement) : plus tard
        if (now - stateMs_ > kCaptureTimeoutMs) {
            state_ = State::Idle;
            Schedule(kIntervalMs);
        }
        return;
    case State::Reading: {
        bool stillDrawing = false;
        for (EyeCopy& e : eyes_) {
            if (e.read || ReadEye(ctx, e, stillDrawing))
                continue;
            if (!stillDrawing || now - stateMs_ > kReadTimeoutMs) {
                state_ = State::Idle; // lecture impossible : échantillon suivant
                Schedule(kIntervalMs);
            }
            return; // copie GPU pas encore finie : frame suivante
        }
        StartAnalysis();
        return;
    }
    case State::Analyzing:
        if (!done_.load(std::memory_order_acquire))
            return;
        worker_.join();
        Finish(result_);
        return;
    }
}

void EyeCheck::Finish(const eyeorder::Result& r)
{
    using eyeorder::Verdict;
    if (r.verdict == Verdict::Correct)
        ++correct_;
    else if (r.verdict == Verdict::Swapped)
        ++swapped_;
    else
        ++undetermined_;
    if (r.verdict != Verdict::Undetermined) {
        streak_ = r.verdict == last_ ? streak_ + 1 : 1;
        last_ = r.verdict;
        if (streak_ >= kConfirm && r.verdict != logged_) {
            logged_ = r.verdict;
            const eyeorder::Score& s = r.asLabelled;
            if (r.verdict == Verdict::Correct)
                LOG_XR("ordre des yeux (vraie stereo, d'apres les images) : correct (disparites nettes : %d positives, "
                       "%d negatives, %d nulles)",
                       s.positive, s.negative, s.zero);
            else
                LOG_XR("ALERTE : yeux inverses (vraie stereo, d'apres les images : chaque oeil recoit l'image de "
                       "l'autre ; disparites nettes : %d positives, %d negatives, %d nulles)",
                       s.positive, s.negative, s.zero);
        }
    }
    state_ = State::Idle;
    const bool settled = streak_ >= 3 * kConfirm;
    Schedule(settled ? kSettledIntervalMs : kIntervalMs);
    // Verdict établi : échantillons espacés, les copies (jusqu'à plus de 100 Mo de mémoire vidéo en haute
    // résolution) ne sont pas gardées entre deux, recréées au suivant
    if (settled)
        ReleaseTextures();
}

void EyeCheck::ReleaseTextures()
{
    for (EyeCopy& c : eyes_) {
        SafeRelease(c.pending);
        SafeRelease(c.srv);
        SafeRelease(c.mips);
        SafeRelease(c.staging);
        c.width = c.height = c.format = c.level = 0;
        c.copied = c.read = false;
    }
}

void EyeCheck::Release()
{
    if (worker_.joinable())
        worker_.join();
    ReleaseTextures();
    for (EyeCopy& c : eyes_) {
        c.raw.clear();
        c.raw.shrink_to_fit();
    }
    if (correct_ + swapped_ + undetermined_)
        LOG_XR("ordre des yeux : %u analyse(s) en vraie stereo : %u correcte(s), %u inversee(s), %u indeterminee(s)",
               correct_ + swapped_ + undetermined_, correct_, swapped_, undetermined_);
    correct_ = swapped_ = undetermined_ = 0;
    state_ = State::Idle;
    nextMs_ = 0;
    streak_ = 0;
    last_ = logged_ = eyeorder::Verdict::Undetermined;
}

} // namespace xr
