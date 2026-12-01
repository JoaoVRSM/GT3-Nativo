# Script de deploy automatico do GT3 Online + Relay UDP no Fly.io (Sao Paulo - gru)
$ErrorActionPreference = "Stop"

$OnlineDir = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $OnlineDir

function Find-Fly {
    $cmd = Get-Command flyctl, fly -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($cmd) { return $cmd.Source }
    $defaultPath = Join-Path $env:USERPROFILE ".fly\bin\flyctl.exe"
    if (Test-Path $defaultPath) { return $defaultPath }
    return $null
}

$fly = Find-Fly
if (-not $fly) {
    Write-Host "[GT3-FLY] Instalando Fly.io CLI (flyctl)..." -ForegroundColor Cyan
    pwsh -Command "iwr https://fly.io/install.ps1 -useb | iex" 2>$null
    if (-not (Find-Fly)) {
        iwr https://fly.io/install.ps1 -useb | iex
    }
    $fly = Find-Fly
    if (-not $fly) {
        throw "Nao foi possivel localizar flyctl apos a instalacao. Reabra o PowerShell e execute novamente."
    }
}

Write-Host "[GT3-FLY] Verificando login na sua conta Fly.io..." -ForegroundColor Cyan
& $fly auth whoami 2>$null
if ($LASTEXITCODE -ne 0) {
    Write-Host "[GT3-FLY] Abrindo login do Fly.io no navegador..." -ForegroundColor Yellow
    & $fly auth login
}

$appName = Read-Host "Nome do app no Fly.io (Enter para 'gt3-nativo-online-' + aleatorio)"
if ([string]::IsNullOrWhiteSpace($appName)) {
    $suffix = -join ((48..57) + (97..122) | Get-Random -Count 5 | ForEach-Object { [char]$_ })
    $appName = "gt3-nativo-online-$suffix"
}

# Atualiza o nome do app no fly.toml
$tomlPath = Join-Path $OnlineDir "fly.toml"
$toml = Get-Content $tomlPath -Raw
$toml = [regex]::Replace($toml, '(?m)^app\s*=\s*".*"$', "app = `"$appName`"")
Set-Content -Path $tomlPath -Value $toml -Encoding UTF8

Write-Host "[GT3-FLY] Criando app '$appName' em Sao Paulo (gru)..." -ForegroundColor Cyan
& $fly apps create $appName 2>$null

Write-Host "[GT3-FLY] Alocando IPv4 dedicado (obrigatorio para Relay UDP sem VPN)..." -ForegroundColor Cyan
& $fly ips allocate-v4 --yes -a $appName

Write-Host "[GT3-FLY] Criando volume persistente SQLite (1 GB) em gru..." -ForegroundColor Cyan
& $fly volumes create gt3_online_data --region gru --size 1 --yes -a $appName 2>$null

Write-Host "[GT3-FLY] Fazendo deploy do servidor GT3 Online..." -ForegroundColor Cyan
& $fly deploy -a $appName --yes

$hostDomain = "$appName.fly.dev"
$cfgPath = Join-Path $OnlineDir "server_address.txt"
@"
# Configurado automaticamente pelo deploy_flyio.ps1 (SEM VPN / SEM Radmin!)
HTTP_SERVER=${hostDomain}:8765
UDP_RELAY=${hostDomain}:13950
"@ | Set-Content -Path $cfgPath -Encoding UTF8

Write-Host ""
Write-Host "=======================================================================" -ForegroundColor Green
Write-Host " SERVIDOR GT3 ONLINE NO AR EM SAO PAULO (FLY.IO)!" -ForegroundColor Green
Write-Host "   HTTP: ${hostDomain}:8765" -ForegroundColor Yellow
Write-Host "   UDP:  ${hostDomain}:13950" -ForegroundColor Yellow
Write-Host "   online\server_address.txt atualizado automaticamente!" -ForegroundColor Green
Write-Host " Agora e so mandar a pasta pro seu amigo e clicar em JOGAR_HUB_ONLINE_GT3.cmd!" -ForegroundColor Cyan
Write-Host "=======================================================================" -ForegroundColor Green
