<#
.SYNOPSIS
    Configure, build, test and (optionally) package WinShun.

.EXAMPLE
    ./scripts/build.ps1                      # Release build, no tests
    ./scripts/build.ps1 -Tests 'tst_capture' # and the tests this change touches
    ./scripts/build.ps1 -Config Debug
    ./scripts/build.ps1 -Deploy              # also produce dist/WinShun with all Qt DLLs
    ./scripts/build.ps1 -DeployDir dist\preview\WinShun
    ./scripts/build.ps1 -BuildDir build\preview -DeployDir dist\preview\WinShun
    ./scripts/build.ps1 -QtDir C:\Qt\6.12.0\msvc2022_64
#>
param(
    [ValidateSet('Debug', 'Release')] [string] $Config = 'Release',
    [string] $QtDir = $env:QTDIR,
    [switch] $Deploy,
    # Where to deploy (implies -Deploy); default dist\WinShun. For a staged
    # copy to compare with, or test from, while the deployed one is running.
    [string] $DeployDir,
    [string] $BuildDir, # optional isolated CMake binary directory; defaults to build/<config>
    # Only the tests a change touches, as a ctest -R regex ('tst_capture|tst_clipimage');
    # none run without it, a release included.
    [string] $Tests,
    [switch] $IncludeOcr, # full offline deployment; the standard package downloads enhanced OCR on demand
    # Extra -D options for the configure step, e.g. '-DWINSHUN_BUILD_TESTS=OFF'
    # in CI, where building the tests is the bulk of the time.
    [string[]] $CMakeArgs = @()
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if ($DeployDir) { $Deploy = $true }

# Qt: use -QtDir / %QTDIR%, otherwise the newest MSVC kit under C:\Qt. A
# %QTDIR% without Qt in it (left over from a Qt since removed, in a program
# started before it was changed) is passed over; a -QtDir given is not.
if ($QtDir -and -not $PSBoundParameters.ContainsKey('QtDir') -and -not (Test-Path "$QtDir\bin\qmake.exe")) {
    Write-Host "No Qt in QTDIR ($QtDir): looking under C:\Qt"
    $QtDir = $null
}
if (-not $QtDir) {
    $QtDir = Get-ChildItem 'C:\Qt' -Directory -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -match '^\d+\.\d+\.\d+$' } |
        Sort-Object { [version]$_.Name } -Descending |
        ForEach-Object { Join-Path $_.FullName 'msvc2022_64' } |
        Where-Object { Test-Path $_ } | Select-Object -First 1
}
if (-not $QtDir -or -not (Test-Path "$QtDir\bin\qmake.exe")) { throw "Qt not found. Pass -QtDir C:\Qt\<version>\msvc2022_64" }
$env:QTDIR = $QtDir
Write-Host "Qt:  $QtDir"

# MSVC developer environment (cl, rc, link on PATH).
. (Join-Path $PSScriptRoot 'devshell.ps1')

