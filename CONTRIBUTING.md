# Contributing to PrestoIDE

Thank you for your interest in contributing to **PrestoIDE**! Whether you are reporting a bug, proposing a new feature, or submitting a pull request, your help is greatly appreciated.

## Ways to Contribute

### Reporting Bugs
Before opening a new issue, please search existing issues to see if the problem has already been reported. When creating a bug report in the **Issues** tab, please include:
* **Environment:** Windows version (e.g., Windows 11 24H2), MSVC / Visual Studio Build Tools version, and compiler toolchain (`MSVC` or `LLVM/clang-cl`).
* **PrestoIDE version:** Installer version or git commit hash.
* **Steps to reproduce:** Clear, minimal steps to trigger the issue.
* **Expected vs. actual behavior:** What you expected to happen and what actually occurred.
* **Logs / Screenshots:** Any relevant console output, `probe` output, or screenshots.

### Suggesting Features & Improvements
If you have an idea for an enhancement, please open an issue describing:
* The problem or workflow your suggestion addresses.
* How the feature should behave from a user's perspective.
* Any impact on startup performance or memory footprint (PrestoIDE aims to keep startup under 200 ms and core memory low).

### Pull Requests

#### 1. Prerequisites
* Windows 10 / 11
* **MSVC (Visual Studio Build Tools)**
* **PowerShell (`pwsh`)**
* *(Optional)* **NSIS** — only required if you are running `scripts/package.ps1`

#### 2. Setup, Build, and Test
1. **Fork** the repository and create a new branch from `main` (e.g., `git checkout -b feat/my-change`).
2. Fetch the pinned external dependencies (`CMake`, `Ninja`, `clangd`, `CodeLLDB`, and `WebView2 SDK`):
   ```powershell
   pwsh -File scripts/fetch-tools.ps1
   ```
3. Build the project:
   ```powershell
   pwsh -File scripts/build.ps1
   ```
4. Run the `ctest` suite (`doctest` tests under `tests/`):
   ```powershell
   pwsh -File scripts/build.ps1 -Test .
   ```

#### 3. Coding Guidelines
* **Language standard:** C++20 (`CMAKE_CXX_STANDARD 20`, extensions off).
* **Zero warnings policy:** All modules under `src/`, `sdk/`, `plugins/`, and `samples/` are compiled with `/utf-8 /W4 /WX /permissive-`. Warnings are treated as errors—please ensure your changes compile cleanly with zero warnings.
* **Win32 conventions:** The project defines `UNICODE`, `_UNICODE`, `WIN32_LEAN_AND_MEAN`, and `NOMINMAX`, and links the CRT statically.
* **Project structure & CMake globbing:**
  * Core modules live in `src/<module>/` (`core`, `project`, `rpc`, `lsp`, `dap`, `asm`, `terminal`, `mcp`, `ui`, `editor`, `app`, `probe`). New `.cpp` and `.h` files placed in these folders are picked up automatically by CMake.
  * Unit tests live in `tests/<name>_test.cpp` (using `doctest`), and each file is built as its own test executable. Please add tests for new functionality or bug fixes when applicable.
  * Avoid modifying vendored code under `third_party/` unless necessary.
* **Code style:** Match the formatting, naming, and comment style of the surrounding code.

#### 4. Submitting Your PR
* Ensure `pwsh -File scripts/build.ps1 -Test .` passes cleanly.
* Keep commits focused and write clear commit messages.
* In your Pull Request description, clearly explain **what** changed, **why** it is needed, and how it was tested.
