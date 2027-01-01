<#
.SYNOPSIS
  Build (optionally) and smoke-test the Freya MSI in both
  install scopes.

.DESCRIPTION
  With -DistRoot, builds the MSI from that distribution root
  (bin\freya.exe, bin\freya-lsp.exe, bin\libfreya.dll,
  include\Freya.h, share\freya\std) with WiX
  5.0.2 and the pinned WixToolset.UI.wixext 5.0.2 extension.
  With -MsiPath, smoke-tests an already built MSI instead.

  Cases, each installed silently, verified, uninstalled, and
  verified clean (executable gone, PATH entry gone).
  Every install and uninstall log must also show
  RollbackDisabled and no Config.Msi path: the package
  disables Windows Installer rollback, whose .rbf files
  under <drive>:\Config.Msi fail with error 1926
  (access denied setting file security) on secondary
  volumes whose root ACL, filesystem, or antivirus
  refuses the rollback security descriptor:
    1. Per-user, custom INSTALLFOLDER, FREYA_ADDTOPATH=0.
    2. Per-user, default folder (%LOCALAPPDATA%\Programs\Freya),
       PATH on by default (user PATH).
    3. All-users, custom INSTALLFOLDER, FREYA_ADDTOPATH=1
       (system PATH).
    4. All-users, default folder (%ProgramFiles%\Freya),
       FREYA_ADDTOPATH=0.

  Every case runs the installed freya --version,
  freya run examples\hello.frey, a probe project whose
  build.frey imports std/build and whose program imports
  std/collections, a program importing std modules, and
  freya new + freya build on a scaffolded project, each
  with FREYA_STD unset and empty: std discovery must come
  from the installed layout, never the environment or a
  ./std in the working directory, which is how the MSI
  once shipped unable to find its standard library (the
  exe sits in the install folder beside share\freya\std,
  not in a bin\ below it). Any failure throws, prints
  the msiexec log tail, and exits nonzero. All-users cases
  need an elevated shell (CI runners qualify); pass
  -SkipMachine to run only the per-user cases.

.EXAMPLE
  pwsh packaging\windows\smoke-msi.ps1 -DistRoot C:\dist\freya-0.3.0 -Arch x64
.EXAMPLE
  pwsh packaging\windows\smoke-msi.ps1 -MsiPath .\freya-windows-x86_64.msi
#>
[CmdletBinding()]
param(
    [string]$DistRoot,
    [string]$MsiPath,
    [ValidateSet('x64', 'arm64')]
    [string]$Arch = 'x64',
    [string]$Version,
    [string]$HelloPath,
    [switch]$SkipMachine
)

$ErrorActionPreference = 'Stop'
$script:RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$script:WorkDir = Join-Path ([IO.Path]::GetTempPath()) `
    ("freya-msi-smoke-" + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $script:WorkDir | Out-Null
$script:LogDir = Join-Path $script:WorkDir 'logs'
New-Item -ItemType Directory -Path $script:LogDir | Out-Null

function Assert-True {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) { throw "ASSERT FAILED: $Message" }
    Write-Host "  ok: $Message"
}

function Get-NormalizedPath {
    param([string]$Path)
    return $Path.Trim().TrimEnd('\').ToLowerInvariant()
}

function Get-PathEntries {
    param([ValidateSet('User', 'Machine')][string]$Scope)
    if ($Scope -eq 'User') {
        $key = 'HKCU:\Environment'
    } else {
        $key = 'HKLM:\SYSTEM\CurrentControlSet\Control\' +
               'Session Manager\Environment'
    }
    $value = (Get-ItemProperty -Path $key -Name 'Path' `
        -ErrorAction SilentlyContinue).Path
    if (-not $value) { return @() }
    return @($value -split ';' | Where-Object { $_.Trim() } |
        ForEach-Object { Get-NormalizedPath $_ })
}

