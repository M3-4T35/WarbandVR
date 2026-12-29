# Test de fumée, sans casque : lance le jeu (solo, module Native, menu principal) avec la DLL de
# build\Release, attend, vérifie le log (signatures trouvées, hooks posés, images rendues, pas
# d'erreur), puis ferme le jeu. Ne teste ni le rendu dans le casque ni le combat.
#
#   powershell -ExecutionPolicy Bypass -File tools\smoke_test.ps1 [-Seconds 60] [-Vr] [-VrHz 90]
#       [-Script tests\scripts\X.txt] [-ExpectStereo] [-Set "Advanced.true_stereo=0"]
#       [-Game "PostFx.iHighDynamicRange=0,PostFx.iFxaa=0"] [-Name nom]
#
# -Vr : démarre d'abord un casque simulé (tools\vr_null.ps1 : SteamVR, pilote « null »), lance le jeu
#   sur SteamVR (--steamvr) et vérifie en plus que la session OpenXR atteint FOCUSED et que des images
#   du jeu partent vers le casque. -VrHz : fréquence du casque simulé (90 par défaut).
#   Sans -Vr : aucun runtime OpenXR (manifeste factice), rien n'est démarré côté VR.
# -Script <fichier> : script d'entrées rejoué par la DLL (clics, touches, captures ; voir
#   src\input\test_script.h), pour aller plus loin que le menu principal. Transmis par la variable
#   WARBANDVR_TEST_SCRIPT au seul jeu lancé ici : jamais rejoué en jeu normal.
# -ExpectStereo : avec un script qui entre en mission, exige des paires stéréo, le squelette du
#   joueur reconnu et, pour les captures des deux yeux, des yeux dans le bon ordre (stereo_check).
# -Set "Section.cle=valeur,..." : réglages de warband_vr.ini pour cet essai seulement (le fichier
#   d'origine est remis, ou retiré s'il n'existait pas).
# -ExpectBlade : exige au moins un coup porté par la lame toujours active (tests\scripts\melee.txt).
# -Game "Section.cle=valeur,..." : graphismes du jeu (Documents\Mount&Blade Warband WSE2\
#   rgl_config.ini) pour cet essai seulement ; le fichier d'origine est remis à l'identique.
# -Fov "gauche,droite,haut,bas" : champ de vue de l'œil gauche en degrés (droit en miroir) imposé à la
#   place de celui du casque simulé, symétrique : pour essayer celui d'un vrai casque (asymétrique),
#   ex. "-52,44,48,-52" (proche du Quest 2). Variable WARBANDVR_TEST_FOV, lue par la DLL.
# -Disable "msaa_resolve,ui_depth" : corrections désactivées pour un essai comparatif (avant / après),
#   variable WARBANDVR_TEST_DISABLE ; avec -ExpectSwapped, des yeux inversés sont attendus (et non une
#   erreur) : l'essai vérifie que le défaut corrigé se reproduit bien sans sa correction.
# -Module <nom> : module chargé (Native par défaut). Regarder d'abord son menu principal
#   (tests\scripts\menu_shot.txt) avant de lui donner un script qui clique.
# -Name : le log est recopié dans build\smoke\<nom>.log, les captures dans build\smoke\<nom>\.
# -Views (avec -Vr et -Script) : aux commandes view du script, l'image affichee par le casque simule est
#   enregistrée pour chaque œil (build\smoke\<nom>\vue_*.png, tools\vr_view), puis vérifiée d'après la pose
#   de tête imposée par le script : monde droit quand la tête se penche, pas d'écart vertical entre les yeux.
# -Marks (avec -Vr et un script qui entre en mission) : numéro de paire dessiné dans chaque œil et relu 20 s dans
#   l'image affichée par le casque simulé : les deux yeux doivent toujours montrer la même paire.
# -Jitter (avec -Vr et un script qui contient sweep) : tête simulée qui balaie, écart entre les deux yeux mesuré
#   10 s dans l'image affichée : il doit rester constant.
# -Load "copies[:periode ms]" : charge GPU ajoutee au rendu de chaque oeil pour faire chuter la cadence (ex. 40 ;
#   40:4000 = chutes de 2 s repetees).
# -BinDir <dossier> : essaie une autre compilation (injecteur, DLL et warband_vr.ini de ce dossier ; ex. une
#   version de correctif dans un worktree) au lieu de build\Release. Les outils (stereo_check, casque simulé)
#   restent ceux de ce dépôt ; la vérification du log précédent gardé (absente des anciennes versions) est
#   sautée.
#
# Sécurité : un seul essai à la fois ; jeu, injecteur et SteamVR simulé fermés et fichiers .ini remis
# même si l'essai est interrompu (Ctrl+C) ; après un essai tué (fenêtre fermée), le suivant remet les
# fichiers d'origine avant tout et garde à côté ceux qu'il a trouvés (.apres_essai_interrompu).
# Variables d'environnement de l'essai remises à la fin (rien ne reste dans la console).
#
# Code de sortie : 0 = bon, 1 = problème (détail affiché).
param([int]$Seconds = 60, [switch]$Vr, [int]$VrHz = 90, [string]$Script, [switch]$ExpectStereo, [string]$Set,
    [string]$Game, [string]$Fov, [string]$Disable, [switch]$ExpectSwapped, [string]$Name = "demarrage", [string]$BinDir, [switch]$Views,
    [switch]$ExpectBlade, [switch]$Marks, [switch]$Jitter, [string]$Load, [string]$Module = "Native")

