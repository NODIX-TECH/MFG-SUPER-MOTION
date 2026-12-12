using System;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Threading;
using MfgSuperMotion.Mods;

namespace HelloMod
{
    // The one public class that implements IMod: the app creates it and calls Load once, on the window's thread.
    public sealed class HelloMod : IMod
    {
        private IModHost host = null!;
        private TextBlock rates = null!;

        public void Load(IModHost host)
        {
            this.host = host;

            // A page of the mod's own: a button under "More" in the sidebar.
            host.AddPage(new ModPage
            {
                Id = "hello",
                Title = "Hello",
                Icon = "M 12,2 A 10,10 0 1 1 11.99,2 Z M 8,10 L 10,10 L 10,12 L 8,12 Z M 14,10 L 16,10 L 16,12 L 14,12 Z M 7,15 L 17,15 L 17,16 L 7,16 Z",
                Content = MakePage
            });

            // A card at the end of the app's Settings page.
            host.AddToPage(Pages.Settings, new TextBlock
            {
                Text = "Hello Mod is installed.",
                TextWrapping = TextWrapping.Wrap,
                Margin = new Avalonia.Thickness(0, 8, 0, 0)
            });

            // Every line the engine writes - "@fps <real> <shown>" while it runs. Off the window's thread: post.
            host.EngineLine += (_, line) =>
            {
                if (!line.StartsWith("@fps ")) return;
                var parts = line.Split(' ');
                if (parts.Length < 3) return;
                Dispatcher.UIThread.Post(() =>
                {
                    if (rates != null) rates.Text = $"Game {parts[1]} FPS  ->  shown {parts[2]} FPS";
                });
            };

            host.Log("loaded");
        }

        private Control MakePage()
        {
            var panel = new StackPanel { Spacing = 12 };
            panel.Children.Add(new TextBlock { Text = "Hello from a mod", FontSize = 22, FontWeight = FontWeight.SemiBold });
            rates = new TextBlock { Text = "Start motion to see the frame rates here.", FontSize = 15 };
            panel.Children.Add(rates);

            var flow = new TextBlock { Text = "Flow of this profile: " + host.GetOption("Flow") + "%" };
            panel.Children.Add(flow);

            var buttons = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 12 };
            var toggle = new Button { Content = "Start / stop motion" };
            toggle.Click += (_, _) => host.ToggleMotion();
            var about = new Button { Content = "About" };
            about.Click += (_, _) => host.ShowMessage("Hello Mod", "An example mod for MFG SUPER MOTION " + host.AppVersion + ".");
            buttons.Children.Add(toggle);
            buttons.Children.Add(about);
            panel.Children.Add(buttons);
            return panel;
        }
    }
}
