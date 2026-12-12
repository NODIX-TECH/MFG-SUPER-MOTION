# MFG SUPER MOTION — Mod kit

A mod adds features, tools or a new look to MFG SUPER MOTION without changing the app. Users install it in
**App Mods → Add mod**. The app keeps only the path to the mod and runs it from there. A `.zip` is read as it is,
and nothing is unpacked or copied.

This file is written for people who make mods, and for the AI they make them with. Give it to your AI as it is.

---

## 1. What a mod is

A mod is a **.NET 8 class library (C#)** together with a **`mod.json`** beside it. Users get it in one of two forms:

* a **`.zip`** holding `mod.json` and the dll, either at the top of the zip or inside one folder, or
* a **folder** with `mod.json` and the dll. Add mod accepts the folder's `mod.json`.

The library references the mod kit's library `MfgSuperMotion.ModSdk.dll` (in `sdk\`) and Avalonia **12.1.0**, the
same version the app uses. The mod uses both of them but ships neither, because the app already brings them.

```
MyMod.zip
├── mod.json
├── MyMod.dll
├── MyMod.pdb        (optional: with it, mods.log shows line numbers)
└── anything else    (images, data: read them with host.ReadFile("images/logo.png"))
```

### mod.json

```json
{
  "id": "yourname.mymod",
  "name": "My Mod",
  "version": "1.0.0",
  "author": "Your name",
  "description": "One or two sentences shown in App Mods.",
  "entry": "MyMod.dll",
  "minAppVersion": "1.0.4"
}
```

| field | |
|---|---|
| `id` | **Required.** Unique, without spaces. Use `yourname.modname`. |
| `name`, `version`, `author`, `description` | Shown in App Mods. |
| `entry` | The dll with your `IMod` class. Default: `<id>.dll`. |
| `minAppVersion` | The mod is not loaded on older apps (the user is told why). |

---

## 2. Quick start

1. Copy `template\HelloMod` somewhere of your own and rename it (folder, `.csproj`, class, and `id` in `mod.json`).
2. Build it with `dotnet build -c Release`. The build makes `bin\Release\HelloMod.zip`.
3. In the app, open App Mods → **Add mod** and pick that zip. The mod loads at once.
4. To try a new build, restart the app. (While you work, you can also add the folder `bin\Release\net8.0`: it has `mod.json` beside the dll.)

If the kit is not beside the template, build with `dotnet build -c Release -p:ModSdkPath=<path>\MfgSuperMotion.ModSdk.dll`.

---

## 3. The code

Write one **public** class that implements `IMod` and has a constructor without arguments:

```csharp
using MfgSuperMotion.Mods;

public sealed class MyMod : IMod
{
    public void Load(IModHost host)
    {
        // set everything up here; keep `host` if you need it later
    }
}
```

`Load` is called once, on the window's (UI) thread, after the main window is up. Everything on `IModHost` is
called on that thread, except where it says otherwise.

### IModHost: what the app gives your mod

| member | what it does |
|---|---|
| `ModId`, `AppVersion` | Your id; the app's version (`"1.1.0"`). |
| `Language`, `RightToLeft`, `LanguageChanged` | The app's language code (`en`, `ar`, `fr`…). Rebuild your texts when it changes. |
| `MainWindow` | The app's Avalonia `Window`: every control, style and resource. |
| `ViewModel` | The app's own view model (`MainViewModel`), with every property and command the window binds to. |
| `AddPage(ModPage)` | A page of your own: a sidebar button under **More**, plus its content (built the first time it is opened). |
| `AddToPage(page, control, order)` | Add a control at the end of an app page (`Pages.Display`, `Video`, `Mods`, `Support`, `Settings`, `Help`) or of a mod page (`"<mod id>/<page id>"`). |
| `ShowPage(page)`, `CurrentPage`, `PageChanged` | Open a page, and know which one is shown. |
| `OptionNames`, `GetOption(name)`, `SetOption(name, value)` | The options of the profile in use, by name (see §4). `SetOption` saves, updates the window, and tells the running engine, exactly like a change made by hand. |
| `IsMotionRunning`, `ToggleMotion()` | Frame generation running; START / STOP MOTION. |
| `SendToEngine(key, value)` | Tell the running engine one option now (see §5). |
| `SetEngineStartOption(key, value)` | A line added to the engine's start file at every start, after the app's own (your value wins for the same key). |
| `EngineLine` | Every line the engine writes. **Raised off the UI thread**: use `Dispatcher.UIThread.Post(...)` before you touch controls. |
| `ReadFile(path)` | A file of your mod (beside `mod.json` or in its zip), or `null`. |
| `DataFolder` | A folder of your own to keep files in. |
| `Log(text)` | A line in `%LOCALAPPDATA%\MFG SUPER MOTION\Mods\mods.log`. |
| `ShowMessage(title, text)` | The app's small message window. |
| `OpenUrl(url)` | Open an `http(s)` address in the user's browser. |

### Building UI

UI is Avalonia 12, written in C#. You can also use AXAML compiled into your dll; the template's Avalonia package
reference supports that. To match the app's look, take its resources:

```csharp
var accent = host.MainWindow.FindResource("AccentBrush");          // also SurfaceBrush, SelectionBrush, LineBrush
var card = new Border { Classes = { "card" } };                     // the app's card look
var label = new TextBlock { Classes = { "muted" } };               // the app's grey text
var sw = new ToggleButton { Theme = (ControlTheme)host.MainWindow.FindResource("ArmoSwitch")! };   // the app's switch
```

---

## 4. Options (`GetOption` / `SetOption`)

These are the names of the profile's options, as `preferences.json` stores them. The values are text: numbers like
`"35"`, and switches as `"true"` / `"false"` (or `"1"` / `"0"`). `OptionNames` lists them all. The main ones are:

| name | values |
|---|---|
| `FrameGeneration` | true / false |
| `Generator` | 0 DLSS MFG, 1 XeSS MFG, 2 SMFG |
| `Adaptive`, `AdaptiveFps` | Mode Adaptive; its target FPS (0 = the screen's rate) |
| `Mode` | fixed multiplier: 0 = x2, 1 = x3 … 4 = x6 |
| `GameType` | 0 auto, 1 2D, 2 2.5D, 3 first person, 4 third person, 5 racing, 6 open world, 7 custom |
| `Flow` | 25–100 (used when GameType is custom) |
| `Upscaler`, `Sharpness`, `OverSharpness` | 0 off, 1 sharpness only, 2 integer, 3 nearest, 4 Anime4K; 0–100; 0–100 |
| `PairPacing` | false = Even pacing on |
| `QueueTarget` | 0, 1, 2 |
| `FrameLimit`, `GameFps` | 0 or FPS |
| `Vrr`, `SyncMode`, `LowLatency`, `Hdr` | true/false; 0 off, 1 default, 2 VSync, 3 half, 4 third; true/false; true/false |
| `CaptureApi` | 0 DXGI, 1 WGC |
| `AdaptiveLearning`, `AdaptiveFlow`, `AmlGuideOff` | true / false |
| `StillPixels`, `FpsCounter`, `Spout` | true / false |

The app checks every value: a number out of range is brought back into range.

---

## 5. The engine

The engine is a separate program. The app starts it with a start file of `key=value` lines and can change options
while it runs.

* Options a mod can send with `SendToEngine` or `SetEngineStartOption` include `multiplier`, `flow`, `game`,
  `sharpness`, `upscaler`, `counter`, `vrr`, `sync`, `queue`, `fixed_beat`, `still`, `spout`, `capture_api`, and so on.
  These are the same names the app sends. An unknown key is ignored.
* Lines the engine writes (`EngineLine`) include:

| line | meaning |
|---|---|
| `@state picking` / `starting` / `running` | where it is |
| `@pick <seconds>` | countdown to pick the game |
| `@source <id> <w> <h> <api> <placement>` | the game's window it took |
| `@fps <real> <shown>` | the game's FPS and the FPS shown (about once a second) |
| `@mfg <n>` / `@mfg off` / `@mfg unavailable` | frame generation's count |
| `@aml learning <percent>` / `@aml learned …` | Adaptive Motion Learning |
| `@error <what>` | why it stopped |

Other lines are its log and may change between versions. Do not depend on them.

---

## 6. Rules

* **A mod may change anything in the app except** its download places (GitHub, mfgsm.com, the releases page), its
  maker (NODIX TECH, the YouTube and Patreon links), its name and its version, and the update check. The app watches
  these and puts them back.
* **Do not block the UI thread.** Do long work with `Task.Run`, and come back with `Dispatcher.UIThread.Post`.
* **Errors:** an exception thrown on the UI thread from your code stops it there, not the app, and the user sees a
  note in App Mods. Catch your own exceptions anyway. If the app goes down while mods load, the next start loads no
  mods (Safe start) and tells the user.
* **Turning off or removing a mod** takes full effect after a restart, because .NET cannot unload a running mod.
* A mod runs with the app's rights, and App Mods tells users to install only mods they trust. Be one of those mods:
  do not read files that are not yours, and do not send anything anywhere without telling the user.

---

## 7. Debugging

* Read `%LOCALAPPDATA%\MFG SUPER MOTION\Mods\mods.log`. Load errors (with the whole exception), your `host.Log`
  lines, and errors from your event handlers all go there.
* Ship the `.pdb` in the zip so errors show line numbers.
* To debug in Visual Studio, attach to `Mfg Super Motion.exe` (Debug → Attach to Process) with your mod's project
  open. Breakpoints work because the mod's pdb is loaded.

---

## 8. Examples

* `template\HelloMod`: the smallest mod. It has a page, a card on Settings, and the engine's `@fps` lines.
* `examples\FpsGraph`: a live graph of the game's FPS and the shown FPS over the last two minutes, with
  steadiness and drops. It has a page of its own, a small card on Super Motion, and English/Arabic text that
  follows the app's language. Its chart is drawn by hand in `FpsChart.Render`, a good start for any graph.
  Running it with `FPSGRAPH_DEMO=1` in the environment shows made-up readings.

## 9. Asking an AI to write a mod

Give it this README and the template, then say what you want. For example:

> "Using the MFG SUPER MOTION mod kit (README attached) and the HelloMod template, make a mod that adds a page
> with a graph of the game's FPS and the shown FPS over the last 60 seconds, from the engine's @fps lines.
> C#, Avalonia 12, no extra NuGet packages. Keep mod.json up to date."

Ask it to:
* keep everything in one project based on the template;
* post to the UI thread in `EngineLine` handlers;
* read options with `GetOption` and change them with `SetOption`, using the names in §4;
* build with `dotnet build -c Release` and give you `bin\Release\<name>.zip`.
