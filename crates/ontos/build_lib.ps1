# SPDX-License-Identifier: GPL-3.0-or-later
# Builds conduit_ontos.lib with static CRT (/MT) and strips intel_tex_2's prebuilt /MD ASTC encoder object.
param()
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
Push-Location $here
try {
    cargo build --release --target x86_64-pc-windows-msvc --lib
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
} finally {
    Pop-Location
}
$lib = Join-Path $here 'target\x86_64-pc-windows-msvc\release\conduit_ontos.lib'
$dead = llvm-ar t $lib | Where-Object { $_ -match 'kernel_astc_ispc|ispc_texcomp_astc' }
foreach ($m in $dead) {
    llvm-ar d $lib $m
}
Write-Host ("conduit_ontos.lib ready: {0:N2} MiB" -f ((Get-Item $lib).Length / 1MB))
