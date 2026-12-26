<div align="center">
  <img src="res/prestoide.svg" alt="PrestoIDE" width="96" height="96">
  <h1>PrestoIDE</h1>
  <p>English | <a href="README.ja.md">日本語</a></p>
</div>

A **small, fast** Windows IDE, **built directly on Win32**.  
It is built around C/C++, with other languages added through plugins. It works well for pure C/C++ projects, and especially for multi-language projects that embed C/C++.  
Written in **C++20 / Win32** with no JVM or browser engine for the core editor.

```text
PrestoIDE.exe [folder or file]
```

> Pass `--new-window` to open the welcome screen even if another PrestoIDE window is already open.

![A C++ and Node.js project in PrestoIDE: JavaScript, C++ and the running maze app side by side](docs/images/EmscriptenAndNode.png)

## Why PrestoIDE?

- **Fast and lightweight**: To stay light, it uses Win32 directly, with no UI framework in between. It targets < 200 ms startup (~100 ms median measured) and < 50 MB core memory (~14–24 MB measured).
- **C/C++ out of the box**: No setup needed. Automatically detects MSVC and LLVM (`clang-cl`), and builds using bundled CMake and Ninja without modifying your `PATH`. Folders without a `CMakeLists.txt` can still build and run single `.cpp` files.
- **Multi-language projects in one window**: JavaScript / TypeScript and Python plugins are included. CMake targets and plugin targets appear in the same list.
- **Extend it without making the core heavier**: Plugins run as separate processes and start when needed.
- **Everything Included**: Bundles CMake, Ninja, `clangd`, and `CodeLLDB` out of the box—just install MSVC separately.

## Features

### C++ Editing & Intelligence (`clangd` + Scintilla)
- Code completion, go-to-definition, find references, rename symbol, and document formatting
- `clang-tidy` diagnostics and quick fixes (`Alt+Enter`)
- CLion-style inline type hints for `auto` variables and lambdas
- Occurrence highlighting, overview scrollbar strip with diagnostics/Git markers, and file-type icons & colors

### Build, Run & Debug (`CodeLLDB`)
- 6 automatic build configurations: `Dev` / `Release` / `RelWithDebInfo` × `MSVC` / `LLVM` (`clang-cl`), or follows `CMakePresets.json` if present
- Integrated debugger with breakpoints, step over/into/out, call stack, variables, registers, disassembly view, and instruction-level stepping
- **Release Assembly View (`Alt+2`)**: Inspect correlated Release assembly side-by-side with source lines (or live disassembly while paused in the debugger)

![Release assembly shown next to the C++ source, with matching lines colored](docs/images/Assembly.png)

![Debugger stopped at a break instruction, with disassembly next to the source](docs/images/Debugger.png)

### Workspace & Built-in Tools
- **Split Editor Groups**: Drag and drop tabs to reorder, move across groups, or split horizontally/vertically
- **Built-in Terminal**: ConPTY + `libvterm` terminal with `Ctrl+Click` to open URLs and file paths (`file.cpp:12` or `docs/file.md`)
- **Git Integration**: Status, diff view, commit, amending the last commit (message and/or files; asks first if it was already pushed, never force-pushes; merge commits are refused), read-only history graph, unpushed commit list, push, fetch and fast-forward-only pull (never merges), discarding the changes of one file after a confirmation (right-click a file in the Git panel; untracked files are deleted), stashing your changes (untracked files too) and restoring them with apply, pop or drop (a conflict keeps the stash; nothing is forced), switching or creating branches, and creating a GitHub repository with the `gh` CLI (uses your `gh auth login`; the IDE stores no token)
- **Full-Text Search, Markdown Viewer & Embedded Browser**: Search across files, read Markdown in a WebView2 viewer with synchronized scrolling, and run Emscripten `.html` targets in an embedded WebView2 browser
- **Image Viewer**: Open a PNG, JPEG, GIF, BMP, WebP, SVG or ICO file from the explorer, quick open or search and view it in an editor tab, with fit-to-window, 100%, mouse-wheel zoom, drag to pan, the pixel and file size, and automatic reload when the file changes on disk (read-only)
- **Audio Player**: Open an MP3, WAV, OGG, FLAC, M4A, AAC or Opus file the same way and play it in an editor tab with play/pause, a seek bar, volume, elapsed and total time, and the file name and size. Space plays or pauses, Left/Right seek, Up/Down change the volume. Playback never starts by itself, and formats the built-in browser cannot play show a clear message
- **Video Player**: MP4, WebM, MOV, M4V and OGV files open the same way in a player tab with play/pause (also by clicking the picture), a seek bar that works on large files, volume, speed, full screen (`F`), elapsed and total time, and the file size and resolution. Formats the built-in browser cannot play (for example MKV, or H.265 without a codec) show a clear message
- **Project Templates**: Built-in presets (Console, Win32 GUI, WebAssembly/Emscripten) plus custom `{{name}}` templates
- **Bilingual UI**: Switch between English and Japanese (`≡` → View → Change Display Language)

