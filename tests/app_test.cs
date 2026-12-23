// Tests what the window reads: NVIDIA's capture log (on temporary files), the shortcut and the update check.
using System;
using System.IO;
using System.Linq;

namespace RareReplay
{
    static class AppTest
    {
        static int failures;

        static void Check(bool condition, string name)
        {
            Console.WriteLine((condition ? "ok    " : "FAIL  ") + name);
            if (!condition) failures++;
        }

        static int Main()
        {
            string folder = Path.Combine(Path.GetTempPath(), "RareReplayTest-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(folder);
            string log = Path.Combine(folder, "CaptureCore.log"), old = Path.Combine(folder, "CaptureCore.old");
            try { FollowLog(log, old); }
            finally
            {
                File.Delete(log);
                File.Delete(old);
                Directory.Delete(folder);
            }
            Shortcut();
            UpdateCheck();
            Console.WriteLine(failures == 0 ? "all tests passed" : failures + " test(s) failed");
            return failures == 0 ? 0 : 1;
        }

        static void FollowLog(string log, string old)
        {
            const string on = "[1] DVR Active = true\n", off = "[1] DVR Active = false\n";
            string noise = String.Concat(Enumerable.Repeat("[1] CCaptureSession: something else\n", 20));

            File.WriteAllText(old, on);
            File.WriteAllText(log, noise);
            var capture = new CaptureLog(log);
            capture.Update();
            Check(capture.DvrActive == true, "just after a rotation the state comes from the old log");
            File.AppendAllText(log, off);
            capture.Update();
            Check(capture.DvrActive == false, "a new line is read");
            File.AppendAllText(log, "[1] DVR Active = tr");
            capture.Update();
            Check(capture.DvrActive == false, "a half-written line waits");
            File.AppendAllText(log, "ue\n");
            capture.Update();
            Check(capture.DvrActive == true, "the finished line is read");

            File.AppendAllText(log, off);
            File.Delete(old);
            File.Move(log, old);
            File.WriteAllText(log, noise.Substring(0, 36));
            capture.Update();
            Check(capture.DvrActive == false, "the end of a rotated log is read");

            File.Delete(old);
            File.Move(log, old);
            File.WriteAllText(log, on + noise + noise);
            capture.Update();
            Check(capture.DvrActive == true, "a new log already longer than the old one is read from its start");
        }

        static string Hotkey(string keys) { return Nvidia.HotkeyLabel(Nvidia.ReadHotkey("{\"DVRToggle\": [" + keys + "]}")); }

        static void Shortcut()
        {
            Check(Hotkey("17, 16, 82") == "Ctrl + Shift + R", "the NVIDIA shortcut is read");
            Check(new[] { "", "121", "18, 115", "17, 87", "18, 13", "18, 121,", "18, 121, 16" }
                .All(keys => Hotkey(keys) == "Alt + Shift + F10"), "unsafe shortcuts fall back to the default one");
        }

        static string Release(string tag, string name, string digest)
        {
            return "{\"tag_name\":\"" + tag + "\",\"assets\":[{\"name\":\"" + name + "\",\"size\":1000,\"digest\":\"" + digest + "\"}]}";
        }

        static bool Refused(string json)
        {
            try { Updates.ParseRelease(json, new Version(1, 0, 0)); return false; }
            catch (InvalidDataException) { return true; }
        }

        static void UpdateCheck()
        {
            string digest = "sha256:" + new string('a', 64);
            const string installer = "RareReplay-Setup-1.0.1.exe";
            var next = Updates.ParseRelease(Release("v1.0.1", installer, digest), new Version(1, 0, 0));
            Check(next != null && next.Version == new Version(1, 0, 1), "a later version is offered");
            Check(Updates.ParseRelease(Release("v1.0.0", "RareReplay-Setup-1.0.0.exe", digest), new Version(1, 0, 0)) == null, "the same version is up to date");
            Check(Refused(Release("v1.0.1", "Other.exe", digest)) && Refused(Release("v1.0.1", installer, "")) &&
                  Refused(Release("1.0.1", installer, digest)), "a release that cannot be verified is refused");
        }
    }
}
