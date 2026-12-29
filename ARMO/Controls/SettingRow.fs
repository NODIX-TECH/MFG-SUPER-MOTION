namespace ARMO.Controls

open System
open Avalonia
open Avalonia.Controls
open Avalonia.Media
open Avalonia.Media.TextFormatting
open ARMO.Localization
open ARMO.ViewModels

/// Widths of words as a control writes them.
module private Written =
    let width (face: Typeface) (size: float) (text: string) =
        if String.IsNullOrEmpty text then 0.
        else
            use line = new TextLayout(text, face, size, null)
            Math.Ceiling line.Width
    /// The least a label must have so that none of its words is broken in the middle (Chinese and Japanese break anywhere).
    let rec least (label: Control) =
        match label with
        | :? TextBlock as t when not (String.IsNullOrWhiteSpace t.Text) ->
            let face = Typeface(t.FontFamily, t.FontStyle, t.FontWeight)
            let word (w: string) = if w |> Seq.exists (fun c -> c >= '\u2E80') then 3. * t.FontSize else width face t.FontSize w
            t.Margin.Left + t.Margin.Right + (t.Text.Split([| ' '; '\n' |], StringSplitOptions.RemoveEmptyEntries) |> Seq.map word |> Seq.fold max 0.)
        // (A label with its "?" or gear beside it stands on one line. Reckoned, not measured: a part measured here, ahead of
        // its turn, is not laid out anew afterwards - the label kept the width of the language before.)
        | :? StackPanel as p when p.Orientation = Layout.Orientation.Horizontal ->
            p.Children
            |> Seq.filter (fun c -> c.IsVisible)
            |> Seq.sumBy (fun c ->
                match c with
                | :? TextBlock as t -> t.Margin.Left + t.Margin.Right + width (Typeface(t.FontFamily, t.FontStyle, t.FontWeight)) t.FontSize t.Text
                | c -> c.Margin.Left + c.Margin.Right + (if Double.IsNaN c.Width then c.DesiredSize.Width else c.Width))
        | :? Panel as p -> p.Children |> Seq.map least |> Seq.fold max 0.
        | _ -> 0.
    /// What a list's box needs to show its longest worded choice whole when it is closed (0: its choices are names, not words).
    let choices (box: ComboBox) =
        let words =
            match box.ItemsSource with
            // (One that shows less when it is closed - the counter's - has a template of its own for that.)
            | :? (ChoiceItem array) as items when isNull box.SelectionBoxItemTemplate || obj.ReferenceEquals(box.SelectionBoxItemTemplate, box.ItemTemplate) -> items |> Array.map _.Label
            | :? (string array) as items when box.Classes.Contains "words" -> items
            | _ -> [||]
        if words.Length = 0 then 0.
        else
            let face = Typeface(box.FontFamily, box.FontStyle, box.FontWeight)
            56. + (words |> Seq.map (width face box.FontSize) |> Seq.fold max 0.)

/// The way a text is written, by its letters. The generators', the upscalers' and the like bars run left to right in every
/// language, and in them a Persian word of two parts joined without a space ("لبه‌ها") came out with its parts swapped, and a
/// sentence with key names in it with its pieces in the wrong order: such a text is told that it runs right to left. (1.1.6)
type WrittenFlow() =
    static let shared = WrittenFlow()
    static member Shared = shared
    static member Of(text: string) = if UiText.isRightToLeft text then FlowDirection.RightToLeft else FlowDirection.LeftToRight
    interface Avalonia.Data.Converters.IValueConverter with
        member _.Convert(value, _, _, _) = box (WrittenFlow.Of(match value with | :? string as text -> text | _ -> ""))
        member _.ConvertBack(_, _, _, _) = raise (NotSupportedException())

