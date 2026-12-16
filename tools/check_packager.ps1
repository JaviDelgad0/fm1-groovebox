# Comprueba que nuestro empaquetador en Python (tools/fm1_package.py)
# produce exactamente el mismo .fwsc que el original de M-VAVE (Package.cs).
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$sdk = Join-Path $root 'fm1open/sdk'
$app = [IO.File]::ReadAllBytes((Join-Path $root 'build/app.bin'))
$product = ([regex]::Match([IO.File]::ReadAllText((Join-Path $root 'fm1open/app/version.h')),
    '#define FM1_UPDATE_PRODUCT "([^"]+)"')).Groups[1].Value
Add-Type -Path (Join-Path $sdk 'Package.cs')
$reference = Join-Path ([IO.Path]::GetTempPath()) 'reference.fwsc'
[FM1.Package]::Create($app, (Join-Path $sdk 'tools/pack'), $reference, 536576, $product) | Out-Null
$ours = Get-ChildItem (Join-Path $root 'build') -Filter '*.fwsc' | Select-Object -First 1
$a = (Get-FileHash $reference -Algorithm SHA256).Hash
$b = (Get-FileHash $ours.FullName -Algorithm SHA256).Hash
if ($a -ne $b) { throw "El empaquetador de Python no coincide con Package.cs ($a vs $b)" }
Write-Host "Empaquetador verificado: idéntico al oficial ($a)"
