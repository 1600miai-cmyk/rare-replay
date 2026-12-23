// What the window reads about NVIDIA Instant Replay, and how it talks to the guard.
// The guard (src/guard/guard.c) does the same reading in C; both agree on these files and names.
using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text.RegularExpressions;
using System.Threading;

namespace RareReplay
{
    static class Nvidia
    {
        static readonly string SettingsFile = Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            @"NVIDIA Corporation\NVIDIA Overlay\ShareSettings.json");
        const int MaxSettingsBytes = 64 * 1024;
        static readonly byte[] DefaultHotkey = { 0x12, 0x10, 0x79 }; // Alt+Shift+F10

        [DllImport("user32.dll", SetLastError = true)]
        static extern uint SendInput(uint count, Input[] inputs, int size);

        [StructLayout(LayoutKind.Sequential)]
        struct Input
        {
            public uint type;
            public KeyboardInput ki;
            readonly long padding; // INPUT is a union: its size is the mouse input's
        }

        [StructLayout(LayoutKind.Sequential)]
        struct KeyboardInput
        {
            public ushort vk, scan;
            public uint flags, time;
            public IntPtr extra;
        }

        public static string ReadSettings()
        {
            try
            {
                using (var stream = new FileStream(SettingsFile, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                {
                    var buffer = new byte[Math.Min(stream.Length, MaxSettingsBytes)];
                    int read = stream.Read(buffer, 0, buffer.Length);
                    return System.Text.Encoding.UTF8.GetString(buffer, 0, read);
                }
            }
            catch (IOException) { return null; }
            catch (UnauthorizedAccessException) { return null; }
        }

        /// <summary>
        /// The capture log says what NVIDIA really does; the settings only hold the user's switch.
        /// Null when NVIDIA is not running or neither has an answer.
        /// </summary>
        public static bool? ReplayState(string json, CaptureLog log)
        {
            if (!IsOverlayRunning()) return null;
            if (log.DvrActive != null) return log.DvrActive;
            Match m = json == null ? Match.Empty : Regex.Match(json, "\"irEnabled\"\\s*:\\s*(true|false)");
            return m.Success ? m.Groups[1].Value == "true" : (bool?)null;
        }

        static bool IsModifier(int vk) { return vk == 0x10 || vk == 0x11 || vk == 0x12; }

        static bool IsAllowed(int vk)
        {
            return IsModifier(vk) || (vk >= 0x30 && vk <= 0x39) || (vk >= 0x41 && vk <= 0x5A) || (vk >= 0x70 && vk <= 0x87);
        }

        /// <summary>Same rules as the guard: modifiers, then one letter, digit or F-key; otherwise Alt+Shift+F10.</summary>
        public static byte[] ReadHotkey(string json)
        {
            // Numbers separated by single commas, as guard.c reads them: "1 2" and a trailing comma are refused.
            Match m = json == null ? Match.Empty
                : Regex.Match(json, "\"DVRToggle\"\\s*:\\s*\\[\\s*(\\d{1,3}(?:\\s*,\\s*\\d{1,3}){1,3})\\s*\\]");
            if (!m.Success) return DefaultHotkey;
            int[] keys = m.Groups[1].Value.Split(',').Select(x => int.Parse(x.Trim())).ToArray();
            int key = keys[keys.Length - 1];
            bool closesWindows = keys.Length == 2 && (key == 0x73 || key == 'W' || key == 'Q');
            bool valid = keys.All(IsAllowed) && keys.Take(keys.Length - 1).All(IsModifier) && !IsModifier(key) && !closesWindows;
            return valid ? keys.Select(k => (byte)k).ToArray() : DefaultHotkey;
        }

        public static string HotkeyLabel(byte[] keys) { return string.Join(" + ", keys.Select(KeyName)); }

        static string KeyName(byte vk)
        {
            switch (vk)
            {
                case 0x10: return "Shift";
                case 0x11: return "Ctrl";
                case 0x12: return "Alt";
            }
            if (vk >= 0x70 && vk <= 0x87) return "F" + (vk - 0x6F);
            return ((char)vk).ToString();
        }

        public static bool IsOverlayRunning()
        {
            Process[] overlays = Process.GetProcessesByName("NVIDIA Overlay");
            foreach (var p in overlays) p.Dispose();
            return overlays.Length > 0;
        }

        public static void PressHotkey(byte[] keys)
        {
            var inputs = new Input[keys.Length * 2];
            for (int i = 0; i < keys.Length; i++)
            {
                inputs[i].type = 1;
                inputs[i].ki.vk = keys[i];
                int up = inputs.Length - 1 - i;
                inputs[up].type = 1;
                inputs[up].ki.vk = keys[i];
                inputs[up].ki.flags = 2; // KEYEVENTF_KEYUP
            }
            SendInput((uint)inputs.Length, inputs, Marshal.SizeOf(typeof(Input)));
        }
    }

    /// <summary>
    /// Follows NVIDIA's capture log and remembers its last "DVR Active" line.
    /// Each Update reads only the bytes appended since the previous one.
    /// </summary>
    sealed class CaptureLog
    {
        public static readonly string NvidiaPath = Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData),
            @"NVIDIA Corporation\ShadowPlay\CaptureCore.log");
        static readonly byte[] Marker = System.Text.Encoding.ASCII.GetBytes("DVR Active = ");
        const long MaxScanBytes = 8L * 1024 * 1024;
        readonly string path, oldPath;
        readonly byte[] buffer = new byte[64 * 1024];
        long offset;
        ulong fileId;

