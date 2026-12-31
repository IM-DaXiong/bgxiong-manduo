param(
    [Parameter(Mandatory)][string]$Build,
    [Parameter(Mandatory)][string]$MediaPrefix,
    [Parameter(Mandatory)][string]$MediaDependencyRoot,
    [Parameter(Mandatory)][string]$Payload,
    [switch]$Release
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$mediaCache = Get-Content -LiteralPath (Join-Path $Build 'CMakeCache.txt')
if ($mediaCache -notcontains 'MANDUO_ENABLE_MLT:BOOL=ON') {
    throw 'The Windows runtime requires an MLT-enabled build.'
}
$qtEntry = $mediaCache | Where-Object { $_.StartsWith('Qt6_DIR:PATH=') } | Select-Object -First 1
if (-not $qtEntry) { throw 'The build does not record its Qt installation.' }
$qtRoot = (Resolve-Path -LiteralPath (Join-Path ($qtEntry -split '=', 2)[1] '../../..')).Path
if (-not (Test-Path -LiteralPath (Join-Path $qtRoot 'bin/windeployqt.exe') -PathType Leaf)) {
    throw 'Cannot find windeployqt in the Qt installation used by this build.'
}
$installedMedia = Get-ChildItem -LiteralPath $MediaPrefix -File -Filter '*.dll'
if (-not ($installedMedia.Name -contains 'mlt-7.dll')) { throw 'MLT runtime DLL is missing.' }
foreach ($directory in @('lib', 'share')) {
    $inputDirectory = Join-Path $MediaPrefix $directory
    $runtimeDirectory = (New-Item -ItemType Directory -Path (Join-Path $payload $directory)).FullName
    foreach ($item in (Get-ChildItem -LiteralPath $inputDirectory -Directory -Filter 'mlt*')) {
        Copy-Item -LiteralPath $item.FullName -Destination (Join-Path $runtimeDirectory $item.Name) -Recurse
    }
}
Copy-Item -LiteralPath $installedMedia.FullName -Destination $payload
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$runtimeDll = & $vswhere -latest -products '*' -find 'VC\Redist\MSVC\*\x64\Microsoft.VC*.CRT\vcruntime140.dll' |
    Select-Object -First 1
if (-not $runtimeDll) { throw 'Visual C++ redistributable DLLs are missing from the build machine.' }
foreach ($dll in (Get-ChildItem -LiteralPath (Split-Path -Parent $runtimeDll) -File -Filter '*.dll')) {
    Copy-Item -LiteralPath $dll.FullName -Destination $payload
}
$dependencyBin = Join-Path $MediaDependencyRoot 'bin'
foreach ($dll in (Get-ChildItem -LiteralPath $dependencyBin -File -Filter '*.dll')) {
    if (-not (Test-Path -LiteralPath (Join-Path $payload $dll.Name))) {
        Copy-Item -LiteralPath $dll.FullName -Destination $payload
    }
}

& (Join-Path $PSScriptRoot 'package-dev.ps1') -Repo $repo -Build $Build -Dest $payload -QtRoot $qtRoot -LaunchTestOnly
$qoffscreen = Join-Path $qtRoot 'plugins/platforms/qoffscreen.dll'
if (Test-Path -LiteralPath $qoffscreen -PathType Leaf) {
    Copy-Item -LiteralPath $qoffscreen -Destination (Join-Path $payload 'platforms/qoffscreen.dll') -Force
}
foreach ($required in @('manduo-app.exe', 'manduo-mcp.exe', 'manduo-cli.exe', 'platforms/qwindows.dll', 'platforms/qoffscreen.dll')) {
    if (-not (Test-Path -LiteralPath (Join-Path $payload $required) -PathType Leaf)) {
        throw "The Windows runtime is missing $required"
    }
}
& (Join-Path $PSScriptRoot 'stage-creator-python.ps1') -Build $Build -Payload $Payload -Release:$Release
$requiredModule = Get-ChildItem (Join-Path $payload 'lib') -Recurse -File -Filter '*avformat*.dll'
if (-not $requiredModule) { throw 'The bundled MLT runtime lacks its FFmpeg module.' }

# Bundle the 5 universal editing-skill/v1 style packs so published/installed packages work out-of-the-box.
$skillsSrcRoot = Join-Path (Split-Path -Parent $repo) 'bgxiong-content-skills/skills'
$bundledSkillIds = @('highlight-cinematic', 'vlog-storyteller', 'event-recap-fast', 'interview-soundbite', 'minimal-product-reel')
if (-not (Test-Path -LiteralPath $skillsSrcRoot -PathType Container)) {
    throw "Sibling bgxiong-content-skills/skills directory is missing: $skillsSrcRoot"
}
$skillSourceLock = Get-Content -LiteralPath (Join-Path (Split-Path -Parent $repo) 'bgxiong-ai-story/resources/official-skills/source-lock.json') -Raw -Encoding utf8 | ConvertFrom-Json
$skillPins = @()
$skillsDstRoot = Join-Path $payload 'skills'
[IO.Directory]::CreateDirectory($skillsDstRoot) | Out-Null
foreach ($sid in $bundledSkillIds) {
    $srcDir = Join-Path $skillsSrcRoot $sid
    if (-not (Test-Path -LiteralPath (Join-Path $srcDir 'profile.json') -PathType Leaf)) {
        throw "Required editing-skill/v1 pack missing profile.json: $srcDir"
    }
    $dstDir = Join-Path $skillsDstRoot $sid
    $pin = @($skillSourceLock.assets | Where-Object { $_.name -ceq $sid })
    if ($pin.Count -ne 1) { throw "Expected exactly one source lock for $sid" }
    $profile = Get-Content -LiteralPath (Join-Path $srcDir 'profile.json') -Raw -Encoding utf8 | ConvertFrom-Json
    if ($profile.id -cne $sid -or $profile.schema -cne 'editing-skill/v1' -or $pin[0].file -cne "$sid-$($profile.version).zip") {
        throw "Editing profile and locked archive disagree for $sid"
    }
    Copy-Item -LiteralPath $srcDir -Destination $dstDir -Recurse -Force
    $digestText = "bgx-agent-skill-digest-v1`n"
    $relativeFiles = [string[]]@(Get-ChildItem -LiteralPath $dstDir -File -Recurse -Force | ForEach-Object {
        $_.FullName.Substring($dstDir.Length + 1).Replace('\','/')
    })
    [Array]::Sort($relativeFiles, [StringComparer]::Ordinal)
    foreach ($relative in $relativeFiles) {
        $hash = (Get-FileHash -LiteralPath (Join-Path $dstDir $relative) -Algorithm SHA256).Hash.ToLowerInvariant()
        $digestText += "$hash  $relative`n"
    }
    $hasher = [Security.Cryptography.SHA256]::Create()
    try { $digest = [BitConverter]::ToString($hasher.ComputeHash([Text.Encoding]::UTF8.GetBytes($digestText))).Replace('-','').ToLowerInvariant() }
    finally { $hasher.Dispose() }
    if ("sha256:$digest" -cne $pin[0].packageDigest) { throw "Editing skill content mismatch for $sid" }
    $skillPins += $pin[0]
}
$skillReceipt = [ordered]@{ sourceCommit = $skillSourceLock.sourceCommit; assets = $skillPins }
[IO.File]::WriteAllText((Join-Path $skillsDstRoot 'source-lock.json'), ($skillReceipt | ConvertTo-Json -Depth 5))
