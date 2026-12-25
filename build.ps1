[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$GameDir,
    [switch]$Package,
    [string]$RuntimeZip,
    [string]$Zig = 'zig'
)
$ErrorActionPreference = 'Stop'
$game = (Get-Item -LiteralPath $GameDir).FullName
$exe = Join-Path $game 'Speed.exe'
if (!(Test-Path -LiteralPath $exe -PathType Leaf)) { throw 'Speed.exe is missing.' }
if ($RuntimeZip) {
    if (!$Package) { throw '-RuntimeZip is used with -Package.' }
    $RuntimeZip = (Get-Item -LiteralPath $RuntimeZip).FullName
}
$compiler = (Get-Command -Name $Zig -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source
$python = (Get-Command python -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source

Push-Location $PSScriptRoot
try {
    $output = Join-Path $PSScriptRoot 'build/mod'
    if ([IO.Path]::GetFullPath($output) -eq $game.TrimEnd('\')) { throw 'Choose a game folder outside the build output.' }
    foreach ($folder in 'scripts', 'FrontEnd', 'fx') {
        [IO.Directory]::CreateDirectory((Join-Path $output $folder)) | Out-Null
    }
    & $python src/build_sdl.py $output
    if ($LASTEXITCODE) { throw 'SDL3 setup failed' }
    $compileArgs = @(
        '-target', 'x86-windows-gnu', '-O2', '-Wall', '-shared',
        'src/circuit.c', 'src/world_views.c', 'src/local_input.c', 'src/gamepads.c', 'src/diagnostics.c', 'src/rumble.c', '-Ibuild/sdl3/include',
        'build/sdl3/libSDL3.dll.a', 'src/local_camera.c', 'src/local_menu.c', 'src/local_garage.c', 'src/split_options.c',
        '-lcfgmgr32', '-lcomctl32', '-lxinput9_1_0', '-lbcrypt'
    )
    & $compiler cc @compileArgs src/layout_loader.c -o build/NFSU.LocalCircuit.asi
    if ($LASTEXITCODE) { throw 'ASI compilation failed' }
    & $compiler cc @compileArgs -DNFSU_EU_LAYOUT -o build/NFSU.LocalCircuit.EU.dll
    if ($LASTEXITCODE) { throw 'ASI compilation failed' }
    & $python src/build_menu.py $game $output
    if ($LASTEXITCODE) { throw 'Front-end build failed' }
    & $python src/build_lights.py $game $output
    if ($LASTEXITCODE) { throw 'Road shader build failed' }
    Copy-Item -LiteralPath build/NFSU.LocalCircuit.asi,build/NFSU.LocalCircuit.EU.dll -Destination (Join-Path $output 'scripts')
    Write-Output "Built mod files in $output"
    if ($Package) {
        $arguments = @('src/package_mod.py')
        if ($RuntimeZip) { $arguments += @('--runtime-zip', $RuntimeZip) }
        & $python @arguments
        if ($LASTEXITCODE) { throw 'Mod packaging failed' }
    }
} finally { Pop-Location }