### AI Integration, Agents & Plugins
- **Built-in MCP Server (`PrestoIDE.exe --mcp`)**: Exposes editor selection, diagnostics, file operations, and `openDiff` review tabs over Claude Code lock files and named pipes
- **Agent Workspace**: Manage parallel `git worktree` tasks with embedded terminals, waiting-for-input badges, read-only diff review, `--no-ff` merges, and conversation branching (Claude Code `.jsonl` session fork)
- **Out-of-Process Plugin SDK (`sdk/presto_plugin.h`)**: Stdio JSON-RPC plugins that can embed their own windows into editor tabs, including a bundled **DSP Scope** plugin (`sdk/presto_dsp.h`)
- **Bundled Plugins**: JavaScript / TypeScript (Web), Python, C#, Go, Zig, Java, GLSL, WGSL and HLSL language support, and Kotlin highlighting, ship with the IDE as plugins. See [the plugin docs](https://prestoide.wheatbread.dev/docs/plugins/) for details
- **Shader Preview**: **≡ → View → Preview Shader** runs a GLSL fragment shader (`.frag`, or `.glsl`) in a read-only editor tab with WebGL2 and Shadertoy-style uniforms (`iResolution`, `iTime`, `iFrame`, `iMouse`). It reruns as you type, shows WebGL compile errors with your own line numbers, and has pause/play, time reset and a resolution and fps line. Write `void main()` or a Shadertoy-style `mainImage`. The preview is WebGL2 GLSL ES, not desktop GLSL, so a `#version 450` shader that passes `glslang` may not run there. A `.wgsl` file with an `@fragment` function runs the same way on WebGPU (the full-screen triangle vertex stage and the uniforms are added for you, or write your own `@vertex`); `@compute` shaders cannot be previewed
- **Discord Rich Presence**: Optional status display (Off / App only / Project & file name)

## Installation

