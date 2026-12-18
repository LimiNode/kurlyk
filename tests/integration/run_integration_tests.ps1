Write-Host "Start script for integration tests" -ForegroundColor Magenta

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path

$configs = @(
    [pscustomobject]@{
        Name                       = "MinGW, fallback all, no preload"
        FolderName                 = "MinGW_fallback"
        Generator                  = "MinGW Makefiles"
        UseFallbackOpenSSL         = "ON"
        UseFallbackCurl            = "ON"
        UseFallbackAsio            = "ON"
        UseFallbackSimpleWsServer  = "ON"
        TestPreloadDeps            = "OFF"
        OpensslShared              = "ON"
        CurlShared                 = "ON"
    },
    [pscustomobject]@{
        Name                       = "MinGW, fallback all, with preload"
        FolderName                 = "MinGW_fallback_preload"
        Generator                  = "MinGW Makefiles"
        UseFallbackOpenSSL         = "ON"
        UseFallbackCurl            = "ON"
        UseFallbackAsio            = "ON"
        UseFallbackSimpleWsServer  = "ON"
        TestPreloadDeps            = "ON"
        OpensslShared              = "ON"
        CurlShared                 = "ON"
    },
    [pscustomobject]@{
        Name                       = "MSVC, all shared, fallback all, no preload"
        FolderName                 = "MSVC_shared_fallback"
        Generator                  = "Visual Studio 17 2022"
        UseFallbackOpenSSL         = "ON"
        UseFallbackCurl            = "ON"
        UseFallbackAsio            = "ON"
        UseFallbackSimpleWsServer  = "ON"
        TestPreloadDeps            = "OFF"
        OpensslShared              = "ON"
        CurlShared                 = "ON"
    },
    [pscustomobject]@{
        Name                       = "MSVC, all shared, fallback all, with preload"
        FolderName                 = "MSVC_shared_fallback_preload"
        Generator                  = "Visual Studio 17 2022"
        UseFallbackOpenSSL         = "ON"
        UseFallbackCurl            = "ON"
        UseFallbackAsio            = "ON"
        UseFallbackSimpleWsServer  = "ON"
        TestPreloadDeps            = "ON"
        OpensslShared              = "ON"
        CurlShared                 = "ON"
    },
    [pscustomobject]@{
        Name                       = "MSVC, shared curl and static OpenSSL, fallback all, no preload"
        FolderName                 = "MSVC_shared_static_fallback"
        Generator                  = "Visual Studio 17 2022"
        UseFallbackOpenSSL         = "ON"
        UseFallbackCurl            = "ON"
        UseFallbackAsio            = "ON"
        UseFallbackSimpleWsServer  = "ON"
        TestPreloadDeps            = "OFF"
        OpensslShared              = "OFF"
        CurlShared                 = "ON"
    },
    [pscustomobject]@{
        Name                       = "MSVC, shared curl and static OpenSSL, fallback all, with preload"
        FolderName                 = "MSVC_shared_static_fallback_preload"
        Generator                  = "Visual Studio 17 2022"
        UseFallbackOpenSSL         = "ON"
        UseFallbackCurl            = "ON"
        UseFallbackAsio            = "ON"
        UseFallbackSimpleWsServer  = "ON"
        TestPreloadDeps            = "ON"
        OpensslShared              = "OFF"
        CurlShared                 = "ON"
    }
)

$failures = @()
foreach ($cfg in $configs) {
    Write-Host "============ Configuration: $($cfg.Name) ============" -ForegroundColor yellow

    $BuildDir = Join-Path $ScriptDir ("build-" + $cfg.FolderName)
    Write-Host "Build dir: $BuildDir"

    Write-Host "--- Configure ---" -ForegroundColor cyan
    cmake -G "$($cfg.Generator)" `
        -S $ScriptDir `
        -B $BuildDir `
        -DCMAKE_BUILD_TYPE=Release `
        -DCMAKE_CXX_STANDARD=17 `
        -DCMAKE_CXX_STANDARD_REQUIRED=ON `
        -Wno-dev `
        "-DKURLYK_USE_FALLBACK_OPENSSL=$($cfg.UseFallbackOpenSSL)" `
        "-DKURLYK_USE_FALLBACK_CURL=$($cfg.UseFallbackCurl)" `
        "-DKURLYK_USE_FALLBACK_ASIO=$($cfg.UseFallbackAsio)" `
        "-DKURLYK_USE_FALLBACK_SIMPLE_WS_SERVER=$($cfg.UseFallbackSimpleWsServer)" `
        "-DKURLYK_TEST_PRELOAD_DEPS=$($cfg.TestPreloadDeps)" `
        "-DKURLYK_OPENSSL_SHARED=$($cfg.OpensslShared)" `
        "-DKURLYK_CURL_SHARED=$($cfg.CurlShared)"

    if ($LASTEXITCODE -ne 0) {
        $failures += "Configure failed for $($cfg.Name)"
        continue
    }

    Write-Host "--- Build ---" -ForegroundColor cyan
    cmake --build $BuildDir --config Release
    if ($LASTEXITCODE -ne 0) {
        $failures += "Build failed for $($cfg.Name)"
        continue
    }

    # CTest owns the test arguments, deadlines and loopback proxy isolation.
    ctest --test-dir $BuildDir -C Release --output-on-failure --no-tests=error
    if ($LASTEXITCODE -ne 0) {
        $failures += "CTest failed for $($cfg.Name)"
        continue
    }

    Write-Host "Config $($cfg.Name) finished OK." -ForegroundColor green
}

if ($failures.Count -gt 0) {
    throw ($failures -join [Environment]::NewLine)
}

Write-Host "All configurations finished" -ForegroundColor Magenta
