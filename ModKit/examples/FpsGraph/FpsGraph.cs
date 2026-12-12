// FPS Graph - an example mod for MFG SUPER MOTION (ModKit\README.md).
// A live graph of the game's FPS and the FPS shown, read from the engine's "@fps <game> <shown>" lines, one reading a
// second while START MOTION runs; how steady the shown rate is, and the drops. A page of its own (under More) and a
// small card at the end of Super Motion. English or Arabic, as the app is.
// (FPSGRAPH_DEMO=1 in the environment feeds it made-up readings - to look at it without a game.)
using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Threading;
using MfgSuperMotion.Mods;

namespace FpsGraph
{
    public sealed class FpsGraphMod : IMod
    {
        private const int Seconds = 120;
        private IModHost host = null!;
        private readonly object gate = new();
        private int lastGame = -1, lastShown = -1;           // the engine's last word (off the window's thread)
        private readonly List<(double game, double shown)> samples = new();
        private readonly List<FpsChart> charts = new();
        private readonly List<Action> refreshers = new();
        private bool arabic;
        private readonly Random demo = new(7);
        private bool demoOn;

        public void Load(IModHost host)
        {
            this.host = host;
            arabic = host.Language == "ar";
            demoOn = Environment.GetEnvironmentVariable("FPSGRAPH_DEMO") == "1";
            host.LanguageChanged += (_, code) => { arabic = code == "ar"; Refresh(); };

            host.EngineLine += (_, line) =>
            {
                if (!line.StartsWith("@fps ", StringComparison.Ordinal)) return;
                var parts = line.Split(' ', StringSplitOptions.RemoveEmptyEntries);
                if (parts.Length < 3) return;
                if (int.TryParse(parts[1], NumberStyles.Integer, CultureInfo.InvariantCulture, out var g) &&
                    int.TryParse(parts[2], NumberStyles.Integer, CultureInfo.InvariantCulture, out var s))
                    lock (gate) { lastGame = g; lastShown = s; }
            };

            host.AddPage(new ModPage
            {
                Id = "graph",
                Title = "FPS Graph",
                // A small rising line in a frame.
                Icon = "M 3,3 L 5,3 L 5,19 L 21,19 L 21,21 L 3,21 Z M 7,15 L 11,10 L 14,13 L 20,6 L 21.4,7.4 L 14,15.8 L 11,12.8 L 8.5,16.2 Z",
                Content = MakePage
            });
            host.AddToPage(Pages.Display, MakeCard(), 500);

            // One reading a second: the engine says "@fps" only when the numbers change, so the last word stands.
            var timer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
            timer.Tick += (_, _) => Tick();
            timer.Start();
            host.Log("FPS Graph loaded" + (demoOn ? " (demo readings)" : ""));
        }

        private void Tick()
        {
            double game, shown;
            if (demoOn)
            {
                var t = samples.Count;
                game = 58 + 3 * Math.Sin(t / 9.0) + demo.NextDouble() * 2 - (t % 37 == 0 ? 14 : 0);
                shown = game * 4 - demo.NextDouble() * 6;
            }
            else
            {
                if (!host.IsMotionRunning) { lock (gate) { lastGame = lastShown = -1; } return; }
                lock (gate) { game = lastGame; shown = lastShown; }
                if (game < 0 || shown < 0) return;
            }
            samples.Add((game, shown));
            if (samples.Count > Seconds) samples.RemoveAt(0);
            Refresh();
        }

        private void Refresh()
        {
            foreach (var chart in charts) chart.SetSamples(samples);
            foreach (var r in refreshers) r();
        }

        // ---- what is worked out from the readings
        private record Stats(double GameNow, double GameAvg, double GameMin, double ShownNow, double ShownAvg, double ShownMin,
                             double Steadiness, int Drops, double Multiplier);

        private Stats? Compute()
        {
            if (samples.Count == 0) return null;
            var game = samples.Select(s => s.game).ToArray();
            var shown = samples.Select(s => s.shown).ToArray();
            // Steadiness: how little the shown rate wanders over the last 30 readings (100 - its spread in percent of its mean).
            var recent = shown.Skip(Math.Max(0, shown.Length - 30)).ToArray();
            var mean = recent.Average();
            var spread = mean > 0 ? Math.Sqrt(recent.Select(v => (v - mean) * (v - mean)).Average()) / mean : 0;
            var steadiness = Math.Clamp(100 - spread * 100 * 4, 0, 100);
            // A drop: a reading of the shown rate 15% or more under the middle of the ten before it.
            var drops = 0;
            for (var i = 10; i < shown.Length; i++)
            {
                var before = shown.Skip(i - 10).Take(10).OrderBy(v => v).ToArray();
                var middle = (before[4] + before[5]) / 2;
                if (middle > 0 && shown[i] < 0.85 * middle) drops++;
            }
            var multiplier = game[^1] > 0 ? shown[^1] / game[^1] : 0;
            return new Stats(game[^1], game.Average(), game.Min(), shown[^1], shown.Average(), shown.Min(), steadiness, drops, multiplier);
        }

        private string T(string en, string ar) => arabic ? ar : en;

