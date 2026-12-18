# Writing PrestoIDE Plugins

Plugins add features to PrestoIDE without changing PrestoIDE itself. A plugin can:

- add commands to the **≡ → Plugins** menu.
- show its own window in an editor tab, such as a viewer, a tool panel, or a graph.
- read what the user is doing: the open files, the current selection, and diagnostics.
- act on the editor: open files, show diffs, save documents, and close tabs.
- react to builds, and find the files each build makes.
- show messages to the user in the notification bar.

These plugins ship with PrestoIDE: Python support (language server, debugger, tests), GLSL support (highlighting, language server, compile errors), and DSP Scope (measures audio processing code). See [Plugins that ship with PrestoIDE](#plugins-that-ship-with-prestoide).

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
- `commands`: The commands listed under **≡ → Plugins**. Give at least one. Each `id` must be unique.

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

### Plugin output

PrestoIDE keeps the last 200 lines that each plugin writes to `stderr`. To see them, choose **≡ → Plugins → Show Plugin Output**.

## SDK and samples

- **SDK**: `sdk/presto_plugin.h`. A single header in C++20. It needs nothing but the Win32 headers.
- **Sample**: `samples/plugin-hello/`. It gets the file name and the selected range with `getCurrentSelection` and draws them in a Win32 window.
- **New plugin from a template**: Choose **≡ → Plugins → New Plugin…**. PrestoIDE creates `CMakeLists.txt`, `main.cpp`, `plugin.json`, and `sdk/presto_plugin.h`, and opens them in a new window.

## Plugins that ship with PrestoIDE

### Python

Located in `plugins/python/`, with the `name` `python`. It runs these tools for Python work:

- ty (language server)
- debugpy (debugger)
- the scripts in `[project.scripts]`, pytest, and Ruff

`bin/python-launch.exe` (from `plugins/runtime-launcher/`) finds the Python installation.

All the Python-specific code lives in this plugin, not in PrestoIDE itself. Use it as a model if you write a plugin for another language.

### GLSL

Located in `plugins/glsl/`, with the `name` `glsl`. It is declarative (only a `plugin.json`, no program of its own) and covers `.vert`, `.frag`, `.geom`, `.comp`, `.tesc`, `.tese` and `.glsl` files:

- Syntax highlighting: the C++ lexer with a GLSL word list (types, qualifiers, built-in functions and variables).
- `glsl_analyzer` as the language server (completion, hover, go to definition, formatting). It does not report errors itself.
- Compile errors from `glslang`: PrestoIDE runs `bin/glslang.exe` on the open shader a moment after you open, edit or save it, and shows the errors as squiggles and in the Problems panel next to the language server's. The stage comes from the extension. For a `.glsl` file it comes from a `.frag.glsl`-style name or `#pragma shader_stage(fragment)`, and defaults to fragment. A `.glsl` file with no `main` is treated as an include and is not checked.
- **≡ → View → Preview Shader** for fragment shaders (`.frag`, `.glsl`): see [Shader preview](#shader-preview).

#### Shader preview

The preview is part of PrestoIDE, not of the plugin, so a future WGSL plugin can reuse it. It opens a read-only tab that runs the shader in WebGL2. It follows the open document while you type, or the file on disk when it is not open. If your shader stops compiling, the last working picture stays and the compile errors are listed with your own line numbers.

Two forms are supported:

- `void main()`: you write the whole shader. Without a `#version` line PrestoIDE adds `#version 300 es` and default precision. Declare the uniforms you use yourself, for example `uniform vec3 iResolution;`.
- `void mainImage(out vec4 fragColor, in vec2 fragCoord)` (Shadertoy style, used when there is no `void main`): PrestoIDE declares the uniforms and the output and calls `mainImage` for you.

Uniforms (any you declare are filled in): `iResolution` (pixels), `iTime` (seconds), `iTimeDelta`, `iFrame`, `iMouse` (Shadertoy rules; the origin is the bottom left), plus `u_resolution`, `u_time` and `u_mouse`.

The preview is WebGL2 GLSL ES (`#version 300 es` or `#version 100`), which is not desktop GLSL (`#version 450` and so on). A shader can compile with `glslang` and still fail in the preview. Compute shaders and other stages cannot be previewed.

### DSP Scope

A plugin that measures audio processing code (DSP). It measures both of these with the same screen and the same analysis:

- DLLs written to the `sdk/presto_dsp.h` interface (sample: `samples/dsp-biquad/`)
- VST3 plugins

The list shows these VST3 plugins:

- `.vst3` files you build: the outputs from `presto_buildTargets` that end in `.vst3`, whatever the target type.
- VST3 plugins installed in `%CommonProgramFiles%\VST3`. Each one loads only when you select it.

VST3 parameters are values from 0 to 1. The screen shows each value as the VST3 plugin formats it.

To open the VST3 plugin's own editor in a separate window, click **プラグインの画面を開く** (Open plugin editor). This plugin's screen is in Japanese only.
