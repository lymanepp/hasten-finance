# SPDX-License-Identifier: GPL-3.0-or-later
# Builds, tests and runs Hasten with MSVC. Started by tools/dev/run-windows
# from WSL, but it also works on its own from PowerShell.
param(
    [Parameter(Mandatory)][ValidateSet('build', 'test', 'app', 'prototype', 'deploy')][string]$Command,
    [ValidateSet('release', 'debug')][string]$Kind = 'release',
    [Parameter(Mandatory)][string]$Work,
    [Parameter(ValueFromRemainingArguments)][string[]]$AppArgs = @()
)
$ErrorActionPreference = 'Stop'

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw 'Build Tools for Visual Studio was not found. See the README.' }
$vs = & $vswhere -products * -latest -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'The MSVC C++ compiler was not found. See the README.' }
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

# HASTEN_QT overrides the newest C:\Qt\6.12.x\msvc2022_64.
$qt = $env:HASTEN_QT
if (-not $qt) {
    $qt = Get-ChildItem 'C:\Qt' -Directory -Filter '6.12.*' -ErrorAction SilentlyContinue |
        Sort-Object { [version]$_.Name } -Descending |
        ForEach-Object { Join-Path $_.FullName 'msvc2022_64' } |
        Where-Object { Test-Path $_ } | Select-Object -First 1
}
if (-not $qt) { throw 'Qt 6.12 for MSVC 2022 was not found under C:\Qt. See the README.' }
$env:PATH = "$qt\bin;$env:PATH"

function Invoke-Checked([string]$Exe, [string[]]$Arguments) {
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

$src = Join-Path $Work 'src'
$build = Join-Path $Work "build\$Kind"
$type = if ($Kind -eq 'debug') { 'Debug' } else { 'Release' }
Invoke-Checked cmake @('-S', $src, '-B', $build, '-G', 'Ninja', "-DCMAKE_BUILD_TYPE=$type",
    "-DCMAKE_PREFIX_PATH=$qt", '--log-level=WARNING')
Invoke-Checked cmake @('--build', $build)

# GUI programs start and return at once; the window stays open on Windows.
switch ($Command) {
    'test' { Invoke-Checked ctest @('--test-dir', $build, '--output-on-failure') }
    'app' { & (Join-Path $build 'src\app\hasten.exe') @AppArgs }
    'prototype' { & (Join-Path $build 'prototypes\register\register_prototype.exe') @AppArgs }
    'deploy' {
        # A folder that runs anywhere: the programs plus the Qt and MSVC
        # runtime files they need, so they open with a double-click.
        $deploy = Join-Path $Work "deploy\$Kind"
        if (Test-Path $deploy) { Remove-Item $deploy -Recurse -Force }
        New-Item -ItemType Directory $deploy | Out-Null
        foreach ($exe in @('src\app\hasten.exe', 'prototypes\register\register_prototype.exe')) {
            $path = Join-Path $build $exe
            if (-not (Test-Path $path)) { continue }
            Copy-Item $path $deploy
            Invoke-Checked (Join-Path $qt 'bin\windeployqt.exe') @('--no-compiler-runtime', '--no-translations',
                '--no-opengl-sw', '--no-system-d3d-compiler', '--verbose', '0', (Join-Path $deploy (Split-Path $path -Leaf)))
        }
        # The MSVC runtime DLLs go beside the programs, so nothing needs installing.
        $crt = Get-ChildItem (Join-Path $env:VCToolsRedistDir 'x64') -Directory -Filter 'Microsoft.VC*.CRT' |
            Select-Object -First 1
        if (-not $crt) { throw 'The MSVC runtime files were not found.' }
        Copy-Item (Join-Path $crt.FullName '*.dll') $deploy
        Write-Host "Deployed to $deploy"
    }
}