function Test-PathEntry {
    param(
        [ValidateSet('User', 'Machine')][string]$Scope,
        [string]$Directory
    )
    $entries = Get-PathEntries -Scope $Scope
    return $entries -contains (Get-NormalizedPath $Directory)
}

function Assert-PathEntry {
    param(
        [ValidateSet('User', 'Machine')][string]$Scope,
        [string]$Directory,
        [bool]$Expected,
        [string]$Label
    )
    $actual = Test-PathEntry -Scope $Scope -Directory $Directory
    Assert-True ($actual -eq $Expected) `
        "$Label : $Scope PATH contains '$Directory' = $Expected (actual $actual)"
}

function Invoke-Msiexec {
    param([string[]]$Arguments, [string]$LogName)
    $log = Join-Path $script:LogDir $LogName
    # Quote only where msiexec expects it: a property value
    # with spaces is NAME="value", a plain argument with
    # spaces is "argument", and a property without spaces
    # stays bare. Quoting the whole NAME=value assignment
    # makes msiexec reject the command line with a modal
    # dialog before it opens the log, which hangs a silent
    # CI install.
    $quoted = foreach ($arg in $Arguments) {
        if ($arg -match '^([A-Za-z_][A-Za-z0-9_]*)=(.*\s.*)$') {
            $Matches[1] + '="' + $Matches[2] + '"'
        } elseif ($arg -match '\s') {
            '"' + $arg + '"'
        } else {
            $arg
        }
    }
    $argLine = ($quoted -join ' ') + " /l*v `"$log`""
    Write-Host "  msiexec $argLine"
    # Never wait unbounded: a hung msiexec (for example an
    # elevation prompt no one can answer on a CI runner)
    # must fail the smoke test with its log, not hang the
    # release job until the runner timeout.
    $process = Start-Process msiexec.exe -ArgumentList $argLine `
        -PassThru
    if (-not $process.WaitForExit(180000)) {
        Write-Host "  msiexec log exists: $(Test-Path $log)"
        if (Test-Path $log) {
            Write-Host "--- tail of $log ---"
            Get-Content $log -Tail 60 | Write-Host
            Write-Host "--- end of log tail ---"
        }
        $process.Kill()
        throw ("msiexec timed out after 180 seconds " +
               "(log: $log)")
    }
    # 3010 is success with a reboot requested; /norestart is
    # always passed, so nothing reboots under the script.
    if ($process.ExitCode -notin @(0, 3010)) {
        if (Test-Path $log) {
            Write-Host "--- tail of $log ---"
            Get-Content $log -Tail 60 | Write-Host
            Write-Host "--- end of log tail ---"
        }
        throw ("msiexec failed with exit code " +
               "$($process.ExitCode) (log: $log)")
    }
    Write-Host "  msiexec exit code $($process.ExitCode)"
}

function Assert-MsiRollbackDisabled {
    param([string]$LogName)
    $log = Join-Path $script:LogDir $LogName
    $text = Get-Content $log -Raw
    Assert-True ($text -match 'RollbackDisabled') `
        "$LogName shows RollbackDisabled"
    Assert-True ($text -notmatch 'Config\.Msi') `
        "$LogName has no Config.Msi rollback path"
}

function Invoke-FreyaTimed {
    param(
        [string]$Exe,
        [string[]]$Arguments,
        [string]$Label,
        [string]$WorkingDirectory,
        # 'unset' removes FREYA_STD, 'empty' sets it to '',
        # 'inherit' leaves the caller's environment alone.
        [ValidateSet('unset', 'empty', 'inherit')]
        [string]$FreyaStd = 'inherit'
    )
    $outFile = Join-Path $script:LogDir `
        ("freya-" + [Guid]::NewGuid().ToString('N') + '.out')
    $errFile = "$outFile.err"
    $savedFreyaStd = $env:FREYA_STD
    try {
        if ($FreyaStd -eq 'unset') {
            Remove-Item Env:FREYA_STD -ErrorAction SilentlyContinue
        } elseif ($FreyaStd -eq 'empty') {
            $env:FREYA_STD = ''
        }
        $startParams = @{
            FilePath = $Exe
            ArgumentList = $Arguments
            RedirectStandardOutput = $outFile
            RedirectStandardError = $errFile
            PassThru = $true
            NoNewWindow = $true
        }
        if ($WorkingDirectory) {
            $startParams.WorkingDirectory = $WorkingDirectory
        }
        $process = Start-Process @startParams
    } finally {
        if ($null -eq $savedFreyaStd) {
            Remove-Item Env:FREYA_STD -ErrorAction SilentlyContinue
        } else {
            $env:FREYA_STD = $savedFreyaStd
        }
    }
    if (-not $process.WaitForExit(180000)) {
        $process.Kill()
        throw "$Label timed out after 180 seconds"
    }
    $output = ''
    if (Test-Path $outFile) {
        $output += Get-Content $outFile -Raw
    }
    if (Test-Path $errFile) {
        $output += Get-Content $errFile -Raw
    }
    Assert-True ($process.ExitCode -eq 0) `
        "$Label exit code 0 (output: $output)"
    return $output
}

function Invoke-InstalledFreya {
    param([string]$Directory)
    $exe = Join-Path $Directory 'freya.exe'
    Assert-True (Test-Path $exe) "installed executable exists: $exe"
    $dll = Join-Path $Directory 'libfreya.dll'
    Assert-True (Test-Path $dll) "bundled libfreya.dll exists: $dll"
    $lsp = Join-Path $Directory 'freya-lsp.exe'
    Assert-True (Test-Path $lsp) "installed freya-lsp.exe exists: $lsp"
    $lspOut = Invoke-FreyaTimed -Exe $lsp `
        -Arguments @('--version') -Label 'freya-lsp --version'
    Assert-True ("$lspOut" -match 'freya-lsp') `
        "freya-lsp --version names the server (output: $lspOut)"
    $versionOut = Invoke-FreyaTimed -Exe $exe `
        -Arguments @('--version') -Label 'freya --version'
    if ($script:Version) {
        Assert-True ("$versionOut" -match [regex]::Escape($script:Version)) `
            "freya --version reports $($script:Version) (output: $versionOut)"
    }
    $helloOut = Invoke-FreyaTimed -Exe $exe `
        -Arguments @('run', $script:HelloPath) `
        -Label 'freya run hello' `
        -WorkingDirectory $script:ProbeDir
    Assert-True ("$helloOut" -match 'hello, freya') `
        "hello output is 'hello, freya' (output: $helloOut)"
    # The installed layout must find its standard library
    # with no FREYA_STD override and no ./std in the working
    # directory: build.frey imports std/build, the program
    # imports std/collections.
    $savedStd = $env:FREYA_STD
    try {
        Remove-Item Env:FREYA_STD -ErrorAction SilentlyContinue
        $runOut = Invoke-FreyaTimed -Exe $exe `
            -Arguments @('run', 'src\main.frey') `
            -Label 'freya run std probe' `
            -WorkingDirectory $script:ProbeDir
        Assert-True ("$runOut" -match '9') `
            "std probe output is '9' (output: $runOut)"
        $buildOut = Invoke-FreyaTimed -Exe $exe `
            -Arguments @('build') `
            -Label 'freya build std/build probe' `
            -WorkingDirectory $script:ProbeDir
        Assert-True ("$buildOut" -match 'checked core-tests') `
            "build.frey probe checked its test target (output: $buildOut)"
        Assert-True (-not (Test-Path (Join-Path $script:ProbeDir 'build'))) `
            "freya build produced no artifact directory"
    } finally {
        if ($null -ne $savedStd) {
            $env:FREYA_STD = $savedStd
        }
    }
    # The installed layout must resolve std imports with no
    # help from the environment: FREYA_STD unset and empty.
    # The MSI puts freya.exe at the install root and std
    # under share\freya\std, a different shape from the
    # archive's bin\ + share\freya\std, and only running
    # the installed binary proves both.
    foreach ($mode in @('unset', 'empty')) {
        $project = Join-Path $script:WorkDir `
            ("std-smoke-" + $mode + '-' +
             [Guid]::NewGuid().ToString('N'))
        New-Item -ItemType Directory -Path $project | Out-Null
        $program = @(
            'FROM std IMPORT strings',
            'FROM std IMPORT random',
            '',
            'PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:',
            "`trandom::seed(7)",
            "`tprint(strings::capitalize(`"freya`"))",
            "`tprint(random::integer(1, 1))",
            'END FUNCTION main'
        ) -join "`n"
        Set-Content -Path (Join-Path $project 'main.frey') `
            -Value $program -Encoding utf8
        $stdOut = Invoke-FreyaTimed -Exe $exe `
            -Arguments @('run', 'main.frey') `
            -Label "freya run std import (FREYA_STD $mode)" `
            -WorkingDirectory $project -FreyaStd $mode
        Assert-True ("$stdOut" -match 'Freya') `
            "std import output (FREYA_STD $mode): $stdOut"
        $null = Invoke-FreyaTimed -Exe $exe `
            -Arguments @('new', 'app') `
            -Label "freya new (FREYA_STD $mode)" `
            -WorkingDirectory $project -FreyaStd $mode
        $null = Invoke-FreyaTimed -Exe $exe `
            -Arguments @('build') `
            -Label "freya build (FREYA_STD $mode)" `
            -WorkingDirectory (Join-Path $project 'app') `
            -FreyaStd $mode
    }
}

