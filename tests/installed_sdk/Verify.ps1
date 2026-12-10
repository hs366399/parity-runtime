param(
    [Parameter(Mandatory)][string] $SdkBuild,
    [Parameter(Mandatory)][ValidateSet('Debug', 'Release')][string] $Configuration,
    [Parameter(Mandatory)][string] $OutputDirectory,
    [string] $Generator = 'Visual Studio 18 2026',
    [switch] $Split,
    [string] $RuntimeBuild,
    [switch] $Audit,
    [ValidateSet('Minimal', 'Complete')][string] $Quickstart,
    [string] $Python = 'python'
)

$ErrorActionPreference = 'Stop'
if ($RuntimeBuild -and -not $Split) {
    throw 'Use -Split when supplying a separate Runtime producer.'
}
if ($Split -and $Audit) {
    throw 'Use the ordinary compatibility SDK invocation for -Audit.'
}
if ($Quickstart) {
    $Python = (Get-Command -Name $Python -CommandType Application -ErrorAction Stop).Source
}

function Invoke-Checked([string] $Executable, [string[]] $Arguments) {
    & $Executable @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "$Executable failed with exit code $LASTEXITCODE"
    }
}

$sdkBuildPath = (Resolve-Path -LiteralPath $SdkBuild).ProviderPath
$runtimeBuildPath = if ($RuntimeBuild) {
    (Resolve-Path -LiteralPath $RuntimeBuild).ProviderPath
} else { $sdkBuildPath }
$source = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).ProviderPath
$output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
$checkout = $source.TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
if ($output -eq $source -or $output.StartsWith($checkout, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Use a fresh output directory outside the Parity checkout for the independent consumer.'
}
if (Test-Path -LiteralPath $output) {
    throw 'The output directory already exists. Choose a fresh directory.'
}
New-Item -ItemType Directory -Path $output | Out-Null
$original = Join-Path $output 'original prefix'
$relocated = Join-Path $output 'relocated prefix'
$consumer = Join-Path $output 'consumer source'
$consumerBuild = Join-Path $output 'consumer build'

if ($Split) {
    $runtimePrefix = Join-Path $output 'runtime prefix'
    Invoke-Checked cmake @('--install', $runtimeBuildPath, '--config', $Configuration,
        '--prefix', $runtimePrefix, '--component', 'Runtime')
    $unexpectedPackages = Get-ChildItem -LiteralPath (Join-Path $runtimePrefix 'lib/cmake') -Force |
        Where-Object Name -NotIn @('Parity', 'ParityRuntime')
    if ((Test-Path -LiteralPath (Join-Path $runtimePrefix 'include/Parity/Platform')) -or
        $unexpectedPackages) {
        throw 'The Runtime install contains platform headers or unexpected CMake packages.'
    }
} else {
    Invoke-Checked cmake @('--install', $sdkBuildPath, '--config', $Configuration, '--prefix', $original)
    $originalPath = (Resolve-Path -LiteralPath $original).ProviderPath
    $outputPath = (Resolve-Path -LiteralPath $output).ProviderPath
    if ($originalPath -ne (Join-Path $outputPath 'original prefix')) {
        throw 'The relocation source must be the SDK prefix installed by this check.'
    }
    Move-Item -LiteralPath $originalPath -Destination (Join-Path $outputPath 'relocated prefix')
}
New-Item -ItemType Directory -Path $consumer | Out-Null
Copy-Item -LiteralPath @(
    (Join-Path $PSScriptRoot CMakeLists.txt),
    (Join-Path $PSScriptRoot BusinessModule.h),
    (Join-Path $PSScriptRoot BusinessModule.cpp),
    (Join-Path $PSScriptRoot BusinessChecks.cpp),
    (Join-Path $PSScriptRoot ManagedChecks.cpp),
    (Join-Path $PSScriptRoot CustomMainChecks.cpp),
    (Join-Path $PSScriptRoot SceneState.h),
    (Join-Path $PSScriptRoot SceneState.cpp),
    (Join-Path $PSScriptRoot ExampleResult.h)
) -Destination $consumer
$package = Join-Path $relocated 'lib/cmake/Parity'
$consumerArgs = @('-S', $consumer, '-B', $consumerBuild, '-G', $Generator, '-A', 'x64',
    "-DCMAKE_CONFIGURATION_TYPES=$Configuration")
if ($Split) {
    $consumerArgs += @('-DPARITY_SDK_CHECK_SPLIT=ON',
        "-DParityRuntime_DIR=$(Join-Path $runtimePrefix 'lib/cmake/ParityRuntime')")
} else {
    $consumerArgs += "-DParity_DIR=$package"
    $runtimePrefix = $relocated
}
if ($Quickstart -eq 'Complete') {
    Copy-Item -LiteralPath @(
        (Join-Path $source 'tests/files/LocalResourceTests.cpp'),
        (Join-Path $source 'tests/files/ResourceTests.py'),
        (Join-Path $source 'tests/unit/Test.h')
    ) -Destination $consumer
    $consumerArgs += @('-DPARITY_SDK_CHECK_EXTENDED=ON', "-DPython3_EXECUTABLE=$Python")
}
Invoke-Checked cmake $consumerArgs
Invoke-Checked cmake @('--build', $consumerBuild, '--config', $Configuration, '--', '/nodeReuse:false')
Invoke-Checked ctest @('--test-dir', $consumerBuild, '-C', $Configuration,
    '--output-on-failure', '--no-tests=error', '-V')

if ($Quickstart) {
    $quickstartSource = Join-Path $output 'quickstart source'
    $quickstartBuild = Join-Path $output 'quickstart build'
    $runtimePackage = Join-Path $runtimePrefix 'lib/cmake/ParityRuntime'
    $exports = Get-Content -LiteralPath (Join-Path $runtimePackage 'ParityRuntimeTargets.cmake') -Raw
    if ($exports.Contains($source.Replace('\', '/')) -or
        $exports -match 'parity_json|nlohmann|httplib|SDL|Parity::(Gui|Platform|Render|Markup)') {
        throw 'The installed Runtime exports expose source paths, private headers or GUI dependencies.'
    }
    if ($Quickstart -eq 'Minimal' -and
        $exports -match 'Parity::(Cli|Mcp|ManagedMcp|ResourceGrants|ActionBakerEntry)') {
        throw 'The minimal SDK exports an optional target.'
    }
    Copy-Item -LiteralPath (Join-Path $runtimePrefix 'share/Parity/examples') -Destination $quickstartSource -Recurse
    $quickstartArgs = @('-S', $quickstartSource, '-B', $quickstartBuild, '-G', $Generator,
        '-A', 'x64', "-DCMAKE_CONFIGURATION_TYPES=$Configuration", "-DParityRuntime_DIR=$runtimePackage")
    if ($Quickstart -eq 'Complete') {
        $quickstartArgs += "-DPython3_EXECUTABLE=$Python"
    }
    Invoke-Checked cmake $quickstartArgs
    Invoke-Checked cmake @('--build', $quickstartBuild, '--config', $Configuration, '--', '/nodeReuse:false')
    Invoke-Checked $Python @('-B', (Join-Path $PSScriptRoot 'VerifyQuickstart.py'),
        $quickstartBuild, $Configuration, $Quickstart)
}

if ($Audit) {
    $probe = Join-Path $output 'probe source'
    New-Item -ItemType Directory -Path $probe | Out-Null
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot SdkProbe.cmake) -Destination (Join-Path $probe CMakeLists.txt)

    function Confirm-Rejected([string] $Case, [string] $Expected, [string] $Prefix,
                              [string[]] $Settings = @()) {
        $checkBuild = Join-Path $output "probe $Case"
        $probeArgs = @('-S', $probe, '-B', $checkBuild, '-G', $Generator, '-A', 'x64',
            "-DPARITY_SDK_PROBE_PREFIX=$Prefix", "-DCMAKE_CONFIGURATION_TYPES=$Configuration") + $Settings
        $PSNativeCommandUseErrorActionPreference = $false
        $diagnostics = & cmake @probeArgs 2>&1
        $result = $LASTEXITCODE
        $diagnostics | Set-Content -LiteralPath (Join-Path $output "$Case.log")
        $normalized = ($diagnostics -join ' ') -replace '\s+', ' '
        if ($result -eq 0 -or -not $normalized.Contains($Expected)) {
            throw "The $Case probe did not report '$Expected'. See $Case.log in $output."
        }
        Write-Output "Verified $Case rejection"
    }

    $otherConfig = if ($Configuration -eq 'Debug') { 'Release' } else { 'Debug' }
    $configOverride = @("-DCMAKE_CONFIGURATION_TYPES=$otherConfig")
    Confirm-Rejected 'configuration' "This prefix has no $otherConfig SDK" $relocated $configOverride
    Confirm-Rejected 'CRT' 'This Parity SDK requires the MSVC DLL CRT' $relocated @('-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded')
    Confirm-Rejected 'requested version' 'requested version "99.0.0"' $relocated @('-DPARITY_SDK_PROBE_VERSION=99.0.0')
    $receipt = Join-Path $package "ParitySdkReceipt-$($Configuration.ToLowerInvariant()).txt"
    $originalReceipt = [IO.File]::ReadAllText($receipt)
    $entries = [IO.File]::ReadAllLines($receipt)
    if ($entries.Length -lt 2) { throw 'Could not construct the duplicate receipt record.' }
    $entries[-1] = $entries[0]
    try {
        [IO.File]::WriteAllLines($receipt, $entries)
        Confirm-Rejected 'receipt record' 'Parity SDK receipt has the wrong artifact count' $relocated
    } finally {
        [IO.File]::WriteAllText($receipt, $originalReceipt)
    }
    $artifactBackup = Join-Path $output 'probe artifact backup'
    function Confirm-MixedArtifact([string] $Case, [string] $RelativePath, [string] $Replacement) {
        $artifact = Join-Path $relocated $RelativePath
        Copy-Item -LiteralPath $artifact -Destination $artifactBackup
        try {
            if (-not $Replacement) {
                $versionHeader = [IO.File]::ReadAllText($artifact)
                $changedVersion = $versionHeader -replace '(?<=VersionString = ")[^"]+', '99.0.0-alpha'
                if ($versionHeader -eq $changedVersion) { throw 'Could not construct the mismatched header.' }
                [IO.File]::WriteAllText($artifact, $changedVersion)
            } else {
                Copy-Item -LiteralPath (Join-Path $relocated $Replacement) -Destination $artifact -Force
            }
            Confirm-Rejected $Case "Parity SDK artifact does not match the installed build: $RelativePath" $relocated
        } finally {
            Copy-Item -LiteralPath $artifactBackup -Destination $artifact -Force
        }
    }

    Confirm-MixedArtifact 'version header' 'include/Parity/Core/Version.h'
    Confirm-MixedArtifact 'Core library' 'lib/parity_core.lib' 'lib/parity_actions.lib'
    if (Test-Path -LiteralPath (Join-Path $relocated 'bin/parity_core.dll')) {
        Confirm-MixedArtifact 'Core runtime' 'bin/parity_core.dll' 'bin/parity_actions.dll'
    }
    if ($Quickstart -eq 'Complete') {
        Confirm-MixedArtifact 'MCP library' 'lib/parity_mcp.lib' 'lib/parity_actions.lib'
        if (Test-Path -LiteralPath (Join-Path $relocated 'bin/parity_mcp.dll')) {
            Confirm-MixedArtifact 'MCP runtime' 'bin/parity_mcp.dll' 'bin/parity_actions.dll'
        }
    }
    if ($Quickstart -eq 'Minimal') {
        Confirm-Rejected 'optional component' 'Available SDK components:' $relocated @('-DPARITY_SDK_PROBE_COMPONENT=ManagedMcp')
    }

    # Remove only a second, disposable prefix created by this invocation. Keep the proof install.
    $uninstallPrefix = Join-Path $output 'disposable uninstall prefix'
    $sentinel = Join-Path $output 'uninstall neighbor.txt'
    Set-Content -LiteralPath $sentinel 'preserve this file'
    Invoke-Checked cmake @('--install', $sdkBuildPath, '--config', $Configuration, '--prefix', $uninstallPrefix)
    $resolved = (Resolve-Path -LiteralPath $uninstallPrefix).ProviderPath
    $resolvedOutput = (Resolve-Path -LiteralPath $output).ProviderPath
    if ($resolved -ne (Join-Path $resolvedOutput 'disposable uninstall prefix') -or
        -not (Test-Path -LiteralPath (Join-Path $resolved 'lib/cmake/Parity/ParityConfig.cmake'))) {
        throw 'The uninstall target must be the disposable SDK prefix installed by this check.'
    }
    Confirm-Rejected 'second Runtime prefix' 'already present from another Parity build or SDK prefix' `
        $relocated @("-DPARITY_SDK_PROBE_SECOND_PREFIX=$resolved")
    Remove-Item -LiteralPath $resolved -Recurse -Force
    if ((Test-Path -LiteralPath $resolved) -or
        (Get-Content -LiteralPath $sentinel -Raw).Trim() -ne 'preserve this file') {
        throw 'Uninstall left the disposable prefix or removed its neighbor.'
    }
    Confirm-Rejected 'uninstall' 'Could not find a package configuration file' $uninstallPrefix
}

exit 0
