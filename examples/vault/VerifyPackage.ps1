param(
    [Parameter(Mandatory = $true)][string]$SdkBuild,
    [Parameter(Mandatory = $true)][string]$EvidenceRoot,
    [string]$Python = 'python',
    [ValidateSet('Release', 'Debug')][string]$Config = 'Release'
)

$ErrorActionPreference = 'Stop'
$PythonExecutable = (Get-Command -Name $Python -CommandType Application).Source
$VaultSdkBuild = (Resolve-Path -LiteralPath $SdkBuild).Path
$VaultEvidenceRoot = (Resolve-Path -LiteralPath $EvidenceRoot).Path
$Run = Join-Path $VaultEvidenceRoot ("Vault SDK " + [guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $Run
$Run = (Resolve-Path -LiteralPath $Run).Path
$RunPrefix = $Run.TrimEnd('\') + '\'

function Move-WithinRun([string]$Origin, [string]$Destination) {
    $OriginPath = (Resolve-Path -LiteralPath $Origin).Path
    $DestinationPath = [IO.Path]::GetFullPath($Destination)
    foreach ($candidate in @($OriginPath, $DestinationPath)) {
        if (-not $candidate.StartsWith($RunPrefix, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Vault package relocation escaped its evidence directory."
        }
    }
    Move-Item -LiteralPath $OriginPath -Destination $DestinationPath
}

function Confirm-Command([string]$Name) {
    if ($LASTEXITCODE -ne 0) {
        throw "$Name failed with exit $LASTEXITCODE."
    }
}

$OriginalSdk = Join-Path $Run 'Original SDK'
$RelocatedSdk = Join-Path $Run 'Relocated Runtime SDK'
$Sample = Join-Path $Run 'Independent Vault source'
$Consumer = Join-Path $Run 'Independent Vault build'
$Bundle = Join-Path $Run 'Vault binary bundle'
$RunDirectory = Join-Path $Run 'Independent fixture work'
$null = New-Item -ItemType Directory -Path $RunDirectory

cmake --install $VaultSdkBuild --config $Config --prefix $OriginalSdk
Confirm-Command 'SDK install'
Move-WithinRun (Join-Path $OriginalSdk 'share/Parity/examples/vault') $Sample
Move-WithinRun $OriginalSdk $RelocatedSdk

$ConfigureArguments = @(
    '-S', $Sample, '-B', $Consumer, '-G', 'Visual Studio 18 2026', '-A', 'x64',
    "-DParityRuntime_DIR=$RelocatedSdk/lib/cmake/ParityRuntime",
    "-DCMAKE_CONFIGURATION_TYPES=$Config", '-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF',
    '-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF'
)
cmake @ConfigureArguments
Confirm-Command 'Independent package-only configure'
cmake --build $Consumer --config $Config -- /m:3 /nodeReuse:false
Confirm-Command 'Consumer build'
cmake --install $Consumer --config $Config --prefix $Bundle
Confirm-Command 'Vault example install'

$Archived = Join-Path $Run 'ParityVault.zip'
Compress-Archive -LiteralPath $Bundle -DestinationPath $Archived
$Unpacked = Join-Path $Run 'Unpacked binary example'
Expand-Archive -LiteralPath $Archived -DestinationPath $Unpacked
$UnpackedBundle = Join-Path $Unpacked 'Vault binary bundle'
$VaultApp = Join-Path $UnpackedBundle 'bin/parity_vault_cli.exe'
$Manifest = Join-Path $UnpackedBundle 'share/parity_vault_manifest.json'

$PreviousPath = $env:PATH
Push-Location -LiteralPath $RunDirectory
try {
    $env:PATH = "$([Environment]::SystemDirectory);$($env:SystemRoot)"
    & $PythonExecutable (Join-Path $UnpackedBundle 'share/ReferenceTests.py') $VaultApp --manifest $Manifest |
        Tee-Object -FilePath (Join-Path $Run 'fixture-result.json')
    Confirm-Command 'Relocated Vault archive fixture'
} finally {
    $env:PATH = $PreviousPath
    Pop-Location
}

$RuntimePackage = Join-Path $RelocatedSdk 'lib/cmake/ParityRuntime'
$Receipt = Join-Path $RuntimePackage "ParitySdkReceipt-$($Config.ToLowerInvariant()).txt"
$RuntimeDlls = @(Get-ChildItem -LiteralPath (Join-Path $UnpackedBundle 'bin') -Filter 'parity_*.dll' -File)
$SdkLinkage = if ($RuntimeDlls.Count) { 'shared' } else { 'static' }
$CompilerRecord = Get-ChildItem -LiteralPath (Join-Path $Consumer 'CMakeFiles') -Recurse -Filter 'CMakeCXXCompiler.cmake' |
    Select-Object -First 1
$Toolchain = Select-String -LiteralPath $CompilerRecord.FullName -Pattern '^set\(CMAKE_CXX_COMPILER_(ID|VERSION) ' |
    ForEach-Object { $_.Line }
$PinnedInputs = @(
    (Join-Path $Sample 'vendor/nlohmann/json.hpp')
    (Join-Path $Sample 'vendor/nlohmann-json-LICENSE.MIT')
)
$Pins = Get-FileHash -LiteralPath $PinnedInputs -Algorithm SHA256
$Files = Get-ChildItem -LiteralPath $UnpackedBundle -Recurse -File | ForEach-Object {
    [ordered]@{
        path = $_.FullName.Substring($UnpackedBundle.Length + 1).Replace('\', '/')
        sha256 = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash
    }
}
[ordered]@{
    configuration = $Config
    linkage = $SdkLinkage
    sdkReceipt = @{ name = Split-Path -Leaf $Receipt; sha256 = (Get-FileHash -LiteralPath $Receipt -Algorithm SHA256).Hash }
    toolchain = @($Toolchain)
    manifestSha256 = (Get-FileHash -LiteralPath $Manifest -Algorithm SHA256).Hash
    archiveSha256 = (Get-FileHash -LiteralPath $Archived -Algorithm SHA256).Hash
    pinnedInputs = @($Pins | ForEach-Object { @{ name = Split-Path -Leaf $_.Path; sha256 = $_.Hash } })
    files = @($Files)
} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $Run 'package-inventory.json')
Write-Output "Vault package evidence at $Run"
