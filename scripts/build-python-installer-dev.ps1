# Build the development-only helper from locked, tracked inputs. Never sign or install it.
param([Parameter(Mandatory)][string]$Build)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$pin = [IO.File]::ReadAllText((Join-Path $repo 'contracts/program/installer.dev.json')) | ConvertFrom-Json
if ($pin.sha256 -cnotmatch '^[0-9a-f]{64}$' -or (rustc -V) -cne $pin.rustc -or (cargo -V) -cne $pin.cargo) {
    throw 'Expected the pinned development installer toolchain.'
}
$buildRoot = (Resolve-Path -LiteralPath $Build).ProviderPath
$target = Join-Path $buildRoot 'installer-dev'
$workspace = Join-Path $buildRoot ('installer-inputs-' + [Guid]::NewGuid().ToString('N'))
$oldFlags = $env:CARGO_ENCODED_RUSTFLAGS
$compiler = (rustc --print sysroot).Trim()
$cargoHome = if ($env:CARGO_HOME) { $env:CARGO_HOME } else { Join-Path $env:USERPROFILE '.cargo' }
$cargoHome = (Resolve-Path -LiteralPath $cargoHome).ProviderPath
function Export-PinnedTree([string]$name, [string]$path, [string]$tree) {
    # A reviewed snapshot can be checked out as manduo-test-<commit>.
    # Only the exported workspace requires the canonical directory name.
    $source = if ($name -ceq 'bgxiong-manduo') { $repo } else { Join-Path (Split-Path -Parent $repo) $name }
    if ((git -C $source rev-parse "HEAD:$path") -cne $tree) { throw "Unexpected input tree for $name/$path" }
    git -C $source diff --quiet HEAD -- $path
    if ($LASTEXITCODE) { throw "Uncommitted inputs for $name/$path" }
    $prefix = (Join-Path $workspace $name).Replace('\','/') + '/'
    $files = git -C $source ls-files -- $path
    if ($LASTEXITCODE -or !$files) { throw "Missing inputs for $name/$path" }
    # Manduo was frozen with Windows checkout endings. The shared download
    # core and embedded policy use LF, also in sparse snapshots without attributes.
    $crlf = if ($name -ceq 'bgxiong-manduo') { 'true' } else { 'false' }
    git -C $source -c "core.autocrlf=$crlf" checkout-index "--prefix=$prefix" -- $files
    if ($LASTEXITCODE) { throw "Could not export $name/$path" }
}
try {
    # Without a common workspace Cargo puts absolute sibling dependency paths
    # into crate identities even if the compiler remaps its debug paths.
    Export-PinnedTree 'bgxiong-manduo' 'scripts/python-install' $pin.installerTree
    Export-PinnedTree 'bgxiong-ai-story' 'packages/component-download-core' $pin.downloadCoreTree
    Export-PinnedTree 'bgxiong-ai-story' 'src-tauri/resources/runtime-manifests/sources/download-policy.json' $pin.policyBlob
    $workspaceManifest = @'
[workspace]
resolver = "2"
members = ["bgxiong-manduo/scripts/python-install"]
exclude = ["bgxiong-ai-story/packages/component-download-core"]
'@
    [IO.File]::WriteAllText((Join-Path $workspace 'Cargo.toml'), $workspaceManifest)
    Copy-Item -LiteralPath (Join-Path $workspace 'bgxiong-manduo/scripts/python-install/Cargo.lock') -Destination $workspace
    $env:CARGO_ENCODED_RUSTFLAGS = @('-C','link-arg=/Brepro','-C','link-arg=/DEBUG:NONE',
        "--remap-path-prefix=$workspace=/workspace", "--remap-path-prefix=$cargoHome=/cargo",
        "--remap-path-prefix=$compiler=/rustup", "--remap-path-prefix=$target=/target") -join [char]31
    Push-Location (Join-Path $workspace 'bgxiong-manduo')
    try {
        cargo build --manifest-path scripts/python-install/Cargo.toml --locked --offline --release --jobs 3 --target x86_64-pc-windows-msvc --target-dir $target
        if ($LASTEXITCODE) { throw 'Installer build failed.' }
    } finally { Pop-Location }
    $exe = Join-Path $target 'x86_64-pc-windows-msvc/release/manduo-python-install.exe'
    if ((Get-FileHash -LiteralPath $exe).Hash -ne $pin.sha256) { throw 'Unexpected development installer digest.' }
    Write-Output $exe
} finally {
    $env:CARGO_ENCODED_RUSTFLAGS = $oldFlags
    if (Test-Path -LiteralPath $workspace) {
        $resolved = (Resolve-Path -LiteralPath $workspace).ProviderPath
        if ($resolved -ceq $workspace -and (Split-Path -Parent $resolved) -ceq $buildRoot) {
            Remove-Item -LiteralPath $resolved -Recurse -Force
        }
    }
}
