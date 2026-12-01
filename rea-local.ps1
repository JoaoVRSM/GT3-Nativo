param(
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]] $ReaArgs
)

$projectRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$env:GHIDRA_INSTALL_DIR = Join-Path $projectRoot 'ferramentas\ghidra_12.1.4_PUBLIC'
$env:JAVA_HOME = Join-Path $projectRoot 'ferramentas\jdk-21.0.12.1+1'
$env:TEMP = Join-Path $projectRoot 'temporarios'
$env:TMP = $env:TEMP
$env:GHIDRA_HEADLESS_MAXMEM = '1G'
$env:REA_GHIDRA_STARTUP_TIMEOUT_MS = '300000'

$rizin = Join-Path $projectRoot 'ferramentas\rizin-v0.9.1\rizin-win-installer-clang_cl-64\bin\rizin.exe'
if (Test-Path -LiteralPath $rizin) {
    $env:REA_RIZIN_COMMAND = $rizin
}

$entry = Join-Path $projectRoot 'rea-tools\node_modules\rea-agents\scripts\rea.mjs'
if (-not (Test-Path -LiteralPath $entry)) {
    throw 'REA local nao encontrado. Instale rea-agents em rea-tools.'
}

& node $entry @ReaArgs
exit $LASTEXITCODE