$root = Split-Path -Parent $PSScriptRoot
if ($Views -and (-not $Vr -or -not $Script)) {
    Write-Output "ECHEC : -Views demande -Vr et -Script"
    exit 1
}
$bin = Join-Path $root "build\Release"
if ($BinDir) {
    if (-not (Test-Path (Join-Path $BinDir "warband_vr_injector.exe")) -or -not (Test-Path (Join-Path $BinDir "warband_vr.dll"))) {
        Write-Output "ECHEC : pas d'injecteur ou de DLL dans $BinDir"
        exit 1
    }
    $bin = (Resolve-Path $BinDir).Path
    Write-Output "compilation essayee : $bin"
}
$logDir = Join-Path $bin "warbandVRlog"
$log = Join-Path $logDir "warband_vr.log"
$keep = Join-Path $root "build\smoke"
$exe = "mb_warband_wse2_x64"
Write-Output "--- essai '$Name' ($(Get-Date -Format HH:mm:ss)) ---"

Add-Type -Namespace WarbandVR -Name Ini -MemberDefinition '[DllImport("kernel32.dll", CharSet = CharSet.Unicode)] public static extern bool WritePrivateProfileString(string section, string key, string value, string path);'

# Essai précédent tué (fenêtre fermée, plantage) : fichier d'origine remis avant tout, quelles que soient
# les options de cet essai ; le fichier trouvé (valeurs d'essai, peut-être modifié depuis) est gardé à côté
function Restore-Leftover([string]$Path) {
    $backup = "$Path.avant_essai"
    $absent = "$Path.absent_avant_essai"
    $aside = "$Path.apres_essai_interrompu"
    if (Test-Path $backup) {
        if (Test-Path $Path) { Copy-Item $Path $aside -Force -ErrorAction Stop }
        Move-Item $backup $Path -Force -ErrorAction Stop
        Write-Output "ATTENTION : $Path remis depuis la sauvegarde d'un essai interrompu (fichier trouve garde dans $aside)"
    } elseif (Test-Path $absent) {
        if (Test-Path $Path) { Move-Item $Path $aside -Force -ErrorAction Stop }
        Remove-Item $absent -Confirm:$false -ErrorAction Stop
        Write-Output "ATTENTION : $Path n'existait pas avant un essai interrompu : fichier trouve mis de cote dans $aside"
    }
}
# Fichier .ini modifié le temps de l'essai : copie de sauvegarde (ou marque d'absence), puis valeurs
function Set-IniForTest([string]$Path, [string]$Pairs) {
    if (Test-Path $Path) { Copy-Item $Path "$Path.avant_essai" -Force -ErrorAction Stop }
    else { New-Item -ItemType File "$Path.absent_avant_essai" -Force -ErrorAction Stop | Out-Null }
    foreach ($pair in $Pairs.Split(",")) {
        if ($pair -match "^\s*(\w+)\.(\w+)=(.*)$") {
            [WarbandVR.Ini]::WritePrivateProfileString($Matches[1], $Matches[2], $Matches[3].Trim(), $Path) | Out-Null
        } elseif ($pair.Trim()) {
            Write-Output "ATTENTION : reglage ignore (attendu Section.cle=valeur) : $pair"
        }
    }
}
function Restore-Ini([string]$Path) {
    $backup = "$Path.avant_essai"
    $absent = "$Path.absent_avant_essai"
    try {
        if (Test-Path $backup) { Move-Item $backup $Path -Force -ErrorAction Stop }
        elseif (Test-Path $absent) {
            if (Test-Path $Path) { Remove-Item $Path -Confirm:$false -ErrorAction Stop }
            Remove-Item $absent -Confirm:$false -ErrorAction Stop
        }
    } catch {
        Write-Output "ECHEC : $Path non remis ($($_.Exception.Message)) : l'essai suivant le remettra"
    }
}

