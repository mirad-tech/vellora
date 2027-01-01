# Build Rust first, then the Qt shell and optional event-driven regressions.
# Requires an existing Qt MSVC kit, Rust MSVC, VS C++ tools and Windows SDK.
# The target (x64 or arm64) follows the Qt kit: msvc2022_64 or msvc2022_arm64.
param(
  [switch]$Debug,
  [switch]$Clean,
  [switch]$Test,
  [switch]$SkipRustTests,
  [switch]$BuildOnly,
  [switch]$RunOnly,
  [string]$QtRoot = $env:QT_ROOT,
  [string]$MsvcRoot = $env:VELLORA_MSVC_ROOT,
  [string]$WindowsSdkRoot = $env:WindowsSdkDir,
  [string]$BuildRoot,
  [string]$CargoTargetDir,
  [bool]$EmitLegacyOutput = $true,
  # Parallel C++ compiles (cl /MP); 1 compiles one file at a time.
  [int]$Jobs = [Environment]::ProcessorCount,
  # Test suite projects built at the same time (each still uses cl /MP).
  [int]$SuiteJobs = [Math]::Max(1, [Math]::Min(4, [int][Math]::Floor($Jobs / 2))),
  # Qt regression suites executed in parallel (each runs offscreen with isolated state).
  [int]$TestJobs = [Math]::Max(1, [Math]::Min(3, $Jobs - 1))
)
$ErrorActionPreference = 'Stop'
$project = $PSScriptRoot
$native = Split-Path -Parent $project
$spec = if ($Debug) { 'debug' } else { 'release' }
if (!$QtRoot) { $QtRoot = Join-Path $native 'qt\6.12.1\msvc2022_64' }
if (!$BuildRoot) { $BuildRoot = Join-Path $native "target\qt-$spec" }
if (!$CargoTargetDir) { $CargoTargetDir = Join-Path $native 'target' }
$BuildRoot = [IO.Path]::GetFullPath($BuildRoot)
$CargoTargetDir = [IO.Path]::GetFullPath($CargoTargetDir)
if ($BuildOnly -and $RunOnly) { throw '-BuildOnly and -RunOnly cannot be used together.' }
if ($RunOnly) {
  if ($QtRoot -and (Test-Path -LiteralPath (Join-Path $QtRoot 'bin'))) {
    $env:PATH = "$QtRoot\bin;$env:PATH"
  }
} else {
if (!(Test-Path -LiteralPath (Join-Path $QtRoot 'bin\qmake.exe'))) { throw "Qt qmake not found: $QtRoot" }
# The Qt kit decides the target: win32-arm64-msvc builds for Windows on Arm, anything else x64.
$xspec = & (Join-Path $QtRoot 'bin\qmake.exe') -query QMAKE_XSPEC
if ($LASTEXITCODE -ne 0) { throw 'Could not query the Qt kit target.' }
$arch = if ($xspec -match 'arm64') { 'arm64' } else { 'x64' }
$vsComponent = if ($arch -eq 'arm64') { 'Microsoft.VisualStudio.Component.VC.Tools.ARM64' } else { 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64' }
# Native compilers first; an x64 machine can still cross-build arm64 (not run it).
$msvcHosts = if ($arch -eq 'arm64') { @('HostARM64', 'Hostx64') } else { @('Hostx64') }
if (!$MsvcRoot) {
  $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
  if (!(Test-Path -LiteralPath $vswhere)) { throw 'Set -MsvcRoot to VC\Tools\MSVC or a version directory.' }
  $vs = & $vswhere -latest -products '*' -requires $vsComponent -property installationPath
  if (!$vs) { throw "No Visual Studio C++ $arch toolchain found." }
  $MsvcRoot = Join-Path $vs 'VC\Tools\MSVC'
}
function Find-MsvcBin([string]$Dir) {
  foreach ($h in $msvcHosts) {
    $bin = Join-Path $Dir "bin\$h\$arch"
    if (Test-Path -LiteralPath (Join-Path $bin 'cl.exe')) { return $bin }
  }
  return $null
}
if (Find-MsvcBin $MsvcRoot) { $msvc = Get-Item -LiteralPath $MsvcRoot }
else { $msvc = Get-ChildItem -LiteralPath $MsvcRoot -Directory | Where-Object { Find-MsvcBin $_.FullName } | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1 }
if (!$msvc) { throw "MSVC ($arch) not found: $MsvcRoot" }
$msvcBin = Find-MsvcBin $msvc.FullName
if (!$WindowsSdkRoot) { $WindowsSdkRoot = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10' }
$sdk = Get-ChildItem -LiteralPath (Join-Path $WindowsSdkRoot 'Lib') -Directory | Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName "um\$arch\kernel32.lib") } | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
if (!$sdk) { throw "Windows SDK ($arch) not found: $WindowsSdkRoot" }
# rc.exe and mt.exe: the SDK's own arm64 tools when present, else x64 ones.
$sdkBin = Join-Path $WindowsSdkRoot "bin\$($sdk.Name)\$arch"
if (!(Test-Path -LiteralPath (Join-Path $sdkBin 'rc.exe'))) { $sdkBin = Join-Path $WindowsSdkRoot "bin\$($sdk.Name)\x64" }
$env:PATH = "$msvcBin;$sdkBin;$QtRoot\bin;$env:PATH"
$env:INCLUDE = @((Join-Path $msvc.FullName 'include'), (Join-Path $WindowsSdkRoot "Include\$($sdk.Name)\ucrt"), (Join-Path $WindowsSdkRoot "Include\$($sdk.Name)\shared"), (Join-Path $WindowsSdkRoot "Include\$($sdk.Name)\um")) -join ';'
$env:LIB = @((Join-Path $msvc.FullName "lib\$arch"), (Join-Path $WindowsSdkRoot "Lib\$($sdk.Name)\ucrt\$arch"), (Join-Path $WindowsSdkRoot "Lib\$($sdk.Name)\um\$arch")) -join ';'
$env:CARGO_TARGET_DIR = $CargoTargetDir
Write-Host "Qt: $QtRoot ($xspec); MSVC: $msvcBin; SDK: $($sdk.Name); output: $BuildRoot"
# Cargo builds for its host unless that is not the Qt kit's target.
$rustTarget = if ($arch -eq 'arm64') { 'aarch64-pc-windows-msvc' } else { 'x86_64-pc-windows-msvc' }
$rustHost = (& rustc -vV | Select-String -Pattern '^host: (.+)$').Matches[0].Groups[1].Value.Trim()
$cargoArgs = @('build', '--manifest-path', (Join-Path $native 'Cargo.toml'), '--locked', '-p', 'vellora-bridge')
if (!$Debug) { $cargoArgs += '--release' }
if ($rustHost -ne $rustTarget) { $cargoArgs += @('--target', $rustTarget) }
& cargo @cargoArgs
if ($LASTEXITCODE -ne 0) { throw "Rust bridge build failed: $LASTEXITCODE" }
$bridge = if ($rustHost -ne $rustTarget) { Join-Path $CargoTargetDir "$rustTarget\$spec" } else { Join-Path $CargoTargetDir $spec }
if (!(Test-Path -LiteralPath (Join-Path $bridge 'vellora_bridge.lib'))) { throw "Missing newly built bridge: $bridge" }
if ($Test -and !$SkipRustTests -and $rustHost -eq $rustTarget) {
  & cargo test --manifest-path (Join-Path $native 'Cargo.toml') --locked -p vellora-core -p vellora-md -p vellora-bridge
  if ($LASTEXITCODE -ne 0) { throw "Rust regressions failed: $LASTEXITCODE" }
}
$useSccache = ($env:VELLORA_SCCACHE -eq '1') -and [bool](Get-Command 'sccache' -CommandType Application -ErrorAction SilentlyContinue)
$jomCmd = Get-Command 'jom' -CommandType Application -ErrorAction SilentlyContinue
$useJom = $useSccache -and [bool]$jomCmd
if ($useJom) {
  Write-Host "Build accelerator: jom ($($jomCmd.Source)) + sccache"
}
function Initialize-QtProject([string]$Pro, [string]$Output, [bool]$TestHooks = $false, [string[]]$ExtraArgs = @()) {
  New-Item -ItemType Directory -Force -Path $Output | Out-Null
  Push-Location $Output
  try {
    # Let the generated makefile clean only its own outputs. Never glob sources.
    if ($Clean -and (Test-Path -LiteralPath 'Makefile')) {
      & nmake /NOLOGO clean
      if ($LASTEXITCODE -ne 0) { throw "Qt clean failed: $LASTEXITCODE" }
    }
    $defines = if ($TestHooks) { 'DEFINES+=VELLORA_ENABLE_TEST_HOOKS' } else { 'DEFINES-=VELLORA_ENABLE_TEST_HOOKS' }
    $qmakeArgs = @($Pro, $defines, "CONFIG+=$spec", 'CONFIG-=debug_and_release', "BRIDGE_DIR=$($bridge.Replace('\','/'))")
    if ($ExtraArgs.Count) { $qmakeArgs += $ExtraArgs }
    if ($useJom) {
      # Single-file rules (no nmake batching) and no shared PDB -FS flag so
      # sccache can cache every Release .cpp compilation under jom /J.
      $qmakeArgs += @('CONFIG+=no_batch', 'QMAKE_CXXFLAGS-=-FS')
    }
    & (Join-Path $QtRoot 'bin\qmake.exe') @qmakeArgs
    if ($LASTEXITCODE -ne 0) { throw "qmake failed: $LASTEXITCODE" }
  } finally { Pop-Location }
}
# qmake's nmake Makefiles compile with batch rules (one cl call per source
# directory), so cl /MP compiles those files in parallel; qmake's -FS keeps the
# shared PDB safe. When jom + sccache is enabled, jom /J provides parallelism
# across single-file sccache cl invocations instead of /MP.
function Use-ParallelCl([scriptblock]$Body) {
  $oldCl = $env:CL
  try {
    if (!$useJom -and $Jobs -gt 1) { $env:CL = ("/MP$Jobs " + $oldCl).Trim() }
    & $Body
  } finally { $env:CL = $oldCl }
}
function Build-QtProject([string]$Pro, [string]$Output, [bool]$TestHooks = $false) {
  Initialize-QtProject $Pro $Output $TestHooks
  Push-Location $Output
  try {
    Use-ParallelCl {
      if ($useJom) {
        & $jomCmd.Source /NOLOGO /J ([Math]::Max(1, $Jobs)) 'CC=sccache cl' 'CXX=sccache cl'
      } else {
        & nmake /NOLOGO
      }
      if ($LASTEXITCODE -ne 0) { throw "Qt build failed: $LASTEXITCODE" }
    }
  } finally { Pop-Location }
}
# Independent projects: qmake one at a time, then up to $Concurrency make runs
# at once, each logging to build.log in its own output directory, which is
# printed whole when that project finishes.
function Build-QtProjects([object[]]$Projects, [int]$Concurrency = $SuiteJobs) {
  foreach ($p in $Projects) {
    $hooks = if ($p.ContainsKey('TestHooks')) { [bool]$p.TestHooks } else { $false }
    $extra = if ($p.ContainsKey('ExtraArgs')) { [string[]]$p.ExtraArgs } else { @() }
    Initialize-QtProject $p.Pro $p.Output $hooks $extra
  }
  # A list, not an array: the block below runs in its own scope.
  $failed = [Collections.Generic.List[string]]::new()
  $limit = [Math]::Max(1, $Concurrency)
  $perMakeJobs = [Math]::Max(1, [int][Math]::Ceiling($Jobs / $limit))
  $makeCmd = if ($useJom) {
    "/d /c `"`"$($jomCmd.Source)`" /NOLOGO /J $perMakeJobs `"CC=sccache cl`" `"CXX=sccache cl`" > build.log 2>&1`""
  } else {
    '/d /c nmake /NOLOGO > build.log 2>&1'
  }
  Use-ParallelCl {
    $queue = [Collections.Generic.Queue[object]]::new([object[]]$Projects)
    $running = @()
    while ($queue.Count -or $running.Count) {
      while ($queue.Count -and $running.Count -lt $limit) {
        $p = $queue.Dequeue()
        $info = [Diagnostics.ProcessStartInfo]::new($env:ComSpec, $makeCmd)
        $info.WorkingDirectory = $p.Output
        $info.UseShellExecute = $false
        $running += [pscustomobject]@{ Project = $p; Process = [Diagnostics.Process]::Start($info) }
      }
      $done = @($running | Where-Object { $_.Process.HasExited })
      if (!$done.Count) { Start-Sleep -Milliseconds 150; continue }
      foreach ($r in $done) {
        $r.Process.WaitForExit()
        $log = Join-Path $r.Project.Output 'build.log'
        Write-Host "==> Built $($r.Project.Pro) (exit $($r.Process.ExitCode))"
        # cl and nmake write the console code page, as when PowerShell reads their output.
        if (Test-Path -LiteralPath $log) { Write-Host ([IO.File]::ReadAllText($log, [Console]::OutputEncoding)) }
        if ($r.Process.ExitCode -ne 0) { $failed.Add("$($r.Project.Pro): $($r.Process.ExitCode)") }
      }
      # Remove only the snapshot whose exit codes were collected above.
      $running = @($running | Where-Object { $_ -notin $done })
    }
  }
  if ($failed.Count) { throw ("Qt build failed: " + ($failed -join '; ')) }
}
# The math renderer, built once and linked by the app and every suite.
$microtexDir = Join-Path $BuildRoot 'microtex'
$microtexLib = Join-Path $microtexDir 'microtex.lib'
if ($env:VELLORA_REUSE_MICROTEX -eq '1' -and !$Clean -and (Test-Path -LiteralPath $microtexLib) -and (Get-Item -LiteralPath $microtexLib).Length -gt 0) {
  Write-Host "==> Reusing cached MicroTeX library: $microtexLib"
} else {
  Build-QtProject (Join-Path $native 'third_party\microtex\microtex.pro') $microtexDir
}
}
$exe = Join-Path $BuildRoot 'app\vellora.exe'
$allSuites = @(
  @{ Project = 'regressions'; Output = 'tests'; Exe = 'vellora-regressions'; Lib = 'app'; NeedsTestApp = $true },
  @{ Project = 'conflict_regressions'; Output = 'conflict-tests'; Exe = 'vellora-conflict-regressions'; Lib = 'app' },
  @{ Project = 'i18n_regressions'; Output = 'i18n-tests'; Exe = 'vellora-i18n-regressions'; Lib = 'app' },
  @{ Project = 'settings_regressions'; Output = 'settings-tests'; Exe = 'vellora-settings-regressions'; Lib = 'app' },
  @{ Project = 'wikilink_regressions'; Output = 'wikilink-tests'; Exe = 'vellora-wikilink-regressions'; Lib = 'app' },
  @{ Project = 'document_stats_regressions'; Output = 'document-stats-tests'; Exe = 'vellora-document-stats-regressions'; Lib = 'app' },
  @{ Project = 'code_copy_regressions'; Output = 'code-copy-tests'; Exe = 'vellora-code-copy-regressions'; Lib = 'app' },
  @{ Project = 'chrome_ui_regressions'; Output = 'chrome-ui-tests'; Exe = 'vellora-chrome-ui-regressions'; Lib = '' },
  @{ Project = 'ime_raw_regressions'; Output = 'ime-raw-tests'; Exe = 'vellora-ime-raw-regressions'; Lib = 'app' },
  @{ Project = 'file_tree_regressions'; Output = 'file-tree-tests'; Exe = 'vellora-file-tree-regressions'; Lib = 'app' },
  @{ Project = 'focused_ui_feedback'; Output = 'focused-ui-tests'; Exe = 'vellora-focused-ui-feedback'; Lib = '' },
  @{ Project = 'fidelity_regressions'; Output = 'fidelity-tests'; Exe = 'vellora-fidelity-regressions'; Lib = 'docview' },
  @{ Project = 'theme_regressions'; Output = 'theme-tests'; Exe = 'vellora-theme-regressions'; Lib = 'app' },
  @{ Project = 'rename_regressions'; Output = 'rename-tests'; Exe = 'vellora-rename-regressions'; Lib = 'app' },
  @{ Project = 'tab_regressions'; Output = 'tab-tests'; Exe = 'vellora-tab-regressions'; Lib = 'app' },
  @{ Project = 'body_layout_regressions'; Output = 'body-layout-tests'; Exe = 'vellora-body-layout-regressions'; Lib = 'app' },
  @{ Project = 'accessibility_regressions'; Output = 'accessibility-tests'; Exe = 'vellora-accessibility-regressions'; Lib = 'docview' },
  @{ Project = 'serialization_regressions'; Output = 'serialization-tests'; Exe = 'vellora-serialization-regressions'; Lib = 'docview' },
  @{ Project = 'feedback_document_regressions'; Output = 'feedback-document-tests'; Exe = 'vellora-feedback-document-regressions'; Lib = 'app' },
  @{ Project = 'chrome_accessibility_regressions'; Output = 'chrome-accessibility-tests'; Exe = 'vellora-chrome-accessibility-regressions'; Lib = '' },
  @{ Project = 'parity_document_regressions'; Output = 'parity-document-tests'; Exe = 'vellora-parity-document-regressions'; Lib = 'app' },
  @{ Project = 'highlight_parity'; Output = 'highlight-parity-tests'; Exe = 'vellora-highlight-parity'; Lib = '' }
)
$selectedRaw = if ($env:VELLORA_QT_SUITES) { $env:VELLORA_QT_SUITES.Trim() } else { '' }
if ($selectedRaw) {
  $selectedSet = @($selectedRaw -split '\s+' | Where-Object { $_ })
  $suites = @($allSuites | Where-Object { $_.Project -in $selectedSet })
  if (!$suites.Count) { throw "VELLORA_QT_SUITES matched no suites: $selectedRaw" }
} else {
  $suites = $allSuites
}
if (!$RunOnly) {
if ($Test) {
  # Build shared static libraries once concurrently (app-common avoids compiling
  # 29 unchanged .cpp files twice for app + test-app; test-lib-docview avoids
  # compiling 12 docview .cpp files twice for test-lib-docview + test-lib-app).
  $needsTestApp = @($suites | Where-Object { $_.NeedsTestApp }).Count -gt 0
  $needsAppLib = @($suites | Where-Object { $_.Lib -eq 'app' }).Count -gt 0
  $needsDocviewLib = $needsAppLib -or (@($suites | Where-Object { $_.Lib -eq 'docview' }).Count -gt 0)
  $libProjects = [Collections.Generic.List[object]]::new()
  if ($needsTestApp) {
    $libProjects.Add(@{ Pro = (Join-Path $project 'vellora_common.pro'); Output = (Join-Path $BuildRoot 'app-common'); TestHooks = $false })
  } else {
    $libProjects.Add(@{ Pro = (Join-Path $project 'vellora.pro'); Output = (Join-Path $BuildRoot 'app'); TestHooks = $false })
  }
  if ($needsDocviewLib) {
    $libProjects.Add(@{ Pro = (Join-Path $project 'tests\test_lib_docview.pro'); Output = (Join-Path $BuildRoot 'test-lib-docview'); TestHooks = $false })
  }
  if ($needsAppLib) {
    $libProjects.Add(@{ Pro = (Join-Path $project 'tests\test_lib_app.pro'); Output = (Join-Path $BuildRoot 'test-lib-app'); TestHooks = $false })
  }
  Build-QtProjects @($libProjects) $SuiteJobs
  if ($needsTestApp) {
    $appTargets = @(
      @{ Pro = (Join-Path $project 'vellora.pro'); Output = (Join-Path $BuildRoot 'app'); TestHooks = $false; ExtraArgs = @('VELLORA_APP_COMMON_LIB=1') },
      @{ Pro = (Join-Path $project 'vellora.pro'); Output = (Join-Path $BuildRoot 'test-app'); TestHooks = $true; ExtraArgs = @('VELLORA_APP_COMMON_LIB=1') }
    )
    Build-QtProjects @($appTargets) $SuiteJobs
  }
} else {
  Build-QtProject (Join-Path $project 'vellora.pro') (Join-Path $BuildRoot 'app')
}
if (!(Test-Path -LiteralPath $exe)) { throw "Missing built app: $exe" }
# Retain the installer script's established input path, never use it as input.
if ($EmitLegacyOutput) { Copy-Item -LiteralPath $exe -Destination (Join-Path $project 'vellora.exe') -Force }
}
if ($Test) {
  if (!$RunOnly) {
    # Most suites compile a single .cpp and link against the prebuilt static test
    # library, so saturate all cores (up to 4) for their compile+link phase.
    $suiteLinkJobs = [Math]::Max(1, [Math]::Min(4, $Jobs))
    $suiteProjects = foreach ($s in $suites) {
      @{ Pro = (Join-Path $project ("tests\" + $s.Project + '.pro')); Output = (Join-Path $BuildRoot $s.Output) }
    }
    Build-QtProjects @($suiteProjects) $suiteLinkJobs
  }
  if (!$BuildOnly) {
  $oldPlatform = $env:QT_QPA_PLATFORM
  $oldFontDir = $env:QT_QPA_FONTDIR
  try {
    $env:QT_QPA_PLATFORM = 'offscreen'
    if (!$env:QT_QPA_FONTDIR -and $env:WINDIR) { $env:QT_QPA_FONTDIR = Join-Path $env:WINDIR 'Fonts' }
    $failedSuites = [Collections.Generic.List[string]]::new()
    # Timing-sensitive suites (event-loop pause budget, sub-100ms animation frames,
    # async-index races) run serially after the parallel pool to avoid CPU contention flakes.
    $serialNames = @('regressions', 'wikilink_regressions', 'parity_document_regressions')
    $parallelSuites = @($suites | Where-Object { $_.Project -notin $serialNames })
    $serialSuites = @($suites | Where-Object { $_.Project -in $serialNames })
    $testLimit = [Math]::Max(1, $TestJobs)
    $testQueue = [Collections.Generic.Queue[object]]::new([object[]]$parallelSuites)
    $runningTests = @()
    while ($testQueue.Count -or $runningTests.Count) {
      while ($testQueue.Count -and $runningTests.Count -lt $testLimit) {
        $suite = $testQueue.Dequeue()
        $output = Join-Path $BuildRoot $suite.Output
        $bin = Join-Path $output ($suite.Exe + '.exe')
        $xml = Join-Path $output 'results.xml'
        $txt = Join-Path $output 'results.txt'
        $runLog = Join-Path $output 'run.log'
        $cmdLine = "/d /c `"`"$bin`" -o `"$xml,junitxml`" -o `"$txt,txt`" > `"$runLog`" 2>&1`""
        $info = [Diagnostics.ProcessStartInfo]::new($env:ComSpec, $cmdLine)
        $info.WorkingDirectory = $output
        $info.UseShellExecute = $false
        $runningTests += [pscustomobject]@{ Suite = $suite; Output = $output; Process = [Diagnostics.Process]::Start($info) }
      }
      $doneTests = @($runningTests | Where-Object { $_.Process.HasExited })
      if (!$doneTests.Count) { Start-Sleep -Milliseconds 100; continue }
      foreach ($r in $doneTests) {
        $r.Process.WaitForExit()
        $txt = Join-Path $r.Output 'results.txt'
        $runLog = Join-Path $r.Output 'run.log'
        if (Test-Path -LiteralPath $txt) { Get-Content -LiteralPath $txt }
        elseif (Test-Path -LiteralPath $runLog) { Get-Content -LiteralPath $runLog }
        if ($r.Process.ExitCode -ne 0) { $failedSuites.Add("$($r.Suite.Project): $($r.Process.ExitCode)") }
      }
      $runningTests = @($runningTests | Where-Object { $_ -notin $doneTests })
    }
    foreach ($suite in $serialSuites) {
      $output = Join-Path $BuildRoot $suite.Output
      & (Join-Path $output ($suite.Exe + '.exe')) -o "$(Join-Path $output 'results.xml'),junitxml" -o "$(Join-Path $output 'results.txt'),txt"
      $suiteExit = $LASTEXITCODE
      if (Test-Path -LiteralPath (Join-Path $output 'results.txt')) { Get-Content -LiteralPath (Join-Path $output 'results.txt') }
      if ($suiteExit -ne 0) { $failedSuites.Add("$($suite.Project): $suiteExit") }
    }
    if ($failedSuites.Count) { throw ("Qt regressions failed: " + ($failedSuites -join '; ')) }
  } finally { $env:QT_QPA_PLATFORM = $oldPlatform; $env:QT_QPA_FONTDIR = $oldFontDir }
  }
}
if (!$RunOnly) { Write-Host "Built: $exe" }
