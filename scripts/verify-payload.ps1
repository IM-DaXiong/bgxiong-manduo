# The Windows PowerShell launcher can inherit a module path without Get-FileHash.
function Get-ManduoPayloadSha256([string]$FilePath) {
    $stream = [IO.File]::OpenRead($FilePath)
    try {
        $sha = [Security.Cryptography.SHA256]::Create()
        try { return [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-', '') }
        finally { $sha.Dispose() }
    } finally { $stream.Dispose() }
}

function Test-ManduoPayload([string]$Payload) {
    $r = [IO.File]::ReadAllText((Join-Path $Payload 'manduo.build.json')) | ConvertFrom-Json
    if ($r.sourceCommit -cnotmatch '^[a-f0-9]{40}$' -or !$r.requiredFiles -or !$r.executableSha256) { throw 'Invalid Manduo build receipt.' }
    foreach ($name in @($r.requiredFiles) + @('manduo-app.exe','manduo-cli.exe','manduo-mcp.exe','Qt6Quick.dll','platforms/qwindows.dll','mlt-7.dll')) {
        if ($name -match '(^|[\\/])\.\.?([\\/]|$)|^[\\/]|:' -or !(Test-Path -LiteralPath (Join-Path $Payload $name) -PathType Leaf)) {
            throw "Invalid or missing Manduo file: $name"
        }
    }
    foreach ($name in @('manduo-app.exe','manduo-cli.exe','manduo-mcp.exe')) {
        $hash = Get-ManduoPayloadSha256 (Join-Path $Payload $name)
        if ($hash -ne $r.programs.$name -or ($name -eq 'manduo-app.exe' -and $hash -ne $r.executableSha256)) {
            throw "Manduo digest mismatch: $name"
        }
    }
    if ($r.directorSha256 -and
        (Get-ManduoPayloadSha256 (Join-Path $Payload 'director.zh-CN.json')) -ne $r.directorSha256) {
        throw 'Manduo audio director rules digest mismatch.'
    }
    if ($r.speakerSha256 -and
        (Get-ManduoPayloadSha256 (Join-Path $Payload 'speaker.py')) -ne $r.speakerSha256) {
        throw 'Manduo speaker verification digest mismatch.'
    }
    # Older generations retain their original verification during rollback.
    if ($r.pythonLockSha256) {
        $root = Join-Path $Payload 'creator-python'
        $lockFile = Join-Path $root 'runner.lock.json'
        if ((Get-ManduoPayloadSha256 $lockFile) -ne $r.pythonLockSha256) { throw 'Python component lock changed.' }
        $lock = [IO.File]::ReadAllText($lockFile) | ConvertFrom-Json
        if ((Get-ManduoPayloadSha256 (Join-Path $root 'bgx-python-runner.exe')) -ne $lock.sha256 -or
            (Get-ManduoPayloadSha256 (Join-Path $root 'manduo-python-install.exe')) -ne $lock.installerSha256) {
            throw 'Python executable digest mismatch.'
        }
        foreach ($file in $lock.sdkFiles) {
            if ($file.path -cnotmatch '^bgxiong/[a-zA-Z0-9_]+\.py$' -or
                (Get-ManduoPayloadSha256 (Join-Path $root ('sdk/' + $file.path))) -ne $file.sha256) {
                throw 'Python SDK digest mismatch.'
            }
        }
    }
    return $r
}
