namespace ARMO.Views

open Avalonia
open Avalonia.Controls
open Avalonia.Input
open Avalonia.Markup.Xaml
open Avalonia.Media
open Avalonia.Platform.Storage
open Avalonia.Styling
open Avalonia.Threading
open ARMO.Infrastructure
open ARMO.ViewModels
open ARMO.Models

/// Digits typed with a Persian, Arabic, Hindi or Bengali keyboard as 0-9: the number boxes let them in, and nothing reads them.
module private Digits =
    let plain (typed: string) =
        typed |> String.map (fun c -> if System.Char.IsDigit c then char (int '0' + System.Globalization.CharUnicodeInfo.GetDecimalDigitValue c) else c)
    /// A decimal mark: the point, the comma, the Arabic one - and whatever this PC writes.
    let isMark (c: char) =
        c = '.' || c = ',' || c = '\u066B' || string c = System.Globalization.CultureInfo.CurrentCulture.NumberFormat.NumberDecimalSeparator

/// The custom multiplier as text. 2.1 and 2,1 are one number whatever the PC's own decimal mark is (1.1.6): on a PC with
/// "." a typed 2,1 was read as 21 and put back, on one with "," 2.1 was not read at all - and the help names it "2,1" in
/// the languages that write it so. Shown with the PC's own mark.
type private MultiplierText() =
    interface Avalonia.Data.Converters.IValueConverter with
        member _.Convert(value, _, _, _) =
            let text = match value with | :? string as typed -> Digits.plain (typed.Trim()) |> String.map (fun c -> if Digits.isMark c then '.' else c) | _ -> ""
            match System.Decimal.TryParse(text, System.Globalization.NumberStyles.AllowDecimalPoint, System.Globalization.CultureInfo.InvariantCulture) with
            | true, number -> box number
            | _ -> raise (System.FormatException())
        member _.ConvertBack(value, _, _, _) =
            match value with
            | :? decimal as number -> box (number.ToString("0.0", System.Globalization.CultureInfo.CurrentCulture))
            | _ -> box ""

