$ErrorActionPreference = 'Stop'
$raizGT3 = $PSScriptRoot
$env:PATH = "$raizGT3\ferramentas\w64devkit\bin;$env:PATH"
$env:TEMP = "$raizGT3\temporarios"
$env:TMP = $env:TEMP
$cmakeGT3 = "$raizGT3\ferramentas\cmake-4.4.4-windows-x86_64\bin\cmake.exe"
$jobsGT3 = [Math]::Max(1, [Environment]::ProcessorCount)
& $cmakeGT3 -S "$raizGT3\PS2Recomp" -B "$raizGT3\build" '-DPS2X_BUILD_RUNTIME=ON' '-DPS2X_ENABLE_DEBUG_UI=OFF' '-DPS2X_ENABLE_FFMPEG=OFF' '-DPS2X_ENABLE_AGRESSIVE_LOGS=OFF' '-DFETCHCONTENT_UPDATES_DISCONNECTED=ON' "-DGT3_GENERATED_DIR=$raizGT3/jogo/1d3a9010cda8/core-refinado-output" '-DPS2X_RUNNER_UNITY_BUILD_BATCH_SIZE=64'
if ($LASTEXITCODE -ne 0) { throw 'Falha na configuracao.' }
Write-Host "Compilando com $jobsGT3 tarefas paralelas."
& $cmakeGT3 --build "$raizGT3\build" --target ps2EntryRunner --parallel $jobsGT3
if ($LASTEXITCODE -ne 0) { throw 'Falha na compilacao do prototipo.' }
Write-Host 'Prototipo compilado. Isso ainda nao comprova que o jogo funciona.'
