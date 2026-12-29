@echo off
rem WarbandVR - compile puis lance les tests unitaires (sans le jeu) ; resultat dans build\test.log, qui finit
rem par TESTS OK ou TESTS ECHEC.
setlocal
cd /d "%~dp0"
call build.bat nopause >nul
if errorlevel 1 (
    echo COMPILATION EN ECHEC : voir build\build.log > build\test.log
    echo TESTS ECHEC >> build\test.log
    exit /b 1
)
echo === WarbandVR : tests du %DATE% %TIME% === > build\test.log
build\Release\warband_vr_tests.exe >> build\test.log 2>&1
if errorlevel 1 (echo TESTS ECHEC >> build\test.log) else (echo TESTS OK >> build\test.log)
exit /b 0
