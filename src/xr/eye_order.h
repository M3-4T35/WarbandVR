#pragma once
// Ordre des yeux d'une paire d'images, d'après leur contenu (sans D3D : testé hors jeu).
//
// Les deux images sont rectifiées dans un repère commun (orientation moyenne des deux vues, champ
// de vue symétrique couvert par les deux) d'après l'orientation et le champ de vue de leur rendu :
// un point lointain y est au même endroit dans les deux images, un point proche est plus à droite
// dans celle de l'œil gauche (disparité positive). Deux hypothèses sont comparées :
//  - images à leur place : A (étiquetée gauche) rendue avec la vue gauche, B avec la droite ;
//  - images échangées : A est l'image de l'œil droit, rendue avec la vue droite, B celle de l'œil
//    gauche (cas d'une image finale copiée au mauvais moment : celle de l'autre œil).
// Avec un champ de vue asymétrique (Quest, Frame...), l'hypothèse fausse ne recale même pas le
// lointain ; avec un champ symétrique, elle donne des disparités négatives.
#include <vector>

namespace xr::eyeorder {

struct View {
    float qx = 0, qy = 0, qz = 0, qw = 1;                // orientation (même espace pour les deux vues)
    float angleLeft = 0, angleRight = 0, angleUp = 0, angleDown = 0; // radians
};

struct Image {
    int width = 0, height = 0;
    std::vector<float> luma; // luminance 0..255, ligne par ligne, de haut en bas
};

enum class Verdict { Undetermined, Correct, Swapped };

// Appariements d'une hypothèse : disparités nettement positives (attendues), négatives, et nulles
// (le lointain). Sans lointain recalé (paire de deux instants : caméra tournée entre les deux
// images), pas de conclusion. Scène de jeu : le sol proche est en bas de l'image, le lointain en
// haut ; une hypothèse où le bas est nettement plus lointain que le haut est écartée (une rotation
// inconnue entre les deux images, qui décale tout, imite sinon une inversion).
struct Score {
    int textured = 0; // patchs assez texturés
    int matched = 0;  // appariements nets
    int positive = 0;
    int negative = 0;
    int zero = 0;
    int topCount = 0, bottomCount = 0;     // appariements des moitiés haute et basse
    float topMean = 0, bottomMean = 0;     // disparité moyenne de chaque moitié (pixels rectifiés)
    bool consistent = false; // assez d'appariements positifs, presque aucun négatif, du lointain recalé
};

struct Result {
    Verdict verdict = Verdict::Undetermined;
    Score asLabelled; // A gauche (vue gauche), B droite (vue droite)
    Score exchanged;  // B gauche (vue gauche), A droite (vue droite)
};

// a : image étiquetée œil gauche, b : œil droit ; left / right : vues de l'œil gauche et droit
Result Analyze(const Image& a, const Image& b, const View& left, const View& right);

} // namespace xr::eyeorder
