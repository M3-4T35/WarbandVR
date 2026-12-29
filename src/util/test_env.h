#pragma once
// Variables d'environnement des essais sans casque (tools\smoke_test.ps1), jamais réglées en jeu
// normal : WARBANDVR_TEST_DISABLE = liste de corrections à désactiver pour un essai comparatif
// (« avant / après »), ex. "msaa_resolve,ui_depth".
#include "util/log.h"

#include <windows.h>

#include <cstdlib>
#include <cstring>

namespace testenv {

// Liste lue une fois (vide hors essai)
inline const char* DisabledList()
{
    static char list[256] = {};
    static const bool read = [] {
        const DWORD n = GetEnvironmentVariableA("WARBANDVR_TEST_DISABLE", list, sizeof(list));
        if (n >= sizeof(list))
            list[0] = 0;
        return true;
    }();
    (void)read;
    return list;
}

// Script d'entrées en cours d'essai (smoke_test.ps1 -Script)
inline bool Active()
{
    static const bool active = GetEnvironmentVariableA("WARBANDVR_TEST_SCRIPT", nullptr, 0) != 0;
    return active;
}

// Numéro de paire dessiné dans l'image de chaque œil, relu dans l'image affichée par le casque simulé
// (smoke_test.ps1 -Marks, vr_view marks)
inline bool Marks()
{
    static const bool marks = GetEnvironmentVariableA("WARBANDVR_TEST_MARKS", nullptr, 0) != 0;
    return marks;
}

// Charge GPU ajoutée au rendu de chaque œil, pour faire chuter la cadence (smoke_test.ps1 -Load "copies[:période en ms]") :
// nombre de copies plein écran par œil ; avec une période, une moitié du temps seulement (chutes répétées)
inline int GpuLoad()
{
    static int copies = 0, period = 0;
    static const bool read = [] {
        char v[32]{};
        const DWORD n = GetEnvironmentVariableA("WARBANDVR_TEST_LOAD", v, sizeof(v));
        if (n && n < sizeof(v)) {
            copies = std::atoi(v);
            if (const char* p = std::strchr(v, ':'))
                period = std::atoi(p + 1);
        }
        return true;
    }();
    (void)read;
    return period > 0 && GetTickCount64() % period < static_cast<ULONGLONG>(period) / 2 ? 0 : copies;
}

// Fréquence réelle du casque simulé (0 = celle du runtime) : le pilote null de SteamVR affiche plus vite qu'il ne
// l'annonce (smoke_test.ps1 le compense), ce qu'un vrai casque ne fait pas
inline double HeadsetHz()
{
    static const double hz = [] {
        char v[32]{};
        const DWORD n = GetEnvironmentVariableA("WARBANDVR_TEST_HZ", v, sizeof(v));
        const double h = n && n < sizeof(v) ? std::atof(v) : 0;
        return h >= 30 && h <= 500 ? h : 0;
    }();
    return hz;
}

// Correction name désactivée pour cet essai ?
inline bool Disabled(const char* name)
{
    const char* list = DisabledList();
    const size_t len = std::strlen(name);
    for (const char* p = list; (p = std::strstr(p, name)) != nullptr; p += len) {
        const bool start = p == list || p[-1] == ',';
        const bool end = p[len] == 0 || p[len] == ',';
        if (start && end)
            return true;
    }
    return false;
}

// Au démarrage : une variable d'essai restée dans l'environnement (PowerShell de l'essai réutilisé pour
// lancer le jeu) couperait des corrections sans rien dire. Formulé sans « desactive » : smoke_test.ps1
// compte ce mot comme une erreur.
inline void LogActive()
{
    if (DisabledList()[0])
        LOG_CORE("ATTENTION : essai : corrections coupees par WARBANDVR_TEST_DISABLE : %s", DisabledList());
}

} // namespace testenv
