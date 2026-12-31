function Test-ManduoPayload([string]$Payload) {
    $r = [IO.File]::ReadAllText((Join-Path $Payload 'manduo.build.json')) | ConvertFrom-Json
    if ($r.sourceCommit -cnotmatch '^[a-f0-9]{40}$' -or !$r.requiredFiles -or !$r.executableSha256) { throw 'Invalid Manduo build receipt.' }
    foreach ($name in @($r.requiredFiles) + @('manduo-app.exe','manduo-cli.exe','manduo-mcp.exe','Qt6Quick.dll','platforms/qwindows.dll','mlt-7.dll')) {
        if ($name -match '(^|[\\/])\.\.?([\\/]|$)|^[\\/]|:' -or !(Test-Path -LiteralPath (Join-Path $Payload $name) -PathType Leaf)) {
            throw "Invalid or missing Manduo file: $name"
        }
    }
    foreach ($name in @('manduo-app.exe','manduo-cli.exe','manduo-mcp.exe')) {
        $stream = [IO.File]::OpenRead((Join-Path $Payload $name))
        $sha = [Security.Cryptography.SHA256]::Create()
        try { $hash = [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-', '') }
        finally { $sha.Dispose(); $stream.Dispose() }
        if ($hash -ne $r.programs.$name -or ($name -eq 'manduo-app.exe' -and $hash -ne $r.executableSha256)) {
            throw "Manduo digest mismatch: $name"
        }
    }
    if ($r.directorSha256 -and
        (Get-FileHash -LiteralPath (Join-Path $Payload 'director.zh-CN.json')).Hash -ne $r.directorSha256) {
        throw 'Manduo audio director rules digest mismatch.'
    }
    if ($r.speakerSha256 -and
        (Get-FileHash -LiteralPath (Join-Path $Payload 'speaker.py')).Hash -ne $r.speakerSha256) {
        throw 'Manduo speaker verification digest mismatch.'
    }
    # Older generations retain their original verification during rollback.
    if ($r.pythonLockSha256) {
        $root = Join-Path $Payload 'creator-python'
        $lockFile = Join-Path $root 'runner.lock.json'
        if ((Get-FileHash -LiteralPath $lockFile).Hash -ne $r.pythonLockSha256) { throw 'Python component lock changed.' }
        $lock = [IO.File]::ReadAllText($lockFile) | ConvertFrom-Json
        if ((Get-FileHash -LiteralPath (Join-Path $root 'bgx-python-runner.exe')).Hash -ne $lock.sha256 -or
            (Get-FileHash -LiteralPath (Join-Path $root 'manduo-python-install.exe')).Hash -ne $lock.installerSha256) {
            throw 'Python executable digest mismatch.'
        }
        foreach ($file in $lock.sdkFiles) {
            if ($file.path -cnotmatch '^bgxiong/[a-zA-Z0-9_]+\.py$' -or
                (Get-FileHash -LiteralPath (Join-Path $root ('sdk/' + $file.path))).Hash -ne $file.sha256) {
                throw 'Python SDK digest mismatch.'
            }
        }
    }
    return $r
}
