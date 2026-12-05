// FFT of the processed signal and a scrolling spectrogram.
using System;
using System.Numerics;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using Image = System.Windows.Controls.Image;
using Point = System.Windows.Point;
using Pen = System.Windows.Media.Pen;
using Brushes = System.Windows.Media.Brushes;
using Color = System.Windows.Media.Color;

namespace AudioMasterPro
{
    public sealed class SpectrumEngine
    {
        public int Size = 8192;
        public double Smoothing = 0.7; // 0 = none
        private float[] samples = Array.Empty<float>(), db;
        private Complex[] work;

        public float[] Update(string device)
        {
            if (samples.Length != Size)
            {
                samples = new float[Size];
                work = new Complex[Size];
                db = new float[Size / 2];
                Array.Fill(db, -140f);
            }
            if (Native.ampSpectrum(device, samples, Size) == 0) return null;
            for (int i = 0; i < Size; i++) work[i] = samples[i] * (0.5 - 0.5 * Math.Cos(2 * Math.PI * i / Size));
            Fft(work);
            for (int i = 0; i < Size / 2; i++)
            {
                // Hann window: a full-scale sine reads 0 dBFS.
                float v = (float)(20 * Math.Log10(work[i].Magnitude * 4 / Size + 1e-7));
                db[i] = v > db[i] ? v : (float)(db[i] * Smoothing + v * (1 - Smoothing));
            }
            return db;
        }

        public static void Fft(Complex[] a)
        {
            int n = a.Length;
            for (int i = 1, j = 0; i < n; i++)
            {
                int bit = n >> 1;
                for (; (j & bit) != 0; bit >>= 1) j ^= bit;
                j ^= bit;
                if (i < j) (a[i], a[j]) = (a[j], a[i]);
            }
            for (int len = 2; len <= n; len <<= 1)
            {
                var step = Complex.FromPolarCoordinates(1, -2 * Math.PI / len);
                for (int i = 0; i < n; i += len)
                {
                    Complex w = Complex.One;
                    for (int k = 0; k < len / 2; k++, w *= step)
                    {
                        Complex u = a[i + k], v = a[i + k + len / 2] * w;
                        a[i + k] = u + v;
                        a[i + k + len / 2] = u - v;
                    }
                }
            }
        }
    }

    // Goniometer: mid on the vertical axis, side on the horizontal one. Mono is a vertical line,
    // out-of-phase material spreads horizontally.
    public sealed class PhaseScope : FrameworkElement
    {
        private readonly float[] pairs = new float[2 * 1024];
        private bool live;

        public void Update(string device)
        {
            live = Native.ampScope(device, pairs, pairs.Length / 2) != 0;
            InvalidateVisual();
        }

        public void Clear() { live = false; InvalidateVisual(); }

        protected override void OnRender(DrawingContext dc)
        {
            double w = ActualWidth, h = ActualHeight, r = Math.Min(w, h) / 2;
            dc.DrawRoundedRectangle(new SolidColorBrush(Color.FromRgb(13, 15, 20)), null, new Rect(0, 0, w, h), 10, 10);
            var grid = new Pen(new SolidColorBrush(Color.FromRgb(60, 66, 78)), 1);
            var c = new Point(w / 2, h / 2);
            dc.DrawLine(grid, new Point(c.X, c.Y - r), new Point(c.X, c.Y + r));
            dc.DrawLine(grid, new Point(c.X - r, c.Y), new Point(c.X + r, c.Y));
            dc.DrawLine(grid, new Point(c.X - r * 0.7, c.Y - r * 0.7), new Point(c.X + r * 0.7, c.Y + r * 0.7));
            dc.DrawLine(grid, new Point(c.X + r * 0.7, c.Y - r * 0.7), new Point(c.X - r * 0.7, c.Y + r * 0.7));
            if (!live) return;
            float peak = 0.05f;
            foreach (var v in pairs) peak = Math.Max(peak, Math.Abs(v));
            var dot = new SolidColorBrush(Color.FromArgb(150, 63, 169, 245));
            for (int i = 0; i < pairs.Length; i += 2)
            {
                double side = (pairs[i + 1] - pairs[i]) / 2.0 / peak, mid = (pairs[i + 1] + pairs[i]) / 2.0 / peak;
                dc.DrawRectangle(dot, null, new Rect(c.X + side * r * 0.95, c.Y - mid * r * 0.95, 1.6, 1.6));
            }
        }
    }

    public sealed class Spectrogram : Border
    {
        private const int Columns = 600, Rows = 256;
        private readonly WriteableBitmap bitmap = new(Columns, Rows, 96, 96, PixelFormats.Bgr32, null);
        private readonly int[] pixels = new int[Columns * Rows];

        public Spectrogram() => Child = new Image { Source = bitmap, Stretch = Stretch.Fill };

        public void Push(float[] db, double fs)
        {
            for (int y = 0; y < Rows; y++)
            {
                int row = y * Columns;
                Array.Copy(pixels, row + 1, pixels, row, Columns - 1);
                double f = 20 * Math.Pow(Math.Min(20000, fs / 2) / 20, 1 - y / (double)(Rows - 1));
                int bin = Math.Min(db.Length - 1, (int)(f * db.Length * 2 / fs));
                double t = Math.Clamp((db[bin] + 100) / 90, 0, 1);
                int r = (int)(255 * Math.Clamp(t * 2 - 0.6, 0, 1)), g = (int)(255 * Math.Clamp(t * 1.8 - 0.8, 0, 1)),
                    b = (int)(255 * Math.Clamp(t < 0.5 ? t * 1.6 : 1.6 - t * 1.6, 0.05, 1));
                pixels[row + Columns - 1] = r << 16 | g << 8 | b;
            }
            bitmap.WritePixels(new Int32Rect(0, 0, Columns, Rows), pixels, Columns * 4, 0);
        }
    }
}