        // ---- the page
        private Control MakePage()
        {
            var panel = new StackPanel { Spacing = 14 };
            var title = new TextBlock { FontSize = 22, FontWeight = FontWeight.SemiBold };
            var note = new TextBlock { FontSize = 12, TextWrapping = TextWrapping.Wrap, Classes = { "muted" } };
            panel.Children.Add(title);
            panel.Children.Add(Legend(out var gameLabel, out var shownLabel));
            var chart = new FpsChart(host.MainWindow) { Height = 260 };
            charts.Add(chart);
            chart.SetSamples(samples);
            panel.Children.Add(chart);

            var grid = new Grid { ColumnDefinitions = new ColumnDefinitions("*,*,*"), RowDefinitions = new RowDefinitions("Auto,Auto") };
            var tiles = new List<(TextBlock head, TextBlock value)>();
            for (var i = 0; i < 6; i++)
            {
                var tile = new Border { CornerRadius = new CornerRadius(10), Padding = new Thickness(12, 10), Margin = new Thickness(0, 0, i % 3 < 2 ? 10 : 0, 10) };
                tile.Bind(Border.BackgroundProperty, host.MainWindow.GetResourceObservable("SelectionBrush"));
                var head = new TextBlock { FontSize = 12, Classes = { "muted" } };
                var value = new TextBlock { FontSize = 20, FontWeight = FontWeight.SemiBold };
                tile.Child = new StackPanel { Spacing = 2, Children = { head, value } };
                Grid.SetColumn(tile, i % 3);
                Grid.SetRow(tile, i / 3);
                grid.Children.Add(tile);
                tiles.Add((head, value));
            }
            panel.Children.Add(grid);
            panel.Children.Add(note);

            void Update()
            {
                title.Text = T("FPS Graph", "رسم الفريمات");
                gameLabel.Text = T("Game FPS", "فريمات اللعبة");
                shownLabel.Text = T("Shown FPS", "الفريمات المعروضة");
                note.Text = T("One reading a second while START MOTION runs; the last two minutes. Steadiness: how little the shown FPS wanders over the last 30 seconds. A drop: a second 15% or more under the ten before it.",
                              "قراءة كل ثانية أثناء تشغيل START MOTION، لآخر دقيقتين. الثبات: قلة تذبذب الفريمات المعروضة في آخر 30 ثانية. الهبوط: ثانية أقل بـ15% أو أكثر من العشر التي قبلها.");
                var s = Compute();
                string F(double v) => v.ToString("0", CultureInfo.InvariantCulture);
                var heads = new[] { T("Game FPS now", "فريمات اللعبة الآن"), T("Game FPS average · lowest", "متوسط · أدنى فريمات اللعبة"), T("Multiplier now", "المضاعف الآن"),
                                    T("Shown FPS now", "المعروضة الآن"), T("Shown FPS average · lowest", "متوسط · أدنى المعروضة"), T("Steadiness · drops", "الثبات · الهبوط") };
                var values = s is null
                    ? new[] { "-", "-", "-", "-", "-", "-" }
                    : new[] { F(s.GameNow), F(s.GameAvg) + " · " + F(s.GameMin), "x" + s.Multiplier.ToString("0.0", CultureInfo.InvariantCulture),
                              F(s.ShownNow), F(s.ShownAvg) + " · " + F(s.ShownMin), F(s.Steadiness) + "% · " + s.Drops };
                for (var i = 0; i < 6; i++) { tiles[i].head.Text = heads[i]; tiles[i].value.Text = values[i]; }
            }
            refreshers.Add(Update);
            Update();
            return panel;
        }

        // ---- the small card on Super Motion
        private Control MakeCard()
        {
            var card = new Border { Classes = { "card" } };
            var panel = new StackPanel { Spacing = 8 };
            var head = new Grid { ColumnDefinitions = new ColumnDefinitions("*,Auto") };
            var title = new TextBlock { FontSize = 16, FontWeight = FontWeight.SemiBold, VerticalAlignment = VerticalAlignment.Center };
            var line = new TextBlock { FontSize = 13, VerticalAlignment = VerticalAlignment.Center, Classes = { "muted" } };
            Grid.SetColumn(line, 1);
            head.Children.Add(title);
            head.Children.Add(line);
            panel.Children.Add(head);
            var chart = new FpsChart(host.MainWindow) { Height = 90, Compact = true };
            charts.Add(chart);
            chart.SetSamples(samples);
            panel.Children.Add(chart);
            card.Child = panel;
            void Update()
            {
                title.Text = T("FPS Graph", "رسم الفريمات");
                var s = Compute();
                line.Text = s is null
                    ? T("Start motion to see it", "شغّل الحركة لتراه")
                    : string.Format(CultureInfo.InvariantCulture, T("{0:0} → {1:0} FPS · steady {2:0}%", "{0:0} ← {1:0} فريم · ثبات {2:0}%"), s.GameNow, s.ShownNow, s.Steadiness);
            }
            refreshers.Add(Update);
            Update();
            return card;
        }

