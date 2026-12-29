namespace ARMO.Infrastructure

open Avalonia
open Avalonia.Media
open Avalonia.Styling
open Avalonia.Controls

/// 1.1.3: the app's own colour (Settings > Appearance) - the blue of its buttons, switches, sliders and titles
/// (AccentBrush and its hover / pressed, Fluent's SystemAccentColor) and the tint of what is picked (SelectionBrush),
/// from a short list made to sit with the app's look. 0 is the app's own blue, as it always was.
module AccentPalette =
    /// Name, colour, hover, pressed.
    let colors =
        [| "Blue", "#1E9BFA", "#40ABFC", "#1686D9"
           "Indigo", "#6366F1", "#7C7FF4", "#4F52DB"
           "Violet", "#8B5CF6", "#9D76F8", "#7442E0"
           "Pink", "#EC4899", "#F06AAE", "#D02F82"
           "Red", "#EF4444", "#F26464", "#D42F2F"
           "Orange", "#F97316", "#FA8B3D", "#DB600C"
           "Green", "#22C55E", "#3FD077", "#16A34A"
           "Teal", "#14B8A6", "#2DCBB9", "#0F9C8C"
           "Graphite", "#64748B", "#7A8AA0", "#4F5D72" |]

    let count = colors.Length
    let clamp index = if index < 0 || index >= count then 0 else index
    let color index = let _, c, _, _ = colors[clamp index] in Color.Parse c
    let name index = let n, _, _, _ = colors[clamp index] in n

    let private mix (a: Color) (b: Color) (share: float) =
        let m (x: byte) (y: byte) = byte (System.Math.Round(float x * (1.0 - share) + float y * share))
        Color.FromRgb(m a.R b.R, m a.G b.G, m a.B b.B)

    /// Puts the colour into the app's resources (every brush of it is a DynamicResource: it changes at once).
    let apply (app: Application) (index: int) =
        let index = clamp index
        let _, c, h, p = colors[index]
        let accent = Color.Parse c
        let res = app.Resources
        res["AccentBrush"] <- SolidColorBrush(accent)
        res["AccentHoverBrush"] <- SolidColorBrush(Color.Parse h)
        res["AccentPressedBrush"] <- SolidColorBrush(Color.Parse p)
        res["SystemAccentColor"] <- accent
        res["SystemAccentColorLight1"] <- Color.Parse h
        res["SystemAccentColorDark1"] <- Color.Parse p
        // What is picked, tinted with it (the app's own blue keeps the tints it had).
        let setTheme (variant: ThemeVariant) (value: Color) =
            match res.ThemeDictionaries.TryGetValue variant with
            | true, (:? ResourceDictionary as d) -> d["SelectionBrush"] <- SolidColorBrush(value)
            | _ -> ()
        if index = 0 then
            setTheme ThemeVariant.Default (Color.Parse "#DBEBFF")
            setTheme ThemeVariant.Dark (Color.Parse "#2A323C")
        else
            setTheme ThemeVariant.Default (mix Colors.White accent 0.16)
            setTheme ThemeVariant.Dark (mix (Color.Parse "#2A323C") accent 0.18)
