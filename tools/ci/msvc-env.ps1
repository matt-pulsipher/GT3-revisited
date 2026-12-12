# The x64 MSVC compiler's environment (vcvars64.bat) for the rest of a CI job (.github/workflows/build.yml, job desktop):
# Ninja builds need cl.exe and its INCLUDE / LIB on the environment, as the Visual Studio generator sets up by itself.
# Visual Studio's own Ninja comes with it on PATH.
$ErrorActionPreference = 'Stop'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'no Visual Studio with the x64 C++ tools' }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
$lines = cmd /c "`"$vcvars`" >nul && set"
if ($LASTEXITCODE -ne 0) { throw "$vcvars failed" }
foreach ($line in $lines) {
    if ($line -match '^([^=]+)=(.*)$') { "$($Matches[1])=$($Matches[2])" | Out-File -FilePath $env:GITHUB_ENV -Encoding utf8 -Append }
}
