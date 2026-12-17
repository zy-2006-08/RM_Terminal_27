# 在 Windows 上把终端打成双击就能装的离线安装包（Inno Setup .exe）和免安装 zip。
#
#   powershell -ExecutionPolicy Bypass -File scripts\package_windows.ps1
#
# 先按 BUILD.md 编好 Release（build\ci 或 build\windows），脚本用 -BuildDir 找它；
# 找不到构建目录时会尝试配置并编译。第一次打包要联网下载 piper 语音（约 22 MB）和
# 中文模型（约 63 MB），都有 SHA256 校验，缓存在 build\windows-downloads。
# ffmpeg.exe / ffplay.exe 用 -FfmpegDir 指定，或事先放进 PATH。
#
# 默认还会打 Windows 傻瓜版模拟器（RM-Simulator-Setup-*.exe / RM-Simulator-Portable-*.zip）：
# 复用终端 stage，再带上 Python 3.12 运行时（含 tkinter）、paho-mqtt / protobuf 离线包和
# mosquitto.exe。需要 -PythonDir（或 PATH 里的 python.exe，带 tkinter）和 -MosquittoDir
# （或 Program Files\mosquitto / PATH 里的 mosquitto.exe）；-SkipSimulator 可跳过。
param(
    [string]$BuildDir = "",
    [string]$Config = "Release",
    [string]$FfmpegDir = "",
    [string]$VoiceDir = "",
    [string]$QtBin = "",
    [string]$Iscc = "",
    [string]$PythonDir = "",
    [string]$MosquittoDir = "",
    [string]$Version = "",
    [switch]$SkipInstaller,
    [switch]$SkipVoiceDownload,
    [switch]$SkipSimulator
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

$Root = Split-Path -Parent $PSScriptRoot
Set-Location $Root

function Step([string]$Message) { Write-Host "[打包] $Message" }
function Warn([string]$Message) { Write-Warning "[打包] $Message" }
function Die([string]$Message) {
    [Console]::Error.WriteLine("[打包] 出错：$Message")
    exit 1
}

function Find-Binary([string]$DirHint, [string]$Name) {
    if ($DirHint) {
        $direct = Join-Path $DirHint $Name
        if (Test-Path $direct) { return (Resolve-Path $direct).Path }
        $found = Get-ChildItem -Path $DirHint -Filter $Name -Recurse -File -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($found) { return $found.FullName }
        return $null
    }
    $cmd = Get-Command $Name -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    return $null
}

function Get-CheckedFile([string]$Path, [string[]]$Urls, [string]$Sha256) {
    if (Test-Path $Path) {
        $existing = (Get-FileHash -Algorithm SHA256 -Path $Path).Hash.ToLowerInvariant()
        if ($existing -eq $Sha256) { return }
        Remove-Item -Force $Path -ErrorAction SilentlyContinue
    }
    $part = "$Path.part"
    foreach ($url in $Urls) {
        try {
            Step "下载 $url"
            & curl.exe -fL --retry 3 --http1.1 --connect-timeout 20 -o $part $url
            if ($LASTEXITCODE -ne 0) { throw "curl 退出码 $LASTEXITCODE" }
            $hash = (Get-FileHash -Algorithm SHA256 -Path $part).Hash.ToLowerInvariant()
            if ($hash -ne $Sha256) { throw "SHA256 不对：$hash" }
            Move-Item -Force $part $Path
            return
        } catch {
            Remove-Item -Force $part -ErrorAction SilentlyContinue
            Warn $_.Exception.Message
        }
    }
    Die "下载失败：$Path（检查网络后重试，或用 -VoiceDir 指定本地语音目录）"
}

# ---------------------------------------------------------------- 1. 构建目录
if (-not $BuildDir) {
    if (Test-Path "build\ci\CMakeCache.txt") { $BuildDir = "build\ci" }
    elseif (Test-Path "build\windows\CMakeCache.txt") { $BuildDir = "build\windows" }
    else { $BuildDir = "build\windows" }
}
if (-not [System.IO.Path]::IsPathRooted($BuildDir)) { $BuildDir = Join-Path $Root $BuildDir }

if (-not (Test-Path (Join-Path $BuildDir "CMakeCache.txt"))) {
    Step "没找到构建目录 $BuildDir，先用 CMake 配置（Release）"
    $cmakeArgs = @("-S", $Root, "-B", $BuildDir, "-DCMAKE_BUILD_TYPE=$Config", "-DBUILD_TESTING=OFF")
    if ($env:CMAKE_TOOLCHAIN_FILE) { $cmakeArgs += "-DCMAKE_TOOLCHAIN_FILE=$($env:CMAKE_TOOLCHAIN_FILE)" }
    if ($env:CMAKE_PREFIX_PATH) { $cmakeArgs += "-DCMAKE_PREFIX_PATH=$($env:CMAKE_PREFIX_PATH)" }
    & cmake @cmakeArgs
    if ($LASTEXITCODE -ne 0) { Die "CMake 配置失败：先按 BUILD.md 的 Windows 部分装好 Qt6、vcpkg 依赖并设置 CMAKE_PREFIX_PATH / CMAKE_TOOLCHAIN_FILE" }
}
Step "编译 rm_terminal（$Config）"
& cmake --build $BuildDir --config $Config --target rm_terminal --parallel
if ($LASTEXITCODE -ne 0) { Die "编译失败" }

$exe = @((Join-Path $BuildDir "$Config\rm_terminal.exe"), (Join-Path $BuildDir "rm_terminal.exe")) |
    Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $exe) { Die "在 $BuildDir 里找不到 rm_terminal.exe" }
