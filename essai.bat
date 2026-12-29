@echo off
rem WarbandVR - compile, puis un essai sans casque dont les arguments sont dans build\essai_args.txt (ceux de
rem tools\smoke_test.ps1, sur une ligne, ex. : -Vr -Seconds 130 -Script tests\scripts\custom_battle.txt
rem -ExpectStereo -Name mon_essai). Resultat : build\essai.log, qui finit par ESSAI FINI.
setlocal
cd /d "%~dp0"
if not exist build mkdir build
if not exist build\essai_args.txt (
    echo Ecrire les arguments de tools\smoke_test.ps1 dans build\essai_args.txt
    exit /b 1
)
set /p ARGS=<build\essai_args.txt
call build.bat nopause >nul
if errorlevel 1 (
    echo COMPILATION EN ECHEC : voir build\build.log > build\essai.log
    echo ESSAI FINI >> build\essai.log
    exit /b 1
)
echo === WarbandVR : essai du %DATE% %TIME% : %ARGS% === > build\essai.log
powershell -NoProfile -ExecutionPolicy Bypass -File tools\smoke_test.ps1 %ARGS% >> build\essai.log 2>&1
echo ESSAI FINI >> build\essai.log
