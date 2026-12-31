param(
    [Parameter(Mandatory)][string]$Build,
    [Parameter(Mandatory)][string]$Payload,
    [switch]$Release
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$lockFile = Join-Path $repo 'contracts/program/runner.lock.json'
$lock = [IO.File]::ReadAllText($lockFile) | ConvertFrom-Json
if ($lock.schemaVersion -ne 1 -or $lock.version -cne '0.2.0' -or $lock.platform -ne 'windows-x64' -or
    $lock.pythonVersion -ne '3.12.13-20260310' -or !$lock.sdkFiles) { throw 'Invalid Python component lock.' }
# A standalone build can use a previously verified bundle. No live network or PATH discovery.
$bundle = Join-Path $Build 'creator-python'
if (Test-Path -LiteralPath $bundle -PathType Container) {
    $runner = Join-Path $bundle 'bgx-python-runner.exe'
    $sdk = Join-Path $bundle 'sdk'
    $installer = Join-Path $bundle 'manduo-python-install.exe'
} else {
    $hostRepo = Join-Path (Split-Path -Parent $repo) 'bgxiong-ai-story'
    $runner = Join-Path $hostRepo 'build/creator-python/target/release/bgx-python-runner.exe'
    $sdk = Join-Path $hostRepo 'packages/creator-client/v1/clients/python'
    $installer = Join-Path $repo 'build/py31/install/release/manduo-python-install.exe'
}
$names = @($lock.sdkFiles | ForEach-Object { $_.path })
if ($names.Count -ne @($names | Sort-Object -Unique).Count -or
    $names -cnotcontains 'bgxiong/_operations.py' -or $names -cnotcontains 'bgxiong/__init__.py' -or
    $names -cnotcontains 'bgxiong/_worker.py') { throw 'Missing or duplicate SDK module.' }
$inventoryText = ($lock.sdkFiles | ForEach-Object { "$($_.path)`t$($_.sha256)`n" }) -join ''
$hasher = [Security.Cryptography.SHA256]::Create()
try { $digest = [BitConverter]::ToString($hasher.ComputeHash([Text.Encoding]::UTF8.GetBytes($inventoryText))).Replace('-', '') }
finally { $hasher.Dispose() }
if ($digest -ne $lock.sdkSha256) { throw 'Invalid SDK inventory digest.' }
$dest = (New-Item -ItemType Directory -Path (Join-Path $Payload 'creator-python')).FullName
function Copy-PinnedFile([string]$Source, [string]$Relative, [string]$Digest) {
    $file = Join-Path $dest $Relative
    Copy-Item -LiteralPath $Source -Destination $file -ErrorAction Stop
    if ($Digest -notmatch '^[0-9a-f]{64}$' -or (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -ne $Digest) {
        throw "Python component digest mismatch: $Relative"
    }
    if ($file.EndsWith('.exe')) {
        $status = (Get-AuthenticodeSignature -LiteralPath $file).Status
        if ($status -ne 'Valid' -and ($Release -or $status -ne 'NotSigned')) {
            throw "Invalid Python component signature ($status): $Relative"
        }
    }
}
Copy-PinnedFile $runner 'bgx-python-runner.exe' $lock.sha256
Copy-PinnedFile $installer 'manduo-python-install.exe' $lock.installerSha256
New-Item -ItemType Directory -Path (Join-Path $dest 'sdk/bgxiong') -Force | Out-Null
foreach ($item in $lock.sdkFiles) {
    if ($item.path -cnotmatch '^bgxiong/[a-zA-Z0-9_]+\.py$') { throw 'Invalid SDK file path.' }
    Copy-PinnedFile (Join-Path $sdk $item.path) ('sdk/' + $item.path) $item.sha256
}
Copy-Item -LiteralPath $lockFile -Destination $dest