function New-StdProbeProject {
    $probe = Join-Path $script:WorkDir 'std-probe'
    New-Item -ItemType Directory -Path (Join-Path $probe 'src') `
        -Force | Out-Null
    New-Item -ItemType Directory -Path (Join-Path $probe 'lib') `
        -Force | Out-Null
    $buildFrey = @'
FROM std IMPORT build

PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:
`tb.crate("core", root: "lib/core.frey")
`tIMMUTABLE VALUE VARIABLE tests: build::Target = b.freya_test("core-tests", entry: "src/main.frey")
`tRETURN b.graph(ARRAY tests END)
END FUNCTION targets
'@
    # Freya blocks are tab-indented; the here-string above
    # writes `t escapes literally, so expand them here.
    $buildFrey = $buildFrey.Replace('`t', "`t")
    Set-Content -Path (Join-Path $probe 'build.frey') `
        -Value $buildFrey -Encoding utf8
    $coreFrey = @'
PUBLIC FUNCTION answer() RETURNS IMMUTABLE VALUE integer:
`tRETURN 42
END FUNCTION answer
'@
    Set-Content -Path (Join-Path $probe 'lib\core.frey') `
        -Value $coreFrey.Replace('`t', "`t") -Encoding utf8
    $mainFrey = @'
FROM std IMPORT collections
FROM core IMPORT core

PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:
`tMUTABLE VALUE VARIABLE heap: collections::Heap OF integer = collections::heap_new OF integer()
`theap.push(3)
`theap.push(9)
`tprint(heap.pop().value_or(0))
END FUNCTION main
'@
    Set-Content -Path (Join-Path $probe 'src\main.frey') `
        -Value $mainFrey.Replace('`t', "`t") -Encoding utf8
    return $probe
}