$exeDir = Split-Path -Parent $exe

if (-not $Version) {
    $cmakeText = Get-Content (Join-Path $Root "CMakeLists.txt") -Raw
    if ($cmakeText -match 'project\(rm_terminal VERSION ([0-9.]+)') { $Version = $Matches[1] } else { $Version = "0.0.0" }
}
$version4 = $Version
if (($Version -split '\.').Count -eq 3) { $version4 = "$Version.0" }

$OutRoot = Join-Path $Root "build\windows-package"
$Stage = Join-Path $OutRoot "RM Terminal"
$Dist = Join-Path $OutRoot "dist"
if (Test-Path $Stage) { Remove-Item -Recurse -Force $Stage }
New-Item -ItemType Directory -Force -Path $Stage, $Dist | Out-Null

# ---------------------------------------------------------------- 2. 程序与库
Step "1/6 收集程序、依赖库和配置"
Copy-Item $exe $Stage
Get-ChildItem $exeDir -Filter *.dll -File -ErrorAction SilentlyContinue | ForEach-Object { Copy-Item $_.FullName $Stage }
# 构建时没开 VCPKG_APPLOCAL_DEPS 的话，vcpkg 的 DLL 还在 installed\x64-windows\bin 里，补一份。
$vcpkgBins = @(
    (Join-Path $BuildDir "vcpkg_installed\x64-windows\bin"),
    $(if ($env:VCPKG_INSTALLATION_ROOT) { Join-Path $env:VCPKG_INSTALLATION_ROOT "installed\x64-windows\bin" })
) | Where-Object { $_ -and (Test-Path $_) }
foreach ($bin in $vcpkgBins) {
    Get-ChildItem $bin -Filter *.dll -File -ErrorAction SilentlyContinue | ForEach-Object {
        $target = Join-Path $Stage $_.Name
        if (-not (Test-Path $target)) { Copy-Item $_.FullName $Stage }
    }
}
$conf = Join-Path $Root "rm_terminal.conf"
if (-not (Test-Path $conf)) { Die "仓库里缺少 rm_terminal.conf" }
Copy-Item $conf $Stage

Step "2/6 用 windeployqt 收集 Qt 运行库和 QML 模块"
$windeployqt = $null
if ($QtBin) {
    $windeployqt = Join-Path $QtBin "windeployqt.exe"
} elseif ($env:QT_ROOT_DIR) {
    $QtBin = Join-Path $env:QT_ROOT_DIR "bin"
    $windeployqt = Join-Path $QtBin "windeployqt.exe"
}
if (-not $windeployqt -or -not (Test-Path $windeployqt)) {
    $cmd = Get-Command windeployqt.exe -ErrorAction SilentlyContinue
    if ($cmd) {
        $windeployqt = $cmd.Source
        $QtBin = Split-Path -Parent $windeployqt
    }
}
if (-not $windeployqt -or -not (Test-Path $windeployqt)) { Die "找不到 windeployqt.exe，请用 -QtBin 指定 Qt 的 bin 目录" }
$env:PATH = "$(Split-Path -Parent $windeployqt);$env:PATH"
& $windeployqt --release --qmldir (Join-Path $Root "qml") --compiler-runtime --dir $Stage (Join-Path $Stage "rm_terminal.exe")
if ($LASTEXITCODE -ne 0) { Die "windeployqt 失败" }

