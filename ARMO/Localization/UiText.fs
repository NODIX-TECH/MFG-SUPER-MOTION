namespace ARMO.Localization

open System
open System.Collections.Concurrent
open System.Text.Json
open Microsoft.FSharp.Reflection

[<CLIMutable>]
type UiText =
    { Display: string; Support: string; Profiles: string; Settings: string; Help: string
      FrameGeneration: string; Generator: string; XessUnavailable: string; Mode: string; Flow: string; Upscaling: string
      Upscaler: string; Sharpness: string; OverSharpness: string; SharpnessOnly: string; Advanced: string; Language: string
      // The headings the advanced rows stand under ("Display" is the page's own word).
      GroupPacing: string; GroupMotion: string; GroupCapture: string; GroupGpu: string
      // 1.1.0: the page's quick settings, and the More card's group of what was on the frame generation card.
      QuickSettings: string; GroupGenerator: string
      Appearance: string; Light: string; Dark: string; System: string
      Transparency: string; TransparencyDescription: string
      SettingsDescription: string
      // 1.1.0, last page round: the Settings page's cards, and the engine's version when it is this build's own (no version file).
      SettingsGeneral: string; SettingsStartup: string; EngineLocal: string
      // Console Link (2026-11-16): a console's picture streamed here.
      ConsoleLink: string; ConsoleIntro: string; ConsoleYourLink: string; ConsoleCable: string; ConsoleWifi: string; ConsoleNoLink: string
      ConsoleConsoles: string; ConsoleSearch: string; ConsoleSearching: string; ConsoleNone: string; ConsoleAddress: string
      ConsoleReady: string; ConsoleStandby: string; ConsoleStream: string; ConsoleResolution: string; ConsoleFps: string
      ConsoleBitrate: string; ConsoleCodec: string; ConsoleMultiplier: string; ConsoleAuto: string; ConsoleStreamMissing: string
      ConsoleAccount: string; ConsoleSignIn: string; ConsoleSignInHelp: string; ConsolePasteHint: string; ConsoleSignInDone: string
      ConsoleSignOut: string; ConsoleSignedIn: string; ConsoleSigningIn: string; ConsoleSignInFailed: string; ConsoleNeedsAccount: string
      ConsolePin: string; ConsolePinHelp: string; ConsoleLinkIt: string; ConsoleLinking: string; ConsoleLinked: string; ConsoleLinkFailed: string
      ConsolePlay: string; ConsoleStop: string; ConsoleWaking: string; ConsoleConnecting: string; ConsoleStreaming: string
      ConsolePasscode: string; ConsolePasscodeAsked: string; ConsoleMenuHelp: string
      ConsoleBack: string; ConsoleApply: string; ConsoleCardsBelow: string
      ConsoleXboxAccount: string; ConsoleXboxSignInHelp: string; ConsoleXboxSignIn: string; ConsoleXboxSigningIn: string
      ConsoleXboxSignedIn: string; ConsoleXboxSignInFailed: string; ConsoleXboxFind: string; ConsoleXboxFinding: string
      ConsoleXboxNone: string; ConsoleXboxHelp: string; ConsoleXboxOff: string; ConsoleXboxAway: string
      ConsoleXboxEdgeMissing: string; ConsoleXboxMenuHelp: string
      ConsoleDirectLan: string; ConsoleDirectLanHelp: string; ConsoleDirectLanEnable: string; ConsoleDirectLanDisable: string
      ConsoleDirectLanWorking: string; ConsoleDirectLanOff: string; ConsoleDirectLanWaiting: string
      ConsoleDirectLanReady: string; ConsoleDirectLanConnected: string; ConsoleDirectLanCancelled: string; ConsoleDirectLanFailed: string
      // 1.1.6: what stood in English in every language. The two modes of the multiplier; the Quick Menu's way back to this window;
      // what a stream's window says while it connects ({0}: which try, or the console's name), and why it ended.
      ModeFixed: string; ModeAdaptive: string; QuickFullApp: string
      XboxAsking: string; XboxRetrying: string; XboxWaking: string; XboxAuthorizing: string; XboxConnecting: string
      XboxPictureAgain: string; XboxBusy: string; XboxLost: string; XboxNewQuality: string; XboxEnding: string
      XboxServiceStuck: string; XboxUnreachable: string; XboxRefused: string; XboxNoPicture: string
      PsConnecting: string; PsWaiting: string; PsPasscode: string; PsStopped: string; PsInUse: string; PsCrashed: string
      PsRefused: string; PsOff: string; PsDisconnected: string; PsUnknown: string
      // ... and the details a message puts after its own words, "Failed: ..." (UiText.detail).
      WhyPin: string; WhyCodec: string; WhyConsoleSilent: string; WhyTooLong: string; WhyNoCode: string; WhyNoAdapter: string
      WhyNotAllowed: string; WhyUnfinished: string; WhyWrongFile: string; WhyNoAppFile: string; WhyNoAddress: string; WhyNoLayer: string
      WhyEngineMissing: string; WhyEngineStopped: string; WhyNoCard: string; WhyNoRoom: string; WhyNoFfmpeg: string
      WhyVideoOpen: string; WhyVideoDecode: string; WhyVideoRate: string; WhyVideoEncoder: string
      WhyVideoBegin: string; WhyVideoRead: string; WhyVideoClose: string
      // The page that asks for support: its button, and the thanks under it.
      SupportButton: string; SupportThanks: string; SupportText1: string; SupportText2: string
      LocalOnly: string; Reset: string; Add: string; Rename: string; Delete: string
      ProfileName: string; Save: string; Cancel: string; Ok: string; DeleteQuestion: string
      InvalidName: string; HelpTitle: string; HelpDescription: string
      ProfileHelp: string; SliderHelp: string; KeyboardHelp: string; Default: string
      Minimize: string; Maximize: string; Close: string; SaveFailed: string
      StartWithWindows: string; StartMinimized: string; MinimizeToTray: string
      StartupDescription: string; StartupFailed: string; Restore: string; Exit: string
      // The engine: what the page says while it runs, and the advanced rows.
      StatusReady: string; StatusPicking: string; StatusPickingClick: string; StatusStarting: string; StatusRunning: string
      StatusNoWindow: string; StatusClosed: string; StatusNoGpu: string; StatusUnavailable: string
      // (1.1.6: the game's picture could not be taken - it was told as "the engine stopped unexpectedly".)
      StatusSource: string
      StatusFailed: string; StatusMissing: string; VrrFixed: string; MotionHelp: string
      CaptureApi: string; WindowMode: string; Borderless: string; Scaled: string; Windowed: string
      Countdown: string; CountdownDirect: string; CountdownHelp: string; Seconds: string; MotionGuard: string; QueueTarget: string
      GameType: string; GameAuto: string; GameFirstPerson: string; GameThirdPerson: string
      GameRacing: string; GameOpenWorld: string; GameCustom: string
      FrameLimit: string; ScreenLimit: string; Off: string; LowLatency: string; GpuPriority: string; PreferredGpu: string; Realtime: string
      // (1.1.6, GitHub 158: what "Normal" does.)
      GpuPriorityHelp: string
      SyncMode: string; SyncOff: string; SpoutOutput: string
      Normal: string; MotionSource: string; GpuEstimate: string; StillPixels: string
      FpsCounter: string; Shortcut: string; PressKey: string; ShortcutTaken: string
      // Adaptive Motion Learning (its name is the same in every language): the switch's own word of how far
      // along it is, and the list of what is kept in Settings.
      AdaptiveLearning: string; AdaptiveFlow: string; LearningProgress: string; LearnedDone: string
      // (Round 61: its lines on the game while it studies one, shown or not.)
      AmlGuide: string
      // What Adaptive Flow Scale is (Help); the "?" beside the app's own techniques: each in a few words; and the
      // switch that keeps the engine's log (Settings).
      HelpAfs: string; WhatIsAml: string; WhatIsAfs: string; EngineLog: string
      LearningCache: string; CacheEmpty: string; DeleteCache: string; Fast: string
      // DLSS MFG's preset row (NVIDIA's preset letter kept in each name).
      DlssPreset: string; PresetPerformance: string; PresetQuality: string; PresetBalanced: string; PresetDriver: string
      // Shown when Performance (preset C) is picked.
      PresetCWarning: string
      // Game FPS (the game's own frame rate, typed; empty: Auto) and what it is for.
      GameFps: string; GameFpsHelp: string
      // A message to the developer (Help): its title, the box's hint, the log's tick and why it cannot be ticked, the
      // button, what is said while and after it is sent ({0}: what went wrong), and what is sent.
      FeedbackTitle: string; FeedbackHint: string; FeedbackAttach: string; FeedbackNoLog: string; FeedbackNoLogLinux: string; FeedbackSend: string
      FeedbackSending: string; FeedbackSent: string; FeedbackFailed: string; FeedbackWait: string; FeedbackWhat: string
      // Super Video (round 48): the page, its lists, what each video is doing ({0}: percent; in VideoFailed: why), and
      // that only SMFG makes a video's frames.
      VideoTitle: string; VideoIntro: string; VideoAdd: string; VideoEmpty: string; VideoOutput: string; VideoNextToEach: string
      VideoChooseFolder: string; VideoFrames: string; VideoSize: string; VideoSameSize: string; VideoCodec: string
      VideoStart: string; VideoStop: string; VideoRemove: string; VideoShow: string; VideoWaiting: string; VideoWorking: string
      VideoDone: string; VideoStopped: string; VideoFailed: string; VideoStopMotionFirst: string; VideoNote: string
      // Round 49: the sidebar's "More" (Super Video, App Mods) and the Help page's button that opens the guide.
      NavMore: string; HelpGuide: string
      // Round 52: SMFG AI - its switch, and what it is and costs.
      SmfgAi: string; SmfgAiHelp: string
      // Round 53, Adaptive MFG: its target's name, what an empty one means, and what it does.
      AdaptiveTarget: string; AdaptiveScreen: string; AdaptiveHelp: string
      // Round 54: the multiplier's own row (Mode is now Fixed or Adaptive).
      Multiplier: string
      // Round 57 (GitHub issue 39): Settings say the versions, and look for a newer app when asked.
      VersionLabel: string; CheckUpdates: string; UpdateChecking: string; UpToDate: string; UpdateFailed: string
      // Round 58: a fixed multiplier at an even beat of its own.
      EvenPacing: string; EvenPacingHelp: string
      // Round 72: the "?" beside the study guide and Even pacing - what each is for, in plain words.
      WhatIsAmlGuide: string; WhatIsEvenPacing: string
      // Round 96: "Ultra Smooth" - its row, its tip and what the "?" says.
      UltraSmooth: string; UltraSmoothHelp: string; WhatIsUltraSmooth: string
      TriangleMesh: string; TriangleMeshHelp: string; WhatIsTriangleMesh: string
      TriPitch: string; TriPitchHelp: string; TriRounds: string; TriRoundsHelp: string; TriFine: string; TriFineHelp: string
      TriFull: string; TriFullHelp: string; TriHome: string; TriHomeHelp: string; TriRange: string; TriRangeHelp: string
      TriExact: string; TriExactHelp: string; TriRelax: string; TriRelaxHelp: string
      // Round 74: a picture of another shape than the screen stretched over all of it.
      Stretch: string; WhatIsStretch: string
      // Round 79: SMFG locked to the screen's refreshes; the FPS counter with its frame time line.
      LockRefresh: string; WhatIsLockRefresh: string; CounterOn: string; CounterAdvanced: string
      // Round 84: the shaders made once for this PC after an update.
      PreparingShaders: string
      // Round 93: {0} = the monitoring programs found running.
      MonitorNote: string
      // Round 85 (GitHub 71): the FPS counter's size.
      CounterSize: string
      CounterPosition: string
      CornerTopLeft: string
      CornerTopRight: string
      CornerBottomLeft: string
      CornerBottomRight: string
      LinkedGames: string
      RunningApps: string
      BrowseExe: string
      GameExeNone: string
      GameExeHint: string
      GameExeClear: string
      MultiplierHelp: string
      CustomMultiplier: string
      XessTensor: string
      XessTensorHelp: string
      // Round 90: SMHUD.
      HudAi: string
      HudAiHelp: string
      HelpSmai: string
      // Round 88n: SMSR 1.0 in play on Linux.
      LinuxSmsrHelp: string
      // Round 88o: SMSR's strength.
      SmsrStrength: string
      // 1.1.3: Console Link's audio buffer (PlayStation).
      ConsoleAudioBuffer: string
      ConsoleAudioBufferHelp: string
      // 1.1.3: the Upscaler's Performance mode.
      UpscalePerformance: string
      UpscalePerformanceHelp: string
      // 1.1.3: the Quick Menu in any game, and its key.
      QuickMenuKey: string
      QuickMenuKeyHelp: string
      // 1.1.3: the app's own colour.
      AccentColor: string
      AccentColorHelp: string
      // 1.1.3: "Find my Xbox" - Xbox's services did not answer.
      ConsoleXboxNoAnswer: string
      // 1.1.4: the upscaler tile's help for FSR 4 (AMD Radeon RX 9000 only).
      UpscalerFsr4Help: string
      // 1.1.4 (GitHub 130): videos - no frames in between across a scene cut.
      SceneCuts: string
      SceneCutsHelp: string
      // 1.1.4: "SMFG AI" - SMFG's selector network baked into its shaders (the engine's msm_net).
      SmfgNet: string
      SmfgNetHelp: string
      WhatIsSmfgNet: string
      // 1.1.4 (GitHub 148): the FPS counter's figures alone, no card behind them.
      CounterMinimal: string
      // 1.1.4 (GitHub 143): Preferred GPU - the card the main screen / a screen hangs on.
      GpuMainScreen: string
      GpuScreen: string
      // 1.1.4 (GitHub 145): RIFE 4.25 in SMAI's network list.
      SmaiRifeHelp: string
      // 1.1.3: Settings > Credits - the people who helped, each by name.
      Credits: string
      CreditsShow: string
      CreditsThanks: string
      CreditZhHans: string
      CreditPtBr: string
      CreditLowMotion: string
      // Round 88q: what "Limit to refresh rate" does.
      ScreenLimitHelp: string
      Bloom: string
      BloomHelp: string
      BloomWide: string
      // Round 72, App Mods: the page's words ({0} in ModsBy: the mod's maker; in ModsFailed and ModsRunError: why).
      ModsIntro: string; ModsAdd: string; ModsKit: string; ModsWarning: string; ModsEmpty: string; ModsRestart: string
      ModsSafeStart: string; ModsFailed: string; ModsRemove: string; ModsBy: string; ModsBadFile: string; ModsAlready: string
      ModsRunError: string
      ModsSoon: string; ModsSoonWhat: string; ModsSoonHow: string        // (1.1.6: the page while mods are not open yet; they stood in English in the page itself)
      // Round 73, Linux: the card that installs the Vulkan layer and says how a game gets it.
      LinuxTitle: string; LinuxIntro: string; LinuxLayerReady: string; LinuxLayerMissing: string; LinuxLayerOld: string
      LinuxInstall: string; LinuxUninstall: string; LinuxLaunch: string; LinuxLaunchHelp: string; LinuxEverywhere: string
      LinuxEverywhereHelp: string; LinuxWaiting: string; LinuxOpenLog: string
      // Round 43: multi-display mode, Crop input (each side's box) and the pointer's options; what they are for.
      MultiDisplay: string; MultiDisplayHelp: string; CropInput: string; CropHelp: string; CropLeft: string; CropTop: string
      CropRight: string; CropBottom: string; Cursor: string; CursorClip: string; CursorSpeed: string; CursorHide: string
      CursorScale: string; CursorScaledOnly: string
      // What the engine writes at the top of the frame while it studies a game: that it is studying ({0} how
      // far along, percent; {1} about how many seconds are left), the step it asks for just now - which ones
      // goes by the kind of game - and that it is through.
      StudyLine: string; StudyTurn: string; StudyLook: string; StudyWalk: string; StudyDrive: string
      StudyStraight: string; StudyTurns: string; StudyScroll: string; StudyDone: string
      StudyNotice: string; StudyBack: string; StudyHud: string; StudyRun: string; StudyAim: string; StudyFree: string
      // The Help page: getting started, the generators, each option (under the option's own name), recording
      // with OBS, what to try when something is wrong, and the links ({0} in LinkDrivers: the card's maker).
      HelpOfficial: string; HelpMaker: string
      // The engine's download when the app is opened ({0}: its version; in EngineDownloading: percent), and the
      // word that a newer app is out ({0}: its version).
      EngineTitle: string; EngineChecking: string; EngineRequired: string; EngineUpdate: string; EngineDownloading: string
      EngineFailed: string; Download: string; UpdateNow: string; Skip: string; Retry: string; AppUpdate: string
      OpenLogs: string
      HelpStartTitle: string; HelpStart: string; HelpGeneratorsTitle: string; HelpDlss: string; HelpXess: string; HelpMsm: string
      HelpOptionsTitle: string; HelpMode: string; HelpGameType: string; HelpAml: string; HelpUpscaling: string; HelpStill: string
      HelpPacing: string; HelpScreen: string; HelpMotion: string; HelpCapture: string; HelpGpu: string; HelpCounter: string
      HelpObsTitle: string; HelpObs: string; HelpTroubleTitle: string; HelpTrouble: string
      HelpKeysTitle: string; HelpLinksTitle: string; LinkDrivers: string
      CleanOldCache: string; CleanNow: string
      // 1.1.4, the app's own update: while it runs ({0}: version, {1}: percent), when it failed ({0}: why), and the
      // notes the new version shows before it is used ({0}: its version), with the warning about the site's ads
      // (the notes open at release.mfgsm.com, a site of their own; nothing is downloaded there).
      AppUpdating: string; AppUpdateFailed: string; AppUpdatedTitle: string; AppUpdated: string; UpdateNotes: string; AdsWarningTitle: string; AdsWarning: string
      // 1.1.4: SMAI's network, picked above the multiplier ({0}: the one Auto takes on this card), and its "?".
      SmaiModel: string; SmaiModelAuto: string; WhatIsSmaiModel: string
      Dlss5Dll: string; Dlss5Browse: string; Dlss5DllMissing: string; Dlss5Model: string
      Dlss5Style: string; Dlss5StyleNatural: string; Dlss5StyleCinematic: string
      Dlss5Scale: string; Dlss5Passes: string; Dlss5Intensity: string; Dlss5Tone: string
      Dlss5Structure: string; Dlss5Skin: string; Dlss5Denoise: string; Dlss5Edge: string
      Dlss5KeepColors: string; Dlss5LowLight: string; Dlss5Brightness: string
      Dlss5Contrast: string; Dlss5Saturation: string; Dlss5Warmth: string }