/// Reflows one label/control pair using the space available to the row, in logical pixels.
type SettingRow() as this =
    inherit Grid()
    let mutable stacked = None
    // (1.1.6, 30 languages: the control's own width, from its style, and the one it has now.)
    let mutable own = nan
    let mutable given = nan
    do
        this.RowDefinitions <- RowDefinitions("Auto,Auto")
        this.MinHeight <- 44.

    override _.MeasureOverride(availableSize: Size) =
        // (1.1.6: and where a list's box and the longest word of its label have no room beside each other.)
        let tight =
            this.Children.Count = 2
            && (match this.Children[1] with
                | :? ComboBox as box when not (Double.IsNaN box.Width) -> Written.least this.Children[0] + (if Double.IsNaN own then box.Width else own) > availableSize.Width
                | _ -> false)
        let shouldStack = availableSize.Width < 330. || tight
        if stacked <> Some shouldStack then
            stacked <- Some shouldStack
            this.ColumnDefinitions <- ColumnDefinitions(if shouldStack then "*" else "*,Auto")
            // Side by side the pair shares one row as tall as the row itself: a
            // switch then sits in the middle of it like a taller box does (in two
            // rows sized to their content it sat at the top, eight pixels higher
            // than its neighbours).
            this.RowDefinitions <- RowDefinitions(if shouldStack then "Auto,Auto" else "*")
            this.Margin <- if shouldStack then Thickness(0., 4., 0., 8.) else Thickness(0.)
            for child in this.Children do
                if child.Classes.Contains("row-control") then
                    Grid.SetColumn(child, if shouldStack then 0 else 1)
                    Grid.SetRow(child, if shouldStack then 1 else 0)
                    child.Margin <- if shouldStack then Thickness(0., 6., 0., 0.) else Thickness(0.)
        // 1.1.6: the rows were made for English. A slider gives way to a label whose longest word would be broken beside it,
        // and a list's box grows for a choice it would cut - both as far as there is room; where all fits nothing changes.
        if this.Children.Count = 2 && Double.IsFinite availableSize.Width then
            let label, control = this.Children[0], this.Children[1]
            if Double.IsNaN own && not (Double.IsNaN control.Width) then own <- control.Width
            if not (Double.IsNaN own) then
                let room = if shouldStack then availableSize.Width else availableSize.Width - Written.least label
                let width =
                    match control with
                    | :? ComboBox as box -> max own (min room (Written.choices box))
                    | :? Grid -> min own (max 150. room)
                    | _ -> own
                if width <> given && (width <> own || not (Double.IsNaN given)) then
                    given <- width
                    if width = own then control.ClearValue(Layout.Layoutable.WidthProperty) else control.Width <- width
        base.MeasureOverride(availableSize)

/// A field's name and its number on one line. Where the name would leave the number no room - "Multiplicateur", with
/// Custom's number, its arrows and the list's own beside it - the short name (the second child) stands for it. (1.1.6: the
/// number was cut in twelve languages.)
type FieldRow() =
    inherit Panel()
    let needs (child: Control) =
        match child with
        | _ when not child.IsVisible -> 0.
        | :? NumericUpDown as n -> n.Margin.Left + n.Margin.Right + 94.      // "12.0" and the two arrows
        | :? ComboBox -> 80.
        | _ -> 0.

    override this.MeasureOverride(available: Size) =
        let name, brief, value = this.Children[0], this.Children[1], this.Children[2] :?> Panel
        name.Measure(Size(Double.PositiveInfinity, available.Height))
        brief.Measure(Size(Double.PositiveInfinity, available.Height))
        let need = value.Children |> Seq.map needs |> Seq.fold max 0.
        let whole = name.DesiredSize.Width + need <= available.Width
        name.Opacity <- (if whole then 1. else 0.)
        brief.Opacity <- (if whole then 0. else 1.)
        let first = if whole then name.DesiredSize.Width else brief.DesiredSize.Width
        value.Measure(Size(max 0. (available.Width - first), available.Height))
        Size((if Double.IsFinite available.Width then available.Width else first + value.DesiredSize.Width), max name.DesiredSize.Height value.DesiredSize.Height)

    override this.ArrangeOverride(final: Size) =
        let name, brief, value = this.Children[0], this.Children[1], this.Children[2]
        let first = if name.Opacity > 0.5 then name.DesiredSize.Width else brief.DesiredSize.Width
        name.Arrange(Rect(0., 0., name.DesiredSize.Width, final.Height))
        brief.Arrange(Rect(0., 0., brief.DesiredSize.Width, final.Height))
        value.Arrange(Rect(first, 0., max 0. (final.Width - first), final.Height))
        final
