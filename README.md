# Neo

Neo-brutalist widgets for C++ GUIs: thick borders, hard offset shadows, flat loud colors,
and a press animation where widgets slide onto their shadow.

| Light | Dark |
|---|---|
| ![Light theme](docs/screenshot-light.png) | ![Dark theme](docs/screenshot-dark.png) |

## Showcase: BRUTE//BEAT

<img src="docs/logo-brute-beat.png" width="96" alt="BRUTE//BEAT logo">

![BRUTE//BEAT](docs/brute-beat.png)

A complete drum machine and bass synthesizer built with Neo, in `apps/brute_beat`. Every sound
is synthesized in real time: no samples, no audio libraries.

- **6 synthesized drums:** kick, snare, clap, closed and open hat (the open hat is cut off by
  the closed one), tom. Each has volume, tune and decay knobs plus mute and solo.
- **16-step sequencer:** accents (right-click), click-and-drag painting, swing, 4 pattern
  slots that switch on the next bar, presets, an algorithmic groove generator and a mutator.
  The playhead physically presses the cells it plays.
- **Bass synth with piano roll:** sawtooth and sub oscillator, resonant filter with envelope,
  glide between consecutive notes, and a choice of key, scale and octave, so every note fits.
- **Live play:** pads and a bass keyboard (mouse or keys `1`-`6` and `A`-`K`), with a REC mode
  that records what you play into the pattern.
- **Effects:** tempo-synced ping-pong delay, drive, master level.
- **Visuals:** an oscilloscope locked to the waveform, a 24-band FFT spectrum with peak hold,
  and level meters.
- **Other:** undo (`Ctrl+Z`), tap tempo, export 4 bars to WAV, dark theme.

```powershell
build\brute_beat.exe            # --dark, --play
```

The UI uses Neo two ways: ready-made widgets (`ui::Button`, `ui::Knob`, `ui::Toggle`,
`ui::BeginCard`...) and custom widgets (step cells, pads, piano roll, meters, scope) drawn with
`neo::drawBlock` through `neo::imgui::ImGuiPainter`, so everything shares one look.

## In progress: BRUTE//LLM

<img src="docs/logo-brute-llm.png" width="96" alt="BRUTE//LLM logo">

A native local-LLM workstation in `apps/brute_llm`: it runs llama.cpp's `llama-server` in the
background and shows what the hardware does while a model runs. Milestone 1: pick a `.gguf`
model, set GPU layers and context, load it, chat with streamed replies (STOP works mid-reply), and
watch live tokens per second, VRAM, GPU load, temperature, power and clock (NVIDIA, via the
driver's NVML), plus CPU, RAM and the server process. If the app exits, the server goes with it.

Milestone 2, models:

- **Fit check:** the app reads each model file's header (layers, KV heads, head size) and
  estimates the VRAM needed at the chosen context: weights + KV cache + working buffers. A badge
  shows FITS, TIGHT, PARTIAL (with how many layers fit on the GPU), CPU ONLY or TOO BIG, against
  the VRAM free right now. Free VRAM comes from Windows' counters, so checking doesn't wake a
  sleeping GPU.
- **AUTO** picks GPU layers and the longest context that fits.
- **Calibration:** after a load, the model card shows predicted vs measured VRAM (NVML, before vs
  after). On an RTX 4060 with Qwen2.5 1.5B: KV cache measured at 28 KB per token, as computed;
  predicted 1.4 GB vs 1.2 GB measured at 4K context, and 0.7 vs 0.5 GB for Qwen2.5 0.5B (it errs
  high, on purpose).
- **FIND MODELS:** searches Hugging Face for GGUF repos (most downloaded first), lists each
  repo's quantizations with sizes and a fit badge. The badge comes from the first few MB of one
  file (an HTTP range request), so nothing big is downloaded to judge it.
- **Download:** to models\ with progress and speed, PAUSE / RESUME (continues the .part
  file), a disk-space check, and split models (-00001-of-0000N) fetched part by part. Public
  repos only for now; gated ones need a login. A bar under the header shows progress, speed and
  time left on every screen.

Milestone 3, chats and comparing:

- **Chat history:** every chat is saved as you go, one JSON file per chat in `chats\`. The
  list beside the chat shows each one's title, date and model; click to reopen, right-click to
  delete (it goes to the Recycle Bin). NEW CHAT starts a fresh one.
- **COMPARE:** load a second model as B next to the one in the MODEL card. Both stay loaded,
  each in its own `llama-server`, and the fit check warns if B won't fit beside A. One prompt
  goes to both, one after the other so they never share the GPU, and the replies stream side by
  side with tokens/s, first-token time and a verdict like "A is 1.58x faster". Each model first
  answers a tiny prompt once, untimed, since the first answer after loading is slow.
- **Context bar:** under the chat, how much of the context window the conversation fills, e.g.
  "91 / 4,096 tokens" (the server's exact count: cached + new prompt + reply). It turns yellow at
  60% and red at 85%, with a hint to start a new chat.

Milestone 4, polish:

- **Logo and icon:** a pink tile with a speech bubble, drawn by `tools\make_logos.ps1` (now
  making all three app logos) and in the app header.
- **Settings** are kept in `settings.json`: theme, GPU layers, context, last model, model B and
  the API port.
- **API for other apps:** the loaded model's OpenAI-compatible address is in the LIVE card with a
  COPY button. FIXED PORT 8080 gives it a stable address (`http://127.0.0.1:8080/v1`) for
  other tools; it only listens on this PC.
- **First run:** with no `runtime\`, the MODEL card looks up llama.cpp's recent releases on
  GitHub, picks the build for this PC (CUDA 13 or 12 from the NVIDIA driver's version, Vulkan
  for AMD and Intel, else CPU), shows its size, and on DOWNLOAD RUNTIME fetches and unpacks it
  (with the `tar.exe` built into Windows).
- **Release zip:** `tools\package_llm.ps1` builds and writes
  `dist\BRUTE-LLM-<date>-win-x64.zip` (about 1 MB: the static .exe, a README, `models\`).

**Milestone 5: chat polish and fixes**

- **Rich replies:** Markdown via Neo's new text engine (headings, lists, tables, code blocks
  with COPY, links that open in the browser, emoji and Chinese/Japanese/Korean). Any text can
  be selected with the mouse and copied (Ctrl+C or right-click); each reply has a COPY button.
- **Chat SETTINGS:** system prompt and temperature, saved. EDIT takes your last message back
  to fix and resend; REGENERATE asks again.
- **Gated models:** TOKEN in FIND MODELS stores a Hugging Face read token, encrypted for your
  Windows account (DPAPI) and sent to huggingface.co only.
- **Downloads survive restarts:** a paused download comes back as PAUSED, ready to RESUME.
- **llama.cpp updates:** checked once per start. UPDATE unpacks the new build next to the old
  one and swaps it in when no model is loaded.
- **Exact fit:** sizes come from the GGUF tensor table (what goes to the GPU, what stays in
  RAM). Overhead was measured with nvidia-smi on llama.cpp b13171: predictions are within 1%
  for full and partial offload (they were 15% high). MoE models can keep their experts in
  system RAM (`--cpu-moe`), and AUTO picks that when it's what fits.

- **AMD/Intel (Vulkan):** tested on a Radeon 780M (104 tok/s with Qwen2.5 0.5B). Its driver
  crashed on llama.cpp's cooperative-matrix shaders, so when a Vulkan load dies, the app
  retries once without them (`GGML_VK_DISABLE_COOPMAT`) and remembers that.
- **Delete models:** DELETE above the model list (or right-click a model) moves it to the
  Recycle Bin after you confirm, all parts of a split model included. A loaded model can't
  be deleted. Right-click also has SHOW IN FOLDER.
- **FONTS:** pick any installed font for the interface, headings, chat text and code, with
  live preview. Interface size, chat text size, line spacing and code size are adjustable.
  Everything is saved; RESET TO DEFAULT goes back to Segoe UI and Consolas.

Not done yet: emoji are drawn in one color (color emoji need FreeType); Intel GPUs and the
update swap haven't run on real hardware here; the fit overhead was measured on one NVIDIA
GPU with Qwen2.5 models.

Setup: run the app and press DOWNLOAD RUNTIME, or unpack llama.cpp's Windows build (`llama-<build>-bin-win-cuda-<ver>-x64.zip` plus the
matching `cudart-...zip`) into `runtime\`, and put `.gguf` models in `models\`, both next to
the .exe or its parent folder. Neither folder is part of the source.

```powershell
build\brute_llm.exe              # --dark, --autoload (load the first model at start)
```

**Installing (once released):**

```powershell
scoop bucket add brute https://github.com/x86GOKUL/scoop-bucket
scoop install brute-llm
```

```powershell
winget install x86GOKUL.BRUTE-LLM
```

Or download the zip from the releases page and unpack it anywhere. The .exe isn't code-signed
yet, so Windows may show "Windows protected your PC": click **More info**, then **Run anyway**.
Scoop and winget installs don't show that warning. With Scoop, `models\`, `runtime\`, chats and
settings live in Scoop's persist folder, so updates keep them.

**Releasing a version:**

1. Set the version in `apps/brute_llm/VERSION`, then run
   `tools\package_llm.ps1`. It writes `dist\BRUTE-LLM-<version>-win-x64.zip`.
2. Create a GitHub release tagged `v<version>` and upload that zip.
3. Run `tools\make_manifests.ps1 -GitHub <you>/<repo> -Publisher "<name>"` (license: Apache-2.0).
   It writes manifests pinned to the zip's SHA-256 into `dist\manifests\`.
4. **Scoop:** commit `scoop\brute-llm.json` to your bucket repo (a GitHub repo named, say,
   `scoop-bucket`, with the file in a `bucket\` folder). After that, its `checkver` and
   `autoupdate` let Scoop's tools pick up new releases.
5. **winget:** open a pull request to
   [microsoft/winget-pkgs](https://github.com/microsoft/winget-pkgs) with the `winget\manifests\...`
   folder (`wingetcreate submit` can do it for you). Microsoft's bots validate and scan it; a
   human reviewer usually merges within a few days. Later versions go the same way.

## Showcase: BRUTE//SYS

<img src="docs/logo-brute-sys.png" width="96" alt="BRUTE//SYS logo">

![BRUTE//SYS](docs/brute-sys.png)

A live system monitor built with Neo, in `apps/brute_sys`. It reads Windows directly: no
libraries beyond the Windows SDK.

- **Five stat tiles:** CPU, memory (with commit charge), GPU, disk and network, each with a big
  live number and a scrolling 48-sample history chart that slides smoothly between samples.
- **GPU:** follows the busiest GPU (`AUTO`), so on a laptop with an idle discrete GPU it shows
  the integrated one doing the work. Click the tile's header to pin one GPU instead
  (`AUTO -> GPU 1 -> GPU 2 -> AUTO`). Usage is the busiest engine (3D, copy, video...), like Task Manager.
- **Network:** click the header to swap download and upload as the main number and bars.
- **Per-thread CPU:** one bar per logical processor, colored by load.
- **Storage:** every fixed and removable drive, with used space and free space.
- **Processes:** sortable columns (click a header), filter by name or PID, group by name
  (`firefox.exe x15`), and **END TASK** with a confirmation dialog. It won't end processes
  Windows needs (csrss, winlogon, lsass...), or itself.
- **Right-click a process:** open its file location, copy the PID (or all PIDs of a group) or
  the path, set its priority (Low to High; Realtime is left out on purpose), or end it.
- **Sensors:** the battery badge shows charge or drain power in watts (from the battery driver),
  and the CPU tile shows the ACPI thermal-zone temperature. Without admin rights or a kernel
  driver Windows doesn't expose the CPU die temperature or fan speed, so the thermal zone (the
  firmware's own reading, usually a few degrees under the die) is labelled `THERMAL`, not CPU.
- **Mini mode:** `MINI` (or `M`) shrinks the window to the five metrics as compact rows, in the
  top-right corner and always on top, for a second monitor while gaming or compiling. `ON TOP`
  (or `T`) unpins it, `FULL` (or `M`) brings the full view back.
- **Per-process GPU and I/O columns** (sortable): GPU is the busiest engine the process uses;
  I/O is all its file and device traffic (disk, network, pipes) in bytes per second. Windows
  only gives per-process network traffic to admin tools, so there's no separate network column.
- **CSV log:** `LOG CSV` (or `L`) writes every sample to `brute_sys_<date>_<time>.csv` next to
  the .exe: CPU, RAM, GPU, disk, network, thermal, battery and the busiest process.
- **SENSORS panel** (`SENSORS` button or `S`): every reading Windows gives without admin rights,
  in one place. CPU: usage, real clock speed now, cores, busiest thread, hottest thermal zone,
  processes, handles, uptime. Memory: in use, available, committed, page file, biggest process.
  Battery: charge, charge/drain watts, time left, energy now/full, **health** (full vs design
  capacity), voltage, cycles. Temperatures: every ACPI thermal zone and every SSD/NVMe sensor.
- **Tray icon and alerts:** the tray tooltip shows CPU, RAM, GPU and temperature. Minimizing
  hides the window to the tray (click the icon to bring it back, right-click for Show / Exit).
  A Windows notification fires for thermal >= 85 Â°C, battery <= 20 % unplugged, RAM >= 92 %,
  or CPU >= 90 % for 30 seconds, once per crossing. Logging and alerts keep running while hidden.
- **Other:** refresh every 0.5, 1 or 2 seconds, pause, uptime, dark theme.
  Keys: `Ctrl+F` search, `Up/Down` select, `Del` end task, `G` group, `P` pause, `S` sensors, `L` log, `M` mini.

<img src="docs/brute-sys-mini.png" width="320" alt="BRUTE//SYS mini mode, dark theme">

```powershell
build\brute_sys.exe             # --dark
```

Sampling runs on a background thread (`sysinfo.cpp`): `GetSystemTimes` and
`NtQuerySystemInformation` for CPU, PDH counters for disk and GPU (added by their English
names, so any Windows language works), `GetIfTable2` for network, and a Toolhelp snapshot for
processes. The UI only copies the latest snapshot, so it never waits on Windows.

## How it's built

Neo is split into a **core** that knows the design, and **adapters** that connect it to a
GUI toolkit.

```
include/neo/neo_core.h    The look: theme, Painter interface, one draw function per widget
src/neo_core.cpp          Plain C++17, no dependencies

include/neo/neo_text.h    Rich text: Markdown layout, hit testing, selection drawing
src/neo_text.cpp

include/neo/neo_imgui.h   Adapter for Dear ImGui (1.92+)
src/neo_imgui.cpp         Uses only ImGui's public API, so it works with any ImGui backend

examples/imgui_win32_dx11 Demo app (Windows, DirectX 11)
tests/test_neo.cpp        Core tests + headless ImGui interaction tests
```

The core never calls a toolkit. It draws through `neo::Painter`, which needs six methods:
`fillRect`, `strokeRect`, `fillCircle`, `polyline`, `text` and `measureText`.

## Using it with Dear ImGui

```cpp
#include "neo/neo_imgui.h"
namespace ui = neo::imgui;

// Once at startup (after ImGui::CreateContext):
ui::SetTheme(neo::Theme::light());          // or Theme::dark(), or your own
ui::SetFonts(bodyFont, headingFont);         // optional

// In your frame:
ui::BeginCard("Settings");
if (ui::Button("Save")) save();
ui::Checkbox("Autosave", &autosave);
ui::Toggle("Wi-Fi", &wifi);
ui::SliderFloat("Volume", &volume, 0, 100, "%.0f%%");
ui::InputText("Name", &name, "Your name");   // std::string or char buffer
ui::ProgressBar(progress);
ui::EndCard();
```

Widgets return `true` when clicked or changed, just like ImGui. They work alongside normal
`ImGui::` widgets, and `SetTheme()` restyles those too so the whole window matches.

Available: `Button`, `Checkbox`, `RadioButton`, `Toggle`, `SliderFloat`, `SliderInt`, `Knob`,
`ProgressBar`, `InputText`, `BeginCard`/`EndCard` (nestable), `Badge`, `Heading`, `Divider`,
`BeginDisabled`/`EndDisabled`, `Markdown`.

### Rich text

```cpp
ui::LoadWindowsFonts();   // Windows: Segoe UI + Consolas, with emoji and CJK merged in
// or any files (empty = default); call between frames to change fonts at run time:
ui::FontFiles files;
files.text = "C:\\Windows\\Fonts\\georgia.ttf";
ui::LoadWindowsFonts(files);
std::vector<ui::FontFamily> fonts = ui::ListWindowsFonts();  // installed families and styles
// or bring your own: ui::SetFonts(ui::FontSet{body, heading, text, textBold, textItalic, textBoldItalic, mono});

neo::TextStyle style;     // size, lineSpacing (1.45), codeScale (0.92), color, markdown
std::string link = ui::Markdown("##reply", text, width, style);  // returns a clicked link, or ""
```

`Markdown` handles what chat models write: headings, **bold**, *italic*, ~~strike~~, `code`,
fenced code blocks (with a COPY button), lists, quotes, rules, tables and links. Text can be
selected with the mouse (double-click for a word) and copied with Ctrl+C or the right-click
menu. Layouts are cached per id, so it's cheap every frame, even while text streams in. Set
`TextStyle::markdown = false` for plain, selectable text. The layout itself
(`neo::layoutMarkdown`) is in the core and draws through any `Painter`.

### Theming

Every color and size lives in `neo::Theme`. Change any field, or start from a preset:

```cpp
neo::Theme t = neo::Theme::light();
t.primary = neo::Color::hex(0x00E5A0);
t.borderWidth = 4;
t.rounding = 8;               // 0 = sharp corners
ui::SetTheme(t.scaled(dpiScale));
```

## Building

Requires CMake 3.16+ and a C++17 compiler. Dear ImGui is expected in `third_party/imgui`
(or set `NEO_IMGUI_DIR`).

```powershell
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 8
build\neo_tests.exe
build\brute_beat_tests.exe
build\brute_sys_tests.exe         # reads this machine; ends only a child copy of itself
build\neo_demo_imgui.exe          # add --dark for the dark theme
build\brute_beat.exe
build\brute_sys.exe
```

The two showcase apps share their window setup in `apps/common/platform_win32.cpp`
(Win32 + Direct3D 11); each app implements the small interface in `apps/common/app.h`.

Their logos are drawn by `tools/make_logos.ps1` on a 64-unit grid, which writes the `.ico`
files embedded in the executables (`apps/*/*.rc`) and the PNGs in `docs/`. The apps draw the
same geometry in their headers with Neo's painter (`drawLogo`), in the current theme's colors.
After changing a logo, update both and rerun:

```powershell
powershell -ExecutionPolicy Bypass -File tools\make_logos.ps1
```

### Adding Neo to your project

```cmake
add_subdirectory(neo)
target_link_libraries(my_app PRIVATE neo::imgui)   # or neo::core for the core only
```

If your project already builds ImGui as a target named `imgui`, Neo uses it instead of
building its own copy.

## Writing an adapter for another toolkit

1. Implement `neo::Painter` with the toolkit's drawing calls. For Qt that is `QPainter`
   (`fillRect`, `drawPolyline`, `drawText`, `QFontMetrics`); for SDL, wxWidgets, FLTK or JUCE,
   their 2D drawing APIs. `tests/test_neo.cpp` has a minimal example (`RecordingPainter`).
2. For each widget, use the toolkit's own input handling to work out hover, press, focus and
   value, put them in a `neo::WidgetState`, and call the matching `neo::draw*` function.
   In Qt that means subclassing e.g. `QAbstractButton` and calling `neo::drawButton` from
   `paintEvent`.
3. Reserve `theme.hoverLift` pixels above/left and `theme.shadowOffset` below/right of each
   widget for the lift and shadow.

## Known limitations

- `SliderFloat`/`SliderInt` can be reached with Tab but not adjusted with arrow keys yet
  (ImGui's public API has no clean way to take the arrow keys from navigation).
- Only the Dear ImGui adapter exists so far. The demo is Windows-only, but the core and the
  ImGui adapter are standard C++17 with no platform code.
- `Markdown` needs ImGui built with `IMGUI_USE_WCHAR32` for emoji (the CMake build sets it),
  and draws emoji in one color. Right-to-left scripts and complex shaping (such as Devanagari
  conjuncts) aren't supported, as in ImGui itself.
- Tested with Dear ImGui 1.93.1 and MinGW-w64 GCC 15.2 on Windows 11.

## License

Apache License 2.0: see [LICENSE](LICENSE) and [NOTICE](NOTICE). Dear ImGui is MIT-licensed
(`third_party/imgui/LICENSE.txt`); release zips include both licenses.
