namespace ARMO.Infrastructure

open System
open System.Diagnostics
open System.IO
open System.Reflection

/// Where the app keeps what is the user's: settings, what Adaptive Motion Learning has learnt, the engine's
/// log - %LOCALAPPDATA%\MFG SUPER MOTION, the app's own name. It was %LOCALAPPDATA%\ARMO: a folder of that name
/// from an earlier version is taken over whole, once, the first time this version is opened. (The engine uses
/// the same folder: sm_options.h, EngineDataPath.)
module AppData =
    let private local = Environment.GetFolderPath Environment.SpecialFolder.LocalApplicationData
    // (MSM_DATA_DIR: another folder instead - the app's own update test, which must not clean the user's real one.)
    let folder =
        match Environment.GetEnvironmentVariable "MSM_DATA_DIR" with
        | null | "" -> Path.Combine(local, "MFG SUPER MOTION")
        | other -> other

    let currentVersion =
        let v = Assembly.GetExecutingAssembly().GetName().Version
        if isNull v then "1.1.4" else sprintf "%d.%d.%d" v.Major v.Minor (max 0 v.Build)

    let private cleanedFile = Path.Combine(folder, "cleaned-version.txt")

    let private takenOver =
        lazy (
            try
                let old = Path.Combine(local, "ARMO")
                if not (Directory.Exists folder) && Directory.Exists old then Directory.Move(old, folder)
            with _ -> ())

    /// The folder (an older version's taken over first), or a place in it.
    let path (parts: string[]) =
        takenOver.Force()
        Path.Combine(Array.append [| folder |] parts)

    let needsClean () =
        takenOver.Force()
        try
            not (File.Exists cleanedFile) || File.ReadAllText(cleanedFile).Trim() <> currentVersion
        with _ -> true

    /// What the user owns and a cleanup never deletes (1.1.3, issue #115): settings and per-game profiles,
    /// what Adaptive Motion Learning has learnt, mods, and the consoles' pairings / sign-ins.
    let private keptFiles = set [ "preferences.json"; "preferences.json.tmp" ]
    let private keptDirs = set [ "learned"; "mods"; "console" ]

    // 1.1.4, the app's own update (Updates.fs AppUpdate): the version it went to, kept until the user has opened
    // the update's notes - the app is not used before that.
    let private notesFile = Path.Combine(folder, "update-notes.txt")
    let markUpdateNotes (version: string) =
        try
            Directory.CreateDirectory folder |> ignore
            File.WriteAllText(notesFile, version)
        with _ -> ()
    let updateNotes () =
        try (if File.Exists notesFile then Some(File.ReadAllText(notesFile).Trim()) else None) with _ -> None
    let clearUpdateNotes () = try (if File.Exists notesFile then File.Delete notesFile) with _ -> ()

    /// The cleanup (what the user owns kept), then marked as done for `version`.
    let clean (version: string) =
        takenOver.Force()
        let keepDownloadedEngine = not (File.Exists(Path.Combine(AppContext.BaseDirectory, "Engine", "nvngx.dll")))
        try
            if Directory.Exists folder then
                for file in Directory.GetFiles folder do
                    if not (keptFiles.Contains((Path.GetFileName file).ToLowerInvariant())) then
                        try File.Delete file with _ -> ()
                for dir in Directory.GetDirectories folder do
                    let name = (Path.GetFileName dir).ToLowerInvariant()
                    let keep = keptDirs.Contains name || (keepDownloadedEngine && name = "enginefiles")
                    if not keep then
                        try Directory.Delete(dir, true) with _ -> ()
        with _ -> ()
        if OperatingSystem.IsLinux() then
            let clearDir d =
                try
                    if Directory.Exists d then
                        for f in Directory.GetFiles d do try File.Delete f with _ -> ()
                        for s in Directory.GetDirectories d do try Directory.Delete(s, true) with _ -> ()
                with _ -> ()
            let home = Environment.GetFolderPath Environment.SpecialFolder.UserProfile
            let xdg varName fallback =
                match Environment.GetEnvironmentVariable varName with
                | null | "" -> Path.Combine(home, fallback)
                | v -> v
            clearDir (Path.Combine(xdg "XDG_CACHE_HOME" ".cache", "mfgsm"))
            clearDir (Path.Combine(xdg "XDG_CONFIG_HOME" ".config", "mfgsm"))
        try
            Directory.CreateDirectory folder |> ignore
            File.WriteAllText(cleanedFile, version)
        with _ -> ()

    let cleanAndRestart () =
        clean currentVersion
        try
            let exe = Environment.ProcessPath
            if not (String.IsNullOrEmpty exe) then
                let info = ProcessStartInfo(exe, UseShellExecute = false)
                let argv = Environment.GetCommandLineArgs()
                if Path.GetFileNameWithoutExtension(exe).Equals("dotnet", StringComparison.OrdinalIgnoreCase) then
                    for a in argv do info.ArgumentList.Add a
                else
                    for a in argv |> Array.skip 1 do info.ArgumentList.Add a
                Process.Start info |> ignore
        with _ -> ()
        Environment.Exit 0
