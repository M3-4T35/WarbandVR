@echo off
rem WarbandVR - essais sans casque : le jeu est lance (solo) puis ferme par le script, trois fois (5 minutes).
rem Resultat : build\smoke.log, qui finit par SMOKE FINI. Journaux et captures de chaque essai : build\smoke\.
setlocal
cd /d "%~dp0"
if not exist build mkdir build
set "LOG=build\smoke.log"
set "PS=powershell -NoProfile -ExecutionPolicy Bypass -File tools\smoke_test.ps1"
echo === WarbandVR : essais sans casque du %DATE% %TIME% === > "%LOG%"
%PS% -Seconds 45 -Name demarrage >> "%LOG%" 2>&1
%PS% -Vr -Seconds 60 -Script tests\scripts\menu_shot.txt -Name menu >> "%LOG%" 2>&1
%PS% -Vr -Seconds 130 -Script tests\scripts\custom_battle.txt -ExpectStereo -Name bataille >> "%LOG%" 2>&1
echo SMOKE FINI >> "%LOG%"
