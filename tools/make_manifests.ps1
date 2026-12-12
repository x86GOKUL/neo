# Writes Scoop and winget manifests for a BRUTE//LLM release zip.
#
#   powershell -ExecutionPolicy Bypass -File tools\package_llm.ps1
#   powershell -ExecutionPolicy Bypass -File tools\make_manifests.ps1 -GitHub you/brute-llm -License MIT
#
# Upload dist\BRUTE-LLM-<version>-win-x64.zip to a GitHub release tagged
# v<version> first: both manifests point at that download and pin its SHA-256.
# Output in dist\manifests\:
#   scoop\brute-llm.json                          -> commit to your Scoop bucket repo
#   winget\manifests\<x>\<Id>\<version>\*.yaml    -> pull request to microsoft/winget-pkgs

param(
    [Parameter(Mandatory = $true)][string]$GitHub,   # owner/repo hosting the releases
    [Parameter(Mandatory = $true)][string]$License,  # e.g. MIT (SPDX id), or Proprietary
    [string]$Publisher = '',                          # shown in winget; default: the GitHub owner
    [string]$Version = '',
    [string]$Root = ''
)

$ErrorActionPreference = 'Stop'
if (-not $Root) { $Root = Split-Path -Parent $PSScriptRoot }
if ($GitHub -notmatch '^[\w.-]+/[\w.-]+$') { throw "GitHub must look like owner/repo" }
$owner = $GitHub.Split('/')[0]
if (-not $Publisher) { $Publisher = $owner }
if (-not $Version) { $Version = (Get-Content (Join-Path $Root 'apps\brute_llm\VERSION') -Raw).Trim() }
$name = "BRUTE-LLM-$Version-win-x64"
$zip = Join-Path $Root "dist\$name.zip"
if (-not (Test-Path $zip)) { throw "Missing $zip - run tools\package_llm.ps1 first" }
$hash = (Get-FileHash $zip -Algorithm SHA256).Hash
$url = "https://github.com/$GitHub/releases/download/v$Version/$name.zip"
$home_ = "https://github.com/$GitHub"
$short = 'Run local LLMs on your PC: checks if a model fits your GPU, downloads it, chat and compare.'
$long = 'BRUTE//LLM is a small native app for running GGUF language models with llama.cpp. ' +
        'It predicts whether a model fits your VRAM before you download it, finds and downloads models ' +
        'from Hugging Face, shows live speed and GPU use, compares two models side by side, and serves an ' +
        'OpenAI-compatible API for other apps. On first run it downloads the right llama.cpp build for ' +
        'your GPU (CUDA, Vulkan or CPU).'
$out = Join-Path $Root 'dist\manifests'
if (Test-Path $out) { Remove-Item $out -Recurse -Force }
$utf8 = New-Object Text.UTF8Encoding $false
function Quote-Yaml([string]$s) { "'" + $s.Replace("'", "''") + "'" }  # single-quoted YAML scalar

# --- Scoop -------------------------------------------------------------------
# persist: models, llama.cpp, chats, settings and the token survive app updates.
$scoop = [ordered]@{
    version      = $Version
    description  = $short
    homepage     = $home_
    license      = $License
    notes        = 'First run: press DOWNLOAD RUNTIME in the app to get llama.cpp for your GPU.'
    architecture = [ordered]@{ '64bit' = [ordered]@{ url = $url; hash = $hash.ToLower() } }
    extract_dir  = $name
    bin          = @(, @('brute_llm.exe', 'brute-llm'))
    shortcuts    = @(, @('brute_llm.exe', 'BRUTE LLM'))
    persist      = @('models', 'runtime', 'chats', 'settings.json', 'hf_token.bin')
    checkver     = [ordered]@{ github = $home_ }
    autoupdate   = [ordered]@{
        architecture = [ordered]@{ '64bit' = [ordered]@{ url = "https://github.com/$GitHub/releases/download/v`$version/BRUTE-LLM-`$version-win-x64.zip" } }
        extract_dir  = 'BRUTE-LLM-$version-win-x64'
    }
}
New-Item -ItemType Directory -Force (Join-Path $out 'scoop') | Out-Null
[IO.File]::WriteAllText((Join-Path $out 'scoop\brute-llm.json'), ($scoop | ConvertTo-Json -Depth 6), $utf8)

# --- winget ------------------------------------------------------------------
# A portable app inside a zip: winget unpacks it and adds a "brute-llm" command.
$id = ($Publisher -replace '[^A-Za-z0-9]', '') + '.BRUTE-LLM'
$mv = '1.10.0'
$dir = Join-Path $out ("winget\manifests\{0}\{1}\{2}" -f $id.Substring(0, 1).ToLower(), ($id -replace '\.', '\'), $Version)
New-Item -ItemType Directory -Force $dir | Out-Null
$date = Get-Date -Format 'yyyy-MM-dd'
$files = [ordered]@{
    "$id.yaml" = @"
# yaml-language-server: `$schema=https://aka.ms/winget-manifest.version.$mv.schema.json
PackageIdentifier: $id
PackageVersion: $Version
DefaultLocale: en-US
ManifestType: version
ManifestVersion: $mv
"@
    "$id.installer.yaml" = @"
# yaml-language-server: `$schema=https://aka.ms/winget-manifest.installer.$mv.schema.json
PackageIdentifier: $id
PackageVersion: $Version
Platform:
- Windows.Desktop
MinimumOSVersion: 10.0.17763.0
InstallerType: zip
NestedInstallerType: portable
NestedInstallerFiles:
- RelativeFilePath: $name\brute_llm.exe
  PortableCommandAlias: brute-llm
ReleaseDate: $date
Installers:
- Architecture: x64
  InstallerUrl: $url
  InstallerSha256: $hash
ManifestType: installer
ManifestVersion: $mv
"@
    "$id.locale.en-US.yaml" = @"
# yaml-language-server: `$schema=https://aka.ms/winget-manifest.defaultLocale.$mv.schema.json
PackageIdentifier: $id
PackageVersion: $Version
PackageLocale: en-US
Publisher: $(Quote-Yaml $Publisher)
PublisherUrl: https://github.com/$owner
PackageName: BRUTE LLM
PackageUrl: $home_
License: $(Quote-Yaml $License)
ShortDescription: $(Quote-Yaml $short)
Description: $(Quote-Yaml $long)
Moniker: brute-llm
Tags:
- llm
- llama-cpp
- gguf
- local-ai
- chat
ReleaseNotesUrl: $home_/releases/tag/v$Version
ManifestType: defaultLocale
ManifestVersion: $mv
"@
}
foreach ($f in $files.Keys) { [IO.File]::WriteAllText((Join-Path $dir $f), $files[$f] + "`n", $utf8) }

"Scoop:  $(Join-Path $out 'scoop\brute-llm.json')"
"winget: $dir"
"Both expect: $url"
"SHA-256: $hash"
