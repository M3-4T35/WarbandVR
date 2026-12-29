#include "render/game_graphics.h"
#include "util/log.h"

#include <windows.h>
#include <shlobj.h>

#include <string>

namespace render {

void LogGameGraphics()
{
    wchar_t docs[MAX_PATH]{};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, SHGFP_TYPE_CURRENT, docs))) {
        LOG_RENDER("graphismes du jeu : dossier Documents introuvable");
        return;
    }
    const std::wstring path = std::wstring(docs) + L"\\Mount&Blade Warband WSE2\\rgl_config.ini";
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        LOG_RENDER("graphismes du jeu : rgl_config.ini absent (valeurs par defaut du jeu)");
        return;
    }
    struct Key {
        const wchar_t* section;
        const wchar_t* key;
        const char* label;
    };
    // MSAA + au moins un post-effet : la scène passe par une cible multi-échantillonnée résolue par
    // le moteur (render/msaa_resolve) ; MSAA sans post-effet : back buffer multi-échantillonné
    static const Key kKeys[] = {
        {L"Graphics", L"iMultisampleType", "antialiasing MSAA"},
        {L"PostFx", L"iHighDynamicRange", "HDR"},
        {L"PostFx", L"bAutoExposure", "exposition auto"},
        {L"PostFx", L"bDepthEffects", "effets de profondeur"},
        {L"PostFx", L"iFxaa", "FXAA"},
        {L"Graphics", L"iShaderQuality", "shaders"},
        {L"Graphics", L"iPreset", "prereglage"},
        {L"Threads", L"bThreadedRenderer", "rendu multithread"},
    };
    std::string line;
    for (const Key& k : kKeys) {
        wchar_t value[32]{};
        GetPrivateProfileStringW(k.section, k.key, L"-", value, 32, path.c_str());
        char utf8[64]{};
        WideCharToMultiByte(CP_UTF8, 0, value, -1, utf8, sizeof(utf8), nullptr, nullptr);
        if (!line.empty())
            line += ", ";
        line += k.label;
        line += ' ';
        line += utf8;
    }
    LOG_RENDER("graphismes du jeu (rgl_config.ini) : %s", line.c_str());
}

} // namespace render
