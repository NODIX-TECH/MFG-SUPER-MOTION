// The mod kit of MFG SUPER MOTION (round 72). A mod is a .NET 8 class library with one public class that implements
// IMod; the app makes one of it at start and calls Load with the host - everything the mod may use. See ModKit\README.md.
using System;
using System.Collections.Generic;
using Avalonia.Controls;

namespace MfgSuperMotion.Mods
{
    /// <summary>A mod. The app creates the one public class that implements this (it needs a constructor without
    /// arguments) and calls <see cref="Load"/> once, on the window's thread, after the main window is up.</summary>
    public interface IMod
    {
        /// <summary>Set the mod up: add pages and controls, listen to the engine, change the look. Keep the host.</summary>
        void Load(IModHost host);
    }

    /// <summary>The pages of the app a mod can add to with <see cref="IModHost.AddToPage"/>.</summary>
    public static class Pages
    {
        /// <summary>Super Motion - frame generation and its options (the first page).</summary>
        public const string Display = "display";
        /// <summary>Super Video.</summary>
        public const string Video = "video";
        /// <summary>App Mods - the page that lists the mods.</summary>
        public const string Mods = "mods";
        /// <summary>Support the app.</summary>
        public const string Support = "support";
        /// <summary>Settings.</summary>
        public const string Settings = "settings";
        /// <summary>Help.</summary>
        public const string Help = "help";
    }

    /// <summary>A page of the mod's own: a button in the sidebar (under "More") and what it shows.</summary>
    public sealed class ModPage
    {
        /// <summary>The page's name for <see cref="IModHost.ShowPage"/> and <see cref="IModHost.AddToPage"/> - the mod's id
        /// is put before it ("&lt;mod id&gt;/&lt;Id&gt;"), so two mods never take the same one.</summary>
        public string Id { get; set; } = "page";
        /// <summary>The sidebar button's text.</summary>
        public string Title { get; set; } = "Mod page";
        /// <summary>The sidebar button's icon: path data in a 24 x 24 box, as Avalonia's Path.Data takes it (empty: a plain square).</summary>
        public string Icon { get; set; } = "";
        /// <summary>Makes what the page shows. Called once, the first time the page is opened.</summary>
        public Func<Control> Content { get; set; } = () => new TextBlock { Text = "" };
    }

    /// <summary>The app, as a mod sees it. Everything is called on the window's thread unless it says otherwise.</summary>
    public interface IModHost
    {
        /// <summary>The mod's id (mod.json "id").</summary>
        string ModId { get; }
        /// <summary>The app's version, "1.1.1".</summary>
        string AppVersion { get; }
        /// <summary>The app's language: its code ("en", "ar", "fr" ...).</summary>
        string Language { get; }
        /// <summary>The app's language is written right to left (Arabic, Persian, Hebrew, Urdu).</summary>
        bool RightToLeft { get; }
        /// <summary>The app's language was changed (the new code).</summary>
        event EventHandler<string>? LanguageChanged;

        /// <summary>The app's main window - its whole look and every control in it (Avalonia).</summary>
        Window MainWindow { get; }
        /// <summary>The app's own view model (MainViewModel) - every property and command the window binds to.</summary>
        object ViewModel { get; }

        /// <summary>Add a page of the mod's own (a button in the sidebar under "More").</summary>
        void AddPage(ModPage page);
        /// <summary>Add a control at the end of one of the app's pages (<see cref="Pages"/>) or of a mod page ("&lt;mod id&gt;/&lt;page id&gt;").
        /// Controls are kept in the order of <paramref name="order"/>, then in the order they came.</summary>
        void AddToPage(string page, Control control, int order = 1000);
        /// <summary>Open a page (<see cref="Pages"/> or a mod page).</summary>
        void ShowPage(string page);
        /// <summary>The page shown just now.</summary>
        string CurrentPage { get; }
        /// <summary>Another page was opened (its name).</summary>
        event EventHandler<string>? PageChanged;

        /// <summary>The names of the options of the profile in use (as preferences.json has them: "Generator", "Mode", "Flow" ...).</summary>
        IReadOnlyList<string> OptionNames { get; }
        /// <summary>An option of the profile in use, as text ("2", "True", "35"); null for a name that is not one.</summary>
        string? GetOption(string name);
        /// <summary>Change an option of the profile in use (saved, shown, and sent to the engine when it runs, as a change by hand
        /// would be). False when the name is not an option or the value does not fit it.</summary>
        bool SetOption(string name, string value);

        /// <summary>Frame generation (the engine) is running.</summary>
        bool IsMotionRunning { get; }
        /// <summary>Start frame generation as START MOTION does (the user then picks the game), or stop it.</summary>
        void ToggleMotion();
        /// <summary>Tell the running engine one of its options now ("key=value", as its start file has them - Engine\README.md).
        /// Nothing happens when it is not running.</summary>
        void SendToEngine(string key, string value);
        /// <summary>A line the engine gets in its start file each time it starts, after the app's own (the same key: the mod's wins).</summary>
        void SetEngineStartOption(string key, string value);
        /// <summary>Every line the engine writes ("@fps 60 240", "@state running" ...). Raised off the window's thread.</summary>
        event EventHandler<string>? EngineLine;

        /// <summary>A file of the mod (beside mod.json, or in its zip), by its path inside the mod ("images/logo.png"); null when not there.</summary>
        byte[]? ReadFile(string path);
        /// <summary>A folder the mod may keep its own files in (made for it).</summary>
        string DataFolder { get; }
        /// <summary>A line in the mods' log (%LOCALAPPDATA%\MFG SUPER MOTION\Mods\mods.log).</summary>
        void Log(string text);
        /// <summary>A small window with a title, a text and OK, as the app's own "?" has.</summary>
        void ShowMessage(string title, string text);
        /// <summary>Open a web address in the user's browser.</summary>
        void OpenUrl(string url);
    }
}
