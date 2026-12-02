param(
    [switch]$Cmd
)

$ErrorActionPreference = "Stop"

$vswhere = $null

foreach ($root in @(
    ${env:ProgramFiles(x86)},
    $env:ProgramFiles
)) {
    if (-not $root) {
        continue
    }

    $candidate = Join-Path $root `
        "Microsoft Visual Studio\Installer\vswhere.exe"

    if (Test-Path -LiteralPath $candidate -PathType Leaf) {
        $vswhere = $candidate
        break
    }
}

if (-not $vswhere) {
    $vswhere = (
        Get-Command vswhere.exe -CommandType Application `
            -ErrorAction SilentlyContinue |
        Select-Object -First 1
    ).Source
}

if (-not $vswhere) {
    throw "Unable to locate vswhere.exe. Install Visual Studio or Build Tools."
}

$installations = & $vswhere `
    -products "*" `
    -prerelease `
    -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
    -property installationPath

if ($LASTEXITCODE -ne 0) {
    throw "Visual Studio discovery failed."
}

$devShell = $null

foreach ($installation in $installations) {
    $candidate = Join-Path $installation `
        "Common7\Tools\Launch-VsDevShell.ps1"

    if (Test-Path -LiteralPath $candidate -PathType Leaf) {
        $devShell = $candidate
        break
    }
}

if (-not $devShell) {
    throw "No compatible Visual Studio C++ installation found."
}

& $devShell `
    -Arch amd64 `
    -HostArch amd64 `
    -SkipAutomaticLocation

if ($env:VSCMD_ARG_TGT_ARCH -notin @("x64", "amd64")) {
    throw "Failed to initialize the x64 developer environment."
}

if ($Cmd) {
    & $env:ComSpec /d /k
}

$llvm = Join-Path $PSScriptRoot `
    "..\build\winand\devtools\bin\llvm\bin"

if (Test-Path -LiteralPath $llvm -PathType Container) {
    $env:Path = "$(Resolve-Path $llvm);$env:Path"
}
