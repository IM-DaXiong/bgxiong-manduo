# Regression for the development command launcher under Windows PowerShell.
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
. (Join-Path $repo 'scripts/verify-payload.ps1')
$temp = Join-Path ([IO.Path]::GetTempPath()) ('manduo-verify-' + [guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $temp
try {
    $files = @('manduo-app.exe','manduo-cli.exe','manduo-mcp.exe','Qt6Quick.dll','platforms/qwindows.dll','mlt-7.dll',
        'director.zh-CN.json','speaker.py','creator-python/bgx-python-runner.exe','creator-python/manduo-python-install.exe',
        'creator-python/sdk/bgxiong/_worker.py')
    $hash = 'ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad'
    foreach ($name in $files) {
        $path = Join-Path $temp $name
        $null = [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($path))
        [IO.File]::WriteAllText($path, 'abc')
    }
    $lockPath = Join-Path $temp 'creator-python/runner.lock.json'
    $lock = @{sha256=$hash; installerSha256=$hash; sdkFiles=@(@{path='bgxiong/_worker.py'; sha256=$hash})}
    [IO.File]::WriteAllText($lockPath, ($lock | ConvertTo-Json -Depth 5))
    $receipt = @{sourceCommit=('a'*40); requiredFiles=$files; executableSha256=$hash;
        programs=@{'manduo-app.exe'=$hash;'manduo-cli.exe'=$hash;'manduo-mcp.exe'=$hash};
        directorSha256=$hash; speakerSha256=$hash; pythonLockSha256=(Get-ManduoPayloadSha256 $lockPath)}
    [IO.File]::WriteAllText((Join-Path $temp 'manduo.build.json'), ($receipt | ConvertTo-Json -Depth 6))
    function Get-FileHash { throw 'Unavailable in launcher environment' }
    $null = Test-ManduoPayload $temp
    foreach ($name in $files[0,1,2,6,7,8,9,10] + @('creator-python/runner.lock.json')) {
        $path = Join-Path $temp $name
        $bytes = [IO.File]::ReadAllBytes($path)
        [IO.File]::AppendAllText($path,'!')
        $rejected = $false
        try { $null = Test-ManduoPayload $temp }
        catch { if ($_.Exception.Message -notmatch 'digest mismatch|lock changed') { throw }; $rejected = $true }
        if (!$rejected) { throw "Not rejected: $name" }
        [IO.File]::WriteAllBytes($path,$bytes)
    }
    'PASS valid payload and 9 modified files'
} finally {
    $resolved = (Resolve-Path -LiteralPath $temp).Path
    if ([IO.Path]::GetFullPath($temp) -eq $resolved -and (Split-Path $resolved -Leaf) -match '^manduo-verify-[a-f0-9]{32}$') {
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
