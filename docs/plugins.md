# Writing PrestoIDE Plugins

Plugins add features to PrestoIDE without changing PrestoIDE itself. A plugin can:

- add commands to the **≡ → Plugins** menu.
- show its own window in an editor tab, such as a viewer, a tool panel, or a graph.
- show a preview of the open file with an HTML page (see [Previews](#previews)).
- read what the user is doing: the open files, the current selection, and diagnostics.
- act on the editor: open files, show diffs, save documents, and close tabs.
- react to builds, and find the files each build makes.
- show messages to the user in the notification bar.

These plugins ship with PrestoIDE: Python support (language server, debugger, tests), C# support (language server, debugger, build and run), Go support (highlighting, language server, debugger, build, run and test), Zig support (highlighting, language server, debugger, build steps), Java support (language server, debugger, Gradle and Maven), Kotlin support (highlighting, Gradle), GLSL support (highlighting, language server, compile errors), WGSL support (highlighting, language server, errors), HLSL support (highlighting, compile errors), DSP Scope (measures audio processing code), and VTune (profiles the program you build with Intel VTune Profiler). See [Plugins that ship with PrestoIDE](#plugins-that-ship-with-prestoide).

## How a plugin works

A plugin is a separate Windows program that runs alongside PrestoIDE.

- It starts only when you use it.
- It talks to PrestoIDE with JSON-RPC 2.0 messages over stdin and stdout.
- It can show its own Win32 window inside a PrestoIDE editor tab.

## Where to put a plugin

Make a folder for each plugin, and put a `plugin.json` file in it:

```
%LOCALAPPDATA%\wheatBread1306\PrestoIDE\plugins\<folder name>\plugin.json
```

To open this location, choose **≡ → Plugins → Open Plugins Folder**.

PrestoIDE also reads the `plugins\` folder next to `PrestoIDE.exe`. That folder holds the plugins that ship with PrestoIDE. If both places have a plugin with the same `name`, PrestoIDE uses yours (the one in the location above).

## plugin.json

```json
{
  "name": "hello",
  "title": "Hello プラグイン",
  "exe": "bin/plugin-hello.exe",
  "args": [],
  "commands": [
    { "id": "show", "title": "Hello を表示" },
    { "id": "refresh", "title": "Hello を更新" }
  ]
}
```

- `name`: The plugin's ID. Use only letters, digits, `_`, and `-`. Each command's ID becomes `plugin.<name>.<id>`.
- `title`: The name shown in menus and on tabs.
- `exe`: The path to the executable, either relative to the folder that holds `plugin.json` or absolute.
- `args`: Optional. Command-line arguments to pass at startup (an array of strings).
- `commands`: The commands listed under **≡ → Plugins**. Each `id` must be unique. A plugin with no commands needs no `exe`, but must declare something else, such as `languages` or `previews`.
- `previews`: Optional. See [Previews](#previews).

## Previews

A preview is an HTML page in your plugin folder that draws the open file. **≡ → View** opens it in a read-only tab. No program is started.

```json
"previews": [
  {
    "id": "diagram",
    "title": "図を表示",
    "titleEn": "Show Diagram",
    "languages": ["mylang"],
    "extensions": [".dmo"],
    "contains": ["@diagram"],
    "page": "preview/index.html"
  }
]
```

- `id`: letters, digits, `_` and `-`, unique in the plugin.
- `title`: the command's name. `titleEn` is optional and used when PrestoIDE is in English.
- `languages` (language IDs) and `extensions` (the last extension of the file name): give at least one. If you give both, the file must match both.
- `contains`: optional. Plain strings (not patterns); at least one must be in the file.
- `page`: a relative path to an `.html` file inside the plugin folder. `..`, absolute paths and links that lead out of the folder are refused.

An entry with a mistake is ignored and listed in the Problems panel. If two plugins can preview the same file, yours (not a shipped one) wins, then the first by `name`.

The page:

- is served from a private `https` address. Only the files in the page's folder can be loaded.
- has no network. PrestoIDE sends a `Content-Security-Policy` that allows only the page's own files, so scripts and styles must be separate files (nothing inline).
- cannot navigate away or open windows, and has no developer tools.
- runs also in restricted mode (untrusted folder), so treat the file's text as data, never as HTML or script.

PrestoIDE and the page talk with `chrome.webview` messages:

```js
// preview/page.js
chrome.webview.addEventListener('message', e => {
  const m = e.data;  // { type: 'source', opening, text, fileName, languageId, uiLanguage, theme }
  document.getElementById('out').textContent = m.text;
});
chrome.webview.postMessage({ type: 'ready' });
```

- The page sends `{ type: 'ready' }` when it can receive. PrestoIDE then sends `source`, and sends it again when the document or the file on disk changes. Files over 4 MiB are not sent.
- `uiLanguage` is `ja` or `en`. `theme` holds `#RRGGBB` colours: `bg`, `panel`, `text`, `dim`, `border`, `accent`, `error`, `warning`.
- `{ type: 'problem', text, close }` shows `text` (up to 2000 bytes) as a notice, at most once per `source`. With `close: true` in answer to the first `source` (`opening` is true), PrestoIDE also closes the new tab.

Any other message is ignored.

## When a plugin starts

When PrestoIDE starts, it only reads `plugin.json`. It starts `exe` the first time you run one of the plugin's commands.

When PrestoIDE starts the plugin, it:

- sets the working directory to the plugin's folder.
- sets the environment variables `PRESTOIDE_PLUGIN_DIR` and `PRESTOIDE_PROJECT_ROOT`.

## The plugin list

Click **Plugins** in the icon bar on the far left to open the plugin list in the left panel. **≡ → Plugins → Show Plugins** opens it too.

For each plugin in the list, you can:

- run it
- stop it
- see its output
- open its folder

## Protocol

Messages are JSON-RPC 2.0, one message per line, separated by `\n`. This is the same format as MCP's stdio transport.

### Notifications from PrestoIDE

- `presto/command` `{ "id": "<command id>" }`: The user ran one of your commands.
- `presto/buildFinished` `{ "ok": bool }`: A build finished. `ok` is true if it succeeded and false if it failed. You do not get this notification when the user cancels a build.
- `presto/shutdown` `{}`: PrestoIDE asks the plugin to exit. If it is still running after 2 seconds, PrestoIDE kills it.

### Tools a plugin can call (`tools/call`)

These IDE tools are the same as in MCP:

- `getWorkspaceFolders`, `getOpenEditors`, `getCurrentSelection`, `getLatestSelection`, `openFile`, `getDiagnostics`, `checkDocumentDirty`, `saveDocument`, `openDiff`, `close_tab`, `closeAllDiffTabs`

These tools are only for plugins:

- `presto_attachWindow { "hwnd": <HWND as a decimal number>, "title"?: "<tab name>" }`: Shows a window inside an editor tab. The window must be a top-level window of your own process.
- `presto_detachWindow {}`: Removes the window you attached and closes its tab.
- `presto_notify { "text": "<message>", "level"?: "info"|"warning"|"error" }`: Shows a message in the bar at the top of the editor.
- `presto_buildTargets {}`: Returns the current project's build configurations, targets, and the paths of the files each build makes.
- `presto_setDecorations { "file": "<path>", "lines": [{ "line": <1-based>, "color": "#RRGGBB" }, ...] }`: Colors the background of lines in a file, for example the slowest lines from a profiler. It replaces what your plugin set on that file before, and an empty `lines` removes it. The colors follow the text when the user edits, and show on the strip at the right edge of the editor. See [Line colors](#line-colors).
- `presto_clearDecorations { "file"?: "<path>" }`: Removes the line colors your plugin set, on one file or (without `file`) on all files.

`openFile` also takes `"line": <1-based>` to put the caret on a line. It is ignored when `startText` is given.

A plugin can pass any path to these tools. AI tools connected over MCP are more limited:

- Network paths (`\\server\...`) and device paths (`\\?\...`, `\\.\...`) are refused unless they are inside a workspace folder. So are links and junctions that lead to them.
- `openFile` asks you first when the file is outside the workspace folders and is not already open.
- `saveDocument` is refused while the folder is in restricted mode.

A diff tab belongs to the client that opened it. `close_tab`, `closeAllDiffTabs` and `openDiff` with the same `tab_name` do not touch another client's diff. After the owner disconnects, its diffs stay open and any client can close them. You can always close them yourself.

### Line colors

`presto_setDecorations` is for anything that marks lines: profiler results, coverage, and so on. It is not tied to debugging.

- `file` is an absolute path or a path from the project folder. It does not have to be open: the colors show when the file is opened.
- Lines past the end of the file are ignored.
- One file shows at most 10 different colors at a time. If you send more, close colors are merged into one, so a gradient of about 10 steps is enough.
- If several plugins color the same line, the one that set its colors last wins. When your plugin stops, its colors are removed.
- With the SDK: `plugin.setDecorations("src/main.cpp", {{12, 0xC04040}, {13, 0x803030}});` and `plugin.clearDecorations();`.

### Plugin output

PrestoIDE keeps the last 200 lines that each plugin writes to `stderr`. To see them, choose **≡ → Plugins → Show Plugin Output**. A `stderr` line longer than 16 KB is split. One message on `stdout` can be up to 64 MB; PrestoIDE stops a plugin that sends a longer one.

## Language servers

A plugin can name language servers in `plugin.json` (`languageServers`). PrestoIDE uses what each server says it can do, such as completion, hover, go to definition and diagnostics.

**Semantic coloring**: If a server has `semanticTokensProvider` with `full`, PrestoIDE colors the text from its answers, on top of the syntax highlighting. It asks again after you edit. These token types get their own color: `function`, `method`, `property`, `enumMember`, `class`, `struct`, `interface`, `enum`, `type`, `typeParameter`, `concept`, `namespace`, `macro`, `parameter` and `comment`. All other types, such as `variable` and `keyword`, keep the color of the syntax highlighting. Token modifiers do not change the color. C and C++ files are always colored by clangd.

## SDK and samples

- **SDK**: `sdk/presto_plugin.h`. A single header in C++20. It needs nothing but the Win32 headers.
- **Optional helpers**, also header-only: `sdk/presto_text.h` (UTF-8, paths, `file:` URIs), `sdk/presto_lsp.h` (`Content-Length` framing) and `sdk/presto_process.h` (run a child process with a timeout, no window, safe quoting, and only its three standard handles). `sdk/launcher/` has the shared code of the runtime launchers and of the programs that list run targets. The template below copies only `presto_plugin.h`.
- **Sample**: `samples/plugin-hello/`. It gets the file name and the selected range with `getCurrentSelection` and draws them in a Win32 window.
- **New plugin from a template**: Choose **≡ → Plugins → New Plugin…**. PrestoIDE creates `CMakeLists.txt`, `main.cpp`, `plugin.json`, and `sdk/presto_plugin.h`, and opens them in a new window.

## Plugins that ship with PrestoIDE

Rules for the plugins in this repository:

- A plugin uses only its own folder and `sdk/`. It never uses `src/` or another plugin's folder. `sdk/` uses nothing outside `sdk/`. The test `plugin_isolation_test` checks the `#include` lines and the CMake files.
- A plugin that builds something has its own `plugins/<name>/CMakeLists.txt`. The root `CMakeLists.txt` adds every one it finds, so you can delete any plugin folder and the rest still builds. The exe files go to the top of the build folder.
- The tests of a plugin (`tests/<name>_plugin_test.cpp`) are skipped when its folder is not there. `kotlin` also needs `java`.

### Python

Located in `plugins/python/`, with the `name` `python`. It runs these tools for Python work:

- ty (language server)
- debugpy (debugger)
- the scripts in `[project.scripts]`, pytest, and Ruff

`bin/python-launch.exe` finds the Python installation.

All the Python-specific code lives in this plugin, not in PrestoIDE itself. Use it as a model if you write a plugin for another language.

### GLSL

Located in `plugins/glsl/`, with the `name` `glsl`. It has one small program, `glsl-check.exe` (a diagnostics-only language server), and covers `.vert`, `.frag`, `.geom`, `.comp`, `.tesc`, `.tese` and `.glsl` files:

- Syntax highlighting: the C++ lexer with a GLSL word list (types, qualifiers, built-in functions and variables).
- The language server only reports errors: there is no completion, hover or go to definition.
- Compile errors from `glslang`: `glsl-check.exe` runs `bin/glslang.exe` a moment after you open, edit or save a shader, and the errors show as squiggles and in the Problems panel. Like any language server, it does not run in restricted mode (untrusted folder). The stage comes from the extension. For a `.glsl` file it comes from a `.frag.glsl`-style name or `#pragma shader_stage(fragment)`, and defaults to fragment. A `.glsl` file with no `main` is treated as an include and is not checked.
- `#include` is not supported: `glslang` is run without an include reader, so it opens no other file and reports an error on the `#include` line. An `#include` of a network or device path (`\\server\share`) is refused with its own message, and the file is not checked.
- **≡ → View → Preview Shader** for fragment shaders (`.frag`, `.glsl`): see [Shader preview](#shader-preview).

#### Shader preview

The preview is a page of the plugin (`preview/`, see [Previews](#previews)). The GLSL page runs the shader in WebGL2 and the WGSL page in WebGPU; the parts they share are in `sdk/preview/` and are copied into each page folder when the plugins are packaged. The tab follows the open document while you type, or the file on disk when it is not open. If your shader stops compiling, the last working picture stays and the compile errors are listed with your own line numbers.

Two forms are supported:

- `void main()`: you write the whole shader. Without a `#version` line PrestoIDE adds `#version 300 es` and default precision. Declare the uniforms you use yourself, for example `uniform vec3 iResolution;`.
- `void mainImage(out vec4 fragColor, in vec2 fragCoord)` (Shadertoy style, used when there is no `void main`): PrestoIDE declares the uniforms and the output and calls `mainImage` for you.

Uniforms (any you declare are filled in): `iResolution` (pixels), `iTime` (seconds), `iTimeDelta`, `iFrame`, `iMouse` (Shadertoy rules; the origin is the bottom left), plus `u_resolution`, `u_time` and `u_mouse`.

The preview is WebGL2 GLSL ES (`#version 300 es` or `#version 100`), which is not desktop GLSL (`#version 450` and so on). A shader can compile with `glslang` and still fail in the preview. Compute shaders and other stages cannot be previewed: **Preview Shader** says so.

### WGSL

Located in `plugins/wgsl/`, with the `name` `wgsl`. It has no program of its own (a `plugin.json` and the preview page) and covers `.wgsl` files:

- Syntax highlighting: the C++ lexer with a WGSL word list (keywords, types such as `vec2f` and `mat4x4`, attributes such as `@vertex`, `@fragment`, `@compute`, `@builtin`, `@location`, `@group`, `@binding` and `@workgroup_size`, address spaces and built-in functions).
- `wgsl-analyzer` as the language server (completion, hover, go to definition, formatting). It also reports errors, and these include the checks of `naga`, the WGSL compiler of wgpu. They show as squiggles and in the Problems panel as you type. There is no separate `naga` program to run.
- **≡ → View → Preview Shader** for files with an `@fragment` function: see [WGSL in the preview](#wgsl-in-the-preview).

#### WGSL in the preview

The tab, live reload, pause/play and time reset buttons, status line and error list work the same as for GLSL. Only the shader language and the graphics API differ: the shader runs on WebGPU in the WebView2 runtime, with a full-screen triangle as the geometry. If this computer or the runtime has no WebGPU, the tab says "WebGPU is not available in this WebView2 runtime".

What you write:

- An `@fragment` function with any name, for example `@fragment fn fs_main(@builtin(position) pos: vec4f) -> @location(0) vec4f`. The first `@fragment` function in the file is used. `@builtin(position)` is in pixels with the origin at the top left.
- Nothing for the vertex stage. PrestoIDE adds a vertex function `presto_vs` that draws one triangle covering the screen and passes `@location(0) uv: vec2f` (0 to 1, origin at the top left) to the fragment function. If your file has its own `@vertex` function, that one is used as it is and nothing is added.

Uniforms are at `@group(0) @binding(0)`, with this fixed layout:

```wgsl
struct Uniforms {
    iResolution: vec3f, // pixels; z is 1
    iTime: f32,         // seconds
    iMouse: vec4f,      // Shadertoy rules, but the origin is the top left like @builtin(position)
    iTimeDelta: f32,    // seconds since the last frame
    iFrame: u32,
}
@group(0) @binding(0) var<uniform> u: Uniforms;
```

Paste this into your file to use it, with any names you like. If you do not declare anything at `@group(0) @binding(0)`, PrestoIDE adds `presto: PrestoUniforms` with the same layout (so `presto.iTime` works), but `wgsl-analyzer` does not know about it and shows an error in the editor. Other resources (`@group(1)` and up, or other bindings in group 0) are not provided, so a shader that needs them cannot run in the preview.

The code PrestoIDE adds goes after your code, so line numbers in errors are the same as in the editor. The errors come from WebGPU. An error with no line (for example, a mismatch between the vertex and fragment stages) is shown at line 1, and a line past the end of your file belongs to the added code.

Compute shaders cannot be previewed. A file with only `@compute` functions still gets highlighting and errors, and **Preview Shader** says that it cannot be previewed.

### HLSL

Located in `plugins/hlsl/`, with the `name` `hlsl`. It covers `.hlsl`, `.hlsli` and `.fx` files, and Unreal Engine's `.usf` and `.ush` files:

- Syntax highlighting: the C++ lexer with an HLSL word list (keywords, types such as `float4x4`, attributes such as `numthreads`, semantics such as `SV_Position`, and built-in functions).
- Compile errors and warnings from DXC, the DirectX Shader Compiler, as you type. They show as squiggles and in the Problems panel.
- No completion, hover, go to definition, or preview.

What is checked:

- `.hlsl` and `.fx`: the whole file is compiled as a library (`lib_6_8`), so you do not have to name an entry point or a shader stage. `technique` blocks are ignored.
- `.hlsli`: highlighted only, because it often needs declarations from the file that includes it. An error in an included file shows on the `#include` line of the file you have open. Save the included file to check again.
- `.usf` and `.ush`: highlighted only. They need macros and includes that only Unreal Engine provides.

To pass your own options to DXC, put a `dxc_flags.txt` next to the shader or in a folder above it, up to the project folder. Write one argument per line; lines that start with `#` are comments, and relative paths start from the folder of `dxc_flags.txt`. If you give a target profile, it replaces `lib_6_8`:

```
# include folder, a macro, and an older language version
-Ishaders/include
-DUSE_FOG=1
-HV
2018
```

A `dxc_flags.txt` can come with a project you did not write, and some DXC options write files. So only options that affect checking are passed: target profile, entry point, macros, include folders, HLSL version, warnings, optimization, matrix packing, strictness, 16-bit types, and `-spirv` with its `-fvk-*` and `-fspv-*` options. Anything else is ignored, as are input files, `@` response files, include folders on a network or device path (`\\server\share`), and a file over 64 KiB. A warning on the first line of the shader lists what was ignored.

`#include` never opens a network or device path. Opening `\\server\share` sends your Windows sign-in data to that server, and checking starts as soon as you open a file. This also covers names built with macros, nested includes, and links that lead to the network. The error shows on the `#include` line. One exception: if the shader you check is itself on a network share, includes from that same share work. With `-spirv`, the options `-Zi`, `-Qembed_debug` and `-fspv-debug=...` are not passed, because they make DXC read the files named in `#line`.

`bin/hlsl-check.exe` is a small language server. For each check it starts itself as a child process, which loads `bin/dxcompiler.dll` and reads the included files itself; the child is stopped after 20 seconds. If DXC is missing, it says so on the first line of the file.

### C#

Located in `plugins/csharp/`, with the `name` `csharp`. It lets you write, build, run, and debug C# in the folder you open:

- `csharp-ls` as the language server: completion and diagnostics as you type. It finds the `.sln` or `.csproj` in the folder by itself.
- `netcoredbg` as the debugger: breakpoints, the call stack, and variables in the Debug panel.
- Targets: if the folder has a `.sln`, `.slnx`, or `.csproj`, the plugin lists **dotnet build** and **dotnet run**. Compiler errors from a build show in the Problems panel. Debugging starts the newest `bin\...\<project name>.dll`, so build first.

You need the .NET SDK. `bin/csharp-launch.exe` finds `dotnet.exe` (on `PATH`, in `DOTNET_ROOT`, or in `%ProgramFiles%\dotnet`) and says so when it cannot. It also sets the console code page to UTF-8, so program output with Japanese text is not garbled in the debug output.

The language server and the debugger are `csharp-ls` and `netcoredbg`, both MIT-licensed.

### Go

Located in `plugins/go/`, with the `name` `go`. It lets you write, build, run, test, and debug Go in the folder you open:

- Syntax highlighting for `.go` files.
- `gopls` as the language server: completion, hover, go to definition, formatting and diagnostics as you type.
- Delve (`dlv`) as the debugger: breakpoints, the call stack, and variables in the Debug panel. Delve builds the program itself, so you do not have to build first.
- Targets: if the folder has a `go.mod`, the plugin lists **go build**, **go test**, **go vet**, and one **go run** for each `main` package. Compiler errors, vet messages and the lines of failed tests show in the Problems panel.

To debug one package, pick its **go run** target and start debugging. **Debug Current File** debugs the package that the open file belongs to.

Open the folder that has the `go.mod`. A folder with only a `go.work` gets the language server but no targets.

You need Go. `bin/go-launch.exe` finds `go.exe` (on `PATH`, in `GOROOT`, in `%ProgramFiles%\Go`, or in `%LOCALAPPDATA%\Programs\Go`) and says so when it cannot.

`gopls` has no official Windows binary, so `scripts/fetch-tools.ps1` builds a pinned version from source.

### Zig

Located in `plugins/zig/`, with the `name` `zig`. It lets you write, build, run, test, and debug Zig in the folder you open:

- Syntax highlighting for `.zig` and `.zon` files.
- ZLS (`zls`) as the language server: completion, hover, go to definition, formatting and syntax errors as you type. Type errors come from the compiler, so they show when you build.
- CodeLLDB, the debugger that PrestoIDE uses for C and C++: breakpoints, the call stack, and variables in the Debug panel.
- Targets: if the folder has a `build.zig`, the plugin lists **zig build** and one target for each step, such as **zig build run** and **zig build test**. If it only has a `main.zig`, it lists **zig run**, **zig test** and **zig build-exe** for that file. Compiler errors from a build show in the Problems panel.

To debug, build first, then pick **zig build run** (or **zig build-exe main.zig**) and start debugging. It starts `zig-out\bin\<name>.exe`, with the name of the first `addExecutable` in `build.zig`. **Debug Current File** does not work for Zig.

On Windows, Zig writes a `.pdb` by default, and CodeLLDB reads only line numbers from it: breakpoints work, but variables do not show. To see variables, ask for DWARF in the module of your program in `build.zig`. **zig build-exe main.zig** already does this for you.

```zig
.root_module = b.createModule(.{
    .root_source_file = b.path("src/main.zig"),
    .dwarf_format = .@"32",
    // ...
}),
```

The plugin reads step names from the text of `build.zig`. It does not find a step whose name is not written as a string there, or one that another file adds.

You need Zig. `bin/zig-launch.exe` finds `zig.exe` (on `PATH`, in `%ProgramFiles%\Zig`, or in `%LOCALAPPDATA%\Programs\Zig`) and says so when it cannot. The bundled ZLS is 0.17.1 and is meant for Zig 0.17.

### Java

Located in `plugins/java/`, with the `name` `java`. It lets you write, build, run, test, and debug Java in the folder you open:

- Syntax highlighting for `.java` files.
- Eclipse JDT Language Server as the language server: completion, hover, go to definition, formatting and compile errors as you type.
- Microsoft's `java-debug` as the debugger: breakpoints, the call stack, and variables in the Debug panel.
- Targets, which depend on the files in the folder:
  - Gradle (`build.gradle`, `settings.gradle`, or their `.kts` forms): **gradle build**, **gradle test**, and **gradle run** if a module uses the `application` plugin. `gradlew.bat` is used if the folder has one.
  - Maven (`pom.xml`): **mvn compile**, **mvn test** and **mvn package**. `mvnw.cmd` is used if the folder has one.
  - Neither: **java Main.java**, if the folder has a `Main.java` or `src/Main.java`. Other files that it uses are compiled too.

Compiler errors from a build show in the Problems panel.

To debug, pick **gradle run**, **mvn compile** or **java Main.java** and start debugging. The debugger starts the first class with a `main` method that it finds. To choose the class yourself, open its file and use **Debug Current File**. The program does not start if its file has compile errors. Debugging does not run Gradle or Maven, and options set there, such as `applicationDefaultJvmArgs`, are not used.

When you open a Gradle or Maven project for the first time, the language server downloads what the project needs, which can take a few minutes. If you start debugging before it is ready, the Debug panel asks you to try again.

You need a JDK, version 21 or later, even if your project targets an older version. PrestoIDE looks in `JAVA_HOME`, on `PATH`, and in the usual install folders. If the project has no `gradlew.bat` or `mvnw.cmd`, you also need Gradle or Maven on `PATH`.

`bin/java-bridge.exe` starts the language server and passes debugging requests to it, because `java-debug` runs inside the language server. The language server keeps its data in `%LOCALAPPDATA%\wheatBread1306\PrestoIDE\java`, one folder for each project. You can delete it while PrestoIDE is closed.

### Kotlin

Located in `plugins/kotlin/`, with the `name` `kotlin`. It covers `.kt` and `.kts` files:

- Syntax highlighting.
- Building, running and testing with Gradle. The targets come from the [Java plugin](#java), and Kotlin compiler errors show in the Problems panel. Warnings show only in the build output. If the path of a file has spaces or other characters that are escaped in a URL, such as `%20`, its errors show but do not open the file.
- No completion, hover, go to definition, or debugging.

### VTune

Located in `plugins/vtune/`, with the `name` `vtune`. It profiles the program you build with Intel VTune Profiler (C and C++) and shows every result in its own tab. PrestoIDE does not include VTune: install Intel VTune Profiler (oneAPI) yourself.

Run an analysis from **≡ → Plugins**. These are all the analyses VTune has for Windows:

| Menu item | Needs administrator rights |
|---|---|
| Performance Snapshot, Hotspots, Threading, XPU Offload, GPU Hotspots | no |
| Anomaly Detection, Microarchitecture Exploration, Memory Access, HPC Performance Characterization, TSX Exploration, TSX Hotspots, SGX Hotspots | yes |

VTune also has Memory Consumption, I/O, System Overview and Graphics Rendering (Linux only), and GPU Offload and NPU (VTune has dropped them). They are not in the menu.

Some analyses need hardware that not every PC has (a sampling driver, TSX, SGX, a GPU). If VTune cannot run one, the message shows VTune's own error.

An analysis that needs administrator rights asks Windows for a confirmation, and only that one run gets the rights. The plugin runs a second copy of `presto-vtune.exe`, which starts `vtune.exe` and writes its output to a `.log` file next to the result. PrestoIDE and the plugin keep running as you. If you cancel the prompt, nothing is profiled.

Other menu items:

- **VTune: Show Last Result** shows the newest result in the tab again.
- **VTune: Open Last Result in VTune** opens it in the VTune GUI.
- **VTune: Clear Line Colors** removes the colors from the editor.

Result tab: when a run finishes, the tab **VTune: Result** opens next to the editor. It is a viewer of its own and does not follow the look of PrestoIDE. It follows the light or dark setting of Windows. VTune is never opened by itself. **Open in VTune** in the tab opens the same result in the VTune GUI.

- **Overview** (every analysis): what VTune says about the whole run, as VTune's own summary: elapsed time, thread count, utilization and so on, with its recommendations. The details of the machine are folded.
- **Functions** (when VTune can report them, as for Hotspots and Threading): the functions from the one that used the most CPU time, with the module, the seconds and the share of the whole run. Threading adds the wait time. Functions in DLLs without a `.pdb` are listed too, by name when the DLL exports it and as `func@address` otherwise. Click a heading to sort, and use the box, the module list and the check box to narrow the list. Open a function to see its heaviest lines, and click a line to open it in the editor. The top of the tab splits the run into the lines in your project, the lines outside it, and the time with no source.

The heaviest lines of your project are also colored in the editor, from dull yellow-brown to red-brown in 10 steps, and on the strip at the right edge. Only files inside the project folder are colored, and lines under 2% of the busiest line are left out. The colors are from the run, so run again after you change the code. Closing the tab stops the plugin and removes the colors.

The tab is a web page (HTML, CSS and JavaScript with Preact and htm, no build step) in `plugins/vtune/web/`, shown with WebView2 inside the plugin's own window and attached with `presto_attachWindow`. It needs the WebView2 Runtime, which Windows 11 includes. The data comes from `vtune -report summary` and `vtune -report hotspots`, so the tab appears a few seconds after the run.

What it profiles: the selected target of the project if it is a runnable `.exe`, otherwise the first runnable `.exe`. Build first. It runs the program in its own folder, and looks for symbols (`.pdb`) next to it and for source files in the project folder.

Where things are:

- VTune: found from `VTUNE_PROFILER_DIR` (set by `setvars.bat`), `ONEAPI_ROOT`, the default oneAPI folders under `Program Files`, then `PATH`. Folders in `PATH` that are relative or inside your project are skipped.
- Source files: the result tab reads and opens only files on a drive letter, or inside your project if the project is on a network share. Paths in debug information cannot make it open another network path.
- Results: `%LOCALAPPDATA%\wheatBread1306\PrestoIDE\vtune\<program name>\<analysis>-<date and time>`. They are kept outside your project.

One run at a time. A path that contains `"` or `%` cannot be profiled.

### DSP Scope

A plugin that measures audio processing code (DSP). It measures both of these with the same screen and the same analysis:

- DLLs written to the `sdk/presto_dsp.h` interface (sample: `samples/dsp-biquad/`)
- VST3 plugins

The list shows these VST3 plugins:

- `.vst3` files you build: the outputs from `presto_buildTargets` that end in `.vst3`, whatever the target type.
- VST3 plugins installed in `%CommonProgramFiles%\VST3`. Each one loads only when you select it.

VST3 parameters are values from 0 to 1. The screen shows each value as the VST3 plugin formats it.

To open the VST3 plugin's own editor in a separate window, click **プラグインの画面を開く** (Open plugin editor). This plugin's screen is in Japanese only.

You can also measure without the screen or the IDE. Run the plugin's program with `--mcp` and it becomes an MCP server on standard input and output, so scripts and AI tools can use it:

```
plugin-dsp-scope.exe --mcp
```

It has five tools:

- `load`: load a VST3 plugin or DLL.
- `params`: list the parameters and their values.
- `set_param`: change parameters. The values stay until the next `load`.
- `measure`: measure the frequency response, harmonics, intermodulation, dynamics, slow release, how one frequency range affects the others, or the processing time for each block size. The answer is a short list of numbers.
- `render_wav`: run a WAV file through the plugin. It tells you the loudness (LUFS), the true peak and the level of each octave before and after. It can also write the result to a new `.wav` file. It never replaces an existing file.

The AI tool that calls the server could be tricked into loading harmful code, so the server limits paths:

- `load` reads plugins only from the folder the server was started in, the standard VST3 folders (`%CommonProgramFiles%\VST3` and `%LOCALAPPDATA%\Programs\Common\VST3`), and folders you add with `--allow <folder>`. You can repeat `--allow`.
- `render_wav` reads its input only from the same folders as `load`. It writes only to the folder the server was started in and to `--allow` folders, not to the standard VST3 folders. The output path must not go through a link or junction. The input can be 512 MB at most.
- The folder the server was started in does not count if it is the root of a drive, inside the Windows folder, or the folder of the program itself.
- A link or junction counts as the place it points to. A VST3 bundle that contains one is not loaded.
- Network paths (such as `\\server\share`) and device paths are refused in every tool. `load` and `--allow` also refuse mapped network drives.

```
plugin-dsp-scope.exe --mcp --allow C:\work\my-plugin\build
```

The frequency response uses a quiet signal (-40 dBFS) by default, so that a compressor or limiter does not change the result. Set `levelDb` to use another level.