# Un seul essai à la fois : deux essais mêlés se reprendraient leurs sauvegardes et fermeraient le jeu
# l'un de l'autre
$lock = New-Object System.Threading.Mutex($false, "Local\WarbandVR_smoke_test")
$locked = $false
try { $locked = $lock.WaitOne(0) } catch [System.Threading.AbandonedMutexException] { $locked = $true }
if (-not $locked) {
    Write-Output "ECHEC : un autre essai est en cours"
    exit 1
}

$envNames = "WARBANDVR_TEST_DISABLE", "WARBANDVR_TEST_FOV", "WARBANDVR_TEST_SCRIPT", "WARBANDVR_TEST_MARKS", "WARBANDVR_TEST_LOAD", "WARBANDVR_TEST_HZ", "VR_CONFIG_PATH", "VR_LOG_PATH"
$savedEnv = @{}
foreach ($v in $envNames) { $savedEnv[$v] = [Environment]::GetEnvironmentVariable($v, "Process") }
$ini = Join-Path $bin "warband_vr.ini"
$rglConfig = Join-Path ([Environment]::GetFolderPath("MyDocuments")) "Mount&Blade Warband WSE2\rgl_config.ini"

try {
    $launched = $false
    $vrStarted = $false
    $viewer = $null
    $marker = $null
    $markFile = Join-Path $keep "$Name.marques.txt"
    $viewDir = Join-Path $keep $Name
    $iniSet = $false
    $gameSet = $false
    $injector = $null
    try {
        if (Get-Process $exe -ErrorAction SilentlyContinue) {
            Write-Output "ECHEC : le jeu tourne deja, ferme-le avant le test"
            exit 1
        }
        Restore-Leftover $ini
        Restore-Leftover $rglConfig
        # Diagnostics de l'image d'un seul oeil toujours coupes (sauf demande de l'essai) : restes actifs dans les
        # reglages du joueur, ils faisaient comparer l'image gauche a elle-meme (-Marks, -Jitter toujours bons)
        $iniSet = $true
        Set-IniForTest $ini ("Advanced.debug_left_image_both_eyes=0,Advanced.debug_right_image_both_eyes=0" + $(if ($Set) { ",$Set" }))
        if ($Set) { Write-Output "reglages de l'essai : $Set" }
        if ($Game) {
            if (-not (Test-Path $rglConfig)) { Write-Output "ATTENTION : $rglConfig absent : le jeu le creera" }
            $gameSet = $true
            Set-IniForTest $rglConfig $Game
            Write-Output "graphismes de l'essai : $Game"
        }

        # Runtime OpenXR de l'essai : SteamVR simulé, ou aucun (manifeste dont la bibliothèque n'existe pas :
        # sans lui, le runtime actif de Windows démarrait, SteamVR compris, avec la configuration réelle)
        if ($Vr) {
            # Le pilote null affiche chaque image 3,93 ms trop tot (mesure a 48, 60, 72 et 90 Hz : 72 annonces = 100 reels) :
            # frequence annoncee plus basse pour en obtenir la bonne, donnee a la DLL (WARBANDVR_TEST_HZ)
            $declaredHz = [Math]::Max(30, 1000 / (1000 / $VrHz + 3.93))
            $env:WARBANDVR_TEST_HZ = "$VrHz"
            & (Join-Path $PSScriptRoot "vr_null.ps1") start -Hz $declaredHz -Window $(if ($Views -or $Jitter) { 1280 } else { 640 })
            if ($LASTEXITCODE -ne 0) { exit 1 }
            $vrStarted = $true
            $env:VR_CONFIG_PATH = Join-Path $root "build\vr_null\config"
            $env:VR_LOG_PATH = Join-Path $root "build\vr_null\logs"
            $runtimeArgs = @("--steamvr")
        } else {
            New-Item -ItemType Directory -Force $keep | Out-Null
            $noRuntime = Join-Path $keep "sans_runtime.json"
            '{ "file_format_version": "1.0.0", "runtime": { "name": "aucun (essai sans casque)", "library_path": "runtime_absent.dll" } }' |
                Out-File $noRuntime -Encoding ascii
            $runtimeArgs = @("--runtime", "`"$noRuntime`"")
        }
        if ($Fov) { $env:WARBANDVR_TEST_FOV = $Fov; Write-Output "champ de vue impose (oeil gauche, degres) : $Fov" }
        else { Remove-Item Env:WARBANDVR_TEST_FOV -ErrorAction SilentlyContinue }
        if ($Disable) { $env:WARBANDVR_TEST_DISABLE = $Disable; Write-Output "corrections desactivees pour l'essai : $Disable" }
        else { Remove-Item Env:WARBANDVR_TEST_DISABLE -ErrorAction SilentlyContinue }
        if ($Script) { $env:WARBANDVR_TEST_SCRIPT = (Resolve-Path (Join-Path $root $Script) -ErrorAction Stop).Path }
        else { Remove-Item Env:WARBANDVR_TEST_SCRIPT -ErrorAction SilentlyContinue }

        if ($Load) { $env:WARBANDVR_TEST_LOAD = $Load; Write-Output "charge GPU ajoutee : $Load" }
        else { Remove-Item Env:WARBANDVR_TEST_LOAD -ErrorAction SilentlyContinue }
        if ($Marks) { $env:WARBANDVR_TEST_MARKS = "1" }
        else { Remove-Item Env:WARBANDVR_TEST_MARKS -ErrorAction SilentlyContinue }

        $start = Get-Date
        New-Item -ItemType Directory -Force $logDir | Out-Null
        # Captures d'un essai précédent retirées : celles qui restent à la fin sont celles de cet essai
        Get-ChildItem $logDir -Filter "capture_*.png" -ErrorAction SilentlyContinue | Remove-Item -Confirm:$false
        # Ancien emplacement du script d'entrées (lu par les DLL d'avant WARBANDVR_TEST_SCRIPT)
        $oldScript = Join-Path $logDir "warband_vr_test.txt"
        if (Test-Path $oldScript) { Remove-Item $oldScript -Confirm:$false }
        # Vues d'un essai precedent retirees avant tout : jamais verifiees a la place de celles de cet essai
        if ($Views) {
            New-Item -ItemType Directory -Force $viewDir | Out-Null
            Get-ChildItem $viewDir -Filter "vue*.*" | Remove-Item -Confirm:$false
        }
        $hadLog = Test-Path $log

        # Module toujours imposé (Native par défaut) : les scripts cliquent aux positions de son menu principal
        # (celui choisi en dernier dans le lanceur pourrait y avoir un autre bouton, Multijoueur compris)
        $injectorArgs = @("--no-launcher") + $runtimeArgs + @("--", "--module", $(if ($Module -match ' ') { "`"$Module`"" } else { $Module }), "--no-intro")
        $injector = Start-Process -FilePath (Join-Path $bin "warband_vr_injector.exe") -ArgumentList $injectorArgs `
            -WorkingDirectory $bin -PassThru -WindowStyle Hidden
        $launched = $true
        $deadline = (Get-Date).AddSeconds($Seconds)
        $alive = $false
        while ((Get-Date) -lt $deadline) {
            Start-Sleep -Seconds 2
            # Capture du casque : une fois le log de cet essai commence (l'ancien a ses propres vues)
            if ($Views -and $Vr -and -not $viewer -and (Test-Path $log) -and (Get-Item $log).LastWriteTime -ge $start) {
                $viewer = Start-Process -FilePath (Join-Path $root "build\Release\vr_view.exe") -PassThru -WindowStyle Hidden `
                    -ArgumentList "capture", "`"$log`"", "`"$viewDir`"", $Seconds `
                    -RedirectStandardOutput (Join-Path $viewDir "vues_capture.txt")
            }
            if ($Jitter -and -not $marker -and (Test-Path $log) -and (Get-Item $log).LastWriteTime -ge $start) {
                New-Item -ItemType Directory -Force $keep | Out-Null
                $marker = Start-Process -FilePath (Join-Path $root "build\Release\vr_view.exe") -PassThru -WindowStyle Hidden `
                    -ArgumentList "jitter", "`"$log`"", $Seconds, 10 -RedirectStandardOutput $markFile
                $null = $marker.Handle
            }
            if ($Marks -and -not $marker) {
                New-Item -ItemType Directory -Force $keep | Out-Null
                $marker = Start-Process -FilePath (Join-Path $root "build\Release\vr_view.exe") -PassThru -WindowStyle Hidden `
                    -ArgumentList "marks", $Seconds, 20 -RedirectStandardOutput $markFile
                $null = $marker.Handle # sans lui, code de sortie perdu
            }
            if (Get-Process $exe -ErrorAction SilentlyContinue) { $alive = $true }
            elseif ($alive) { break } # le jeu s'est arrêté avant la fin : plantage
            if ($marker -and $marker.HasExited) { break } # mesure finie
        }
        $crashed = $alive -and -not (Get-Process $exe -ErrorAction SilentlyContinue)
    } finally {
        # Jeu (lancé par cet essai : aucun ne tournait avant), injecteur, SteamVR simulé, fichiers, variables
        if ($launched) {
            $running = Get-Process $exe -ErrorAction SilentlyContinue
            if ($running) {
                $running | ForEach-Object { $_.CloseMainWindow() | Out-Null }
                Start-Sleep -Seconds 3
                Get-Process $exe -ErrorAction SilentlyContinue | Stop-Process -Force
                Get-Process $exe -ErrorAction SilentlyContinue | Wait-Process -Timeout 10 -ErrorAction SilentlyContinue
            }
        }
        if ($injector -and -not $injector.HasExited) { $injector | Stop-Process -Force }
        if ($viewer -and -not $viewer.HasExited) { $viewer | Stop-Process -Force }
        if ($marker -and -not $marker.HasExited) { $marker | Stop-Process -Force }
        if ($vrStarted) { & (Join-Path $PSScriptRoot "vr_null.ps1") stop | Out-Null }
        if ($iniSet) { Restore-Ini $ini }
        if ($gameSet) { Restore-Ini $rglConfig }
        foreach ($v in $envNames) { [Environment]::SetEnvironmentVariable($v, $savedEnv[$v], "Process") }
    }

    # Log et captures gardés pour être relus après l'essai suivant
    New-Item -ItemType Directory -Force $keep | Out-Null
    if (Test-Path $log) { Copy-Item $log (Join-Path $keep "$Name.log") -Force }
    $shots = @(Get-ChildItem $logDir -Filter "capture_*.png" -ErrorAction SilentlyContinue)
    $shotDir = Join-Path $keep $Name
    if (Test-Path $shotDir) { Get-ChildItem $shotDir -Filter "capture_*.png" | Remove-Item -Confirm:$false }
    if ($shots.Count) {
        New-Item -ItemType Directory -Force $shotDir | Out-Null
        $shots | Copy-Item -Destination $shotDir -Force
    }

    $problems = @()
    if (($Marks -or $Jitter) -and $marker) {
        Get-Content $markFile
        if ($marker.ExitCode -ne 0) { $problems += "les deux yeux du casque ne montrent pas toujours le meme instant (ou mesure impossible)" }
    }
    if (-not $alive) { $problems += "le jeu n'a pas demarre" }
    if ($crashed) { $problems += "le jeu s'est arrete avant la fin du test (plantage ?)" }
    if (-not (Test-Path $log) -or (Get-Item $log).LastWriteTime -lt $start) {
        $problems += "pas de log : la DLL n'a pas ete injectee"
    } else {
        $lines = Get-Content $log -Encoding UTF8
        $errors = $lines | Select-String -Pattern "ERREUR|introuvable|ambigu|desactive" -SimpleMatch:$false |
            # sans casque, aucun runtime : instance refusée, attendu
            Where-Object { $Vr -or $_ -notmatch "runtime OpenXR|casque|xrCreateInstance|enumeration des extensions" } |
            Where-Object { $_ -notmatch "desactive\)|diagnostic" }
        foreach ($e in $errors) { $problems += "log : $e" }
        if ($Vr) {
            if (-not ($lines | Select-String -Pattern "etat de session : FOCUSED")) {
                $problems += "la session OpenXR n'a pas atteint FOCUSED"
            }
            $xr = $lines | Select-String -Pattern "frames casque : (\d+) soumises, (\d+) images du jeu copiees" |
                Select-Object -Last 1
            if (-not $xr) { $problems += "aucune frame soumise au casque" }
            elseif ([int]$xr.Matches[0].Groups[2].Value -lt 100) { $problems += "le jeu n'envoie pas d'images au casque : $($xr.Line.Trim())" }
            else { Write-Output ("casque simule : " + ($xr.Line -replace "^.*frames casque : ", "")) }
            if ($ExpectStereo) {
                $pairs = ($lines | Select-String -Pattern "paires stereo : (\d+) nouvelles" |
                    ForEach-Object { [int]$_.Matches[0].Groups[1].Value } | Measure-Object -Maximum).Maximum
                if (-not $pairs -or $pairs -lt 100) { $problems += "pas de paires stereo : la mission n'a pas demarre ou la stereo ne fonctionne pas" }
                else { Write-Output "stereo : jusqu'a $pairs paires en 10 s" }
                if (-not ($lines | Select-String -Pattern "maillages accroches aux bras du joueur")) {
                    $problems += "squelette du joueur non reconnu (bras VR)"
                }
            }
        }
        $frames = $lines | Select-String -Pattern "\[render\] frames : (\d+) au total" | Select-Object -Last 1
        if (-not $frames) { $problems += "aucune image du jeu vue par le hook du Present" }
        if ($hadLog -and -not $BinDir -and -not (Test-Path (Join-Path $logDir "warband_vr.previous.log"))) {
            $problems += "le log de la session precedente n'a pas ete garde"
        }
        # Coups portés par la lame toujours active (un essai de mêlée sans aucun coup de lame passait pour bon)
        if ($ExpectBlade) {
            $blade = @($lines | Select-String -Pattern "arme active : resultat").Count
            if ($blade) { Write-Output "lame toujours active : $blade coup(s) porte(s)" }
            else { $problems += "la lame toujours active n'a touche personne" }
        }
        if ($Script -and -not ($lines | Select-String -Pattern "script d'entrees termine")) {
            $problems += "le script d'entrees n'est pas alle au bout"
        }
        $mode = $lines | Select-String -Pattern "stereo \((vraie stereo|rendu alterne)" | Select-Object -Last 1
        $hooks = ($lines | Select-String -Pattern "detourne").Count
        Write-Output ("log : {0} lignes, {1} lignes de hooks, {2}{3}" -f $lines.Count, $hooks,
            $(if ($frames) { $frames.Line.Trim() } else { "pas de compteur d'images" }),
            $(if ($mode) { ", " + $mode.Matches[0].Groups[1].Value } else { "" }))
    }

    # Ordre des yeux de chaque capture stéréo (gauche + droit d'une même paire) : tools\stereo_check
    $checker = Join-Path $root "build\Release\stereo_check.exe"
    $eyePairs = @($shots | Where-Object { $_.Name -match "^capture_(\d+)_oeil_gauche\.png$" })
    if ($eyePairs.Count -and (Test-Path $checker)) {
        $right = 0
        foreach ($leftShot in $eyePairs) {
            $n = ($leftShot.Name -replace "^capture_(\d+)_.*$", '$1')
            $rightShot = Join-Path $shotDir "capture_${n}_oeil_droit.png"
            if (-not (Test-Path $rightShot)) { continue }
            # Champ de vue asymétrique : le lointain a déjà un écart entre les yeux, recherche plus large
            $search = if ($Fov) { "30" } else { "8" }
            $out = & $checker (Join-Path $shotDir $leftShot.Name) $rightShot $search 2>&1
            $code = $LASTEXITCODE
            $verdict = ($out | Select-Object -Last 1)
            Write-Output "yeux, capture ${n} : $verdict"
            if ($ExpectSwapped) {
                if ($code -eq 2) { $right++ }
                elseif ($code -eq 0) { $problems += "capture ${n} : yeux dans le bon ordre alors que l'inversion etait attendue" }
            } else {
                if ($code -eq 0) { $right++ }
                elseif ($code -eq 2) { $problems += "capture ${n} : yeux inverses ($verdict)" }
            }
        }
        if ($ExpectStereo -and -not $right) {
            $problems += $(if ($ExpectSwapped) { "aucune capture avec les yeux inverses (attendu sans la correction)" }
                else { "aucune capture stereo avec les yeux dans le bon ordre" })
        }
    } elseif ($eyePairs.Count) {
        Write-Output "ordre des yeux non verifie : $checker absent"
    }

    # Image affichee par le casque simule a chaque commande view : roulis affiche, ecart vertical entre les yeux
    if ($Views) {
        Get-Content (Join-Path $viewDir "vues_capture.txt") -ErrorAction SilentlyContinue | ForEach-Object { Write-Output "casque : $_" }
        $out = & (Join-Path $root "build\Release\vr_view.exe") check $log $viewDir 2>&1
        $code = $LASTEXITCODE
        $out | ForEach-Object { Write-Output "$_" }
        if ($code -eq 1) { $problems += "vues du casque non verifiees" }
        elseif ($code) { $problems += "vues du casque : $($out | Select-Object -Last 1)" }
    }

    # Ordre des yeux vérifié par la DLL elle-même pendant le jeu (vraie stéréo, xr/eye_check : journal)
    if (Test-Path $log) {
        # Lignes [xr] de xr/eye_check seulement ([engine] « ordre des yeux dans la paire » n'est pas un verdict)
        $eyeLines = @(Select-String -Path $log -Pattern "\[xr\]\s+(ordre des yeux|ALERTE : yeux inverses)" -Encoding UTF8)
        foreach ($l in $eyeLines) { Write-Output ("verification de la DLL : " + ($l.Line -replace '^\S+ \[xr\]\s+', '')) }
        $dllSwapped = @($eyeLines | Where-Object { $_.Line -match "ALERTE : yeux inverses" }).Count -gt 0
        if ($ExpectSwapped) {
            if ($eyeLines.Count -and -not $dllSwapped) { Write-Output "note : la verification de la DLL n'a pas vu l'inversion attendue" }
        } elseif ($dllSwapped) {
            $problems += "la DLL a detecte des yeux inverses pendant le jeu"
        }
    }

    if ($problems.Count) {
        Write-Output "ECHEC :"
        $problems | ForEach-Object { Write-Output "  $_" }
        exit 1
    }
    Write-Output "BON : jeu lance, DLL injectee, signatures et hooks en place, pas d'erreur dans le log"
    exit 0
} finally {
    $lock.ReleaseMutex()
    $lock.Dispose()
}
