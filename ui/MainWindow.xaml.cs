using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Threading;
using Microsoft.Win32;
using Button = System.Windows.Controls.Button;
using CheckBox = System.Windows.Controls.CheckBox;
using ComboBox = System.Windows.Controls.ComboBox;
using ListBox = System.Windows.Controls.ListBox;
using TextBox = System.Windows.Controls.TextBox;
using ProgressBar = System.Windows.Controls.ProgressBar;
using MessageBox = System.Windows.MessageBox;
using Orientation = System.Windows.Controls.Orientation;
using Brushes = System.Windows.Media.Brushes;
using Brush = System.Windows.Media.Brush;
using KeyEventArgs = System.Windows.Input.KeyEventArgs;
using OpenFileDialog = Microsoft.Win32.OpenFileDialog;
using SaveFileDialog = Microsoft.Win32.SaveFileDialog;
using Forms = System.Windows.Forms;

namespace AudioMasterPro
{
    public partial class MainWindow : Window
    {
        private const string RunKey = @"Software\Microsoft\Windows\CurrentVersion\Run";
        private static readonly CultureInfo Inv = CultureInfo.InvariantCulture;

        private readonly Config config;
        private readonly History history = new();
        private readonly List<Preset> presets = new();
        private readonly List<Action> syncs = new();      // refresh controls from the model
        private readonly EqGraph graph = new();
        private readonly SpectrumEngine spectrum = new();
        private readonly Spectrogram spectrogram = new();
        private readonly PhaseScope phase = new() { Width = 260, Height = 260 };
        private readonly StackPanel bandRows = new();
        private readonly Dictionary<string, UIElement> pages = new();
        private readonly Dictionary<string, (ProgressBar bar, TextBlock text)> meterViews = new();
        private readonly DispatcherTimer commitTimer = new() { Interval = TimeSpan.FromMilliseconds(600) };
        private readonly DispatcherTimer applyTimer = new() { Interval = TimeSpan.FromMilliseconds(40) };
        private readonly DispatcherTimer frameTimer = new() { Interval = TimeSpan.FromMilliseconds(33) };
        private sealed record Target(string Id, string Label);
        private const string Auto = "auto", Common = "common";
        private Profile active;                 // the profile being edited
        private string activeId, defaultId;     // null = common profile / unknown device
        private string pinned = Auto, deviceSignature;
        private List<AudioDevice> devices = new();
        private Forms.NotifyIcon tray;
        private ListBox presetList, deviceList;
        private TextBox search;
        private TextBlock diagnostics;
        private Params abOther;
        private bool abIsB, syncing, exiting;
        private uint lastBlocks;
        private int idleFrames = 100, frame, applyResult;
        private string bandSignature, currentPage;

        private Params P => active.Current;
        private string MeterId => activeId ?? defaultId;

        public MainWindow()
        {
            InitializeComponent();
            if (Native.ampParamsSize() != Marshal.SizeOf<Params>() || Native.ampMetersSize() != Marshal.SizeOf<Meters>())
                throw new InvalidOperationException("Версия AudioMasterDsp.dll не соответствует интерфейсу.");
            config = Store.Load();
            active = CommonProfile();
            ReloadPresets();

            graph.Source = () => P;
            graph.Changed += Touch;
            graph.SelectionChanged += () => RefreshControls();

            BuildPages();
            BuildTopBar();
            commitTimer.Tick += (s, e) => { if (Mouse.LeftButton != MouseButtonState.Pressed) Commit(); };
            applyTimer.Tick += (s, e) => Apply();
            frameTimer.Tick += (s, e) => Frame();
            history.Commit(P);
            devices = Devices.List();
            ApplyAll();
            UpdateDevice();
            ShowPage("Эквалайзер");
            RefreshControls();
            frameTimer.Start();
            BuildTray();
            PreviewKeyDown += Shortcuts;
            if (Environment.GetCommandLineArgs().Contains("--tray")) { WindowState = WindowState.Minimized; Loaded += (s, e) => Hide(); }
        }

        // ------------------------------------------------------------ model changes

        private Profile CommonProfile() => new() { Current = config.Current, PresetName = config.PresetName };

        // Writes the edited profile back into the configuration. A device gets its own profile on its first change.
        private void Persist()
        {
            if (activeId == null) { config.Current = active.Current; config.PresetName = active.PresetName; }
            else config.Devices[activeId] = active;
        }

        // Stores the edited profile and pushes it to the engine.
        private void Apply()
        {
            applyTimer.Stop();
            if (activeId != null)
            {
                if (config.Devices.ContainsKey(activeId)) applyResult = Native.ampApply(P, activeId);
                return;
            }
            applyResult = Native.ampApply(P, null);
            // Running streams of devices without their own profile follow the common one live.
            foreach (var d in devices.Where(d => d.Installed))
                if (!config.Devices.ContainsKey(DeviceKey(d.Id))) Native.ampPush(P, DeviceKey(d.Id));
        }

        private void ApplyAll()
        {
            applyResult = Native.ampApply(config.Current, null);
            foreach (var d in config.Devices) Native.ampApply(d.Value.Current, d.Key);
            foreach (var d in devices.Where(d => d.Installed))
                if (!config.Devices.ContainsKey(DeviceKey(d.Id))) Native.ampPush(config.Current, DeviceKey(d.Id));
        }

        private static string DeviceKey(string id) => id.ToLowerInvariant();

        private void SwitchProfile(bool force = false)
        {
            var id = pinned == Auto ? defaultId : pinned == Common ? null : pinned;
            if (id == activeId && !force) return;
            if (applyTimer.IsEnabled) Apply();
            if (commitTimer.IsEnabled) Commit();
            activeId = id;
            if (id == null) active = CommonProfile();
            else if (!config.Devices.TryGetValue(id, out active))
                active = new Profile { Current = Store.Clone(config.Current), PresetName = config.PresetName };
            history.Clear();
            history.Commit(P);
            abOther = null;
            abIsB = false;
            AbButton.Content = "A / B: A";
            graph.Selected = -1;
            graph.Spectrum = null;
            graph.SampleRate = 48000;
            bandSignature = null;
            idleFrames = 100;
            RefreshControls();
        }

