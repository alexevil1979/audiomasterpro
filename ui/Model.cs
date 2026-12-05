// Configuration persistence, presets and edit history.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;

namespace AudioMasterPro
{
    public sealed class Preset
    {
        public string Name { get; set; }
        public bool Favorite { get; set; }
        public bool BuiltIn { get; set; }
        public Params Settings { get; set; }
        public override string ToString() => (Favorite ? "★ " : "") + Name;
    }

    public sealed class Profile
    {
        public Params Current { get; set; }
        public string PresetName { get; set; }
    }

    public sealed class Config
    {
        // Current/PresetName form the common profile; Devices holds endpoints that have their own.
        public Dictionary<string, Profile> Devices { get; set; } = new();
        public Dictionary<ulong, string> ImpulseNames { get; set; } = new(); // id -> description for display
        public Params Current { get; set; }
        public string PresetName { get; set; } = "Flat / Neutral";
        public List<Preset> UserPresets { get; set; } = new();
        public List<string> Favorites { get; set; } = new();
        public bool CloseToTray { get; set; } = true;
    }

    public static class Store
    {
        public static readonly string Dir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "AudioMasterPro");
        private static string ConfigPath => Path.Combine(Dir, "config.json");
        public static readonly JsonSerializerOptions Json = new() { IncludeFields = true, WriteIndented = true };

        public static string Serialize<T>(T value) => JsonSerializer.Serialize(value, Json);
        public static T Deserialize<T>(string text) => JsonSerializer.Deserialize<T>(text, Json);
        public static Params Clone(Params p) => Deserialize<Params>(Serialize(p));

        public static bool Valid(Params p) => p != null && p.Version == 1 && p.Bands != null && p.Bands.Length == Params.MaxBands;

        public static Config Load()
        {
            foreach (var path in new[] { ConfigPath, ConfigPath + ".bak" })
            {
                if (!File.Exists(path)) continue;
                try
                {
                    var c = Deserialize<Config>(File.ReadAllText(path));
                    if (Valid(c.Current))
                    {
                        c.UserPresets.RemoveAll(p => !Valid(p.Settings));
                        c.Devices ??= new();
                        c.ImpulseNames ??= new();
                        foreach (var id in c.Devices.Where(d => !Valid(d.Value?.Current)).Select(d => d.Key).ToList()) c.Devices.Remove(id);
                        return c;
                    }
                    Log("Invalid configuration: " + path);
                }
                catch (Exception e) { Log(path + ": " + e.Message); }
            }
            return new Config { Current = Native.Defaults() };
        }

        public static void Save(Config c)
        {
            try
            {
                Directory.CreateDirectory(Dir);
                var tmp = ConfigPath + ".tmp";
                File.WriteAllText(tmp, Serialize(c));
                if (File.Exists(ConfigPath)) File.Replace(tmp, ConfigPath, ConfigPath + ".bak");
                else File.Move(tmp, ConfigPath);
            }
            catch (Exception e) { Log("Save failed: " + e.Message); }
        }

