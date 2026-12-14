# ccache for the CI's Windows checks (.github/workflows/build.yml, job desktop): the official build, checked against its
# SHA-256, on the job's PATH.
$ErrorActionPreference = 'Stop'
$version = '4.10.2'
$sha256 = '6252f081876a9a9f700fae13a5aec5d0d486b28261d7f1f72ac11c7ad9df4da9'
$name = "ccache-$version-windows-x86_64"
$zip = Join-Path $env:RUNNER_TEMP "$name.zip"
Invoke-WebRequest -Uri "https://github.com/ccache/ccache/releases/download/v$version/$name.zip" -OutFile $zip
$got = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLower()
if ($got -ne $sha256) { throw "$name.zip: SHA-256 $got, expected $sha256" }
Expand-Archive $zip -DestinationPath $env:RUNNER_TEMP -Force
Join-Path $env:RUNNER_TEMP $name | Out-File -FilePath $env:GITHUB_PATH -Encoding utf8 -Append