        private void ForgetProfile()
        {
            if (activeId == null || !config.Devices.ContainsKey(activeId)) { MessageBox.Show("У этого устройства нет собственного профиля."); return; }
            if (MessageBox.Show("Удалить профиль устройства и вернуть общий?", "AudioMaster Pro", MessageBoxButton.OKCancel) != MessageBoxResult.OK) return;
            applyTimer.Stop();
            commitTimer.Stop();
            config.Devices.Remove(activeId);
            Native.ampForget(activeId);
            Native.ampPush(config.Current, activeId);
            Store.Save(config);
            SwitchProfile(true);
            UpdateDevice();
        }

        private void Touch()
        {
            if (syncing) return;
            Persist();
            if (!applyTimer.IsEnabled) applyTimer.Start();
            commitTimer.Stop();
            commitTimer.Start();
            RefreshControls();
        }

        private void Commit()
        {
            commitTimer.Stop();
            history.Commit(P);
            Store.Save(config);
        }

        private void Replace(Params next, bool record = true)
        {
            if (next == null) return;
            next.Bypass = config.Current.Bypass; // bypass is global
            active.Current = next;
            Persist();
            graph.Selected = -1;
            bandSignature = null;
            Apply();
            RefreshControls();
            if (record) Commit(); else Store.Save(config);
        }

        private void Undo() { if (commitTimer.IsEnabled) Commit(); Replace(history.Undo(), false); }
        private void Redo() { if (commitTimer.IsEnabled) Commit(); Replace(history.Redo(), false); }
        // One switch disables the processing on every device, whatever profile is on screen.
        private void ToggleBypass()
        {
            int value = P.Bypass == 0 ? 1 : 0;
            P.Bypass = value;
            config.Current.Bypass = value;
            foreach (var d in config.Devices.Values) d.Current.Bypass = value;
            ApplyAll();
            Store.Save(config);
            RefreshControls();
        }

        private void RefreshControls()
        {
            syncing = true;
            try
            {
                var signature = string.Join(",", Enumerable.Range(0, Params.MaxBands).Where(i => Used(P.Bands[i])));
                if (signature != bandSignature) { bandSignature = signature; BuildBandRows(); }
                foreach (var sync in syncs.ToArray()) sync();
                foreach (var sync in rowSyncs) sync();
                graph.InvalidateVisual();
            }
            finally { syncing = false; }
        }

        // ------------------------------------------------------------ control factories

        private static Brush Res(string key) => (Brush)System.Windows.Application.Current.Resources[key];
        private static TextBlock Text(string text, double width = double.NaN) => new() { Text = text, Width = width, Margin = new Thickness(3) };
        private static TextBlock Note(string text, double width) =>
            new() { Text = text, Width = width, TextWrapping = TextWrapping.Wrap, Foreground = Res("Muted"), LineHeight = 18, Margin = new Thickness(3, 8, 3, 3), HorizontalAlignment = System.Windows.HorizontalAlignment.Left };

        private static Button Btn(string text, Action click)
        {
            var b = new Button { Content = text };
            b.Click += (s, e) => click();
            return b;
        }

