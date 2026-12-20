[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [ValidateSet("server", "client")]
    [string]$TargetType
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$tooth = Get-Content -Path (Join-Path $PSScriptRoot "..\tooth.json") -Raw -Encoding UTF8 | ConvertFrom-Json
$variantLabel = if ($TargetType -eq "server") { "" } else { "client" }
$variant = @($tooth.variants | Where-Object { $_.label -eq $variantLabel }) | Select-Object -First 1
if ($null -eq $variant) {
    throw "tooth.json does not define a '$variantLabel' variant."
}

$dependencyName = if ($TargetType -eq "server") {
    "github.com/LiteLDev/LeviLamina"
}
else {
    "github.com/LiteLDev/LeviLamina#client"
}

$declaredVersion = [string]$variant.dependencies.$dependencyName
if ([string]::IsNullOrWhiteSpace($declaredVersion)) {
    throw "tooth.json does not declare the LeviLamina dependency for '$TargetType'."
}

$xmakeExtra  = "{configs={target_type='$TargetType'}}"
$xmakeOutput = xmake require --info --format=json "--extra=$xmakeExtra" levilamina 2>&1 | Out-String
$cleanOutput = [regex]::Replace($xmakeOutput, "\x1B\[[0-?]*[ -/]*[@-~]", "")
$jsonStart = $cleanOutput.IndexOf("[")
if ($jsonStart -lt 0) {
    throw "Could not read the LeviLamina package information from xmake."
}

$packageInfo = $cleanOutput.Substring($jsonStart) | ConvertFrom-Json
$resolved = @($packageInfo | Where-Object {
        $_.require -eq "levilamina" -and $_.requires.configs.target_type -eq $TargetType
    }) | Select-Object -First 1
if ($null -eq $resolved) {
    throw "Could not find the resolved LeviLamina package for target '$TargetType'."
}

$resolvedVersion = [string]$resolved.version
if ($declaredVersion -eq "*") {
    Write-Host "LeviLamina $resolvedVersion satisfies Tooth range * for $TargetType."
    exit 0
}

if ($declaredVersion -match "^(\d+)\.(\d+)\.\*$") {
    $expectedPrefix = "$($Matches[1]).$($Matches[2])."
    if (-not $resolvedVersion.StartsWith($expectedPrefix, [System.StringComparison]::Ordinal)) {
        throw "Resolved LeviLamina $resolvedVersion does not match Tooth range $declaredVersion for $TargetType."
    }
}
elseif ($declaredVersion -ne $resolvedVersion) {
    throw "Resolved LeviLamina $resolvedVersion does not match Tooth version $declaredVersion for $TargetType."
}

Write-Host "LeviLamina $resolvedVersion matches Tooth range $declaredVersion for $TargetType."
