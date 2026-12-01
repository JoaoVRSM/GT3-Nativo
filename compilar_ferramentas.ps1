$ErrorActionPreference = 'Stop'
$raizGT3 = $PSScriptRoot
$cmakeGT3 = Get-ChildItem -LiteralPath "$raizGT3\ferramentas" -Directory -Filter 'cmake-*-windows-x86_64' | Select-Object -First 1
if (-not $cmakeGT3) { throw 'CMake ainda nao foi extraido.' }
$env:PATH = "$raizGT3\ferramentas\w64devkit\bin;$($cmakeGT3.FullName)\bin;$env:PATH"
$env:TEMP = "$raizGT3\temporarios"
$env:TMP = $env:TEMP
New-Item -ItemType Directory -Path $env:TEMP -Force | Out-Null
$cmakeExeGT3 = "$($cmakeGT3.FullName)\bin\cmake.exe"
& $cmakeExeGT3 -S "$raizGT3\PS2Recomp" -B "$raizGT3\build" -G 'MinGW Makefiles' '-DCMAKE_BUILD_TYPE=Release' '-DPS2X_BUILD_RUNTIME=OFF' '-DPS2X_BUILD_TEST=OFF' '-DPS2X_BUILD_STUDIO=OFF' '-DCMAKE_C_COMPILER=gcc' '-DCMAKE_CXX_COMPILER=g++' '-DCMAKE_C_FLAGS=-msse4.1' '-DCMAKE_CXX_FLAGS=-msse4.1' '-DCMAKE_POLICY_VERSION_MINIMUM=3.5'
if ($LASTEXITCODE -ne 0) { throw 'Falha ao configurar a compilacao.' }
& $cmakeExeGT3 --build "$raizGT3\build" --parallel 6
if ($LASTEXITCODE -ne 0) { throw 'Falha ao compilar as ferramentas.' }
Write-Host 'Analisador e recompilador compilados. O jogo ainda depende de uma ISO e adaptacao.'