        private static StackPanel Row(params UIElement[] items)
        {
            var p = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 3, 0, 3) };
            foreach (var i in items) p.Children.Add(i);
            return p;
        }

        private static Border Card(string title, params UIElement[] items)
        {
            var stack = new StackPanel();
            stack.Children.Add(new TextBlock { Text = title, FontSize = 14, FontWeight = FontWeights.SemiBold, Margin = new Thickness(3, 0, 0, 12) });
            foreach (var i in items) stack.Children.Add(i);
            return Panel(stack, new Thickness(16), new Thickness(0, 0, 12, 12));
        }

        private static Border Panel(UIElement child, Thickness padding, Thickness margin) =>
            new() { Background = Res("Panel"), BorderBrush = Res("Line"), BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(12), Padding = padding, Margin = margin, Child = child };

        private static ScrollViewer Scroll(params UIElement[] cards)
        {
            var wrap = new WrapPanel();
            foreach (var c in cards) wrap.Children.Add(c);
            return new ScrollViewer { Content = wrap, VerticalScrollBarVisibility = ScrollBarVisibility.Auto };
        }

        private TextBox Number(List<Action> list, Func<double> get, Action<double> set, double min, double max, double width = 70)
        {
            var box = new TextBox { Width = width, Margin = new Thickness(3) };
            void Accept()
            {
                if (double.TryParse(box.Text.Replace(',', '.'), NumberStyles.Float, Inv, out var v) && double.IsFinite(v))
                {
                    v = Math.Clamp(v, min, max);
                    if (v != get()) { set(v); Touch(); return; }
                }
                box.Text = get().ToString("0.###", Inv);
            }
            box.LostKeyboardFocus += (s, e) => Accept();
            box.KeyDown += (s, e) => { if (e.Key == Key.Enter) { Accept(); box.Text = get().ToString("0.###", Inv); } };
            list.Add(() => { if (!box.IsKeyboardFocused) box.Text = get().ToString("0.###", Inv); });
            return box;
        }

        private UIElement Param(string label, Func<double> get, Action<double> set, double min, double max)
        {
            var slider = new Slider { Minimum = min, Maximum = max, Width = 170, Margin = new Thickness(4, 0, 8, 0), VerticalAlignment = VerticalAlignment.Center };
            slider.ValueChanged += (s, e) => { if (!syncing) { set(Math.Round(e.NewValue, 2)); Touch(); } };
            syncs.Add(() => slider.Value = get());
            return Row(Text(label, 150), slider, Number(syncs, get, set, min, max, 64));
        }

        private CheckBox Toggle(List<Action> list, string label, Func<int> get, Action<int> set)
        {
            var c = new CheckBox { Content = label, Margin = new Thickness(3, 5, 3, 5) };
            c.Click += (s, e) => { set(c.IsChecked == true ? 1 : 0); Touch(); };
            list.Add(() => c.IsChecked = get() != 0);
            return c;
        }

        private UIElement Meter(string key, string label)
        {
            bool level = key is "inL" or "inR" or "outL" or "outR" or "rmsL" or "rmsR" or "tp" || key.StartsWith("lufs");
            var bar = new ProgressBar { Width = 220, Height = 8, Minimum = 0, Maximum = 1, Foreground = Res(level ? "Level" : "Accent"), Background = Res("Control"), BorderThickness = new Thickness(0) };
            var text = new TextBlock { Width = 90, TextAlignment = TextAlignment.Right };
            meterViews[key] = (bar, text);
            return Row(Text(label, 120), bar, text);
        }

        // ------------------------------------------------------------ layout

        private void BuildTopBar()
        {
            PresetBox.SelectionChanged += (s, e) => { if (!syncing && PresetBox.SelectedItem is Preset p) ApplyPreset(p); };
            syncs.Add(() => PresetBox.SelectedItem = presets.FirstOrDefault(p => p.Name == active.PresetName));
            DeviceBox.SelectionChanged += (s, e) =>
            {
                if (syncing || DeviceBox.SelectedItem is not Target t) return;
                pinned = t.Id;
                SwitchProfile();
                UpdateDevice();
            };
            UndoButton.Click += (s, e) => Undo();
            RedoButton.Click += (s, e) => Redo();
            AbButton.Click += (s, e) =>
            {
                var next = abOther ?? Store.Clone(P);
                abOther = Store.Clone(P);
                abIsB = !abIsB;
                AbButton.Content = abIsB ? "A / B: B" : "A / B: A";
                Replace(next);
            };
            BypassButton.Click += (s, e) => ToggleBypass();
            syncs.Add(() =>
            {
                bool on = P.Bypass != 0;
                BypassButton.Background = Res(on ? "Warn" : "Control");
                BypassButton.Foreground = on ? Brushes.Black : Res("Text");
                BypassButton.Content = on ? "Bypass: вкл" : "Bypass";
            });
            MasterSlider.ValueChanged += (s, e) => { if (!syncing) { P.MasterDb = Math.Round(e.NewValue, 1); Touch(); } };
            syncs.Add(() => { MasterSlider.Value = P.MasterDb; MasterText.Text = $"{P.MasterDb:0.0} дБ"; });
        }

        private void BuildPages()
        {
            pages["Эквалайзер"] = BuildEqualizer();
            pages["Динамика"] = Scroll(
                Card("Компрессор",
                    Toggle(syncs, "Включён", () => P.CompOn, v => P.CompOn = v),
                    Param("Порог, дБ", () => P.CompThresholdDb, v => P.CompThresholdDb = v, -80, 0),
                    Param("Ratio", () => P.CompRatio, v => P.CompRatio = v, 1, 20),
                    Param("Attack, мс", () => P.CompAttackMs, v => P.CompAttackMs = v, 0.1, 200),
                    Param("Release, мс", () => P.CompReleaseMs, v => P.CompReleaseMs = v, 5, 1000),
                    Param("Knee, дБ", () => P.CompKneeDb, v => P.CompKneeDb = v, 0, 24),
                    Param("Makeup, дБ", () => P.CompMakeupDb, v => P.CompMakeupDb = v, -12, 24),
                    Toggle(syncs, "Auto Gain", () => P.CompAutoMakeup, v => P.CompAutoMakeup = v),
                    Meter("comp", "Подавление")),
                Card("Гейт / экспандер",
                    Toggle(syncs, "Включён", () => P.GateOn, v => P.GateOn = v),
                    Param("Порог, дБ", () => P.GateThresholdDb, v => P.GateThresholdDb = v, -100, 0),
                    Param("Ratio", () => P.GateRatio, v => P.GateRatio = v, 1, 40),
                    Param("Attack, мс", () => P.GateAttackMs, v => P.GateAttackMs = v, 0.1, 200),
                    Param("Release, мс", () => P.GateReleaseMs, v => P.GateReleaseMs = v, 5, 1000),
                    Param("Hold, мс", () => P.GateHoldMs, v => P.GateHoldMs = v, 0, 1000),
                    Meter("gate", "Подавление")),
                Card("Лимитер",
                    Toggle(syncs, "Включён", () => P.LimiterOn, v => P.LimiterOn = v),
                    Toggle(syncs, "True Peak (4×)", () => P.LimiterTruePeak, v => P.LimiterTruePeak = v),
                    Param("Ceiling, дБ", () => P.LimiterCeilingDb, v => P.LimiterCeilingDb = v, -24, 0),
                    Param("Усиление в порог, дБ", () => P.LimiterDriveDb, v => P.LimiterDriveDb = v, 0, 24),
                    Param("Release, мс", () => P.LimiterReleaseMs, v => P.LimiterReleaseMs = v, 5, 1000),
                    Note("Look-ahead 2 мс. Задержка постоянна, поэтому переключение не даёт щелчков.", 390),
                    Meter("limit", "Подавление")));
            pages["Стерео"] = Scroll(
                Card("Стереообработка",
                    Param("Ширина (1 = исходная)", () => P.Width, v => P.Width = v, 0, 2),
                    Param("Баланс", () => P.Balance, v => P.Balance = v, -1, 1),
                    Param("Mid, дБ", () => P.MidDb, v => P.MidDb = v, -24, 12),
                    Param("Side, дБ", () => P.SideDb, v => P.SideDb = v, -24, 12),
                    Toggle(syncs, "Поменять каналы местами", () => P.SwapChannels, v => P.SwapChannels = v),
                    Toggle(syncs, "Моно", () => P.Mono, v => P.Mono = v),
                    Note("Действует на первые два канала.", 390)));
            pages["Свёртка"] = BuildConvolution();
            pages["Анализатор"] = BuildAnalyzer();
            pages["Устройства"] = BuildDevices();
            pages["Пресеты"] = BuildPresets();
            pages["Настройки"] = BuildSettings();
            string[] glyphs = { "\uE9E9", "\uE9D9", "\uE7F6", "\uE81E", "\uE9D2", "\uE7F5", "\uE728", "\uE713" };
            int index = 0;
            foreach (var name in pages.Keys)
            {
                var icon = new TextBlock { Text = glyphs[index++], FontFamily = new System.Windows.Media.FontFamily("Segoe MDL2 Assets"), FontSize = 16, Width = 28, Margin = new Thickness(2, 0, 4, 0) };
                var b = Btn("", () => ShowPage(name));
                b.Content = Row(icon, new TextBlock { Text = name, FontSize = 13 });
                ((StackPanel)b.Content).Margin = new Thickness(0);
                b.Style = (Style)System.Windows.Application.Current.Resources["NavButton"];
                System.Windows.Automation.AutomationProperties.SetName(b, name);
                syncs.Add(() => b.Tag = currentPage == name ? "on" : null);
                Nav.Children.Add(b);
            }
        }

        private void ShowPage(string name)
        {
            currentPage = name;
            PageTitle.Text = name;
            Page.Content = pages[name];
            if (name == "Устройства") ReloadDevices();
            RefreshControls();
        }

        private UIElement BuildEqualizer()
        {
            var tools = Row(Btn("+ Полоса", () =>
            {
                int i = Array.FindIndex(P.Bands, b => !Used(b));
                if (i < 0) return;
                P.Bands[i] = new Band { Enabled = 1, Freq = 1000, Q = 1 };
                graph.Selected = i;
                Touch();
            }));
            tools.Children.Add(new TextBlock { Text = "Графический:", Foreground = Res("Muted"), Margin = new Thickness(12, 0, 3, 0) });
            foreach (var count in new[] { 10, 15, 31 })
                tools.Children.Add(Btn($"{count} полос{(count == 31 ? "а" : "")}", () => { Presets.GraphicLayout(P, count); bandSignature = null; Touch(); }));
            tools.Children.Add(Btn("Сбросить EQ", () => { P.Bands = Native.Defaults().Bands; P.PreampDb = 0; bandSignature = null; Touch(); }));
            tools.Children.Add(new TextBlock { Text = "Preamp, дБ", Foreground = Res("Muted"), Margin = new Thickness(14, 0, 6, 0) });
            tools.Children.Add(Number(syncs, () => P.PreampDb, v => P.PreampDb = v, -24, 24, 60));
            tools.Margin = new Thickness(0, 0, 0, 8);

            var grid = new Grid();
            grid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
            grid.RowDefinitions.Add(new RowDefinition { Height = new GridLength(3, GridUnitType.Star) });
            grid.RowDefinitions.Add(new RowDefinition { Height = new GridLength(8) });
            grid.RowDefinitions.Add(new RowDefinition { Height = new GridLength(2, GridUnitType.Star) });
            var scroll = new ScrollViewer { Content = bandRows, VerticalScrollBarVisibility = ScrollBarVisibility.Auto };
            var table = Panel(scroll, new Thickness(8), new Thickness(0, 0, 8, 0));
            var splitter = new GridSplitter { HorizontalAlignment = System.Windows.HorizontalAlignment.Stretch, Background = Brushes.Transparent };
            var plot = Panel(graph, new Thickness(1), new Thickness(0, 0, 8, 0));
            plot.Background = new SolidColorBrush(System.Windows.Media.Color.FromRgb(17, 20, 26));
            plot.SizeChanged += (s, e) => plot.Clip = new RectangleGeometry(new Rect(e.NewSize), 12, 12);
            UIElement[] parts = { tools, plot, splitter, table };
            for (int i = 0; i < parts.Length; i++) { Grid.SetRow(parts[i], i); grid.Children.Add(parts[i]); }
            return grid;
        }

        private static bool Used(Band b) => b.Enabled != 0 || b.Type != 0 || b.Freq != 1000 || b.GainDb != 0 || b.Q != 1;

        private readonly List<Action> rowSyncs = new();

        private void BuildBandRows()
        {
            rowSyncs.Clear();
            bandRows.Children.Clear();
            var header = Row(Text("Полоса", 76), Text("Тип", 150), Text("Частота, Гц", 100), Text("Усиление, дБ", 100), Text("Q", 80));
            foreach (TextBlock t in header.Children) { t.Foreground = Res("Muted"); t.FontSize = 11; }
            header.Margin = new Thickness(8, 0, 0, 4);
            bandRows.Children.Add(header);
            for (int n = 0; n < Params.MaxBands; n++)
            {
                int i = n;
                if (!Used(P.Bands[i])) continue;
                var on = Toggle(rowSyncs, (i + 1).ToString(), () => P.Bands[i].Enabled, v => P.Bands[i].Enabled = v);
                on.Width = 76;
                on.FontWeight = FontWeights.SemiBold;
                on.Foreground = new SolidColorBrush(EqGraph.BandColor(i));
                var type = new ComboBox { Width = 150, ItemsSource = Presets.FilterNames };
                type.SelectionChanged += (s, e) => { if (!syncing && type.SelectedIndex >= 0) { P.Bands[i].Type = type.SelectedIndex; Touch(); } };
                rowSyncs.Add(() => type.SelectedIndex = P.Bands[i].Type);
                var row = Row(on, type,
                    Number(rowSyncs, () => P.Bands[i].Freq, v => P.Bands[i].Freq = v, 10, 40000, 100),
                    Number(rowSyncs, () => P.Bands[i].GainDb, v => P.Bands[i].GainDb = v, -24, 24, 100),
                    Number(rowSyncs, () => P.Bands[i].Q, v => P.Bands[i].Q = v, 0.1, 40, 80),
                    Btn("✕", () => { P.Bands[i] = new Band { Freq = 1000, Q = 1 }; Touch(); }));
                row.Margin = new Thickness(0);
                var line = new Border { Child = row, CornerRadius = new CornerRadius(8), Padding = new Thickness(8, 0, 0, 0) };
                line.PreviewMouseDown += (s, e) => { graph.Selected = i; graph.InvalidateVisual(); };
                rowSyncs.Add(() => line.Background = graph.Selected == i ? Res("AccentSoft") : Brushes.Transparent);
                bandRows.Children.Add(line);
            }
        }

        private TextBlock irName, irState;

        private UIElement BuildConvolution()
        {
            irName = new TextBlock { Width = 560, TextWrapping = TextWrapping.Wrap, Margin = new Thickness(3) };
            irState = new TextBlock { Width = 560, TextWrapping = TextWrapping.Wrap, Margin = new Thickness(3) };
            syncs.Add(() => irName.Text = P.IrId == 0 ? "Импульсная характеристика не загружена."
                : config.ImpulseNames.TryGetValue(P.IrId, out var n) ? n : "Загружена характеристика без описания.");
            var enable = Toggle(syncs, "Включить свёртку", () => P.ConvOn, v => P.ConvOn = v);
            syncs.Add(() => enable.IsEnabled = P.IrId != 0);
            return Scroll(Card("Свёртка (FIR)",
                Row(Btn("Загрузить WAV…", ImportImpulse), Btn("Убрать", () => { P.IrId = 0; P.ConvOn = 0; Touch(); })),
                irName, enable,
                Param("Уровень, дБ", () => P.ConvGainDb, v => P.ConvGainDb = v, -36, 24),
                irState,
                Note("WAV: моно или стерео, PCM 16/24/32 бит или float. Характеристика пересчитывается под частоту потока; " +
                     "используется не более 65536 отсчётов (1,36 с при 48 кГц, 0,34 с при 192 кГц), остальное отсекается. " +
                     "Задержка не добавляется. График эквалайзера свёртку не показывает: смотрите спектр.", 560)));
        }

        private void ImportImpulse()
        {
            var dialog = new OpenFileDialog { Filter = "Импульсная характеристика (*.wav)|*.wav" };
            if (dialog.ShowDialog() != true) return;
            int error = Native.ampImportIr(dialog.FileName, out var info);
            if (error != 0)
            {
                string[] reasons = { "", "Файл не читается или больше 16 МБ.", "Это не поддерживаемый WAV (PCM 16/24/32 бит или float, 8–384 кГц).",
                    "Поддерживаются только моно и стерео.", "Характеристика длиннее 262144 отсчётов.",
                    "Файл пуст, содержит только тишину или недопустимые значения.", "Не удалось сохранить характеристику для движка." };
                MessageBox.Show(error < reasons.Length ? reasons[error] : "Ошибка импорта.", "AudioMaster Pro");
                return;
            }
            double gain = Math.Round(Math.Clamp(-info.PeakDb, -36, 0), 1); // never louder than the input on a steady tone
            config.ImpulseNames[info.Id] = $"{Path.GetFileName(dialog.FileName)}: {(info.Channels == 1 ? "моно" : "стерео")}, " +
                $"{info.SampleRate / 1000.0:0.#} кГц, {info.Frames} отсчётов, пик АЧХ {info.PeakDb:+0.0;-0.0;0} дБ";
            P.IrId = info.Id;
            P.ConvOn = 1;
            P.ConvGainDb = gain;
            Touch();
        }

        private UIElement BuildAnalyzer()
        {
            var size = new ComboBox { Width = 90, ItemsSource = new[] { 2048, 4096, 8192, 16384, 32768 }, SelectedItem = spectrum.Size };
            size.SelectionChanged += (s, e) => spectrum.Size = (int)size.SelectedItem;
            var smooth = new Slider { Width = 150, Maximum = 0.95, Value = spectrum.Smoothing, VerticalAlignment = VerticalAlignment.Center };
            smooth.ValueChanged += (s, e) => spectrum.Smoothing = e.NewValue;
            var rate = new ComboBox { Width = 90, ItemsSource = new[] { "60 Гц", "30 Гц", "15 Гц" }, SelectedIndex = 1 };
            rate.SelectionChanged += (s, e) => frameTimer.Interval = TimeSpan.FromMilliseconds(new[] { 16, 33, 66 }[rate.SelectedIndex]);
            diagnostics = new TextBlock { Margin = new Thickness(3) };
            spectrogram.Height = 260;
            var left = new StackPanel();
            var right = new StackPanel { Width = 330 };
            left.Children.Add(Card("Уровни",
                Meter("inL", "Вход L, пик"), Meter("inR", "Вход R, пик"), Meter("outL", "Выход L, пик"), Meter("outR", "Выход R, пик"),
                Meter("rmsL", "RMS L"), Meter("rmsR", "RMS R"), Meter("tp", "True Peak"), Meter("corr", "Корреляция")));
            right.Children.Add(Card("Настройки FFT",
                Row(Text("Размер", 100), size), Row(Text("Сглаживание", 100), smooth), Row(Text("Обновление", 100), rate), diagnostics));
            left.Children.Add(Card("Громкость (BS.1770)",
                Meter("lufsM", "Momentary"), Meter("lufsS", "Short-term"), Meter("lufsI", "Integrated"),
                Row(Btn("Сбросить Integrated", () => Native.ampResetLoudness(MeterId)))));
            right.Children.Add(Card("Фазометр", phase));
            var top = new WrapPanel();
            top.Children.Add(left);
            top.Children.Add(right);
            var stack = new StackPanel();
            stack.Children.Add(top);
            stack.Children.Add(Card("Спектрограмма, 20 Гц – 20 кГц", spectrogram));
            return new ScrollViewer { Content = stack, VerticalScrollBarVisibility = ScrollBarVisibility.Auto };
        }

        private UIElement BuildDevices()
        {
            deviceList = new ListBox { Width = 640, Height = 220 };
            return Scroll(Card("Устройства вывода (● — обработка установлена)",
                deviceList,
                Row(Btn("Обновить", ReloadDevices), Btn("Сбросить профиль устройства", ForgetProfile), Btn("Установить обработку…", () => DeviceScript("install")), Btn("Удалить обработку…", () => DeviceScript("uninstall"))),
                Row(Btn("Включить автоустановку…", () => AutoScript(true)), Btn("Выключить и удалить везде…", () => AutoScript(false))),
                Note("Установка требует прав администратора и перезапуска службы звука или перезагрузки. У каждого устройства может быть свой профиль: он создаётся при первом изменении настроек, пока устройство выбрано вверху окна. Остальные используют общий профиль.", 640)));
        }

        private void ReloadDevices()
        {
            deviceList.ItemsSource = Devices.List();
        }

        private void DeviceScript(string action)
        {
            if (deviceList.SelectedItem is not AudioDevice d) { MessageBox.Show("Выберите устройство."); return; }
            var script = Path.Combine(AppContext.BaseDirectory, "device.ps1");
            if (!File.Exists(script)) { MessageBox.Show("Не найден " + script); return; }
            var warning = action == "install"
                ? $"Установить обработку на «{d.Name}»?\n\nAPO не имеет подписи Microsoft, поэтому будет включён параметр DisableProtectedAudioDG=1. " +
                  "Это отключает защищённый аудиотракт Windows: часть DRM-сервисов может перестать выводить звук. " +
                  "Прежние эффекты драйвера на этом устройстве заменяются (резервная копия восстанавливается при удалении)."
                : $"Удалить обработку с «{d.Name}» и восстановить прежние настройки?";
            if (MessageBox.Show(warning, "AudioMaster Pro", MessageBoxButton.OKCancel, MessageBoxImage.Warning) != MessageBoxResult.OK) return;
            var consent = action == "install" ? " -AllowUnsignedApo" : "";
            try
            {
                Process.Start(new ProcessStartInfo("powershell.exe",
                    $"-NoProfile -ExecutionPolicy Bypass -NoExit -File \"{script}\" -Action {action} -DeviceId \"{d.Id}\"{consent}")
                    { UseShellExecute = true, Verb = "runas" });
            }
            catch (Win32Exception e) { Store.Log("Elevation cancelled: " + e.Message); }
        }

        private void AutoScript(bool enable)
        {
            var script = Path.Combine(AppContext.BaseDirectory, "auto.ps1");
            if (!File.Exists(script)) { MessageBox.Show("Не найден " + script); return; }
            var warning = enable
                ? "Включить автоустановку на все устройства вывода, включая будущие?\n\n" +
                  "Будет создана задача Windows с системными правами, запускаемая раз в минуту. Она заменяет эффект на выходе устройств " +
                  "и при изменениях перезапускает службу звука (звук ненадолго пропадёт). Включается DisableProtectedAudioDG=1: " +
                  "часть DRM-сервисов может перестать выводить звук."
                : "Выключить автоустановку и удалить обработку со всех устройств, восстановив прежние настройки?";
            if (MessageBox.Show(warning, "AudioMaster Pro", MessageBoxButton.OKCancel, MessageBoxImage.Warning) != MessageBoxResult.OK) return;
            var args = enable ? "-Action enable -AllowUnsignedApo" : "-Action disable";
            try
            {
                Process.Start(new ProcessStartInfo("powershell.exe", $"-NoProfile -ExecutionPolicy Bypass -NoExit -File \"{script}\" {args}")
                    { UseShellExecute = true, Verb = "runas" });
            }
            catch (Win32Exception e) { Store.Log("Elevation cancelled: " + e.Message); }
        }

        private void ReloadPresets()
        {
            presets.Clear();
            presets.AddRange(Presets.BuiltIn().Concat(config.UserPresets));
            foreach (var p in presets) p.Favorite = config.Favorites.Contains(p.Name);
            var sorted = presets.OrderByDescending(p => p.Favorite).ToList();
            presets.Clear();
            presets.AddRange(sorted);
            bool was = syncing;
            syncing = true;
            if (PresetBox != null) PresetBox.ItemsSource = presets.ToList();
            FilterPresets();
            syncing = was;
        }

        private void FilterPresets()
        {
            if (presetList != null)
                presetList.ItemsSource = presets.Where(p => p.Name.Contains(search.Text, StringComparison.CurrentCultureIgnoreCase)).ToList();
        }

        private void ApplyPreset(Preset preset)
        {
            var next = Store.Clone(preset.Settings);
            next.MasterDb = P.MasterDb;
            next.Bypass = P.Bypass;
            // a response is a correction for the device or room, not part of a tone preset
            if (next.IrId == 0) { next.IrId = P.IrId; next.ConvOn = P.ConvOn; next.ConvGainDb = P.ConvGainDb; }
            active.PresetName = preset.Name;
            Replace(next);
        }

        private UIElement BuildPresets()
        {
            search = new TextBox { Width = 340, Margin = new Thickness(3) };
            presetList = new ListBox { Width = 340, Height = 400, Margin = new Thickness(3) };
            var name = new TextBox { Width = 300, Margin = new Thickness(3) };
            search.TextChanged += (s, e) => FilterPresets();
            presetList.MouseDoubleClick += (s, e) => { if (presetList.SelectedItem is Preset p) ApplyPreset(p); };
            presetList.SelectionChanged += (s, e) => { if (presetList.SelectedItem is Preset p) name.Text = p.BuiltIn ? p.Name + " (копия)" : p.Name; };
            void SaveAs(string title, Params settings)
            {
                title = title.Trim();
                if (title.Length == 0 || presets.Any(p => p.BuiltIn && p.Name == title)) { MessageBox.Show("Укажите имя, отличное от встроенных пресетов."); return; }
                config.UserPresets.RemoveAll(p => p.Name == title);
                config.UserPresets.Add(new Preset { Name = title, Settings = Store.Clone(settings) });
                active.PresetName = title;
                Persist();
                ReloadPresets();
                Commit();
                RefreshControls();
            }
            var buttons = new WrapPanel { Width = 306 };
            foreach (var b in new[]
            {
                Btn("Применить", () => { if (presetList.SelectedItem is Preset p) ApplyPreset(p); }),
                Btn("Сохранить текущий", () => SaveAs(name.Text, P)),
                Btn("Копировать", () => { if (presetList.SelectedItem is Preset p) SaveAs(p.Name + " (копия)", p.Settings); }),
                Btn("★ Избранное", () =>
                {
                    if (presetList.SelectedItem is not Preset p) return;
                    if (!config.Favorites.Remove(p.Name)) config.Favorites.Add(p.Name);
                    ReloadPresets(); Commit(); RefreshControls();
                }),
                Btn("Удалить", () =>
                {
                    if (presetList.SelectedItem is not Preset p || p.BuiltIn) return;
                    if (MessageBox.Show($"Удалить пресет «{p.Name}»?", "AudioMaster Pro", MessageBoxButton.OKCancel) != MessageBoxResult.OK) return;
                    config.UserPresets.RemoveAll(x => x.Name == p.Name);
                    ReloadPresets(); Commit(); RefreshControls();
                }),
                Btn("Экспорт…", () =>
                {
                    var d = new SaveFileDialog { Filter = "Профиль AudioMaster (*.json)|*.json", FileName = "profile.json" };
                    if (d.ShowDialog() == true) File.WriteAllText(d.FileName, Store.Serialize(new Preset { Name = active.PresetName, Settings = P }));
                }),
                Btn("Импорт…", () =>
                {
                    var d = new OpenFileDialog { Filter = "Профиль AudioMaster (*.json)|*.json" };
                    if (d.ShowDialog() != true) return;
                    try
                    {
                        var p = Store.Deserialize<Preset>(File.ReadAllText(d.FileName));
                        if (p == null || !Store.Valid(p.Settings)) throw new InvalidDataException("Это не профиль AudioMaster Pro.");
                        var title = string.IsNullOrWhiteSpace(p.Name) ? Path.GetFileNameWithoutExtension(d.FileName) : p.Name;
                        if (presets.Any(x => x.Name == title)) title += " (импорт)";
                        SaveAs(title, p.Settings);
                        Replace(Store.Clone(p.Settings));
                    }
                    catch (Exception e) when (e is IOException or System.Text.Json.JsonException or InvalidDataException) { MessageBox.Show(e.Message); }
                }),
            }) buttons.Children.Add(b);
            FilterPresets();
            return Scroll(Card("Библиотека", Note("Поиск по названию. Двойной щелчок применяет пресет.", 340), search, presetList),
                Card("Действия", Note("Имя пользовательского пресета", 306), name, buttons));
        }

        private UIElement BuildSettings()
        {
            var autostart = new CheckBox { Content = "Запускать вместе с Windows (в трее)", Margin = new Thickness(3) };
            using (var k = Registry.CurrentUser.OpenSubKey(RunKey)) autostart.IsChecked = k?.GetValue("AudioMasterPro") != null;
            autostart.Click += (s, e) =>
            {
                using var k = Registry.CurrentUser.CreateSubKey(RunKey);
                if (autostart.IsChecked == true) k.SetValue("AudioMasterPro", $"\"{Environment.ProcessPath}\" --tray");
                else k.DeleteValue("AudioMasterPro", false);
            };
            var toTray = new CheckBox { Content = "Закрытие окна сворачивает в трей", Margin = new Thickness(3), IsChecked = config.CloseToTray };
            toTray.Click += (s, e) => { config.CloseToTray = toTray.IsChecked == true; Commit(); };
            return Scroll(Card("Общие", autostart, toTray,
                Text("Горячая клавиша общего Bypass: Ctrl+Alt+B"),
                Row(Btn("Папка конфигурации и журнала", () => Process.Start("explorer.exe", $"\"{Store.Dir}\"")),
                    Btn("Заводские настройки", () => { active.PresetName = "Flat / Neutral"; Replace(Native.Defaults()); }))));
        }

        // ------------------------------------------------------------ metering

        private void SetMeter(string key, double linear)
        {
            var db = 20 * Math.Log10(Math.Max(linear, 1e-6));
            meterViews[key].bar.Value = Math.Clamp((db + 60) / 60, 0, 1);
            meterViews[key].text.Text = db <= -119 ? "—" : $"{db:0.0} дБ";
        }

        private void Loudness(string key, float lufs)
        {
            meterViews[key].bar.Value = Math.Clamp((lufs + 60) / 60.0, 0, 1);
            meterViews[key].text.Text = lufs <= -100 ? "—" : $"{lufs:0.0} LUFS";
        }

        private void Reduction(string key, double db)
        {
            meterViews[key].bar.Value = Math.Clamp(db / 24, 0, 1);
            meterViews[key].text.Text = $"{db:0.0} дБ";
        }

        private void Frame()
        {
            bool connected = Native.ampMeters(MeterId, out var m) != 0;
            if (connected && m.Blocks != lastBlocks) idleFrames = 0; else idleFrames++;
            lastBlocks = m.Blocks;
            bool live = connected && idleFrames < 15;
            if (live) graph.SampleRate = m.SampleRate;
            else m = new Meters();

            if (frame++ % 30 == 0) { UpdateDevice(); return; }
            StatusText.Text = (applyResult & 1) == 0 ? "● Не удаётся сохранить настройки для движка"
                : live ? $"● Обработка идёт: {m.SampleRate / 1000:0.#} кГц, CPU {m.Load * 100:0.0}%"
                : connected ? "● Движок загружен, сейчас звук не идёт"
                : "● Движок не загружен: нет обработки звука";
            StatusText.Foreground = new SolidColorBrush(live ? System.Windows.Media.Color.FromRgb(46, 216, 163)
                : connected ? System.Windows.Media.Color.FromRgb(255, 209, 102) : System.Windows.Media.Color.FromRgb(255, 92, 108));

            if (!IsVisible || WindowState == WindowState.Minimized) return;
            var db = live ? spectrum.Update(MeterId) : null;
            if (currentPage == "Эквалайзер" && (db != null || graph.Spectrum != null)) { graph.Spectrum = db; graph.InvalidateVisual(); }
            if (currentPage == "Анализатор")
            {
                if (db != null) spectrogram.Push(db, m.SampleRate);
                if (live) phase.Update(MeterId); else phase.Clear();
                Loudness("lufsM", live ? m.LufsMomentary : -120); Loudness("lufsS", live ? m.LufsShort : -120); Loudness("lufsI", live ? m.LufsIntegrated : -120);
                SetMeter("inL", m.InPeakL); SetMeter("inR", m.InPeakR); SetMeter("outL", m.OutPeakL); SetMeter("outR", m.OutPeakR);
                SetMeter("rmsL", m.OutRmsL); SetMeter("rmsR", m.OutRmsR); SetMeter("tp", m.TruePeak);
                meterViews["corr"].bar.Value = live ? (m.Correlation + 1) / 2 : 0;
                meterViews["corr"].text.Text = live ? m.Correlation.ToString("0.00") : "—";
                diagnostics.Text = live ? $"Каналов: {m.Channels}\nБлоков: {m.Blocks}\nОтброшено NaN/Inf: {m.NonFinite}" : "Нет данных от движка.";
            }
            if (currentPage == "Свёртка")
                irState.Text = !live ? "Движок сейчас не передаёт данные."
                    : m.IrTaps == 0 ? "В движке характеристика не работает."
                    : $"В движке: {m.IrTaps} отсчётов при {m.SampleRate / 1000:0.#} кГц{(m.IrTruncated != 0 ? " (обрезана)" : "")}.";
            if (currentPage == "Динамика") { Reduction("comp", m.CompReductionDb); Reduction("gate", m.GateReductionDb); Reduction("limit", m.LimiterReductionDb); }
        }

        // Follows the default playback device and keeps the profile selector up to date.
        private void UpdateDevice()
        {
            var full = DefaultEndpoint.Id();
            defaultId = full == null ? null : DeviceKey(full.Substring(full.LastIndexOf('.') + 1));
            devices = Devices.List();
            SwitchProfile();

            string Mark(string id) => config.Devices.ContainsKey(id) ? "свой профиль" : "общий профиль";
            var current = devices.FirstOrDefault(d => DeviceKey(d.Id) == defaultId);
            var items = new List<Target>
            {
                new(Auto, current == null ? "Авто: устройство не определено"
                    : $"Авто: {current.Name} ({(current.Installed ? Mark(defaultId) : "обработка не установлена")})"),
                new(Common, "Общий профиль (для остальных устройств)"),
            };
            items.AddRange(devices.Select(d => new Target(DeviceKey(d.Id), $"{d.Name} ({Mark(DeviceKey(d.Id))})")));
            var signature = pinned + string.Join("|", items);
            if (signature == deviceSignature || DeviceBox.IsDropDownOpen) return;
            deviceSignature = signature;
            bool was = syncing;
            syncing = true;
            DeviceBox.ItemsSource = items;
            DeviceBox.SelectedItem = items.FirstOrDefault(i => i.Id == pinned) ?? items[0];
            syncing = was;
        }

        // ------------------------------------------------------------ shell integration

        private void Shortcuts(object sender, KeyEventArgs e)
        {
            if (Keyboard.Modifiers != ModifierKeys.Control || Keyboard.FocusedElement is TextBox) return;
            if (e.Key == Key.Z) { Undo(); e.Handled = true; }
            if (e.Key == Key.Y) { Redo(); e.Handled = true; }
        }

        private void BuildTray()
        {
            tray = new Forms.NotifyIcon { Icon = System.Drawing.Icon.ExtractAssociatedIcon(Environment.ProcessPath), Text = "AudioMaster Pro", Visible = true };
            var menu = new Forms.ContextMenuStrip();
            menu.Items.Add("Открыть", null, (s, e) => Restore());
            menu.Items.Add("Bypass вкл/выкл", null, (s, e) => ToggleBypass());
            menu.Items.Add("Выход", null, (s, e) => { exiting = true; Close(); });
            tray.ContextMenuStrip = menu;
            tray.DoubleClick += (s, e) => Restore();
        }

        private void Restore() { Show(); WindowState = WindowState.Normal; Activate(); }

        [DllImport("user32.dll")] private static extern bool RegisterHotKey(IntPtr window, int id, uint modifiers, uint key);
        [DllImport("dwmapi.dll")] private static extern int DwmSetWindowAttribute(IntPtr window, int attribute, ref int value, int size);

        protected override void OnSourceInitialized(EventArgs e)
        {
            base.OnSourceInitialized(e);
            var source = (HwndSource)PresentationSource.FromVisual(this);
            int dark = 1;
            DwmSetWindowAttribute(source.Handle, 20, ref dark, sizeof(int)); // dark title bar
            source.AddHook((IntPtr h, int msg, IntPtr w, IntPtr l, ref bool handled) =>
            {
                if (msg == 0x0312) { ToggleBypass(); handled = true; } // WM_HOTKEY
                return IntPtr.Zero;
            });
            if (!RegisterHotKey(source.Handle, 1, 0x0001 | 0x0002 | 0x4000, 'B')) Store.Log("Ctrl+Alt+B is taken by another program");
        }

        protected override void OnClosing(CancelEventArgs e)
        {
            Commit();
            if (config.CloseToTray && !exiting) { e.Cancel = true; Hide(); return; }
            if (applyTimer.IsEnabled) Apply();
            tray.Dispose();
            base.OnClosing(e);
        }
    }

    internal static class DefaultEndpoint
    {
        [ComImport, Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")] private class Enumerator { }

        [ComImport, Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        private interface IEnumerator
        {
            void EnumAudioEndpoints();
            [PreserveSig] int GetDefaultAudioEndpoint(int flow, int role, out IDevice device);
        }

        [ComImport, Guid("D666063F-1587-4E43-81F1-B948E807363F"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        private interface IDevice
        {
            void Activate();
            void OpenPropertyStore();
            [PreserveSig] int GetId([MarshalAs(UnmanagedType.LPWStr)] out string id);
        }

        public static string Id()
        {
            try
            {
                var e = (IEnumerator)new Enumerator();
                return e.GetDefaultAudioEndpoint(0, 1, out var d) == 0 && d.GetId(out var id) == 0 ? id : null;
            }
            catch (COMException) { return null; }
        }
    }
}
