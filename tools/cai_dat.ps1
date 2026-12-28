# Cai cong cu can thiet cho du an tren Windows 10/11.
$ErrorActionPreference = 'Stop'

function Update-PathVariable {
    $env:Path = [Environment]::GetEnvironmentVariable('Path', 'Machine') + ';' + [Environment]::GetEnvironmentVariable('Path', 'User')
}

if (-not (Get-Command winget -ErrorAction SilentlyContinue)) {
    Write-Host 'May chua co winget. Hay cai "App Installer" tu Microsoft Store roi chay lai file nay.' -ForegroundColor Red
    exit 1
}

$packages = @(
    @{ Id = 'Git.Git'; Name = 'Git'; Check = { [bool](Get-Command git -ErrorAction SilentlyContinue) } },
    @{ Id = 'Python.Python.3.12'; Name = 'Python 3.12'; Check = { try { & py -3.12 --version *> $null; $LASTEXITCODE -eq 0 } catch { $false } } },
    @{ Id = 'Microsoft.VisualStudioCode'; Name = 'VS Code'; Check = { [bool](Get-Command code -ErrorAction SilentlyContinue) } }
)
foreach ($package in $packages) {
    if (& $package.Check) { Write-Host "[co san] $($package.Name)" -ForegroundColor Green; continue }
    Write-Host "[dang cai] $($package.Name)" -ForegroundColor Yellow
    winget install --id $package.Id --exact --source winget --accept-package-agreements --accept-source-agreements
    Update-PathVariable
    if (-not (& $package.Check)) {
        Write-Host "Chua thay $($package.Name). Dong cua so nay, khoi dong lai may roi chay lai CAI_DAT.bat." -ForegroundColor Red
        exit 1
    }
}

$root = Split-Path -Parent $PSScriptRoot
$venv = Join-Path $root '.venv'
if (-not (Test-Path (Join-Path $venv 'Scripts\python.exe'))) { & py -3.12 -m venv $venv }
& (Join-Path $venv 'Scripts\python.exe') -m pip install --upgrade pip platformio
if ($LASTEXITCODE -ne 0) { Write-Host 'Khong cai duoc PlatformIO. Hay kiem tra mang.' -ForegroundColor Red; exit 1 }

$include = Join-Path $root 'firmware\node_main\include'
if (-not (Test-Path (Join-Path $include 'secrets.h'))) {
    Copy-Item (Join-Path $include 'secrets.h.example') (Join-Path $include 'secrets.h')
    Write-Host 'Da tao firmware\node_main\include\secrets.h - hay mo file va dien token CoreIOT.' -ForegroundColor Cyan
}
Write-Host 'Xong. Buoc tiep theo: xem README.md' -ForegroundColor Green
