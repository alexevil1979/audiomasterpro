// Interactive response graph with spectrum overlay.
using System;
using System.Globalization;
using System.Windows;
using System.Windows.Input;
using System.Windows.Media;
using Point = System.Windows.Point;
using Brush = System.Windows.Media.Brush;
using Brushes = System.Windows.Media.Brushes;
using Color = System.Windows.Media.Color;
using Pen = System.Windows.Media.Pen;
using MouseEventArgs = System.Windows.Input.MouseEventArgs;
using FlowDirection = System.Windows.FlowDirection;

namespace AudioMasterPro
{
    public sealed class EqGraph : FrameworkElement
    {
        private const double MinF = 10, MaxF = 40000, MaxDb = 24;
        private static readonly Color[] Palette =
        {
            Color.FromRgb(63,169,245), Color.FromRgb(255,159,67), Color.FromRgb(46,213,115), Color.FromRgb(255,107,129),
            Color.FromRgb(165,94,234), Color.FromRgb(254,211,48), Color.FromRgb(72,219,251), Color.FromRgb(255,121,198),
        };

        public Func<Params> Source;
        public double SampleRate = 48000;
        public float[] Spectrum;      // dB per FFT bin, or null
        public int Selected = -1;
        public event Action Changed, Committed, SelectionChanged;
        private int dragging = -1;

        public static Color BandColor(int i) => Palette[i % Palette.Length];
        private double X(double f) => Math.Log(f / MinF) / Math.Log(MaxF / MinF) * ActualWidth;
        private double F(double x) => MinF * Math.Pow(MaxF / MinF, Math.Clamp(x / ActualWidth, 0, 1));
        private double Y(double db) => (0.5 - db / (2 * MaxDb + 4)) * ActualHeight;
        private double Db(double y) => (0.5 - y / ActualHeight) * (2 * MaxDb + 4);
        private static bool HasGain(int type) => type <= 2 || type == 8;
        private Point Node(Band b) => new(X(b.Freq), Y(HasGain(b.Type) ? b.GainDb : 0));

        protected override void OnRender(DrawingContext dc)
        {
            double w = ActualWidth, h = ActualHeight;
            if (w < 10 || h < 10 || Source == null) return;
            var p = Source();
            dc.PushClip(new RectangleGeometry(new Rect(0, 0, w, h)));
            dc.DrawRectangle(new LinearGradientBrush(Color.FromRgb(21, 25, 33), Color.FromRgb(13, 15, 20), 90), null, new Rect(0, 0, w, h));
            var grid = new Pen(new SolidColorBrush(Color.FromRgb(33, 39, 50)), 1);
            var zero = new Pen(new SolidColorBrush(Color.FromRgb(72, 82, 102)), 1);
            foreach (var f in new double[] { 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000 })
            {
                dc.DrawLine(grid, new Point(X(f), 0), new Point(X(f), h));
                Label(dc, f >= 1000 ? $"{f / 1000}k" : f.ToString(), X(f) + 3, h - 16);
            }
            for (int db = -24; db <= 24; db += 6)
            {
                dc.DrawLine(db == 0 ? zero : grid, new Point(0, Y(db)), new Point(w, Y(db)));
                Label(dc, db > 0 ? $"+{db}" : db.ToString(), 4, Y(db) - 14);
            }

            if (Spectrum != null) DrawSpectrum(dc, w, h);

            double nyquist = SampleRate * 0.499;
            int n = Math.Max(2, (int)Math.Min(X(Math.Min(MaxF, nyquist)), w) / 2);
            var freqs = new double[n];
            for (int i = 0; i < n; i++) freqs[i] = F(i * Math.Min(X(nyquist), w) / (n - 1));
            var values = new double[n];
            for (int b = 0; b < Params.MaxBands; b++)
            {
                if (p.Bands[b].Enabled == 0) continue;
                Native.ampResponse(p, SampleRate, freqs, n, b, values);
                var c = BandColor(b);
                Curve(dc, freqs, values, new Pen(new SolidColorBrush(Color.FromArgb(b == Selected ? (byte)220 : (byte)80, c.R, c.G, c.B)), 1));
            }
            Native.ampResponse(p, SampleRate, freqs, n, -1, values);
            if (p.Bypass == 0)
            {
                var area = new StreamGeometry();
                using (var c = area.Open())
                {
                    c.BeginFigure(new Point(X(freqs[0]), Y(0)), true, true);
                    for (int i = 0; i < n; i++) c.LineTo(new Point(X(freqs[i]), Y(Math.Max(values[i], -60))), false, false);
                    c.LineTo(new Point(X(freqs[n - 1]), Y(0)), false, false);
                }
                dc.DrawGeometry(new SolidColorBrush(Color.FromArgb(34, 76, 157, 255)), null, area);
                Curve(dc, freqs, values, new Pen(new SolidColorBrush(Color.FromArgb(60, 76, 157, 255)), 7));
            }
            Curve(dc, freqs, values, new Pen(p.Bypass != 0 ? Brushes.Gray : new SolidColorBrush(Color.FromRgb(235, 242, 255)), 2));

            for (int b = 0; b < Params.MaxBands; b++)
            {
                if (p.Bands[b].Enabled == 0) continue;
                var pt = Node(p.Bands[b]);
                var color = BandColor(b);
                dc.DrawEllipse(new SolidColorBrush(Color.FromArgb(b == Selected ? (byte)90 : (byte)45, color.R, color.G, color.B)), null, pt, 14, 14);
                dc.DrawEllipse(new SolidColorBrush(color), new Pen(b == Selected ? Brushes.White : Brushes.Black, b == Selected ? 2 : 1), pt, 7, 7);
                Label(dc, (b + 1).ToString(), pt.X - 4, pt.Y - 24);
            }
            Label(dc, "Двойной клик: новая полоса · перетаскивание: частота/усиление · колесо: Q · правый клик: выключить", 40, 4);
            dc.Pop();
        }