$preset = $Config.ToLower()
$binary = if ($BuildDir) { [IO.Path]::GetFullPath($BuildDir) } else { Join-Path $root "build\$preset" }
$dist = if ($DeployDir) { [IO.Path]::GetFullPath($DeployDir) } else { Join-Path $root 'dist\WinShun' }
function Assert-DeploymentTarget {
    $target = $dist.TrimEnd('\', '/')
    foreach ($protected in @([IO.Path]::GetPathRoot($target), $root, $binary)) {
        $protected = $protected.TrimEnd('\', '/')
        if ($protected.Equals($target, [StringComparison]::OrdinalIgnoreCase) -or
            $protected.StartsWith($target + '\', [StringComparison]::OrdinalIgnoreCase)) {
            throw "Deployment would replace a drive, source or build directory: $dist"
        }
    }
    # An empty data\ is the shipped portable marker; files in it are user data.
    $dataDir = Join-Path $dist 'data'
    if ((Test-Path -LiteralPath $dataDir) -and
        (Get-ChildItem -LiteralPath $dataDir -Recurse -File -ErrorAction SilentlyContinue | Select-Object -First 1)) {
        throw "User data exists in $dist; choose a fresh -DeployDir."
    }
    $running = Get-Process WinShun -ErrorAction SilentlyContinue | Where-Object {
        $_.Path -and [IO.Path]::GetFullPath($_.Path).StartsWith($target + '\', [StringComparison]::OrdinalIgnoreCase)
    }
    if ($running) { throw "The copy in $dist is running; choose a fresh -DeployDir." }
}
if ($Deploy) { Assert-DeploymentTarget }
Push-Location $root
try {
    # -Tests must actually build tests: the release preset turns them off,
    # and ctest -R matching nothing exits 0 -- a fake green. Appended last
    # so it wins over a caller's -DWINSHUN_BUILD_TESTS=OFF.
    $configureArgs = @($CMakeArgs)
    if ($Tests) { $configureArgs += '-DWINSHUN_BUILD_TESTS=ON' }
    # Changing this configure invocation/arguments must bump the CI cache epoch: see the cache section in .github/workflows/build.yml.
    cmake --preset $preset -B $binary @configureArgs
    if ($LASTEXITCODE) { throw 'configure failed' }
    cmake --build $binary --config $Config
    if ($LASTEXITCODE) { throw 'build failed' }
    if ($Tests) {
        ctest --test-dir $binary -C $Config --output-on-failure --no-tests=error -R $Tests
        if ($LASTEXITCODE) { throw 'tests failed' }
    }
    if ($Deploy) {
        Assert-DeploymentTarget # a running copy or data may have appeared during the build
        if (Test-Path -LiteralPath $dist) { Remove-Item -LiteralPath $dist -Recurse -Force }
        New-Item -ItemType Directory -Force $dist | Out-Null
        Copy-Item "$binary\WinShun.exe" $dist
        New-Item -ItemType Directory -Force "$dist\fonts" | Out-Null
        Copy-Item "$binary\fonts\AlibabaPuHuiTi-3-55-Regular.ttf" "$dist\fonts"
        # The button users pin to the taskbar (src/stub).
        Copy-Item "$binary\WinShunSearch.exe" $dist
        # Plugin processes are started by WinShunPluginHost.exe (src/plugin/runner), with the user's normal rights.
        Copy-Item "$binary\WinShunPluginHost.exe" $dist
        # The index service (src/service): reads the MFT and change journals for a Win顺 with normal rights.
        Copy-Item "$binary\WinShunService.exe" $dist
        # The plugins that come with Win顺 (plugins\, staged by the build with
        # their SDK files and WinShunTools.exe): on by default (lean Q5).
        Copy-Item "$binary\plugins" "$dist\plugins" -Recurse
        # No library-plugins folder in this branch: archive, localsend and
        # capture are staged into plugins\ with the rest of the bundle
        # (CMakeLists.txt), so there is nothing to install from a gallery.
        # Sync is build-only and never packaged (no WinShunSync.exe here).
        # An empty data\ folder beside the exe makes the copy portable
        # (Settings::portableFolder). No preset ships: a fresh copy starts
        # from code defaults (bundled plugins on, capture hotkey unset),
        # and overlay-extracting a new zip does not touch the user's data.
        New-Item -ItemType Directory -Force "$dist\data" | Out-Null
        # Documents are read by WinShunExtract.exe (src/extract), PDFs with
        # PDFium; their licenses go along.
        Copy-Item "$binary\WinShunExtract.exe", "$binary\pdfium.dll" $dist
        $pdfium = Get-ChildItem "$binary\_deps" -Directory -Filter 'pdfium-*' | Sort-Object Name | Select-Object -Last 1
        New-Item -ItemType Directory -Force "$dist\licenses\pdfium" | Out-Null
        Copy-Item "$($pdfium.FullName)\LICENSE" "$dist\licenses\pdfium\LICENSE.txt"
        Copy-Item "$($pdfium.FullName)\licenses\*" "$dist\licenses\pdfium"
        Copy-Item "$root\third_party\miniz\LICENSE" "$dist\licenses\miniz.txt"
        # WinShunExtract.exe lists what is inside an archive with libarchive (the preview of archives), linked
        # with zlib and XZ Utils: their licenses, from the sources the build unpacked.
        $libarchive = Join-Path $binary '_deps\libarchive-dll'
        Copy-Item "$libarchive\archive\s\COPYING" "$dist\licenses\libarchive.txt"
        Copy-Item "$libarchive\xz\s\COPYING.0BSD" "$dist\licenses\xz.txt"
        Copy-Item "$libarchive\zlib\s\LICENSE" "$dist\licenses\zlib.txt"
        # The icons: Phosphor (MIT), compiled into WinShun.exe.
        Copy-Item "$root\third_party\phosphor\LICENSE" "$dist\licenses\phosphor.txt"
        # The words in pictures (platform/PaddleOcr): ONNX Runtime and the
        # PP-OCRv6 tiny models, with their licenses.
        if ($IncludeOcr) {
            Copy-Item "$binary\onnxruntime.dll" $dist
            Copy-Item "$binary\ocr" "$dist\ocr" -Recurse
        }
        $ort = Get-ChildItem "$binary\_deps" -Directory -Filter 'onnxruntime-win-x64-*' | Sort-Object Name | Select-Object -Last 1
        New-Item -ItemType Directory -Force "$dist\licenses\onnxruntime" | Out-Null
        Copy-Item "$($ort.FullName)\LICENSE" "$dist\licenses\onnxruntime\LICENSE.txt"
        Copy-Item "$($ort.FullName)\ThirdPartyNotices.txt" "$dist\licenses\onnxruntime"
        Copy-Item "$root\third_party\ppocr\LICENSE" "$dist\licenses\paddleocr.txt"
        Copy-Item "$root\resources\fonts\LICENSE.txt" "$dist\licenses\alibaba-font.txt"
        # The project's own MIT license, and Qt's LGPLv3 texts with a notice
        # (lean B9): the official Qt binary archives carry no LICENSES/, so
        # the canonical texts are vendored in packaging\licenses\.
        Copy-Item "$root\LICENSE" "$dist\LICENSE.txt"
        New-Item -ItemType Directory -Force "$dist\licenses\qt" | Out-Null
        Copy-Item "$root\packaging\licenses\LGPL-3.0.txt", "$root\packaging\licenses\GPL-3.0.txt", "$root\packaging\licenses\Qt-NOTICE.txt" "$dist\licenses\qt"
        # onnxruntime.dll itself is a runtime download (see the notice);
        # its license texts above ship regardless.
        Copy-Item "$root\packaging\licenses\onnxruntime-NOTICE.txt" "$dist\licenses\onnxruntime\NOTICE.txt"
        # Only what the app uses: no shader compilers (software renderer), no
        # QML debugger, network, TLS or SVG icon engines, and of the database
        # drivers only SQLite (the clipboard history). Qt6OpenGL.dll stays:
        # Qt6Quick.dll hard-imports it (checked in the B9 artifact's import
        # tables, lean B10), so windeployqt is right to bring it.
        # The library plugins share the host's Qt, including their QML imports.
        # qoffscreen besides the windows platform: WinShunExtract.exe draws
        # an .svg with QtSvg on it in the sandbox (src/extract/Svg.cpp),
        # where no window may be made. Nothing deployed imports it, so the
        # import check below cannot see it missing; it is asserted here.
        & "$QtDir\bin\windeployqt.exe" --qmldir "$root\src" --no-translations --no-system-d3d-compiler `
            --no-system-dxc-compiler --no-opengl-sw --no-compiler-runtime `
            --skip-plugin-types qmltooling,generic,networkinformation,tls,iconengines,imageformats `
            --exclude-plugins qsqlibase,qsqlmimer,qsqloci,qsqlodbc,qsqlpsql `
            --include-plugins qoffscreen `
            "--$preset" "$dist\WinShun.exe"
        if ($LASTEXITCODE) { throw 'windeployqt failed' }
        if (-not (Get-ChildItem "$dist\platforms" -Filter 'qoffscreen*.dll' -ErrorAction SilentlyContinue)) {
            throw "platforms/qoffscreen.dll is not in the package: .svg previews would not draw"
        }
        # Clipboard codecs and the inline vector logo; PNG/BMP are built into QtGui.
        $imageFormats = Join-Path $dist 'imageformats'
        New-Item -ItemType Directory -Force $imageFormats | Out-Null
        $codecSuffix = if ($Config -eq 'Debug') { 'd' } else { '' }
        foreach ($codec in @('qgif', 'qjpeg', 'qsvg')) {
            Copy-Item -LiteralPath "$QtDir\plugins\imageformats\$codec$codecSuffix.dll" -Destination $imageFormats
        }
        # App-local C++ runtime, so users need no VC++ redistributable installed.
        # All of msvcp140*/vcruntime140*, not a list kept by hand: Qt 6.12's
        # Qt6Gui and Qt6Quick import msvcp140_2.dll, which the list lacked, and
        # 0.27.0 did not start (0xC0000135) on a PC without the redistributable
        # (found on a clean Windows 10). The library plugins share these too.
        $crt = Join-Path $env:VCToolsRedistDir 'x64\Microsoft.VC143.CRT'
        if (-not (Test-Path -LiteralPath $crt)) {
            $crt = Get-ChildItem (Join-Path $env:VCToolsRedistDir 'x64') -Directory -Filter 'Microsoft.VC*.CRT' |
                Where-Object { Test-Path (Join-Path $_.FullName 'vcruntime140.dll') } |
                Sort-Object Name -Descending | Select-Object -First 1 -ExpandProperty FullName
            if (-not $crt) { throw "No x64 VC++ runtime found under $env:VCToolsRedistDir" }
        }
        Get-ChildItem $crt -Filter '*.dll' | Where-Object { $_.Name -match '^(msvcp140|vcruntime140)' } |
            ForEach-Object { Copy-Item $_.FullName $dist }
        # And checked: whatever anything deployed imports from the runtime's
        # folder or from Qt must be next to it.
        $shipped = @{}
        Get-ChildItem $dist -Recurse -Include '*.dll', '*.exe' | ForEach-Object { $shipped[$_.Name.ToLower()] = $true }
        $runtime = @{}
        Get-ChildItem $crt -Filter '*.dll' | ForEach-Object { $runtime[$_.Name.ToLower()] = $true }
        $lacking = @()
        foreach ($binary in Get-ChildItem $dist -Recurse -Include '*.dll', '*.exe') {
            $delayed = $false
            foreach ($line in (& dumpbin /nologo /dependents $binary.FullName)) {
                if ($line -match 'delay load') { $delayed = $true }
                elseif ($line -match 'Image has the following dependencies') { $delayed = $false }
                elseif (-not $delayed -and $line -match '^\s+(\S+\.dll)\s*$') {
                    $import = $Matches[1].ToLower()
                    if (($runtime[$import] -or $import -like 'qt6*') -and -not $shipped[$import]) {
                        $lacking += "$($binary.Name) needs $import"
                    }
                }
            }
        }
        if ($lacking) { throw "Deployed files import DLLs that are not shipped:`n$(($lacking | Sort-Object -Unique) -join "`n")" }
        Write-Host "Deployed to $dist"
    }
} finally {
    Pop-Location
}
