# 在 Windows 上把终端打成双击就能装的离线安装包（Inno Setup .exe）和免安装 zip。
#
#   powershell -ExecutionPolicy Bypass -File scripts\package_windows.ps1
#
# 先按 BUILD.md 编好 Release（build\ci 或 build\windows），脚本用 -BuildDir 找它；
# 找不到构建目录时会尝试配置并编译。第一次打包要联网下载 piper 语音（约 22 MB）和
# 中文模型（约 63 MB），都有 SHA256 校验，缓存在 build\windows-downloads。
# ffmpeg.exe / ffplay.exe 用 -FfmpegDir 指定，或事先放进 PATH。
param(
    [string]$BuildDir = "",
    [string]$Config = "Release",
    [string]$FfmpegDir = "",
    [string]$VoiceDir = "",
    [string]$QtBin = "",
    [string]$Iscc = "",
    [string]$Version = "",
    [switch]$SkipInstaller,
    [switch]$SkipVoiceDownload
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