type MainWindow() as this =
    inherit Window()
    let mutable transparencyEnabled = false
    let mutable nativeBackdrop = false
    let mutable firstOpen = true

    do
        this.InitializeComponent()
        TextOptions.SetTextRenderingMode(this, TextRenderingMode.Antialias)
        this.SizeChanged.Add(fun _ -> this.Classes.Set("compact", this.ClientSize.Width < UiMetrics.compactWidth))
        this.Opened.Add(fun _ ->
            if firstOpen then
                firstOpen <- false
                this.FitToScreen()
            this.SetTransparency(transparencyEnabled))
        this.PropertyChanged.Add(fun args ->
            if args.Property = TopLevel.ActualTransparencyLevelProperty then this.UpdateMaterial())
        this.ActualThemeVariantChanged.Add(fun _ ->
            WindowsBackdrop.setTheme (this.NativeHandle()) (this.ActualThemeVariant = ThemeVariant.Dark)
            this.InvalidateVisual())
        // While the shortcut is being picked every key is its: Esc leaves it as
        // it was, Backspace or Delete takes it away, anything else with a
        // modifier becomes the shortcut - and alone, one key that types nothing
        // (F1..F24, Insert, Home, End, Page Up/Down, Pause, Scroll Lock, the
        // number pad's digits): F6 by itself. (A letter, a digit or Space alone
        // would go off while the player types or plays.)
        this.AddHandler(InputElement.KeyDownEvent, (fun _ (args: KeyEventArgs) ->
            match this.DataContext with
            | :? MainViewModel as model when model.IsCapturingAnyShortcut ->
                args.Handled <- true
                match args.Key with
                | Key.Escape -> model.EndShortcutCapture 0
                | Key.Back | Key.Delete -> model.EndShortcutCapture -1
                | Key.LeftCtrl | Key.RightCtrl | Key.LeftAlt | Key.RightAlt | Key.LeftShift | Key.RightShift
                | Key.LWin | Key.RWin | Key.System | Key.None -> ()
                | key ->
                    let has modifier = args.KeyModifiers.HasFlag modifier
                    let modifiers =
                        (if has KeyModifiers.Alt then 1 else 0) ||| (if has KeyModifiers.Control then 2 else 0)
                        ||| (if has KeyModifiers.Shift then 4 else 0) ||| (if has KeyModifiers.Meta then 8 else 0)
                    let name = key.ToString()
                    let vk = Shortcut.virtualKey name
                    let alone = (vk >= 0x70 && vk <= 0x87) || (vk >= 0x60 && vk <= 0x69) || vk = 0x2D || (vk >= 0x21 && vk <= 0x24) || vk = 0x13 || vk = 0x91
                    if vk <> 0 && (modifiers <> 0 || alone) then model.EndShortcutCapture((modifiers <<< 16) ||| vk)
            | _ -> ()), Avalonia.Interactivity.RoutingStrategies.Tunnel)
        this.Deactivated.Add(fun _ ->
            match this.DataContext with
            | :? MainViewModel as model when model.IsCapturingAnyShortcut -> model.EndShortcutCapture 0
            | _ -> ())
        this.KeyDown.Add(fun args ->
            match this.DataContext with
            | :? MainViewModel as model when args.Key = Key.Escape && model.IsDialogOpen ->
                model.CancelDialog()
                args.Handled <- true
            | _ -> ())

    member private this.InitializeComponent() =
        AvaloniaXamlLoader.Load(this)
        // The "?" beside one of the app's own techniques: what it is, in a few words, in a small window of its own.
        // (Round 72: and beside two rows users could not tell the use of - the study guide, Even pacing.)
        for name, pick in [ "AmlWhatIs", (fun (m: MainViewModel) -> m.Text.AdaptiveLearning, m.Text.WhatIsAml)
                            "AfsWhatIs", (fun (m: MainViewModel) -> m.Text.AdaptiveFlow, m.Text.WhatIsAfs)
                            "GuideWhatIs", (fun (m: MainViewModel) -> m.Text.AmlGuide, m.Text.WhatIsAmlGuide)
                            "PacingWhatIs", (fun (m: MainViewModel) -> m.Text.EvenPacing, m.Text.WhatIsEvenPacing)
                            "SmoothWhatIs", (fun (m: MainViewModel) -> m.Text.UltraSmooth, m.Text.WhatIsUltraSmooth)
                            "TriWhatIs", (fun (m: MainViewModel) -> m.Text.TriangleMesh, m.Text.WhatIsTriangleMesh)
                            "SmfgNetWhatIs", (fun (m: MainViewModel) -> m.Text.SmfgNet, m.Text.WhatIsSmfgNet)
                            "SmaiModelWhatIs", (fun (m: MainViewModel) -> m.Text.SmaiModel, m.Text.WhatIsSmaiModel)
                            "StretchWhatIs", (fun (m: MainViewModel) -> m.Text.Stretch, m.Text.WhatIsStretch)
                            "LockWhatIs", (fun (m: MainViewModel) -> m.Text.LockRefresh, m.Text.WhatIsLockRefresh)
                            "ConsoleIntroWhatIs", (fun (m: MainViewModel) -> m.Text.ConsoleLink, m.Text.ConsoleIntro)
                            "ConsoleLinkWhatIs", (fun (m: MainViewModel) -> m.Text.ConsoleYourLink, m.ConsoleLink.LinkText)
                            "ConsolePlayingWhatIs", (fun (m: MainViewModel) -> m.Text.ConsoleLink, m.ConsoleLink.MenuHelp)
                            "ConsoleAccountWhatIs", (fun (m: MainViewModel) -> m.Text.ConsoleAccount, m.Text.ConsoleSignInHelp + "\n\n" + m.Text.ConsolePinHelp)
                            "ConsoleXboxWhatIs", (fun (m: MainViewModel) -> m.Text.ConsoleXboxAccount, m.Text.ConsoleXboxSignInHelp + "\n\n" + m.Text.ConsoleXboxHelp)
                            "ConsoleStreamWhatIs", (fun (m: MainViewModel) -> m.Text.ConsoleStream, m.Text.ConsoleCardsBelow + "\n\n" + m.ConsoleLink.MenuHelp) ] do
            let button = this.FindControl<Button>(name)
            if not (isNull button) then
                button.Click.Add(fun _ ->
                    match this.DataContext with
                    | :? MainViewModel as model -> this.ShowWhatIs(pick model)
                    | _ -> ())
        // Crop input's boxes take digits only (round 43).
        // Round 55: Enter or Escape leaves such a box, and so does a click anywhere else (Avalonia keeps the caret
        // in it otherwise); what it would not take is put back to what is kept.
        let leave () = this.Focusable <- true; this.Focus() |> ignore
        for name in [ "CropLeftBox"; "CropTopBox"; "CropRightBox"; "CropBottomBox"; "GameFpsBox"; "AdaptiveFpsBox" ] do
            let box = this.FindControl<Control>(name)
            if not (isNull box) then
                box.AddHandler(InputElement.TextInputEvent, (fun _ (args: TextInputEventArgs) ->
                    if not (isNull args.Text) then
                        if args.Text |> Seq.exists (fun c -> not (System.Char.IsDigit c)) then args.Handled <- true
                        else args.Text <- Digits.plain args.Text),
                               Avalonia.Interactivity.RoutingStrategies.Tunnel)
                box.AddHandler(InputElement.KeyDownEvent, (fun _ (args: KeyEventArgs) ->
                    if args.Key = Key.Enter || args.Key = Key.Escape then
                        leave ()
                        args.Handled <- true),
                               Avalonia.Interactivity.RoutingStrategies.Tunnel)
                box.LostFocus.Add(fun _ ->
                    Dispatcher.UIThread.Post(fun () ->
                        match this.DataContext, box with
                        | (:? MainViewModel as model), _ when box.IsKeyboardFocusWithin -> ()
                        | (:? MainViewModel as model), (:? NumericUpDown as spin) -> spin.Value <- model.AdaptiveTarget
                        | (:? MainViewModel as model), (:? TextBox as text) ->
                            text.Text <-
                                match name with
                                | "GameFpsBox" -> model.GameFpsText
                                | "CropLeftBox" -> model.CropLeftText
                                | "CropTopBox" -> model.CropTopText
                                | "CropRightBox" -> model.CropRightText
                                | _ -> model.CropBottomText
                        | _ -> ()))
        // 1.1.0, last page round: Custom's number, typed in the multiplier's field - digits and one decimal mark; Enter or Escape leaves it,
        // and what it would not take is put back to what is kept.
        match this.FindControl<NumericUpDown>("CustomMultiplierBox") with
        | null -> ()
        | spin ->
            spin.TextConverter <- MultiplierText()
            spin.AddHandler(InputElement.TextInputEvent, (fun _ (args: TextInputEventArgs) ->
                if not (isNull args.Text) then
                    if args.Text |> Seq.exists (fun c -> not (System.Char.IsDigit c || Digits.isMark c)) then args.Handled <- true
                    else args.Text <- Digits.plain args.Text),
                            Avalonia.Interactivity.RoutingStrategies.Tunnel)
            spin.AddHandler(InputElement.KeyDownEvent, (fun _ (args: KeyEventArgs) ->
                if args.Key = Key.Enter || args.Key = Key.Escape then
                    leave ()
                    args.Handled <- true),
                            Avalonia.Interactivity.RoutingStrategies.Tunnel)
            spin.LostFocus.Add(fun _ ->
                Dispatcher.UIThread.Post(fun () ->
                    match this.DataContext with
                    | :? MainViewModel as model when not spin.IsKeyboardFocusWithin -> spin.Value <- model.CustomMultiplier
                    | _ -> ()))
        this.AddHandler(InputElement.PointerPressedEvent, (fun _ (args: PointerPressedEventArgs) ->
            match this.FocusManager.GetFocusedElement(), args.Source with
            | (:? TextBox), (:? Visual as source) ->
                // (A click in a box, this one or another, leaves the caret to it.)
                let inBox = Avalonia.VisualTree.VisualExtensions.FindAncestorOfType<TextBox>(source, true)
                if isNull inBox then leave ()
            | _ -> ()),
                        Avalonia.Interactivity.RoutingStrategies.Tunnel, true)
        // Super Video (round 48): the videos to make, and the folder they go to - picked, never assumed.
        let videoModel () = match this.DataContext with | :? MainViewModel as model -> Some model | _ -> None
        let addButton = this.FindControl<Button>("VideoAddButton")
        if not (isNull addButton) then
            addButton.Click.Add(fun _ ->
                match videoModel () with
                | Some model ->
                    task {
                        let videos = FilePickerFileType("Video", Patterns = [| "*.mp4"; "*.mkv"; "*.mov"; "*.avi"; "*.wmv"; "*.webm"; "*.m4v"; "*.ts"; "*.mts"; "*.m2ts"; "*.flv" |])
                        let options = FilePickerOpenOptions(Title = model.Text.VideoAdd, AllowMultiple = true, FileTypeFilter = [| videos; FilePickerFileTypes.All |])
                        let! files = this.StorageProvider.OpenFilePickerAsync(options)
                        files
                        |> Seq.choose (fun f -> match f.TryGetLocalPath() with | null -> None | path -> Some path)
                        |> model.Video.AddPaths
                    } |> ignore
                | None -> ())
        // (Videos dropped on the page are added the same way.)
        let videoCard = this.FindControl<Border>("VideoCard")
        if not (isNull videoCard) then
            DragDrop.SetAllowDrop(videoCard, true)
            videoCard.AddHandler(DragDrop.DropEvent, (fun _ (args: DragEventArgs) ->
                match videoModel (), args.DataTransfer.TryGetFiles() with
                | Some model, files when not (isNull files) && not model.Video.IsRunning ->
                    files
                    |> Seq.choose (fun f -> match f.TryGetLocalPath() with | null -> None | path -> Some path)
                    |> model.Video.AddPaths
                | _ -> ()))
        let folderButton = this.FindControl<Button>("VideoFolderButton")
        if not (isNull folderButton) then
            folderButton.Click.Add(fun _ ->
                match videoModel () with
                | Some model ->
                    task {
                        let options = FolderPickerOpenOptions(Title = model.Text.VideoChooseFolder, AllowMultiple = false)
                        let! folders = this.StorageProvider.OpenFolderPickerAsync(options)
                        match folders |> Seq.tryHead |> Option.bind (fun f -> match f.TryGetLocalPath() with | null -> None | path -> Some path) with
                        | Some path -> model.Video.SetFolder path
                        | None -> ()
                    } |> ignore
                | None -> ())
        let pickDlss5Dll (model: MainViewModel) =
            task {
                let dlls = FilePickerFileType("nvngx_dlssnr.dll", Patterns = [| "nvngx_dlssnr.dll"; "*.dll" |])
                let options = FilePickerOpenOptions(Title = model.Text.Dlss5Dll, AllowMultiple = false, FileTypeFilter = [| dlls; FilePickerFileTypes.All |])
                let! files = this.StorageProvider.OpenFilePickerAsync(options)
                match files |> Seq.tryHead |> Option.bind (fun f -> match f.TryGetLocalPath() with | null -> None | path -> Some path) with
                | Some path -> model.SetDlss5Dll path
                | None -> ()
            } |> ignore
        // 1.1.4 (GitHub 139): the game's .exe a profile is linked to.
        let pickGameExe (model: MainViewModel) =
            task {
                let exes = FilePickerFileType(".exe", Patterns = [| "*.exe" |])
                let options = FilePickerOpenOptions(Title = model.Text.BrowseExe, AllowMultiple = false, FileTypeFilter = [| exes |])
                let! files = this.StorageProvider.OpenFilePickerAsync(options)
                match files |> Seq.tryHead |> Option.bind (fun f -> match f.TryGetLocalPath() with | null -> None | path -> Some path) with
                | Some path -> model.AddGameExe path
                | None -> ()
            } |> ignore
        // Performance (DLSS MFG's preset C) picked: why it is not advised, in the same small window.
        let mutable heard = null
        this.DataContextChanged.Add(fun _ ->
            match this.DataContext with
            | :? MainViewModel as model when not (obj.ReferenceEquals(heard, model)) ->
                heard <- model
                model.Dlss5DllPickRequested.Add(fun () -> Dispatcher.UIThread.Post(fun () -> pickDlss5Dll model))
                model.GameExePickRequested.Add(fun () -> Dispatcher.UIThread.Post(fun () -> pickGameExe model))
                model.PresetCPicked.Add(fun () -> this.ShowWhatIs(model.Text.PresetPerformance, model.Text.PresetCWarning))
                // Console Link: F1 / Guide + Start opens the compact floating Quick Menu over the stream window;
                // "Back to the game" (or pressing F1/Esc again) closes it and refocuses the stream.
                let mutable quickMenu: ConsoleQuickMenu option = None
                // 1.1.3: the same menu over any game Super Motion runs on (QuickMenuRequested), the console's rows left out.
                let mutable overGame = false
                let hideQuickMenu () =
                    match quickMenu with
                    | Some qm when qm.IsVisible -> qm.HideAndReturn()
                    | _ -> ()
                // (One press, one toggle: a key and a controller's combo, or the stream's own line, within 400 ms are one.)
                let mutable lastToggle = System.DateTime.MinValue
                let toggleAllowed () =
                    let now = System.DateTime.UtcNow
                    if (now - lastToggle).TotalMilliseconds < 400.0 then false
                    else
                        lastToggle <- now
                        true
                let openFullApp () =
                    hideQuickMenu ()
                    model.Navigate(if overGame then "display" else "console")
                    if this.WindowState = WindowState.Minimized then this.WindowState <- WindowState.Normal
                    this.Show()
                    this.Topmost <- true
                    this.Activate()
                    // (1.1.5: over a game the app is put over it only to come in front - Topmost left on, it stayed over the
                    // game after START and the game could not be picked: the owner's "I press Start, go to the game, and it
                    // does not go". The console's stream keeps it until its own BackToGame / StreamEnded, as before.)
                    if overGame then Dispatcher.UIThread.Post((fun () -> this.Topmost <- false), DispatcherPriority.Background)
                // (And whenever the app loses the front over a game, it is never left over it.)
                this.Deactivated.Add(fun _ -> if overGame && this.Topmost then this.Topmost <- false)
                let backToGame () =
                    hideQuickMenu ()
                    if not overGame && this.IsVisible && this.WindowState <> WindowState.Minimized && model.ConsoleLink.BackCommand.CanExecute(null) then
                        model.ConsoleLink.BackCommand.Execute(null)
                let ensureQuickMenu () =
                    match quickMenu with
                    | Some qm -> qm
                    | None ->
                        let qm = new ConsoleQuickMenu(model, backToGame, openFullApp)
                        quickMenu <- Some qm
                        qm
                model.ConsoleLink.MenuRequested.Add(fun () ->
                    Dispatcher.UIThread.Post(fun () ->
                        if toggleAllowed () then
                            match quickMenu with
                            | Some qm when qm.IsVisible && not overGame ->
                                qm.Hide()
                            | _ ->
                                overGame <- false
                                let qm = ensureQuickMenu ()
                                qm.SetMode(false, 0UL, null)
                                qm.Refresh()
                                qm.ShowNoActivateOver(model.ConsoleLink.StreamWindowHandle, this)))
                model.QuickMenuRequested.Add(fun gameWindow ->
                    Dispatcher.UIThread.Post(fun () ->
                        if toggleAllowed () then
                            match quickMenu with
                            | Some qm when qm.IsVisible && overGame ->
                                qm.HideAndReturn()
                            | _ ->
                                overGame <- true
                                let qm = ensureQuickMenu ()
                                qm.SetMode(true, gameWindow, null)
                                qm.Refresh()
                                qm.ShowNoActivateOver(gameWindow, this)))
                model.ConsoleLink.BackToGame.Add(fun () ->
                    Dispatcher.UIThread.Post(fun () ->
                        hideQuickMenu ()
                        this.Topmost <- false
                        if this.IsVisible && this.WindowState <> WindowState.Minimized then
                            this.WindowState <- WindowState.Minimized))
                model.ConsoleLink.StreamEnded.Add(fun () ->
                    Dispatcher.UIThread.Post(fun () ->
                        hideQuickMenu ()
                        this.Topmost <- false))
                this.Closing.Add(fun _ ->
                    match quickMenu with
                    | Some qm ->
                        quickMenu <- None
                        try qm.Close() with _ -> ()
                    | None -> ())
            | _ -> ())

    // (Round 72: also a mod's ShowMessage - Views\ModHost.fs.)
    member this.ShowWhatIs(title: string, text: string) =
        let panel = StackPanel(Spacing = 16.0, Margin = Thickness(24.0, 20.0, 24.0, 20.0))
        panel.Children.Add(TextBlock(Text = title, FontSize = 18.0, FontWeight = FontWeight.SemiBold, TextWrapping = TextWrapping.Wrap))
        panel.Children.Add(TextBlock(Text = text, FontSize = 14.0, TextWrapping = TextWrapping.Wrap, MaxWidth = 400.0))
        let word = match this.DataContext with | :? MainViewModel as model -> model.Text.Ok | _ -> "OK"
        let ok = Button(Content = word, MinWidth = 96.0, HorizontalAlignment = Layout.HorizontalAlignment.Right, HorizontalContentAlignment = Layout.HorizontalAlignment.Center)
        ok.Classes.Add "primary"
        panel.Children.Add ok
        let dialog =
            Window(Title = title, Content = panel, SizeToContent = SizeToContent.WidthAndHeight, CanResize = false,
                   ShowInTaskbar = false, WindowStartupLocation = WindowStartupLocation.CenterOwner,
                   FlowDirection = this.FlowDirection, FontFamily = this.FontFamily, RequestedThemeVariant = this.ActualThemeVariant, Icon = this.Icon)
        dialog.Name <- "WhatIsWindow"
        // (The app's own card colour, as its pages have it, in its light and dark look.)
        match this.TryFindResource("SurfaceBrush", this.ActualThemeVariant) with
        | true, (:? IBrush as brush) -> dialog.Background <- brush
        | _ -> ()
        ok.Click.Add(fun _ -> dialog.Close())
        dialog.ShowDialog(this) |> ignore

    member private _.UpdateMaterial() =
        let level = this.ActualTransparencyLevel
        let supported = level = WindowTransparencyLevel.Mica || level = WindowTransparencyLevel.AcrylicBlur || level = WindowTransparencyLevel.Blur
        this.Classes.Set("material", transparencyEnabled && (supported || nativeBackdrop))

    member private _.NativeHandle() =
        let handle = this.TryGetPlatformHandle()
        if isNull handle then 0n else handle.Handle

    member _.SetTransparency(enabled: bool) =
        // (Linux, round 73: no glass - X11 and Wayland show a window asking for it as see-through, with nothing behind.)
        let enabled = enabled && System.OperatingSystem.IsWindows()
        transparencyEnabled <- enabled
        if nativeBackdrop then
            WindowsBackdrop.trySet (this.NativeHandle()) false (this.ActualThemeVariant = ThemeVariant.Dark) |> ignore
            nativeBackdrop <- false
        this.TransparencyLevelHint <-
            if enabled then [| WindowTransparencyLevel.AcrylicBlur; WindowTransparencyLevel.Transparent |]
            // (Linux: X11 windows are see-through ones whatever is asked; asked for none, their pictures are drawn
            // without the alpha channel and the screen shows them see-through - asked for "transparent", the app's
            // own solid background fills it.)
            elif not (System.OperatingSystem.IsWindows()) then [| WindowTransparencyLevel.Transparent |]
            else [| WindowTransparencyLevel.None |]
        if enabled && this.ActualTransparencyLevel = WindowTransparencyLevel.Transparent then
            nativeBackdrop <- WindowsBackdrop.trySet (this.NativeHandle()) true (this.ActualThemeVariant = ThemeVariant.Dark)
            if not nativeBackdrop then this.TransparencyLevelHint <- [| WindowTransparencyLevel.None |]
        WindowsBackdrop.setTheme (this.NativeHandle()) (this.ActualThemeVariant = ThemeVariant.Dark)
        this.UpdateMaterial()
        this.InvalidateVisual()

    member private _.FitToScreen() =
        let screen = this.Screens.ScreenFromWindow(this)
        if not (isNull screen) then
            let availableWidth = float screen.WorkingArea.Width / screen.Scaling
            let availableHeight = float screen.WorkingArea.Height / screen.Scaling
            let outerWidth, outerHeight =
                WindowsBackdrop.visibleFrameSize (this.NativeHandle()) this.RenderScaling
                |> Option.defaultValue (this.ClientSize.Width, this.ClientSize.Height)
            let decorationWidth = max 0. (outerWidth - this.ClientSize.Width)
            let decorationHeight = max 0. (outerHeight - this.ClientSize.Height)
            let targetWidth = min UiMetrics.defaultWidth (availableWidth * 0.94)
            let targetHeight = min UiMetrics.defaultHeight (availableHeight * 0.94)
            this.MinWidth <- min UiMetrics.minimumWidth (max 1. (targetWidth - decorationWidth))
            this.MinHeight <- min UiMetrics.minimumHeight (max 1. (targetHeight - decorationHeight))
            // Width/Height describe the client area; the reference includes Windows' frame.
            this.Width <- targetWidth - decorationWidth
            this.Height <- targetHeight - decorationHeight
            this.Position <- PixelPoint(
                screen.WorkingArea.X + int ((availableWidth - targetWidth) * screen.Scaling / 2.),
                screen.WorkingArea.Y + int ((availableHeight - targetHeight) * screen.Scaling / 2.))

    member _.FocusProfileName() =
        Dispatcher.UIThread.Post(fun () ->
            let input = this.FindControl<TextBox>("ProfileNameBox")
            if not (isNull input) then
                input.Focus() |> ignore
                input.SelectAll())

