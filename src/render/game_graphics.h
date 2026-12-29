#pragma once
// Réglages graphiques du jeu qui changent son chemin de rendu (antialiasing MSAA, post-effets...),
// lus dans rgl_config.ini (Documents\Mount&Blade Warband WSE2) et écrits dans le log au démarrage :
// pour les rapports de bugs (yeux inversés avec MSAA + post-effets, interface absente...).

namespace render {

void LogGameGraphics();

} // namespace render