        private Control Legend(out TextBlock gameLabel, out TextBlock shownLabel)
        {
            var row = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 18 };
            Control Dot(string brush)
            {
                var b = new Border { Width = 14, Height = 4, CornerRadius = new CornerRadius(2), VerticalAlignment = VerticalAlignment.Center };
                b.Bind(Border.BackgroundProperty, host.MainWindow.GetResourceObservable(brush));
                return b;
            }
            gameLabel = new TextBlock { FontSize = 13 };
            shownLabel = new TextBlock { FontSize = 13 };
            row.Children.Add(new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6, Children = { Dot("AccentBrush"), gameLabel } });
            row.Children.Add(new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6, Children = { Dot("RunningBrush"), shownLabel } });
            return row;
        }
    }

    /// <summary>The graph itself: the two rates over the last readings, the scale on the left, a line every so many FPS.</summary>
    public sealed class FpsChart : Control
    {
        private readonly Window window;
        private (double game, double shown)[] data = Array.Empty<(double, double)>();
        public bool Compact { get; set; }

        public FpsChart(Window window)
        {
            this.window = window;
            window.ActualThemeVariantChanged += (_, _) => InvalidateVisual();
        }

        public void SetSamples(IReadOnlyList<(double game, double shown)> samples)
        {
            data = samples.ToArray();
            InvalidateVisual();
        }

        private IBrush Brush(string key, IBrush fallback) =>
            window.TryFindResource(key, window.ActualThemeVariant, out var v) && v is IBrush b ? b : fallback;

        public override void Render(DrawingContext context)
        {
            var w = Bounds.Width; var h = Bounds.Height;
            if (w < 20 || h < 20) return;
            var text = Brush("TextBrush", Brushes.White);
            var muted = Brush("MutedBrush", Brushes.Gray);
            var line = Brush("LineBrush", Brushes.DimGray);
            var accent = Brush("AccentBrush", Brushes.DodgerBlue);
            var running = Brush("RunningBrush", Brushes.LimeGreen);
            var left = Compact ? 0.0 : 42.0;
            var top = 6.0; var bottom = h - (Compact ? 4.0 : 20.0);
            var plotW = w - left - 6; var plotH = bottom - top;
            var max = data.Length == 0 ? 60 : Math.Max(30, data.Max(d => Math.Max(d.game, d.shown)) * 1.12);
            var step = NiceStep(max / 4);
            max = Math.Ceiling(max / step) * step;
            var gridPen = new Pen(line, 1, dashStyle: new DashStyle(new double[] { 3, 4 }, 0));
            for (var v = 0.0; v <= max + 0.01; v += step)
            {
                var y = bottom - v / max * plotH;
                context.DrawLine(gridPen, new Point(left, y), new Point(left + plotW, y));
                if (!Compact)
                {
                    var label = new FormattedText(v.ToString("0", CultureInfo.InvariantCulture), CultureInfo.InvariantCulture, FlowDirection.LeftToRight, Typeface.Default, 11, muted);
                    context.DrawText(label, new Point(left - 8 - label.Width, y - label.Height / 2));
                }
            }
            if (!Compact)
            {
                var span = new FormattedText("-120 s", CultureInfo.InvariantCulture, FlowDirection.LeftToRight, Typeface.Default, 11, muted);
                context.DrawText(span, new Point(left, bottom + 4));
                var now = new FormattedText("0 s", CultureInfo.InvariantCulture, FlowDirection.LeftToRight, Typeface.Default, 11, muted);
                context.DrawText(now, new Point(left + plotW - now.Width, bottom + 4));
            }
            if (data.Length < 2)
            {
                var wait = new FormattedText("…", CultureInfo.InvariantCulture, FlowDirection.LeftToRight, Typeface.Default, 18, text);
                context.DrawText(wait, new Point(left + plotW / 2 - wait.Width / 2, top + plotH / 2 - wait.Height / 2));
                return;
            }
            // The newest reading at the right edge, 120 readings across.
            void Draw(Func<(double game, double shown), double> pick, IBrush brush, double thickness)
            {
                var geometry = new StreamGeometry();
                using (var g = geometry.Open())
                {
                    for (var i = 0; i < data.Length; i++)
                    {
                        var x = left + plotW - (data.Length - 1 - i) * plotW / 119.0;
                        var y = bottom - Math.Clamp(pick(data[i]) / max, 0, 1) * plotH;
                        if (i == 0) g.BeginFigure(new Point(x, y), false); else g.LineTo(new Point(x, y));
                    }
                    g.EndFigure(false);
                }
                context.DrawGeometry(null, new Pen(brush, thickness, lineJoin: PenLineJoin.Round), geometry);
            }
            Draw(d => d.game, accent, Compact ? 1.5 : 2);
            Draw(d => d.shown, running, Compact ? 1.5 : 2);
        }

        private static double NiceStep(double rough)
        {
            if (rough <= 0) return 10;
            var p = Math.Pow(10, Math.Floor(Math.Log10(rough)));
            var f = rough / p;
            return (f < 1.5 ? 1 : f < 3.5 ? 2 : f < 7.5 ? 5 : 10) * p;
        }
    }
}
