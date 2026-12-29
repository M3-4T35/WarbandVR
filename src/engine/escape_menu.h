#pragma once
// Menu Échap du jeu, ou ses options (ouvertes directement par Échap en bataille personnalisée).

namespace engine {

bool InstallEscapeMenuHook();
void RemoveEscapeMenuHook();
// Un de ces menus est la fenêtre active
bool EscapeMenuOpen();

} // namespace engine
