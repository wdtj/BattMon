# Provision once on the signing computer. Only the public point belongs in Git.
param([switch]$Provision)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$keyName = 'BattMon.Feather.OTA.P256'
$header = Join-Path $root 'src/OtaPublicKey.h'
if ($Provision) {
    if (Test-Path $header) { throw 'Refusing to replace an existing trust anchor.' }
    if (![Security.Cryptography.CngKey]::Exists($keyName)) {
        $params = [Security.Cryptography.CngKeyCreationParameters]::new()
        $params.KeyUsage = [Security.Cryptography.CngKeyUsages]::Signing
        $key = [Security.Cryptography.CngKey]::Create([Security.Cryptography.CngAlgorithm]::ECDsaP256,$keyName,$params)
        $key.Dispose()
    }
}
$key = [Security.Cryptography.CngKey]::Open($keyName)
$signer = [Security.Cryptography.ECDsaCng]::new($key)
try {
    $point = $key.Export([Security.Cryptography.CngKeyBlobFormat]::EccPublicBlob)
    $public = '#pragma once' + "`n" + 'static constexpr unsigned char otaPublicKey[] = {4,' + ($point[8..71] -join ',') + '};'
    if ($Provision) { Set-Content $header $public -Encoding ascii; return }
    if ((Get-Content $header -Raw).Trim().Replace("`r","") -cne $public) { throw 'Wrong signing key.' }
    $dir = Join-Path $root '.pio/build/adafruit_feather_esp32s3_reversetft'
    $image = [IO.File]::ReadAllBytes((Join-Path $dir 'firmware.bin'))
    if ($image.Length -gt 1441792 -or $image[0] -ne 0xe9 -or [BitConverter]::ToUInt16($image,12) -ne 9) { throw 'Expected Feather ESP32-S3 application image.' }
    $text = [Text.Encoding]::ASCII.GetString($image)
    $versions = [regex]::Matches($text,'BattMon-RevTFT-S3-v([0-9]+)!')
    if ($versions.Count -ne 1) { throw 'Missing or ambiguous Feather build ID.' }
    $version = [uint32]$versions[0].Groups[1].Value
    $sha = [Security.Cryptography.SHA256]::Create()
    [byte[]]$manifest = [Text.Encoding]::ASCII.GetBytes('BMS3') + [BitConverter]::GetBytes($version) + [BitConverter]::GetBytes($image.Length) + $sha.ComputeHash($image)
    $hash = $sha.ComputeHash($manifest)
    $signature = $signer.SignHash($hash)
    if ($signature.Length -ne 64 -or !$signer.VerifyHash($hash,$signature)) { throw 'Signature verification failed.' }
    $assets = Join-Path $root '../battmon_app/android/app/src/main/assets'
    New-Item -ItemType Directory -Force $assets | Out-Null
    [IO.File]::WriteAllBytes((Join-Path $assets 'feather.bmu'), ($manifest + $signature + $image))
    Write-Output "Signed Feather build $version ($($image.Length) bytes)"
} finally { $signer.Dispose(); $key.Dispose() }