Step "3/6 收集 ffmpeg / ffplay 和离线语音"
$ffmpegSrc = Find-Binary $FfmpegDir "ffmpeg.exe"
if (-not $ffmpegSrc) { Die "找不到 ffmpeg.exe：用 -FfmpegDir 指定含 ffmpeg.exe 的目录，或把 ffmpeg 加进 PATH" }
$ffmpegSrcDir = Split-Path -Parent $ffmpegSrc
Copy-Item $ffmpegSrc $Stage
Get-ChildItem $ffmpegSrcDir -Filter *.dll -File -ErrorAction SilentlyContinue | ForEach-Object { Copy-Item $_.FullName $Stage }
$ffplaySrc = Find-Binary $FfmpegDir "ffplay.exe"
if ($ffplaySrc) {
    Copy-Item $ffplaySrc $Stage
} else {
    Warn "没找到 ffplay.exe：提醒语音可以合成但播不出来，安装后语音不可用"
}

$tts = Join-Path $Stage "tts"
if ($VoiceDir) {
    $voiceSrc = (Resolve-Path $VoiceDir).Path
    if (-not (Test-Path (Join-Path $voiceSrc "piper.exe"))) { Die "-VoiceDir 里要有 piper.exe" }
    Copy-Item $voiceSrc $tts -Recurse
} elseif ($SkipVoiceDownload) {
    Step "跳过语音下载（安装包里没有语音，提醒语音不可用）"
} else {
    if (-not (Get-Command curl.exe -ErrorAction SilentlyContinue)) { Die "下载语音需要 curl.exe（Windows 10 1803+ 自带）" }
    $cache = Join-Path $Root "build\windows-downloads"
    $voices = Join-Path $cache "voices"
    New-Item -ItemType Directory -Force -Path $cache, $voices | Out-Null

    $piperZip = Join-Path $cache "piper_windows_amd64-2023.11.14-2.zip"
    Get-CheckedFile $piperZip @(
        "https://github.com/rhasspy/piper/releases/download/2023.11.14-2/piper_windows_amd64.zip"
    ) "f3c58906402b24f3a96d92145f58acba6d86c9b5db896d207f78dc80811efcea"

    $model = Join-Path $voices "zh_CN-chaowen-medium.onnx"
    Get-CheckedFile $model @(
        "https://huggingface.co/rhasspy/piper-voices/resolve/main/zh/zh_CN/chaowen/medium/zh_CN-chaowen-medium.onnx",
        "https://hf-mirror.com/rhasspy/piper-voices/resolve/main/zh/zh_CN/chaowen/medium/zh_CN-chaowen-medium.onnx"
    ) "83a5268616ad0aa2d3e2b67158824b5e23b24e0973473ce28859c059457b824e"

    $modelJson = Join-Path $voices "zh_CN-chaowen-medium.onnx.json"
    Get-CheckedFile $modelJson @(
        "https://huggingface.co/rhasspy/piper-voices/resolve/main/zh/zh_CN/chaowen/medium/zh_CN-chaowen-medium.onnx.json",
        "https://hf-mirror.com/rhasspy/piper-voices/resolve/main/zh/zh_CN/chaowen/medium/zh_CN-chaowen-medium.onnx.json"
    ) "48477042ba5f07dc1f10ac535a25f21bb6a0f9c40581d2f6d0ce5f51a1d347a6"

    $piperExtract = Join-Path $cache "piper-extract"
    if (-not (Test-Path (Join-Path $piperExtract "piper\piper.exe"))) {
        Remove-Item -Recurse -Force $piperExtract -ErrorAction SilentlyContinue
        Expand-Archive -Path $piperZip -DestinationPath $piperExtract -Force
    }
    New-Item -ItemType Directory -Force -Path $tts | Out-Null
    Copy-Item (Join-Path $piperExtract "piper\*") $tts -Recurse -Force
    New-Item -ItemType Directory -Force -Path (Join-Path $tts "voices") | Out-Null
    Copy-Item $model, $modelJson (Join-Path $tts "voices")
}

Step "4/6 自检打好的程序"
Push-Location $Stage
try {
    & (Join-Path $Stage "rm_terminal.exe") --safe-smoke
    if ($LASTEXITCODE -ne 0) { Die "便携版自检失败：rm_terminal.exe --safe-smoke 返回 $LASTEXITCODE" }
} finally {
    Pop-Location
}

