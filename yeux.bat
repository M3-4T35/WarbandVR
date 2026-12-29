@echo off
rem WarbandVR - ordre des yeux selon les graphismes, sur casque simule (SteamVR pilote null), sans casque.
rem Chaque essai lance une bataille personnalisee (solo), capture les deux yeux et verifie leur ordre
rem (build\Release\stereo_check.exe, plus la verification faite par la DLL en vraie stereo). Les reglages
rem de l'essai sont remis ensuite (warband_vr.ini et rgl_config.ini du jeu). Environ 3 minutes par essai.
rem   yeux.bat          vraie stereo et rendu alterne, graphismes Bas a Ultra (8 essais) : build\yeux.log
rem   yeux.bat options  variantes : rendu non multithreade, synchro verticale, 120 Hz (3 essais) :
rem                     build\yeux_options.log
rem   yeux.bat msaa     antialiasing MSAA 4x (cause des yeux inverses avec post-effets, et de l'interface
rem                     absente sans post-effets) : corrections actives, puis desactivees (defaut attendu),
rem                     Ultra et Bas, champ de vue de Quest, rendu non multithreade (9 essais) :
rem                     build\yeux_msaa.log
rem Chaque journal finit par YEUX FINI. Journaux et captures de chaque essai : build\smoke\<nom>.
setlocal
cd /d "%~dp0"
if not exist build mkdir build
set "LOG=build\yeux.log"
if /i "%~1"=="options" set "LOG=build\yeux_options.log"
if /i "%~1"=="msaa" set "LOG=build\yeux_msaa.log"
set "PS=powershell -NoProfile -ExecutionPolicy Bypass -File tools\smoke_test.ps1 -Vr -Seconds 130 -Script tests\scripts\custom_battle.txt -ExpectStereo"
set "BAS=PostFx.iHighDynamicRange=0,PostFx.iFxaa=0,PostFx.bDepthEffects=false,PostFx.bAutoExposure=false"
set "ULTRA=PostFx.iHighDynamicRange=2,PostFx.iFxaa=2,PostFx.bDepthEffects=true,PostFx.bAutoExposure=true"
echo === WarbandVR : ordre des yeux du %DATE% %TIME% (%~1) === > "%LOG%"
if /i "%~1"=="options" goto options
if /i "%~1"=="msaa" goto msaa
%PS% -Set "Advanced.true_stereo=1" -Game "%BAS%" -Name vs_bas >> "%LOG%" 2>&1
%PS% -Set "Advanced.true_stereo=1" -Game "PostFx.iHighDynamicRange=1,PostFx.iFxaa=0,PostFx.bDepthEffects=false,PostFx.bAutoExposure=false" -Name vs_hdr >> "%LOG%" 2>&1
%PS% -Set "Advanced.true_stereo=1" -Game "PostFx.iHighDynamicRange=0,PostFx.iFxaa=2,PostFx.bDepthEffects=false,PostFx.bAutoExposure=false" -Name vs_fxaa >> "%LOG%" 2>&1
%PS% -Set "Advanced.true_stereo=1" -Game "PostFx.iHighDynamicRange=0,PostFx.iFxaa=0,PostFx.bDepthEffects=true,PostFx.bAutoExposure=false" -Name vs_profondeur >> "%LOG%" 2>&1
%PS% -Set "Advanced.true_stereo=1" -Game "%ULTRA%" -Name vs_ultra >> "%LOG%" 2>&1
%PS% -Set "Advanced.true_stereo=0" -Game "%BAS%" -Name ra_bas >> "%LOG%" 2>&1
%PS% -Set "Advanced.true_stereo=0" -Game "PostFx.iHighDynamicRange=1,PostFx.iFxaa=0,PostFx.bDepthEffects=false,PostFx.bAutoExposure=false" -Name ra_hdr >> "%LOG%" 2>&1
%PS% -Set "Advanced.true_stereo=0" -Game "%ULTRA%" -Name ra_ultra >> "%LOG%" 2>&1
goto fin
:options
%PS% -Set "Advanced.true_stereo=1" -Game "%ULTRA%,Threads.bThreadedRenderer=false" -Name vs_ultra_monothread >> "%LOG%" 2>&1
%PS% -Set "Advanced.true_stereo=1" -Game "%ULTRA%,Graphics.bForceVSync=true" -Name vs_ultra_vsync >> "%LOG%" 2>&1
%PS% -Set "Advanced.true_stereo=1" -Game "%ULTRA%" -VrHz 120 -Name vs_ultra_120hz >> "%LOG%" 2>&1
goto fin
:msaa
set "MSAA=Graphics.iMultisampleType=4"
set "QUEST=-52,44,48,-52"
%PS% -Set "Advanced.true_stereo=1" -Game "%ULTRA%,%MSAA%" -Name vs_ultra_msaa4 >> "%LOG%" 2>&1
%PS% -Set "Advanced.true_stereo=1" -Game "%ULTRA%,%MSAA%" -Disable msaa_resolve -ExpectSwapped -Name vs_ultra_msaa4_sans_correction >> "%LOG%" 2>&1
%PS% -Set "Advanced.true_stereo=0" -Game "%ULTRA%,%MSAA%" -Name ra_ultra_msaa4 >> "%LOG%" 2>&1
%PS% -Set "Advanced.true_stereo=0" -Game "%ULTRA%,%MSAA%" -Disable msaa_resolve -ExpectSwapped -Name ra_ultra_msaa4_sans_correction >> "%LOG%" 2>&1
%PS% -Set "Advanced.true_stereo=1" -Game "%ULTRA%,%MSAA%" -Fov "%QUEST%" -Name vs_ultra_msaa4_fov_quest >> "%LOG%" 2>&1
%PS% -Set "Advanced.true_stereo=1" -Game "%ULTRA%,%MSAA%,Threads.bThreadedRenderer=false" -Name vs_ultra_msaa4_monothread >> "%LOG%" 2>&1
%PS% -Set "Advanced.true_stereo=1" -Game "%BAS%,%MSAA%" -Name vs_bas_msaa4 >> "%LOG%" 2>&1
%PS% -Set "Advanced.true_stereo=1" -Game "%BAS%,%MSAA%" -Disable ui_depth -Name vs_bas_msaa4_sans_correction >> "%LOG%" 2>&1
%PS% -Set "Advanced.true_stereo=0" -Game "%BAS%,%MSAA%" -Name ra_bas_msaa4 >> "%LOG%" 2>&1
:fin
findstr /c:"--- essai" /c:"yeux, capture" /c:"verification de la DLL" /c:"ECHEC" /c:"inverses" "%LOG%"
echo YEUX FINI >> "%LOG%"