        public static void Log(string message)
        {
            try
            {
                Directory.CreateDirectory(Dir);
                File.AppendAllText(Path.Combine(Dir, "errors.log"), $"{DateTime.Now:s} {message}{Environment.NewLine}");
            }
            catch (IOException) { }
        }
    }

    public sealed class History
    {
        private readonly List<string> states = new();
        private int index = -1;

        public void Commit(Params p)
        {
            var s = Store.Serialize(p);
            if (index >= 0 && states[index] == s) return;
            states.RemoveRange(index + 1, states.Count - index - 1);
            states.Add(s);
            if (states.Count > 200) states.RemoveAt(0);
            index = states.Count - 1;
        }
        public void Clear() { states.Clear(); index = -1; }
        public Params Undo() => index > 0 ? Store.Deserialize<Params>(states[--index]) : null;
        public Params Redo() => index < states.Count - 1 ? Store.Deserialize<Params>(states[++index]) : null;
    }

    public static class Presets
    {
        public static readonly string[] FilterNames =
            { "Peak / Bell", "Low Shelf", "High Shelf", "Low Pass", "High Pass", "Notch", "Band Pass", "All Pass", "Tilt" };
        private const int PK = 0, LS = 1, HS = 2, HP = 4, Tilt = 8;

        private static Preset Make(string name, params (int type, double f, double g, double q)[] bands)
        {
            var p = Native.Defaults();
            double boost = 0;
            for (int i = 0; i < bands.Length; i++)
            {
                var b = bands[i];
                p.Bands[i] = new Band { Enabled = 1, Type = b.type, Freq = b.f, GainDb = b.g, Q = b.q };
                boost = Math.Max(boost, b.type == Tilt ? Math.Abs(b.g) / 2 : b.g);
            }
            p.PreampDb = -boost; // headroom for the largest single boost
            return new Preset { Name = name, BuiltIn = true, Settings = p };
        }

        private static Preset With(Preset preset, Action<Params> tweak) { tweak(preset.Settings); return preset; }

        private static void Compress(Params p, double threshold, double ratio, double attack, double release)
        {
            p.CompOn = 1; p.CompAutoMakeup = 1;
            p.CompThresholdDb = threshold; p.CompRatio = ratio; p.CompAttackMs = attack; p.CompReleaseMs = release;
        }

        public static List<Preset> BuiltIn() => new()
        {
            Make("Flat / Neutral"),
            Make("Studio Reference", (HP, 20, 0, 0.707), (PK, 3000, -1, 1), (HS, 10000, 0.5, 0.707)),
            Make("Bass Boost", (LS, 100, 6, 0.707), (PK, 300, -1.5, 1)),
            Make("Deep Bass", (HP, 25, 0, 0.707), (PK, 45, 7, 1.1), (LS, 90, 3, 0.707), (PK, 250, -2, 1)),
            Make("Vocal Clarity", (HP, 70, 0, 0.707), (PK, 250, -3, 1), (PK, 2800, 3.5, 0.9), (HS, 9000, 1.5, 0.707)),
            With(Make("Podcast", (HP, 80, 0, 0.707), (PK, 300, -2, 1), (PK, 3500, 3, 1)), p => Compress(p, -22, 3, 8, 150)),
            Make("Gaming", (PK, 60, 2, 1), (PK, 400, -2, 1), (PK, 2500, 3, 1.2), (PK, 6000, 3, 1.5)),
            Make("Movies", (LS, 80, 4, 0.707), (PK, 2000, 2, 0.8), (HS, 8000, 2, 0.707)),
            Make("Classical", (LS, 60, 1.5, 0.707), (PK, 3500, -1, 1), (HS, 12000, 2, 0.707)),
            Make("Jazz", (LS, 100, 3, 0.707), (PK, 600, -1, 1), (PK, 5000, 1.5, 1), (HS, 11000, 1.5, 0.707)),
            Make("Rock", (LS, 90, 4, 0.707), (PK, 500, -2.5, 0.9), (PK, 3000, 2, 1), (HS, 8000, 3, 0.707)),
            Make("Electronic", (PK, 55, 5, 1), (PK, 350, -2, 1), (PK, 5000, 1, 1), (HS, 10000, 3.5, 0.707)),
            Make("Acoustic", (HP, 40, 0, 0.707), (PK, 200, 1.5, 1), (PK, 2500, 1.5, 1), (HS, 12000, 2, 0.707)),
            Make("Speech Enhancement", (HP, 120, 0, 0.707), (PK, 1500, 3, 0.8), (PK, 3200, 4, 1.2), (HS, 9000, -2, 0.707)),
            With(Make("Night Listening", (HP, 45, 0, 0.707), (LS, 90, -3, 0.707), (PK, 2500, 1.5, 0.8)), p => Compress(p, -30, 4, 5, 250)),
            Make("Headphones", (LS, 105, 4, 0.707), (PK, 3000, -1.5, 1.4), (PK, 6500, -2, 3), (HS, 10000, 1, 0.707)),
            Make("Speakers", (HP, 35, 0, 0.707), (PK, 120, -2, 1.2), (Tilt, 1000, -1.5, 0.7)),
        };

        public static void GraphicLayout(Params p, int count)
        {
            double[] ten = { 31.5, 63, 125, 250, 500, 1000, 2000, 4000, 8000, 16000 };
            double[] fifteen = { 25, 40, 63, 100, 160, 250, 400, 630, 1000, 1600, 2500, 4000, 6300, 10000, 16000 };
            double[] thirtyOne = { 20, 25, 31.5, 40, 50, 63, 80, 100, 125, 160, 200, 250, 315, 400, 500, 630, 800, 1000, 1250,
                                   1600, 2000, 2500, 3150, 4000, 5000, 6300, 8000, 10000, 12500, 16000, 20000 };
            var f = count == 10 ? ten : count == 15 ? fifteen : thirtyOne;
            double q = count == 10 ? 1.41 : count == 15 ? 2.14 : 4.32;
            p.Bands = Enumerable.Range(0, Params.MaxBands)
                .Select(i => new Band { Enabled = i < f.Length ? 1 : 0, Type = PK, Freq = i < f.Length ? f[i] : 1000, Q = i < f.Length ? q : 1 })
                .ToArray();
        }
    }
}