Step "5/6 打便携版 zip"
$zip = Join-Path $Dist "RM-Terminal-Portable-$Version.zip"
Remove-Item -Force $zip -ErrorAction SilentlyContinue
Compress-Archive -Path $Stage -DestinationPath $zip -CompressionLevel Optimal

if (-not $SkipInstaller) {
    Step "6/6 用 Inno Setup 打安装包"
    if (-not $Iscc) {
        $cmd = Get-Command ISCC.exe -ErrorAction SilentlyContinue
        if ($cmd) { $Iscc = $cmd.Source }
    }
    if (-not $Iscc) {
        foreach ($candidate in @("${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe", "$env:ProgramFiles\Inno Setup 6\ISCC.exe")) {
            if (Test-Path $candidate) { $Iscc = $candidate; break }
        }
    }
    if (-not $Iscc -or -not (Test-Path $Iscc)) { Die "找不到 ISCC.exe：装 Inno Setup 6，或用 -Iscc 指定路径" }

    $issPath = Join-Path $OutRoot "RM-Terminal.iss"
    $iss = @"
[Setup]
AppId={{F4ECCAF6-2E1E-40C9-8EAE-19C973609748}
AppName=RM 终端
AppVersion=$Version
AppVerName=RM 终端 $Version
VersionInfoVersion=$version4
DefaultDirName={autopf}\RM Terminal
DefaultGroupName=RM 终端
DisableProgramGroupPage=yes
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
OutputDir=$Dist
OutputBaseFilename=RM-Terminal-Setup-$Version
Compression=lzma2/fast
SolidCompression=yes
WizardStyle=modern
UninstallDisplayName=RM 终端

[Tasks]
Name: "desktopicon"; Description: "创建桌面快捷方式"; GroupDescription: "附加任务："

[Files]
Source: "$Stage\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "$Stage\rm_terminal.conf"; DestDir: "{commonappdata}\RM Terminal"; Flags: onlyifdoesntexist uninsneveruninstall

[Icons]
Name: "{autoprograms}\RM 终端"; Filename: "{app}\rm_terminal.exe"; WorkingDir: "{app}"
Name: "{autodesktop}\RM 终端"; Filename: "{app}\rm_terminal.exe"; WorkingDir: "{app}"; Tasks: desktopicon

[Run]
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""RM Terminal Video"""; Flags: runhidden
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall add rule name=""RM Terminal Video"" dir=in action=allow program=""{app}\rm_terminal.exe"" protocol=udp enable=yes profile=any"; StatusMsg: "正在添加防火墙规则（UDP）..."; Flags: runhidden
Filename: "{app}\rm_terminal.exe"; Description: "启动 RM 终端"; Flags: nowait postinstall skipifsilent runasoriginaluser

[UninstallRun]
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""RM Terminal Video"""; Flags: runhidden; RunOnceId: "RemoveFirewallRule"
"@
    [System.IO.File]::WriteAllText($issPath, $iss, (New-Object System.Text.UTF8Encoding($true)))
    & $Iscc $issPath
    if ($LASTEXITCODE -ne 0) { Die "Inno Setup 编译失败" }
    $installer = Join-Path $Dist "RM-Terminal-Setup-$Version.exe"
    if (-not (Test-Path $installer)) { Die "Inno Setup 没有产出 $installer" }

    Step "完成：$installer"
}
Step "完成：$zip"

# ---------------------------------------------------------------- 3. Windows 模拟器包
if (-not $SkipSimulator) {
    Step "模拟器 1/5 准备 Python 运行时和 Mosquitto"
    if (-not $PythonDir) {
        $pyCmd = Get-Command python.exe -ErrorAction SilentlyContinue
        if ($pyCmd) {
            $PythonDir = (& $pyCmd.Source -c "import sys; print(sys.base_prefix)").Trim()
        }
    }
    if (-not $PythonDir -or -not (Test-Path (Join-Path $PythonDir "python.exe"))) {
        Die "找不到带标准库的 Python：用 -PythonDir 指定含 python.exe 的目录（需要 Lib\tkinter 和 tcl）"
    }
    $PythonDir = (Resolve-Path $PythonDir).Path
    if (-not (Test-Path (Join-Path $PythonDir "Lib\tkinter")) -or -not (Test-Path (Join-Path $PythonDir "tcl"))) {
        Die "Python 目录 $PythonDir 缺少 tkinter/tcl，模拟器控制面板需要它们"
    }

    if (-not $MosquittoDir) {
        foreach ($candidate in @("${env:ProgramFiles}\mosquitto", "${env:ProgramFiles(x86)}\mosquitto")) {
            if ($candidate -and (Test-Path (Join-Path $candidate "mosquitto.exe"))) { $MosquittoDir = $candidate; break }
        }
    }
    if (-not $MosquittoDir) {
        $mCmd = Get-Command mosquitto.exe -ErrorAction SilentlyContinue
        if ($mCmd) { $MosquittoDir = Split-Path -Parent $mCmd.Source }
    }
    if (-not $MosquittoDir -or -not (Test-Path (Join-Path $MosquittoDir "mosquitto.exe"))) {
        Die "找不到 mosquitto.exe：用 -MosquittoDir 指定含 mosquitto.exe 的目录，或先安装 Mosquitto 2.1.4"
    }
    $MosquittoDir = (Resolve-Path $MosquittoDir).Path

    $SimOutRoot = Join-Path $Root "build\windows-package-sim"
    $SimStage = Join-Path $SimOutRoot "RM Simulator"
    if (Test-Path $SimStage) { Remove-Item -Recurse -Force $SimStage }
    New-Item -ItemType Directory -Force -Path $SimStage | Out-Null

    # 复制终端 stage（程序、Qt、ffmpeg、语音、配置），模拟器包就是完整的终端 + 模拟器环境。
    Get-ChildItem $Stage -Force | ForEach-Object { Copy-Item $_.FullName $SimStage -Recurse -Force }
    Step "模拟器 2/5 收集模拟脚本和 Python 依赖"
    Copy-Item (Join-Path $Root "sim") (Join-Path $SimStage "sim") -Recurse -Force
    Copy-Item (Join-Path $Root "generated") (Join-Path $SimStage "generated") -Recurse -Force
    Get-ChildItem $SimStage -Recurse -Directory -Filter "__pycache__" -ErrorAction SilentlyContinue |
        Remove-Item -Recurse -Force
    Get-ChildItem $SimStage -Recurse -File -Include "*.pyc", "*.pyo" -ErrorAction SilentlyContinue | Remove-Item -Force

    $pyStage = Join-Path $SimStage "python"
    Copy-Item $PythonDir $pyStage -Recurse -Force
    foreach ($rel in @("Lib\test", "Lib\idlelib", "Lib\ensurepip", "Lib\turtledemo", "Lib\lib2to3",
                       "Lib\site-packages", "Scripts", "Doc", "include", "libs", "Tools")) {
        $prune = Join-Path $pyStage $rel
        if (Test-Path $prune) { Remove-Item -Recurse -Force $prune }
    }
    $pyStageSite = Join-Path $pyStage "Lib\site-packages"
    New-Item -ItemType Directory -Force -Path $pyStageSite | Out-Null
    & (Join-Path $PythonDir "python.exe") -m pip install --disable-pip-version-check --no-warn-script-location `
        --no-cache-dir --target $pyStageSite "paho-mqtt==2.2.0" "protobuf==7.36.2"
    if ($LASTEXITCODE -ne 0) { Die "给模拟器包安装 paho-mqtt / protobuf 失败" }

    $mosqStage = Join-Path $SimStage "mosquitto"
    New-Item -ItemType Directory -Force -Path $mosqStage | Out-Null
    Get-ChildItem $MosquittoDir -Force | ForEach-Object { Copy-Item $_.FullName $mosqStage -Recurse -Force }
    if (-not (Test-Path (Join-Path $mosqStage "mosquitto.exe"))) { Die "复制 mosquitto.exe 失败" }

    # 启动脚本保持纯 ASCII，避免 cmd.exe 代码页问题；文件名可以是中文。
    $batPath = Join-Path $SimStage "启动模拟器.bat"
    $bat = "@echo off`r`ntitle RM Simulator`r`ncd /d `"%~dp0`"`r`n`"%~dp0python\python.exe`" -u `"%~dp0sim\run_simulator.py`" %*`r`nif errorlevel 1 (`r`n  echo.`r`n  pause`r`n)`r`n"
    [System.IO.File]::WriteAllText($batPath, $bat, [System.Text.Encoding]::ASCII)

    Step "模拟器 3/5 自检打包后的 Python 和模拟器链路"
    Push-Location $SimStage
    try {
        & (Join-Path $pyStage "python.exe") -c "import sys, tkinter, paho.mqtt.client, google.protobuf, sim.arm_protocol, sim.run_simulator"
        if ($LASTEXITCODE -ne 0) { Die "打包后的 Python 自检失败（tkinter / paho-mqtt / protobuf / sim）" }
        $env:RM_SIM_LOGS = Join-Path $SimOutRoot "smoke-logs-3"
        & (Join-Path $pyStage "python.exe") -u "sim\run_simulator.py" --seat 3 --smoke
        if ($LASTEXITCODE -ne 0) { Die "模拟器包自检失败（席位 3）" }
        $env:RM_SIM_LOGS = Join-Path $SimOutRoot "smoke-logs-6"
        & (Join-Path $pyStage "python.exe") -u "sim\run_simulator.py" --seat 6 --smoke
        if ($LASTEXITCODE -ne 0) { Die "模拟器包自检失败（席位 6）" }
    } finally {
        Remove-Item Env:RM_SIM_LOGS -ErrorAction SilentlyContinue
        Pop-Location
    }

    Step "模拟器 4/5 打便携版 zip"
    $simZipBase = Join-Path $Dist "RM-Simulator-Portable-$Version"
    $simZip = "$simZipBase.zip"
    Remove-Item -Force $simZip -ErrorAction SilentlyContinue
    & (Join-Path $PythonDir "python.exe") -c "import shutil, sys; shutil.make_archive(sys.argv[1], 'zip', root_dir=sys.argv[2], base_dir=sys.argv[3])" `
        $simZipBase $SimOutRoot "RM Simulator"
    if ($LASTEXITCODE -ne 0) { Die "模拟器便携版 zip 打包失败" }
    Step "完成：$simZip"

    if (-not $SkipInstaller) {
        Step "模拟器 5/5 用 Inno Setup 打安装包"
        if (-not $Iscc) {
            $cmd = Get-Command ISCC.exe -ErrorAction SilentlyContinue
            if ($cmd) { $Iscc = $cmd.Source }
        }
        if (-not $Iscc) {
            foreach ($candidate in @("${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe", "$env:ProgramFiles\Inno Setup 6\ISCC.exe")) {
                if (Test-Path $candidate) { $Iscc = $candidate; break }
            }
        }
        if (-not $Iscc -or -not (Test-Path $Iscc)) { Die "找不到 ISCC.exe：装 Inno Setup 6，或用 -Iscc 指定路径" }

        $simIssPath = Join-Path $SimOutRoot "RM-Simulator.iss"
        $simIss = @"
[Setup]
AppId={{8E0C2D64-7B1A-4E1F-9D3C-6A5B2F4C8E71}
AppName=RM 模拟器
AppVersion=$Version
AppVerName=RM 模拟器 $Version
VersionInfoVersion=$version4
DefaultDirName={autopf}\RM Simulator
DefaultGroupName=RM 模拟器
DisableProgramGroupPage=yes
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
OutputDir=$Dist
OutputBaseFilename=RM-Simulator-Setup-$Version
Compression=lzma2/fast
SolidCompression=yes
WizardStyle=modern
UninstallDisplayName=RM 模拟器

[Tasks]
Name: "desktopicon"; Description: "创建桌面快捷方式"; GroupDescription: "附加任务："

[Files]
Source: "$SimStage\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\RM 模拟器"; Filename: "{app}\启动模拟器.bat"; WorkingDir: "{app}"; IconFilename: "{app}\rm_terminal.exe"
Name: "{autodesktop}\RM 模拟器"; Filename: "{app}\启动模拟器.bat"; WorkingDir: "{app}"; IconFilename: "{app}\rm_terminal.exe"; Tasks: desktopicon

[Run]
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""RM Simulator Video"""; Flags: runhidden
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall add rule name=""RM Simulator Video"" dir=in action=allow program=""{app}\rm_terminal.exe"" protocol=udp enable=yes profile=any"; Flags: runhidden
Filename: "{app}\启动模拟器.bat"; Description: "启动 RM 模拟器"; Flags: nowait postinstall skipifsilent runasoriginaluser

[UninstallRun]
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""RM Simulator Video"""; Flags: runhidden; RunOnceId: "RemoveFirewallRule"
"@
        [System.IO.File]::WriteAllText($simIssPath, $simIss, (New-Object System.Text.UTF8Encoding($true)))
        & $Iscc $simIssPath
        if ($LASTEXITCODE -ne 0) { Die "模拟器 Inno Setup 编译失败" }
        $simInstaller = Join-Path $Dist "RM-Simulator-Setup-$Version.exe"
        if (-not (Test-Path $simInstaller)) { Die "Inno Setup 没有产出 $simInstaller" }
        Step "完成：$simInstaller"
    }
}
