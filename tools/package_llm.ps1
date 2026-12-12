# Builds BRUTE//LLM and packs it as a portable zip for a GitHub release.
#
#   powershell -ExecutionPolicy Bypass -File tools\package_llm.ps1
#
# The zip holds brute_llm.exe (statically linked: no DLLs needed), an empty
# models\ folder and a short README. llama.cpp is not included: on first run
# the app downloads the right build for the PC's GPU into runtime\.
# Output: dist\BRUTE-LLM-<version>-win-x64.zip, version from apps\brute_llm\VERSION.
# Then tools\make_manifests.ps1 writes the Scoop and winget manifests for it.

param([string]$Root = (Split-Path -Parent $PSScriptRoot),
      [string]$Version = '')

$ErrorActionPreference = 'Stop'
$build = Join-Path $Root 'build'
cmake --build $build -j 8 --target brute_llm
if ($LASTEXITCODE -ne 0) { throw 'Build failed' }

if (-not $Version) { $Version = (Get-Content (Join-Path $Root 'apps\brute_llm\VERSION') -Raw).Trim() }
$name = "BRUTE-LLM-$Version-win-x64"
$dist = Join-Path $Root 'dist'
$stage = Join-Path $dist $name
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Force (Join-Path $stage 'models') | Out-Null
Copy-Item (Join-Path $build 'brute_llm.exe') $stage
# Licenses: ours (Apache-2.0) and Dear ImGui's MIT notice, which binaries must carry.
Copy-Item (Join-Path $Root 'LICENSE') (Join-Path $stage 'LICENSE.txt')
Copy-Item (Join-Path $Root 'NOTICE') (Join-Path $stage 'NOTICE.txt')
Copy-Item (Join-Path $Root 'third_party\imgui\LICENSE.txt') (Join-Path $stage 'LICENSE-imgui.txt')
Set-Content (Join-Path $stage 'models\PUT-GGUF-MODELS-HERE.txt') -Encoding ascii -Value @'
Put .gguf model files here, or download them in the app's FIND MODELS tab.
'@
Set-Content (Join-Path $stage 'README.txt') -Encoding ascii -Value @'
BRUTE//LLM - run language models on your own PC, made with Neo.

1. Run brute_llm.exe.
2. First run: press DOWNLOAD RUNTIME. The app fetches llama.cpp (the engine
   that runs the models) from github.com/ggml-org/llama.cpp, picking the build
   for your GPU (CUDA for NVIDIA, Vulkan for AMD and Intel, else CPU).
3. Open FIND MODELS, search, and download a model whose badge says FITS.
4. Pick it in the MODEL card and press LOAD MODEL. Then chat.

Everything stays in this folder: runtime\ (llama.cpp), models\, chats\ and
settings.json. To remove the app, delete the folder.

API for other apps: turn on FIXED PORT 8080 in the LIVE card, then point any
OpenAI-compatible tool at http://127.0.0.1:8080/v1 (this PC only).
'@
$zip = Join-Path $dist "$name.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path $stage -DestinationPath $zip
Remove-Item $stage -Recurse -Force
"wrote $zip ({0:N1} MB)" -f ((Get-Item $zip).Length / 1MB)
