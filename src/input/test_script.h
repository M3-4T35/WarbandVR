#pragma once
// Script d'entrées pour les tests sans casque : si la variable d'environnement WARBANDVR_TEST_SCRIPT
// (posée par tools\smoke_test.ps1 -Script pour le seul jeu qu'il lance) donne un fichier, ses
// commandes sont rejouées une fois, par les mêmes chemins que les manettes (pointeur des menus,
// souris et clavier DirectInput). Sans elle : rien ne se passe.
//
// Une commande par ligne, `#` = commentaire :
//   wait <ms>            attendre
//   click <u> <v>        clic gauche au point (0..1, 0..1) de l'image du jeu
//   move <u> <v>         placer le pointeur sans cliquer
//   key <dik> [ms]       touche (code DIK décimal ou 0x..), tenue ms (100 par défaut)
//   text <texte>         texte tapé dans la zone de saisie active (ASCII), puis Entrée
//   shot                 capture PNG (comme F11)
//   log <texte>          ligne dans le log
// Manettes Touch simulées (input/sim_hands, par les associations du profil Touch ; tout est relâché en
// fin de script) ; <main> = gauche|droite, <commande> = trigger grip stick a b x y menu :
//   hand <main> <yaw> [pitch] [x y z] [ms]  main tournée de yaw degrés à droite et pitch vers le haut, à
//                              x y z mètres de la tête (droite, haut, arrière) ; ms : geste régulier
//                              depuis la pose actuelle ; hand <main> off
//   griptilt <degrés>          poignée inclinée vers le haut par rapport au rayon de visée (vraies manettes : ~40)
//   point <main> <u> <v>       manette pointée sur ce point de l'écran virtuel ou de la carte ; off
//   panel <main> <u> <v>       de même sur le panneau des touches, à droite du menu Échap ; off
//   press <main> <commande> [ms]  appui (120 ms par défaut) ; down / up : tenu / relâché
//   trigger|grip <main> [ms]   raccourcis de press
//   stick <main> <x> <y> [ms]  stick poussé, remis au centre après ms (0 = tenu)
//   profile touch|vive        manettes simulees de ce type
//   held | released            touches et boutons injectés tenus, dans le log ; released : erreur s'il en reste
// Tête et affichage simulés :
//   head <roulis> [tangage] [cap]  pose de la tête en degrés (roulis > 0 : penchée à gauche)
//   sweep <degrés> <période ms>  tête qui balaie de droite à gauche en continu ; sweep 0 0 : arrêt
//   cant <degrés>        écrans inclinés : chaque œil tourné vers l'extérieur (0 = parallèles)
//   set <Section.cle> <valeur>     réglage de warband_vr.ini, en mémoire seulement
//   view <nom>           image affichée par le casque simulé, enregistrée par tools\vr_view (smoke_test -Views) ;
//                        les noms en « ref » servent de référence aux vues suivantes

namespace input {

void StartTestScript();

} // namespace input
