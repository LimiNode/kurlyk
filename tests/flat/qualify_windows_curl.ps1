param(
    [Parameter(Mandatory)] [string] $IntegrationBuild,
    [Parameter(Mandatory)] [string] $Work,
    [string] $Generator = 'Ninja',
    [string] $Compiler = '',
    [string] $Architecture = ''
)

$ErrorActionPreference = 'Stop'
$Repo = (Resolve-Path -LiteralPath "$PSScriptRoot/../..").Path
$IntegrationBuild = (Resolve-Path -LiteralPath $IntegrationBuild).Path
$Work = [System.IO.Path]::GetFullPath($Work)
if (Test-Path -LiteralPath $Work) {
    throw "Qualification work directory must be new: $Work"
}
New-Item -ItemType Directory -Path "$Work/source" | Out-Null

function Invoke-Checked {
    $Program = $args[0]
    $Arguments = $args[1..($args.Count - 1)]
    # Windows PowerShell can surface a native warning on stderr as an error record.
    $ErrorActionPreference = 'Continue'
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "$Program exited $LASTEXITCODE"
    }
}

function Confirm-LoadedCurl([string] $Build) {
    $Log = Join-Path $Build 'Testing/Temporary/LastTest.log'
    $Lines = @(Select-String -LiteralPath $Log -Pattern 'Loaded curl DLL: (.+)$')
    if ($Lines.Count -lt 2) { throw "Missing curl DLL receipts for HTTP and direct-connection tests: $Log" }
    $BuildPrefix = (Resolve-Path -LiteralPath $Build).Path.TrimEnd('\') + '\'
    foreach ($Line in $Lines) {
        $Loaded = $Line.Matches[0].Groups[1].Value.Trim()
        if (-not $Loaded.StartsWith($BuildPrefix, [StringComparison]::OrdinalIgnoreCase)) {
            throw "curl DLL was loaded outside the test build directory: $Loaded"
        }
        $File = Get-FileHash -LiteralPath $Loaded -Algorithm SHA256
        if ($File.Hash -ne $CurlHash.Hash) { throw "Loaded curl DLL hash changed: $Loaded" }
        $File | Format-List
    }
}

$Curl = Join-Path $IntegrationBuild '_deps/curl_dep-src'
$Pin = & git -C $Curl rev-parse HEAD
if ($LASTEXITCODE -ne 0 -or $Pin -ne '6b3207decfb4a7b04b086ab47eb186e6784edf0c') {
    throw 'Wrong curl FetchContent checkout'
}
$CurlHash = Get-FileHash -LiteralPath "$Curl/bin/libcurl-x64.dll" -Algorithm SHA256
if ($CurlHash.Hash -ne 'c4eb7c87fa30fe72a46bebf14a82a4407b1a3794a4cdb6b687c876ef5f9fbeeb') {
    throw 'Wrong curl 8.24.0 DLL payload'
}
$PublicInclude = Join-Path $IntegrationBuild 'build/kurlyk-curl/include'
if (Test-Path -LiteralPath "$PublicInclude/openssl") {
    throw 'Windows curl fallback exported private TLS headers'
}
foreach ($Header in Get-ChildItem -LiteralPath "$Curl/include/curl" -File) {
    $Original = Get-FileHash -LiteralPath $Header.FullName -Algorithm SHA256
    $Published = Get-FileHash -LiteralPath "$PublicInclude/curl/$($Header.Name)" -Algorithm SHA256
    if ($Original.Hash -ne $Published.Hash) { throw "Windows curl header mismatch: $($Header.Name)" }
}
Get-FileHash -LiteralPath "$Curl/lib/libcurl.dll.a", "$Curl/include/curl/curl.h" -Algorithm SHA256 | Format-List
Confirm-LoadedCurl $IntegrationBuild

$OpenSSL = Join-Path $IntegrationBuild '_deps/openssl_dep-src'
$Cache = Join-Path $IntegrationBuild 'CMakeCache.txt'
$LocalOpenSSL = Select-String -LiteralPath $Cache -Pattern '^FETCHCONTENT_SOURCE_DIR_OPENSSL_DEP:PATH=(.+)$' | Select-Object -First 1
if ($LocalOpenSSL) { $OpenSSL = $LocalOpenSSL.Matches[0].Groups[1].Value }

Invoke-Checked git -C $Repo archive --format=tar "--output=$Work/source.tar" HEAD
Push-Location "$Work/source"
try { Invoke-Checked cmake -E tar xf "$Work/source.tar" }
finally { Pop-Location }
foreach ($File in @('external/Simple-Web-Server/server_http.hpp', 'external/Simple-WebSocket-Server/client_ws.hpp')) {
    if (Test-Path -LiteralPath "$Work/source/$File") { throw "The flat source snapshot contains $File" }
}

$Common = @(
    '-G', $Generator,
    '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_CXX_STANDARD=17', '-DCMAKE_CXX_STANDARD_REQUIRED=ON',
    '-DCMAKE_DISABLE_FIND_PACKAGE_CURL=TRUE', '-DCMAKE_DISABLE_FIND_PACKAGE_OpenSSL=TRUE',
    "-DKURLYK_TEST_CURL_ROOT=$Curl", "-DKURLYK_TEST_OPENSSL_ROOT=$OpenSSL",
    "-DKURLYK_TEST_ASIO_INCLUDE_DIR=$Repo/external/asio/include",
    "-DKURLYK_TEST_SWS_SOURCE_DIR=$Repo/external/Simple-WebSocket-Server",
    "-DKURLYK_TEST_JSON_INCLUDE_DIR=$Repo/external/json/include",
    "-DKURLYK_SIMPLE_WEB_SERVER_SOURCE_DIR=$Repo/external/Simple-Web-Server"
)
if ($Architecture) { $Common += '-A', $Architecture }
if ($Compiler) { $Common += "-DCMAKE_CXX_COMPILER=$Compiler" }

Invoke-Checked cmake -S "$Repo/tests/flat" -B "$Work/flat" @Common `
    "-DKURLYK_SOURCE_DIR=$Work/source" -DKURLYK_TEST_PROVE_PINNED_CURL=ON -DKURLYK_BUILD_EXAMPLES=ON
Invoke-Checked cmake --build "$Work/flat" --config Release --target http_local_test simple_http_request_example
Invoke-Checked ctest --test-dir "$Work/flat" -C Release -R '^http_(local|direct_connection)_test$' --no-tests=error --output-on-failure
Confirm-LoadedCurl "$Work/flat"
Invoke-Checked cmake --install "$Work/flat" --config Release --prefix "$Work/stage"
$Stage = (Resolve-Path -LiteralPath "$Work/stage").Path
if (-not $Stage.StartsWith($Work.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase)) {
    throw "Install destination is outside the qualification directory: $Stage"
}
Move-Item -LiteralPath $Stage -Destination "$Work/moved"

Invoke-Checked cmake -S "$Repo/tests/flat" -B "$Work/installed" @Common `
    "-DCMAKE_PREFIX_PATH=$Work/moved" -DKURLYK_TEST_INSTALLED=ON
Invoke-Checked cmake --build "$Work/installed" --config Release
Invoke-Checked ctest --test-dir "$Work/installed" -C Release -R '^flat_installed_http(_direct_connection)?$' --no-tests=error --output-on-failure
Confirm-LoadedCurl "$Work/installed"
foreach ($Build in @("$Work/flat", "$Work/installed")) {
    if (Get-ChildItem -LiteralPath $Build -Filter '_deps' -Directory -Recurse) {
        throw "Offline consumer populated dependencies under $Build"
    }
}