Download `PrestoIDE-Setup-<version>.exe` from [GitHub Releases](https://github.com/wheatBread1306/PrestoIDE/releases/latest) and run it. To build the installer yourself, see [Building from Source](#building-from-source); it is created in `dist/`.

The installer is not code signed, so Windows SmartScreen may show a warning.

- Lets you choose which language plugins to install. To add or remove one later, run the installer again. Updates keep your choice.
- Installs per-user into `%LOCALAPPDATA%\Programs\wheatBread1306\PrestoIDE` (no administrator privileges required, `PATH` is untouched).
- Bundles **CMake**, **Ninja**, **clangd**, **CodeLLDB**, **TypeScript** (`tsgo`), **vscode-js-debug**, **ty**, **Ruff**, **debugpy**, **glslang**, **wgsl-analyzer**, **csharp-ls**, **netcoredbg**, **gopls**, **Delve**, **ZLS**, **DXC**, **Eclipse JDT Language Server**, and **java-debug**.
- **Requirement**: Install a C++ compiler separately (**Visual Studio Build Tools** / MSVC).

## Key Shortcuts

| Shortcut | Action |
|---|---|
| `Ctrl+F9` / `Shift+F10` / `Shift+F9` | Build / Run / Debug |
| `F8` / `F7` / `Shift+F8` / `F9` / `Ctrl+F2` | Step over / Step into / Step out / Continue / Stop |
| `Alt+2` | Open Release assembly side-by-side (or disassembly when paused) |
| `Alt+F12` | Toggle terminal |
| `Ctrl+B` / `F10` | Go to definition / Switch header & source |
| `Shift+F6` / `Alt+F7` | Rename symbol / Find references |
| `Ctrl+Shift+F` / `Ctrl+Alt+L` | Find in files / Format document |
| `Alt+Enter` | Show quick fixes for warnings and errors |
| `Alt+1` | Toggle file tree |
| `Ctrl+J` | Toggle bottom panel |
| `Ctrl+S` | Save all |

Every command is also accessible from the top-left `≡` menu.

## CLI (`probe`)

A lightweight command-line companion for quick checks and AI agents:

```text
probe errors <folder>                      Print errors and warnings concisely
probe build  <folder> [target]             Build the project or target
probe run    <folder> <target>             Run a target
probe asm    <folder> <source>             Generate correlated Release assembly
probe debug  <folder> <target> <file:line> Run debugger up to file:line
```

> Supports `--lang ja|en` to override output language.

## Building from Source

Requirements: Windows 10/11, **MSVC (Visual Studio Build Tools)**, PowerShell (`pwsh`), and **NSIS** (only required for `package.ps1`).

```powershell
pwsh -File scripts/fetch-tools.ps1      # Download pinned CMake, Ninja, clangd, CodeLLDB, WebView2 SDK
pwsh -File scripts/build.ps1            # Build Release into build/
pwsh -File scripts/build.ps1 -Test .    # Run ctest suite
pwsh -File scripts/package.ps1          # Create installer in dist/ (requires NSIS)
```

## Project Structure

- `src/core`, `src/project`, `src/rpc` — Core utilities, process/job management, CMake & toolchain detection, JSON-RPC
- `src/lsp`, `src/dap`, `src/asm` — `clangd` client, `CodeLLDB` client, assembly generation & line mapping
- `src/terminal`, `src/mcp` — ConPTY + `libvterm` terminal, MCP server
- `src/ui`, `src/editor`, `src/app` — Win32 UI widgets, Scintilla editor, application features
- `src/probe` — CLI `probe` executable
- `sdk/`, `samples/` — Plugin SDK (`presto_plugin.h`, `presto_dsp.h`) and sample plugins
- `third_party/` — Vendored core dependencies

## Third-Party Libraries & Tools

Core libraries compiled into `PrestoIDE`:

| Name | Version | License |
|---|---|---|
| Scintilla | 5.7.0 | HPND-style |
| Lexilla | 5.6.0 | HPND-style |
| libvterm | 0.3.3 | MIT |
| md4c | 0.6.0 | MIT |
| Seti UI Font | `2d6c5e6` | MIT |
| WebView2 SDK | 1.0.4402.50 | BSD-style |
| VST3 SDK (DSP Scope plugin) | 3.8.1 (build 84) | MIT |
| doctest (tests only) | 2.5.3 | MIT |

External tools fetched by `scripts/fetch-tools.ps1` and bundled in the installer:

| Name | Version | License |
|---|---|---|
| CMake | 4.5.1 | BSD-3-Clause |
| Ninja | 1.13.2 | Apache-2.0 |
| clangd | 23.1.0 | Apache-2.0 (with LLVM Exception) |
| CodeLLDB | 1.12.3 | MIT |
| TypeScript (`tsgo`) | 7.0.2 | Apache-2.0 |
| vscode-js-debug | 1.151.0 | MIT |
| ty | 1.4.0 | MIT |
| Ruff | 0.17.7 | MIT |
| debugpy | 1.8.22 | MIT |
| glslang | 16.7.0 | BSD-3-Clause and others (see `licenses/glslang.txt`) |
| wgsl-analyzer | 2026-11-02 | MIT or Apache-2.0 (see `licenses/wgsl-analyzer.txt`) |
| csharp-ls | 0.28.0 | MIT (see `licenses/csharp-ls.txt`) |
| netcoredbg | 3.2.0-1092 | MIT (see `licenses/netcoredbg.txt`) |
| gopls | 0.25.0 | BSD-3-Clause and others (see `licenses/gopls.txt`) |
| Delve | 1.28.0 | MIT and others (see `licenses/delve.txt`) |
| ZLS | 0.17.1 | MIT |
| DirectX Shader Compiler (DXC) | 1.10.2611 | NCSA and MIT (see `licenses/dxc.txt`) |
| Eclipse JDT Language Server | 1.61.0 | EPL-2.0 and others (see `licenses/jdtls.txt`) |
| java-debug | 0.53.1 | EPL-1.0 and others (see `licenses/java-debug.txt`) |

## License

[MIT License](LICENSE) © 2026 wheatBread1306
