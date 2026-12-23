# Builds bin\RareReplay-Setup-<version>.exe: the native guard (MSVC), the window (.NET Framework) and
# the NSIS installer. -Test runs the tests of the guard and of the window first.
#   .\build.ps1 -Test
param(
    [switch]$Test,
    [string]$Compiler = $env:NSIS
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$src = Join-Path $root 'src'
$obj = Join-Path $root 'obj'
$bin = Join-Path $root 'bin'
New-Item -ItemType Directory -Force -Path $obj, $bin | Out-Null

$match = [regex]::Match((Get-Content -Raw -Encoding UTF8 "$src\app\AssemblyInfo.cs"), 'AssemblyVersion\("(\d+)\.(\d+)\.(\d+)\.0"\)')
if (!$match.Success) { throw 'No version in src\app\AssemblyInfo.cs.' }
$major, $minor, $patch = $match.Groups[1].Value, $match.Groups[2].Value, $match.Groups[3].Value
$version = "$major.$minor.$patch"

function Find-Tool([string]$Name, [string[]]$Places) {
    $known = $Places | Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -First 1
    if ($known) { return $known }
    $command = Get-Command $Name -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($command) { return $command.Source }
}

function Invoke-Checked([string]$What, [scriptblock]$Block) {
    & $Block
    if ($LASTEXITCODE) { throw "$What failed." }
}

# The C compiler's environment, from the Visual Studio Build Tools.
if (!(Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (!(Test-Path -LiteralPath $vswhere)) { throw 'Visual Studio Build Tools (C++) are missing.' }
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (!$vs) { throw 'The C++ tools of Visual Studio are missing.' }
    # vcvars64 prints harmless notes to stderr; PowerShell 5.1 would turn them into errors.
    cmd /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul 2>&1 && set" | ForEach-Object {
        if ($_ -match '^([^=]+)=(.*)$') { Set-Item -LiteralPath "env:$($Matches[1])" -Value $Matches[2] }
    }
}

$cflags = '/nologo', '/O1', '/W4', '/WX', '/GS', '/sdl', '/guard:cf', '/MT', '/DUNICODE', '/D_UNICODE', '/utf-8'
$libs = 'user32.lib', 'shell32.lib', 'ole32.lib', 'advapi32.lib', 'uuid.lib'
$lflags = '/SUBSYSTEM:WINDOWS', '/DYNAMICBASE', '/HIGHENTROPYVA', '/NXCOMPAT', '/CETCOMPAT', '/GUARD:CF',
    '/OPT:REF', '/OPT:ICF', '/DEPENDENTLOADFLAG:0x800', '/MANIFEST:EMBED', "/MANIFESTUAC:level='asInvoker' uiAccess='false'"

if ($Test) {
    Invoke-Checked 'Compiling the tests' { cl.exe $cflags "/Fo$obj\\" "/Fe$obj\guard_test.exe" "$root\tests\guard_test.c" /link /SUBSYSTEM:CONSOLE $libs }
    Invoke-Checked 'The guard tests' { & "$obj\guard_test.exe" }
}

Invoke-Checked 'Compiling the guard resources' {
    rc.exe /nologo /DVER_MAJOR=$major /DVER_MINOR=$minor /DVER_PATCH=$patch "/DVER_TEXT=\`"$version\`"" /fo "$obj\guard.res" "$src\guard\guard.rc"
}
Invoke-Checked 'Compiling the guard' {
    cl.exe $cflags "/Fo$obj\\" "/Fe$obj\RareReplayGuard.exe" "$src\guard\guard.c" "$obj\guard.res" /link $lflags $libs
}

$framework = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319'
$refs = 'System.Xaml.dll', 'System.Web.Extensions.dll', 'WPF\WindowsBase.dll', 'WPF\PresentationCore.dll', 'WPF\PresentationFramework.dll' |
    ForEach-Object { '/r:' + (Join-Path $framework $_) }
if ($Test) {
    Invoke-Checked 'Compiling the window tests' {
        & "$framework\csc.exe" /nologo /codepage:65001 /warnaserror+ /platform:x64 /main:RareReplay.AppTest `
            "/out:$obj\app_test.exe" $refs "$src\app\*.cs" "$root\tests\app_test.cs"
    }
    Invoke-Checked 'The window tests' { & "$obj\app_test.exe" }
}
Invoke-Checked 'Compiling the window' {
    & "$framework\csc.exe" /nologo /codepage:65001 /optimize+ /warnaserror+ /platform:x64 /target:winexe `
        "/out:$obj\RareReplay.exe" "/win32icon:$src\RareReplay.ico" "/win32manifest:$src\app\app.manifest" `
        "/resource:$src\app\Main.xaml,Main.xaml" "/resource:$src\RareReplay.ico,RareReplay.ico" $refs "$src\app\*.cs"
}

$makensis = Find-Tool 'makensis.exe' @($Compiler, "${env:ProgramFiles(x86)}\NSIS\makensis.exe")
if (!$makensis) { throw 'NSIS is missing.' }
$installer = Join-Path $bin "RareReplay-Setup-$version.exe"
Invoke-Checked 'Building the installer' {
    & $makensis /V2 "/DVERSION=$version" "/DPAYLOAD=$obj" "/DOUTPUT=$installer" "$root\installer\app.nsi"
}
Get-Item -LiteralPath $installer