module UiText =
    // Only requested languages are loaded; the fixed catalog bounds this cache.
    let private cache = ConcurrentDictionary<int, UiText>()
    let private fields = FSharpType.GetRecordFields typeof<UiText>

    let private read index =
        let resource = sprintf "ARMO.Localization.%s.json" (Languages.at index).Code
        use stream = typeof<UiText>.Assembly.GetManifestResourceStream(resource)
        if isNull stream then failwithf "Missing translation: %s" resource
        JsonSerializer.Deserialize<UiText>(stream)

    // A string a translation does not have yet is shown in English.
    let private complete (english: UiText) (text: UiText) =
        let values =
            fields |> Array.map (fun field ->
                match field.GetValue text with
                | :? string as value when not (String.IsNullOrWhiteSpace value) -> box value
                | _ -> field.GetValue english)
        FSharpValue.MakeRecord(typeof<UiText>, values) :?> UiText

    let rec forLanguage index =
        let index = if index >= 0 && index < Languages.count then index else 0
        cache.GetOrAdd(index, fun index ->
            let text = read index
            if index = 0 then text else complete (forLanguage 0) text)

    /// A text without what stands in brackets after it: "Advanced" of "Advanced (frame time graph)".
    let withoutBrackets (text: string) =
        if String.IsNullOrEmpty text then ""
        else
            match text.IndexOfAny [| '('; '\uFF08' |] with
            | at when at > 0 -> text.Substring(0, at).TrimEnd()
            | _ -> text

    /// Words written from right to left: Hebrew, Arabic and Persian letters.
    let isRightToLeft (text: string) =
        not (isNull text) && text |> Seq.exists (fun c -> (c >= '\u0590' && c <= '\u08FF') || (c >= '\uFB1D' && c <= '\uFEFC'))

    /// "Auto" where there is little room - a bar of four, the Quick Menu's pills: every Latin language's word for it begins so.
    let autoShort (text: UiText) = if text.GameAuto.StartsWith("Auto", StringComparison.Ordinal) then "Auto" else text.GameAuto

    let defaultNames = lazy (Array.init Languages.count (fun index -> (forLanguage index).Default))

    // 1.1.6: the reasons a message ends with come in English from the code, the engine (Engine\sm_video.inl), the Linux video
    // program and the console players (Console\player, chiaki's own words). The ones a user may meet, by how they begin.
    let private details: (string * (UiText -> string)) array =
        [| "the console did not answer or did not take the PIN", _.WhyPin
           "the console did not answer", _.WhyConsoleSilent
           "the graphics card cannot decode this codec", _.WhyCodec
           "Stopped", _.PsStopped
           "Remote Play on Console is already in use", _.PsInUse
           "Remote Play on Console has crashed", _.PsCrashed
           "Connection Refused in", _.PsRefused
           "Ctrl failed to connect", _.PsRefused
           "Remote has disconnected from Stream Connection the because Server shut down", _.PsOff
           "Remote has disconnected from Stream Connection", _.PsDisconnected
           "Unknown Session Request Error", _.PsUnknown
           "Unknown Ctrl Error", _.PsUnknown
           "Unknown Error in Stream Connection", _.PsUnknown
           "timed out", _.WhyTooLong
           "timeout", _.WhyTooLong
           "closed", (fun _ -> "")          // (the person's own doing: nothing to explain)
           "cancel", (fun _ -> "")
           "no code", _.WhyNoCode
           "missing network adapter", _.WhyNoAdapter
           "could not launch elevated helper", _.WhyNotAllowed
           "Windows did not allow it", _.WhyNotAllowed
           "the update did not finish", _.WhyUnfinished
           "the downloaded file is not the one that was published", _.WhyWrongFile
           "the release has no", _.WhyNoAppFile
           "this build has no address to send to", _.WhyNoAddress
           "the layer is not beside the app", _.WhyNoLayer
           "the engine is missing", _.WhyEngineMissing
           "the engine stopped", _.WhyEngineStopped
           "No compatible graphics card was found", _.WhyNoCard
           "the card has no room for the pictures", _.WhyNoRoom
           "ffmpeg is not installed", _.WhyNoFfmpeg
           "the video could not be opened", _.WhyVideoOpen
           "the video's frames cannot be decoded here", _.WhyVideoDecode
           "the video's size or rate is not known", _.WhyVideoRate
           "the card's encoder does not take this size", _.WhyVideoEncoder
           "the new video could not be begun", _.WhyVideoBegin
           "the video could not be read on", _.WhyVideoRead
           "the new video could not be closed", _.WhyVideoClose
           "ffmpeg could not write the new video", _.WhyVideoClose
           "ffmpeg stopped taking the frames", _.WhyVideoClose |]

    /// Such a reason in the app's language, with the number it ends with in brackets if it has one; any other as it came.
    let detail (text: UiText) (why: string) =
        if String.IsNullOrWhiteSpace why then ""
        else
            match details |> Array.tryFind (fun (begins, _) -> why.StartsWith(begins, StringComparison.OrdinalIgnoreCase)) with
            | Some (_, said) ->
                let code = System.Text.RegularExpressions.Regex.Match(why, @"\(-?\d+\)$")
                if code.Success then said text + " " + code.Value else said text
            | None -> why

    /// A line for a stream's window (Console\player, Console\xbox_native: DirectWrite, read from the left): one of Arabic, Persian
    /// or Hebrew is set from the right as a whole - its dots at its own end, "Xbox" inside it in its place.
    let windowLine (words: string) =
        let line = words.Replace('\r', ' ').Replace('\n', ' ')
        if line |> Seq.exists (fun c -> c >= '\u0590' && c <= '\u08FF') then "\u202B" + line + "\u202C" else line

    /// " (the reason)" after a message of its own, or nothing when there is none to tell.
    let because (text: UiText) (why: string) =
        match detail text why with
        | "" -> ""
        | said -> " (" + said + ")"