        private void DrawSpectrum(DrawingContext dc, double w, double h)
        {
            int size = Spectrum.Length * 2;
            var g = new StreamGeometry();
            using (var c = g.Open())
            {
                c.BeginFigure(new Point(0, h), true, true);
                int previous = 1;
                for (double x = 0; x <= w; x += 2)
                {
                    int bin = (int)(F(x) * size / SampleRate);
                    if (bin >= Spectrum.Length) break;
                    float v = -140;
                    for (int k = Math.Min(previous, bin); k <= bin; k++) v = Math.Max(v, Spectrum[k]);
                    previous = bin + 1;
                    c.LineTo(new Point(x, h * Math.Clamp(-v / 110.0, 0, 1)), true, false);
                    c.LineTo(new Point(x + 2, h * Math.Clamp(-v / 110.0, 0, 1)), true, false);
                }
                c.LineTo(new Point(Math.Min(w, X(SampleRate / 2)), h), true, false);
            }
            dc.DrawGeometry(new LinearGradientBrush(Color.FromArgb(110, 139, 92, 246), Color.FromArgb(25, 76, 157, 255), 90), null, g);
        }

        private void Curve(DrawingContext dc, double[] f, double[] db, Pen pen)
        {
            var g = new StreamGeometry();
            using (var c = g.Open())
            {
                c.BeginFigure(new Point(X(f[0]), Y(Math.Max(db[0], -60))), false, false);
                for (int i = 1; i < f.Length; i++) c.LineTo(new Point(X(f[i]), Y(Math.Max(db[i], -60))), true, true);
            }
            dc.DrawGeometry(null, pen, g);
        }

        private void Label(DrawingContext dc, string text, double x, double y) =>
            dc.DrawText(new FormattedText(text, CultureInfo.InvariantCulture, FlowDirection.LeftToRight, new Typeface("Segoe UI"), 11,
                new SolidColorBrush(Color.FromRgb(140, 148, 162)), VisualTreeHelper.GetDpi(this).PixelsPerDip), new Point(x, y));

        private int Hit(Point at)
        {
            var p = Source();
            for (int b = Params.MaxBands - 1; b >= 0; b--)
                if (p.Bands[b].Enabled != 0 && (Node(p.Bands[b]) - at).Length < 12) return b;
            return -1;
        }

        private void Select(int b) { Selected = b; SelectionChanged?.Invoke(); InvalidateVisual(); }

        protected override void OnMouseLeftButtonDown(MouseButtonEventArgs e)
        {
            var at = e.GetPosition(this);
            int b = Hit(at);
            if (b < 0 && e.ClickCount == 2)
            {
                var p = Source();
                b = Array.FindIndex(p.Bands, x => x.Enabled == 0);
                if (b < 0) return;
                p.Bands[b] = new Band { Enabled = 1, Type = 0, Freq = Math.Round(F(at.X)), GainDb = Math.Round(Math.Clamp(Db(at.Y), -24, 24), 1), Q = 1 };
                Changed?.Invoke();
                Committed?.Invoke();
            }
            Select(b);
            if (b >= 0) { dragging = b; CaptureMouse(); }
        }

        protected override void OnMouseMove(MouseEventArgs e)
        {
            if (dragging < 0) return;
            var at = e.GetPosition(this);
            ref var band = ref Source().Bands[dragging];
            double f = F(at.X);
            band.Freq = f < 100 ? Math.Round(f, 1) : Math.Round(f);
            if (HasGain(band.Type)) band.GainDb = Math.Round(Math.Clamp(Db(at.Y), -24, 24), 1);
            Changed?.Invoke();
        }

        protected override void OnMouseLeftButtonUp(MouseButtonEventArgs e)
        {
            if (dragging < 0) return;
            dragging = -1;
            ReleaseMouseCapture();
            Committed?.Invoke();
        }

        protected override void OnMouseRightButtonDown(MouseButtonEventArgs e)
        {
            int b = Hit(e.GetPosition(this));
            if (b < 0) return;
            Source().Bands[b].Enabled = 0;
            Changed?.Invoke();
            Committed?.Invoke();
        }

        protected override void OnMouseWheel(MouseWheelEventArgs e)
        {
            int b = Hit(e.GetPosition(this));
            if (b < 0) b = Selected;
            if (b < 0 || Source().Bands[b].Enabled == 0) return;
            ref var band = ref Source().Bands[b];
            band.Q = Math.Round(Math.Clamp(band.Q * (e.Delta > 0 ? 1.15 : 1 / 1.15), 0.1, 40), 3);
            Changed?.Invoke();
            Committed?.Invoke();
        }
    }
}
