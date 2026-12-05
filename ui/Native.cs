// Mirror of src/dsp/Params.h and the C ABI in src/api/Api.cpp.
using System.Runtime.InteropServices;

namespace AudioMasterPro
{
    [StructLayout(LayoutKind.Sequential)]
    public struct Band
    {
        public int Enabled, Type;
        public double Freq, GainDb, Q;
    }

    [StructLayout(LayoutKind.Sequential)]
    public sealed class Params
    {
        public const int MaxBands = 32;
        public uint Version;
        public int Bypass;
        public double PreampDb, MasterDb;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = MaxBands)] public Band[] Bands = new Band[MaxBands];
        public int CompOn, CompAutoMakeup;
        public double CompThresholdDb, CompRatio, CompAttackMs, CompReleaseMs, CompKneeDb, CompMakeupDb;
        public int GateOn, GateReserved;
        public double GateThresholdDb, GateRatio, GateAttackMs, GateReleaseMs, GateHoldMs;
        public int SwapChannels, Mono;
        public double Width, Balance, MidDb, SideDb;
        public int LimiterOn, LimiterTruePeak;
        public double LimiterCeilingDb, LimiterDriveDb, LimiterReleaseMs;
        public int ConvOn, ConvReserved;
        public double ConvGainDb;
        public ulong IrId;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct Meters
    {
        public float InPeakL, InPeakR, OutPeakL, OutPeakR, OutRmsL, OutRmsR, TruePeak;
        public float Correlation, CompReductionDb, GateReductionDb, LimiterReductionDb;
        public float SampleRate;
        public uint Channels, Blocks;
        public float Load;
        public uint NonFinite;
        public float LufsMomentary, LufsShort, LufsIntegrated;
        public uint IrTaps, IrTruncated;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct IrInfo
    {
        public ulong Id;
        public uint Frames, Channels, SampleRate, Reserved;
        public double PeakDb;
    }

    internal static class Native
    {
        [DllImport("AudioMasterDsp.dll", CharSet = CharSet.Unicode)] public static extern int ampImportIr(string path, out IrInfo info);
        private const string Dll = "AudioMasterDsp.dll";
        [DllImport(Dll)] public static extern int ampParamsSize();
        [DllImport(Dll)] public static extern int ampMetersSize();
        [DllImport(Dll)] public static extern void ampDefaults([In, Out] Params p);
        [DllImport(Dll)] public static extern void ampResponse([In] Params p, double fs, double[] freqs, int count, int band, [Out] double[] db);
        [DllImport(Dll, CharSet = CharSet.Unicode)] public static extern int ampApply([In] Params p, string device);
        [DllImport(Dll, CharSet = CharSet.Unicode)] public static extern int ampPush([In] Params p, string device);
        [DllImport(Dll, CharSet = CharSet.Unicode)] public static extern void ampForget(string device);
        [DllImport(Dll, CharSet = CharSet.Unicode)] public static extern int ampMeters(string device, out Meters m);
        [DllImport(Dll, CharSet = CharSet.Unicode)] public static extern int ampSpectrum(string device, [Out] float[] samples, int count);

        [DllImport(Dll, CharSet = CharSet.Unicode)] public static extern int ampScope(string device, [Out] float[] pairs, int frames);
        [DllImport(Dll, CharSet = CharSet.Unicode)] public static extern void ampResetLoudness(string device);

        public static Params Defaults()
        {
            var p = new Params();
            ampDefaults(p);
            return p;
        }
    }
}