function Invoke-SmokeCase {
    param(
        [string]$Name,
        [string[]]$InstallProperties,
        [string[]]$UninstallProperties,
        [string]$ExpectedDirectory,
        [ValidateSet('User', 'Machine', 'None')]
        [string]$PathScope,
        [bool]$PathExpected
    )
    Write-Host "Case: $Name"
    $exe = Join-Path $ExpectedDirectory 'freya.exe'
    Assert-True (-not (Test-Path $exe)) `
        "no pre-existing executable at $exe"
    Assert-PathEntry -Scope User -Directory $ExpectedDirectory `
        -Expected $false -Label 'before install'
    Assert-PathEntry -Scope Machine -Directory $ExpectedDirectory `
        -Expected $false -Label 'before install'

    $installed = $false
    try {
        Invoke-Msiexec -LogName "$Name-install.log" -Arguments `
            (@('/i', $script:MsiPath, '/qn', '/norestart') +
             $InstallProperties)
        Assert-MsiRollbackDisabled "$Name-install.log"
        $installed = $true
        Invoke-InstalledFreya -Directory $ExpectedDirectory
        if ($PathScope -ne 'None') {
            Assert-PathEntry -Scope $PathScope `
                -Directory $ExpectedDirectory `
                -Expected $PathExpected -Label 'after install'
            $other = if ($PathScope -eq 'User') { 'Machine' } else { 'User' }
            Assert-PathEntry -Scope $other `
                -Directory $ExpectedDirectory `
                -Expected $false -Label 'after install (other scope)'
        }
    } finally {
        if ($installed) {
            Invoke-Msiexec -LogName "$Name-uninstall.log" -Arguments `
                (@('/x', $script:MsiPath, '/qn', '/norestart') +
                 $UninstallProperties)
            Assert-MsiRollbackDisabled "$Name-uninstall.log"
        }
    }
    Assert-True (-not (Test-Path $exe)) `
        "executable removed by uninstall: $exe"
    Assert-PathEntry -Scope User -Directory $ExpectedDirectory `
        -Expected $false -Label 'after uninstall'
    Assert-PathEntry -Scope Machine -Directory $ExpectedDirectory `
        -Expected $false -Label 'after uninstall'
    Write-Host "Case passed: $Name"
}

function Build-Msi {
    param([string]$DistRoot, [string]$OutPath)
    foreach ($required in @('bin\freya.exe', 'bin\freya-lsp.exe',
                            'bin\libfreya.dll',
                            'include\Freya.h',
                            'share\freya\std')) {
        $path = Join-Path $DistRoot $required
        if (-not (Test-Path $path)) {
            throw "Distribution root is missing $required : $path"
        }
    }
    $toolsDir = Join-Path $env:USERPROFILE '.dotnet\tools'
    if ($env:PATH -notlike "*$toolsDir*") {
        $env:PATH = "$env:PATH;$toolsDir"
    }
    if (-not (Get-Command wix -ErrorAction SilentlyContinue)) {
        Write-Host 'Installing WiX 5.0.2 dotnet tool'
        & dotnet tool install --global wix --version 5.0.2
        if ($LASTEXITCODE -ne 0) {
            throw "dotnet tool install wix failed ($LASTEXITCODE)"
        }
    }
    $extensions = & wix extension list -g 2>&1 | Out-String
    if ($extensions -notmatch 'WixToolset\.UI\.wixext\s+5\.0\.2') {
        Write-Host 'Adding WixToolset.UI.wixext/5.0.2 extension'
        & wix extension add -g 'WixToolset.UI.wixext/5.0.2'
        if ($LASTEXITCODE -ne 0) {
            throw "wix extension add failed ($LASTEXITCODE)"
        }
    }
    # The license RTF path in freya.wxs is relative to the
    # repository root, so build from there.
    Push-Location $script:RepoRoot
    try {
        & wix build packaging\windows\freya.wxs -arch $Arch `
            -ext WixToolset.UI.wixext `
            -d "Version=$($script:Version)" `
            -d "DistRoot=$DistRoot" `
            -o $OutPath
        if ($LASTEXITCODE -ne 0) {
            throw "wix build failed ($LASTEXITCODE)"
        }
    } finally {
        Pop-Location
    }
    if (-not (Test-Path $OutPath)) {
        throw "MSI was not produced: $OutPath"
    }
    Write-Host "Built MSI: $OutPath"
}

try {
    if (-not $HelloPath) {
        $HelloPath = Join-Path $script:RepoRoot 'examples\hello.frey'
    }
    $script:HelloPath = (Resolve-Path $HelloPath).Path
    $script:ProbeDir = New-StdProbeProject
    if (-not $Version) {
        $module = Get-Content (Join-Path $script:RepoRoot 'MODULE.bazel') -Raw
        if ($module -match 'version\s*=\s*"([^"]+)"') {
            $Version = $Matches[1]
        }
    }
    $script:Version = $Version
    Write-Host "Freya MSI smoke: version=$Version arch=$Arch"
    Write-Host "Work directory: $($script:WorkDir)"

    if ($MsiPath) {
        $script:MsiPath = (Resolve-Path $MsiPath).Path
    } elseif ($DistRoot) {
        $script:MsiPath = Join-Path $script:WorkDir "freya-$Arch.msi"
        Build-Msi -DistRoot (Resolve-Path $DistRoot).Path `
            -OutPath $script:MsiPath
    } else {
        throw 'Pass -DistRoot to build the MSI or -MsiPath to test one.'
    }
    Write-Host "MSI under test: $($script:MsiPath)"

    $userDefault = Join-Path $env:LOCALAPPDATA 'Programs\Freya'
    $machineDefault = Join-Path $env:ProgramFiles 'Freya'
    foreach ($dir in @($userDefault, $machineDefault)) {
        if (Test-Path (Join-Path $dir 'freya.exe')) {
            throw ("An existing Freya install was found at $dir; " +
                   'uninstall it before running the smoke test.')
        }
    }

    $userCustom = Join-Path $script:WorkDir 'user-custom'
    Invoke-SmokeCase -Name 'per-user-custom-path-off' `
        -InstallProperties @('MSIINSTALLPERUSER=1', 'ALLUSERS=2',
            "INSTALLFOLDER=$userCustom", 'FREYA_ADDTOPATH=0') `
        -UninstallProperties @('MSIINSTALLPERUSER=1', 'ALLUSERS=2') `
        -ExpectedDirectory $userCustom `
        -PathScope User -PathExpected $false

    Invoke-SmokeCase -Name 'per-user-default-path-on' `
        -InstallProperties @() `
        -UninstallProperties @('MSIINSTALLPERUSER=1', 'ALLUSERS=2') `
        -ExpectedDirectory $userDefault `
        -PathScope User -PathExpected $true

    if ($SkipMachine) {
        Write-Host 'Skipping all-users cases (-SkipMachine).'
    } else {
        $principal = New-Object Security.Principal.WindowsPrincipal(
            [Security.Principal.WindowsIdentity]::GetCurrent())
        if (-not $principal.IsInRole(
                [Security.Principal.WindowsBuiltInRole]::Administrator)) {
            throw ('All-users cases need an elevated shell; ' +
                   're-run elevated or pass -SkipMachine.')
        }
        $machineCustom = Join-Path $script:WorkDir 'machine-custom'
        Invoke-SmokeCase -Name 'all-users-custom-path-on' `
            -InstallProperties @('ALLUSERS=1',
                "INSTALLFOLDER=$machineCustom", 'FREYA_ADDTOPATH=1') `
            -UninstallProperties @('ALLUSERS=1') `
            -ExpectedDirectory $machineCustom `
            -PathScope Machine -PathExpected $true

        Invoke-SmokeCase -Name 'all-users-default-path-off' `
            -InstallProperties @('ALLUSERS=1', 'FREYA_ADDTOPATH=0') `
            -UninstallProperties @('ALLUSERS=1') `
            -ExpectedDirectory $machineDefault `
            -PathScope Machine -PathExpected $false
    }

    Write-Host 'MSI smoke test passed (both scopes).'
    Write-Host "Logs: $($script:LogDir)"
    exit 0
} catch {
    Write-Host "MSI smoke test FAILED: $($_.Exception.Message)"
    Write-Host "Logs: $($script:LogDir)"
    exit 1
}
