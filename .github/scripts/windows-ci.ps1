# Build and test the Windows x64 plugins with MSVC and the static CRT.
$ErrorActionPreference = 'Stop'
$repoRoot = (Get-Location).Path

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw "vswhere not found at $vswhere" }
$vsPath = & $vswhere -latest -products * `
    -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
    -property installationPath | Select-Object -First 1
if (-not $vsPath) { throw 'Visual Studio with the C++ workload not found' }
$vsPath = $vsPath.Trim()

Import-Module (Join-Path $vsPath 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vsPath -SkipAutomaticLocation `
    -DevCmdArguments '-arch=x64 -host_arch=x64'
Set-Location $repoRoot

if (-not (Get-Command cmake -ErrorAction SilentlyContinue)) { throw 'cmake not found' }
if (-not (Get-Command ninja -ErrorAction SilentlyContinue)) { throw 'ninja not found' }

Write-Host '== tools'
& cmake --version
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& ninja --version
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$jobs = [Environment]::ProcessorCount

Write-Host '== configure (Windows x64, MSVC, static CRT)'
& cmake --preset release
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host '== build'
& cmake --build --preset release --parallel $jobs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host '== tests'
& ctest --preset release
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host '== validators'
& cmake --build --preset release --target validate --parallel $jobs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$vst3Bundle = 'build\release\FMVibe.vst3'
$vst3 = $null
if (Test-Path $vst3Bundle) {
    $vst3 = Get-ChildItem $vst3Bundle -Recurse -File |
        Where-Object { $_.Name -like '*.vst3' } | Select-Object -First 1
}
if ($vst3 -and (Get-Command dumpbin -ErrorAction SilentlyContinue)) {
    Write-Host "== imports: $($vst3.FullName)"
    & dumpbin /imports $vst3.FullName | Select-String -Pattern '\.dll' |
        ForEach-Object { $_.Line.Trim() } | Sort-Object -Unique
    Write-Host '== PE versions'
    & dumpbin /headers $vst3.FullName |
        Select-String 'operating system version|subsystem version'
}

# Export-table audit: the VST3 module exposes only its host entry points and
# the CLAP module only clap_entry, matching the Linux version scripts.
function Get-Exports([string] $path) {
    $reader = Get-Command llvm-readobj -ErrorAction SilentlyContinue
    if ($reader) {
        $lines = @(& $reader.Source --coff-exports $path)
        foreach ($line in $lines) {
            $m = [regex]::Match($line, '^\s*Name:\s*(\S+)\s*$')
            if ($m.Success) { $m.Groups[1].Value }
        }
        return
    }
    $dumpbin = Get-Command dumpbin -ErrorAction SilentlyContinue
    if (-not $dumpbin) { throw 'neither llvm-readobj nor dumpbin found' }
    $lines = @(& $dumpbin.Source /nologo /exports $path)
    foreach ($line in $lines) {
        $m = [regex]::Match($line, '^\s*\d+\s+[0-9A-Fa-f]+\s+[0-9A-Fa-f]+\s+(\S+)\s*$')
        if ($m.Success) { $m.Groups[1].Value }
    }
}

function Find-PluginDll([string] $label, [string] $path) {
    if (-not (Test-Path -LiteralPath $path)) { throw "$label not found at $path" }
    $item = Get-Item -LiteralPath $path
    if (-not $item.PSIsContainer) {
        Write-Host "== $label file: $($item.FullName)"
        return $item
    }
    $dll = Get-ChildItem -LiteralPath $path -Recurse -File -Force |
        Where-Object { $_.Extension -ieq '.vst3' } | Select-Object -First 1
    if (-not $dll) { throw "${label}: no .vst3 DLL under $path" }
    Write-Host "== $label file: $($dll.FullName)"
    return $dll
}

function Assert-Exports([string] $label, $file, [string[]] $expected) {
    if (-not $file) { throw "$label DLL not found" }
    $actual = @(Get-Exports $file.FullName | Sort-Object -Unique)
    Write-Host "== exports ($label): $($actual -join ', ')"
    $unexpected = @($actual | Where-Object { $_ -notin $expected })
    $missing = @($expected | Where-Object { $_ -notin $actual })
    if ($unexpected.Count -gt 0) {
        throw "$label has unexpected exports: $($unexpected -join ', ')"
    }
    if ($missing.Count -gt 0) {
        throw "$label is missing exports: $($missing -join ', ')"
    }
}

if ((Get-Command llvm-readobj -ErrorAction SilentlyContinue) -or (Get-Command dumpbin -ErrorAction SilentlyContinue)) {
    $vst3File = Find-PluginDll 'VST3' 'build\release\FMVibe.vst3'
    $clap = Find-PluginDll 'CLAP' 'build\release\FMVibe.clap'
    Assert-Exports 'VST3' $vst3File @('GetPluginFactory', 'InitDll', 'ExitDll')
    Assert-Exports 'CLAP' $clap @('clap_entry')
} else {
    Write-Warning 'neither llvm-readobj nor dumpbin found; skipping the export audit'
}

$distRoot = Join-Path $PWD 'dist'
$dist = Join-Path $distRoot 'FMVibe'
if (Test-Path $dist) { Remove-Item -Recurse -Force $dist }
New-Item -ItemType Directory -Force -Path $dist | Out-Null
Copy-Item -Recurse -Force 'build\release\FMVibe.vst3' $dist
Copy-Item -Force 'build\release\FMVibe.clap' $dist
Compress-Archive -Path $dist `
    -DestinationPath (Join-Path $distRoot 'FMVibe-windows-x64.zip') -Force
Write-Host '== packaged dist\FMVibe-windows-x64.zip'