        [StructLayout(LayoutKind.Sequential)]
        struct FileInformation
        {
            public uint Attributes;
            public System.Runtime.InteropServices.ComTypes.FILETIME Created, Accessed, Written;
            public uint Volume, SizeHigh, SizeLow, Links, IndexHigh, IndexLow;
        }

        [DllImport("kernel32.dll")]
        static extern bool GetFileInformationByHandle(Microsoft.Win32.SafeHandles.SafeFileHandle file, out FileInformation information);

        public CaptureLog(string path)
        {
            this.path = path;
            oldPath = Path.ChangeExtension(path, ".old");
        }

        public bool? DvrActive { get; private set; }

        public void Update()
        {
            if (IsAnotherFile())
            {
                // First read, or NVIDIA renamed the log to CaptureCore.old: the latest state may only be there.
                long start = 0;
                Apply(Scan(oldPath, ref start));
                offset = 0;
            }
            Apply(Scan(path, ref offset));
        }

        void Apply(bool? state) { if (state != null) DvrActive = state; }

        // While the window is minimized the new log can outgrow the old one: its identity tells, not only its length.
        bool IsAnotherFile()
        {
            try
            {
                using (var stream = Open(path))
                {
                    FileInformation information;
                    GetFileInformationByHandle(stream.SafeFileHandle, out information);
                    ulong id = ((ulong)information.IndexHigh << 32) | information.IndexLow;
                    bool changed = id != fileId || stream.Length < offset;
                    fileId = id;
                    return changed;
                }
            }
            catch (IOException) { return false; }
            catch (UnauthorizedAccessException) { return false; }
        }

        static FileStream Open(string file)
        {
            return new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete, 1);
        }

        bool? Scan(string file, ref long position)
        {
            bool? last = null;
            try
            {
                using (var stream = Open(file))
                {
                    long length = stream.Length;
                    if (length < position) position = 0; // NVIDIA rotated the log
                    if (length - position > MaxScanBytes) position = length - MaxScanBytes;
                    while (true)
                    {
                        stream.Position = position;
                        int got = stream.Read(buffer, 0, buffer.Length);
                        if (got == 0) break;
                        int end = Array.LastIndexOf(buffer, (byte)'\n', got - 1) + 1;
                        bool? state = LastState(end);
                        if (state != null) last = state;
                        if (end == 0)
                        {
                            if (got < buffer.Length) break;
                            end = got;
                        }
                        position += end;
                        if (got < buffer.Length) break;
                    }
                }
            }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
            return last;
        }

        bool? LastState(int end)
        {
            for (int i = end - Marker.Length - 1; i >= 0; i--)
            {
                int j = 0;
                while (j < Marker.Length && buffer[i + j] == Marker[j]) j++;
                if (j == Marker.Length) return buffer[i + Marker.Length] == (byte)'t';
            }
            return null;
        }
    }

    /// <summary>The guard runs on its own; the window only checks it, asks it to stop, or starts it.</summary>
    static class Guard
    {
        const string MutexName = @"Local\RareReplayGuard";
        const string QuitEventName = @"Local\RareReplayGuard.Quit";
        public const string RunKey = @"Software\Microsoft\Windows\CurrentVersion\Run";
        public const string RunValue = "RareReplay";
        public const string ReEnabledMarker = "Instant Replay re-enabled";

        public static readonly string Dir = AppDomain.CurrentDomain.BaseDirectory;
        public static readonly string Exe = Path.Combine(Dir, "RareReplayGuard.exe");
        public static readonly string LogFile = Path.Combine(Dir, "RareReplayGuard.log");

        /// <summary>The guard's mutex exists and this folder's RareReplayGuard.exe runs: a name alone proves nothing.</summary>
        public static bool IsRunning()
        {
            Mutex mutex;
            if (!Mutex.TryOpenExisting(MutexName, System.Security.AccessControl.MutexRights.Synchronize, out mutex)) return false;
            mutex.Dispose();
            bool found = false;
            foreach (var process in System.Diagnostics.Process.GetProcessesByName("RareReplayGuard"))
            {
                using (process)
                {
                    try { found |= String.Equals(process.MainModule.FileName, Exe, StringComparison.OrdinalIgnoreCase); }
                    catch (System.ComponentModel.Win32Exception) { }
                    catch (InvalidOperationException) { }
                }
            }
            return found;
        }

        public static void Stop()
        {
            EventWaitHandle quit;
            if (!EventWaitHandle.TryOpenExisting(QuitEventName, System.Security.AccessControl.EventWaitHandleRights.Modify, out quit)) return;
            using (quit) quit.Set();
        }

        public static void Start()
        {
            if (!File.Exists(Exe)) throw new FileNotFoundException("RareReplayGuard.exe est introuvable. Réinstalle Rare Replay.");
            Updates.Start(Exe, "");
        }
    }
}
