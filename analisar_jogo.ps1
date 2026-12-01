param([Parameter(Mandatory = $true)][string]$Iso)
$ErrorActionPreference = 'Stop'
$raizGT3 = $PSScriptRoot
$env:PATH = "$raizGT3\ferramentas\w64devkit\bin;$env:PATH"
$analisadorGT3 = "$raizGT3\build\ps2xAnalyzer\ps2_analyzer.exe"
if (-not (Test-Path -LiteralPath $analisadorGT3)) { throw 'Execute compilar_ferramentas.ps1 primeiro.' }
& python "$raizGT3\preparar_iso.py" $Iso
if ($LASTEXITCODE -ne 0) { throw 'Nao foi possivel extrair o executavel da ISO.' }
$jogoGT3 = Get-ChildItem -LiteralPath "$raizGT3\jogo" -Filter metadados.json -Recurse | Where-Object {
    (Get-Content -LiteralPath $_.FullName -Raw | ConvertFrom-Json).iso -eq (Resolve-Path -LiteralPath $Iso).Path
} | Select-Object -First 1
if (-not $jogoGT3) { throw 'Metadados da extracao nao encontrados.' }
$pastaGT3 = $jogoGT3.Directory.FullName
Push-Location $pastaGT3
try {
    & $analisadorGT3 'boot.elf' 'config.toml'
    if ($LASTEXITCODE -ne 0) { throw 'O analisador nao conseguiu processar este executavel.' }
} finally { Pop-Location }
Write-Host "Analise gravada em $pastaGT3\config.toml"
Write-Host 'A configuracao precisa de revisao e mapeamento de funcoes antes de tentar executar o jogo.'
