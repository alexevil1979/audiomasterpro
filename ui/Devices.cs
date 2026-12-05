// Read-only view of the Windows render endpoints.
using System;
using System.Collections.Generic;
using System.Linq;
using Microsoft.Win32;

namespace AudioMasterPro
{
    public sealed class AudioDevice
    {
        public string Id, Name, Format;
        public bool Installed;
        public override string ToString() => $"{(Installed ? "● " : "○ ")}{Name}   {Format}";
    }

    public static class Devices
    {
        public const string ApoClsid = "{6F1C2A7E-3B94-4E0D-9C51-8A7D2E4B90F3}";
        private const string Render = @"SOFTWARE\Microsoft\Windows\CurrentVersion\MMDevices\Audio\Render";

        public static List<AudioDevice> List()
        {
            var result = new List<AudioDevice>();
            using var root = RegistryKey.OpenBaseKey(RegistryHive.LocalMachine, RegistryView.Registry64).OpenSubKey(Render);
            if (root == null) return result;
            foreach (var id in root.GetSubKeyNames())
            {
                using var key = root.OpenSubKey(id);
                if (key?.GetValue("DeviceState") is not int state || state != 1) continue;
                using var props = key.OpenSubKey("Properties");
                using var fx = key.OpenSubKey("FxProperties");
                var name = $"{props?.GetValue("{a45c254e-df1c-4efd-8020-67d146a850e0},2")} — {props?.GetValue("{b3f8fa53-0004-438e-9003-51a46e139bfc},6")}";
                var format = "";
                // PROPVARIANT blob: 8 bytes of header, then WAVEFORMATEXTENSIBLE.
                if (props?.GetValue("{f19f064d-082c-4e27-bc73-6882a1bb8e4c},0") is byte[] blob && blob.Length >= 28)
                {
                    var bits = BitConverter.ToUInt16(blob, 22);
                    if (blob.Length >= 28 && BitConverter.ToUInt16(blob, 8) == 0xFFFE) bits = BitConverter.ToUInt16(blob, 26);
                    format = $"{BitConverter.ToUInt32(blob, 12) / 1000.0:0.#} кГц / {bits} бит / {BitConverter.ToUInt16(blob, 10)} кан.";
                }
                bool installed = fx != null && fx.GetValueNames().Any(v => string.Equals(fx.GetValue(v) as string, ApoClsid, StringComparison.OrdinalIgnoreCase));
                result.Add(new AudioDevice { Id = id, Name = name, Format = format, Installed = installed });
            }
            return result.OrderBy(d => d.Name).ToList();
        }
    }
}
