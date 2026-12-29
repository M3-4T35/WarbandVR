#pragma once
// Vérification de l'ordre des yeux pendant le jeu, d'après les images (journal seulement : rien n'est
// changé à l'affichage). Toutes les quelques secondes, les deux images d'une même paire en vraie
// stéréo (rendues au même instant, avec la même pose de tête) sont réduites sur le GPU, lues sans
// attente puis analysées (xr/eye_order) sur un thread à part. Le log dit « ordre des yeux : correct »
// ou « ALERTE : yeux inverses » au premier verdict net et à chaque changement, et un bilan à la fin.
// Rendu alterné : non vérifié (le corps et la scène bougent entre les deux images d'une paire, ce
// qui fausse la disparité).
#include "render/frame_share.h"
#include "xr/eye_order.h"

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11Texture2D;
struct ID3D11ShaderResourceView;

namespace xr {

class EyeCheck {
public:
    EyeCheck() = default;
    EyeCheck(const EyeCheck&) = delete;
    EyeCheck& operator=(const EyeCheck&) = delete;
    ~EyeCheck() { Release(); }

    // Thread XR, après la copie de l'image d'un œil vers le casque (src : image du jeu en D3D11,
    // view : sa vue, view.eye = 0 ou 1) : image notée, copiée par Flush
    void OnEyeCopied(ID3D11Device* device, ID3D11Texture2D* src, const render::RenderView& view);
    // Thread XR, après les copies vers le casque de la frame (images du casque déjà rendues au
    // runtime) et AVANT leur soumission (SubmitCopies) : les images du jeu notées restent protégées
    // jusqu'à la fin de ces copies GPU
    void Flush(ID3D11DeviceContext* ctx);
    // Thread XR, à chaque frame : lecture des copies prêtes, analyse, verdict
    void Update(ID3D11DeviceContext* ctx);
    // Fin de session : textures libérées, analyse en cours attendue, bilan dans le log
    void Release();

private:
    enum class State { Idle, Capturing, Reading, Analyzing };
    struct EyeCopy {
        ID3D11Texture2D* mips = nullptr;   // copie de l'image avec ses niveaux réduits
        ID3D11ShaderResourceView* srv = nullptr;
        ID3D11Texture2D* staging = nullptr; // niveau réduit lisible par le processeur
        unsigned width = 0, height = 0, format = 0, level = 0;
        ID3D11Texture2D* pending = nullptr; // image du jeu notée à cette frame (référence gardée)
        uint64_t pendingPair = 0;
        bool copied = false;                // copiée pendant cet échantillon...
        uint64_t copiedPair = 0;            // ... depuis cette paire
        bool read = false;
        std::vector<unsigned char> raw;     // niveau réduit lu (4 octets par pixel, lignes jointives)
        unsigned rawWidth = 0, rawHeight = 0;
    };
    bool Ensure(ID3D11Device* device, EyeCopy& c, ID3D11Texture2D* src);
    bool ReadEye(ID3D11DeviceContext* ctx, EyeCopy& c, bool& stillDrawing);
    void StartAnalysis();
    void Finish(const eyeorder::Result& r);
    void Schedule(uint64_t delayMs);
    void ReleaseTextures();

    State state_ = State::Idle;
    uint64_t nextMs_ = 0;      // prochain échantillon
    uint64_t stateMs_ = 0;     // début de l'étape en cours (délai maximal)
    EyeCopy eyes_[2];
    eyeorder::View views_[2];
    bool failed_ = false;      // copie impossible (format...) : vérification abandonnée

    std::thread worker_;
    std::atomic<bool> done_{false};
    eyeorder::Result result_;  // écrit par le thread d'analyse avant done_

    // Verdicts : nets consécutifs identiques avant de les écrire, bilan
    eyeorder::Verdict logged_ = eyeorder::Verdict::Undetermined;
    eyeorder::Verdict last_ = eyeorder::Verdict::Undetermined;
    int streak_ = 0;
    unsigned correct_ = 0, swapped_ = 0, undetermined_ = 0;
};

} // namespace xr
