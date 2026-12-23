// Rare Replay window: shows whether Instant Replay is on and controls the background guard.
// It only reads and asks; the guard (RareReplayGuard.exe) does the work and keeps going when this closes.
using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Shapes;
using System.Windows.Threading;
using Microsoft.Win32;

namespace RareReplay
{
    static class App
    {
        // Same name as REG_NAME in installer/app.nsi: the installer waits until no window holds it.
        const string WindowMutex = @"Local\RareReplay";

        [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr hWnd);
        [DllImport("user32.dll")] static extern bool ShowWindowAsync(IntPtr hWnd, int cmd);

        [STAThread]
        static void Main()
        {
            bool isOnlyInstance;
            using (var mutex = new Mutex(true, WindowMutex, out isOnlyInstance))
            {
                if (!isOnlyInstance)
                {
                    FocusOtherInstance();
                    return;
                }
                // Software rendering: no Direct3D device for a static window, tens of MB less.
                RenderOptions.ProcessRenderMode = RenderMode.SoftwareOnly;
                ThreadPool.QueueUserWorkItem(_ => Updates.CleanOldDownloads());
                var app = new Application { ShutdownMode = ShutdownMode.OnMainWindowClose };
                app.Run(new MainController().Window);
                mutex.ReleaseMutex();
            }
        }

        static void FocusOtherInstance()
        {
            using (Process self = Process.GetCurrentProcess())
            {
                foreach (Process p in Process.GetProcessesByName(self.ProcessName))
                {
                    if (p.Id != self.Id && p.MainWindowHandle != IntPtr.Zero)
                    {
                        ShowWindowAsync(p.MainWindowHandle, 9); // SW_RESTORE
                        SetForegroundWindow(p.MainWindowHandle);
                    }
                    p.Dispose();
                }
            }
        }
    }

    sealed class MainController
    {
        static readonly TimeSpan RefreshInterval = TimeSpan.FromSeconds(3);
        static readonly Brush OffInk = Frozen(Color.FromRgb(0x5A, 0x5A, 0x5A));

        public readonly Window Window;
        readonly DispatcherTimer refreshTimer;
        readonly CaptureLog capture = new CaptureLog(CaptureLog.NvidiaPath);
        bool updatingStartupBox;
        Updates.Release availableUpdate;

        [DllImport("psapi.dll")] static extern bool EmptyWorkingSet(IntPtr process);

        static Brush Frozen(Color color)
        {
            var brush = new SolidColorBrush(color);
            brush.Freeze();
            return brush;
        }

        public MainController()
        {
            var assembly = Assembly.GetExecutingAssembly();
            using (Stream xaml = assembly.GetManifestResourceStream("Main.xaml"))
                Window = (Window)System.Windows.Markup.XamlReader.Load(xaml);
            using (Stream icon = assembly.GetManifestResourceStream("RareReplay.ico"))
                Window.Icon = BitmapFrame.Create(icon, BitmapCreateOptions.None, BitmapCacheOption.OnLoad);

            Find<TextBlock>("VersionLabel").Text = "Version " + Updates.CurrentVersion;
            Find<FrameworkElement>("TitleBar").MouseLeftButtonDown += delegate { Window.DragMove(); };
            Find<Button>("MinimizeButton").Click += delegate { Window.WindowState = WindowState.Minimized; };
            Find<Button>("CloseButton").Click += delegate { Window.Close(); };
            Find<Button>("PowerButton").Click += delegate { Guarded(ToggleGuard); };
            Find<Button>("EnableNowButton").Click += delegate { EnableNow(); };
            Find<Button>("CheckUpdates").Click += async delegate { await UpdateClicked(); };
            Find<Button>("UninstallButton").Click += delegate { Guarded(Uninstall); };
            Find<CheckBox>("StartupBox").Checked += delegate { SetStartup(true); };
            Find<CheckBox>("StartupBox").Unchecked += delegate { SetStartup(false); };
            Find<Button>("UninstallButton").IsEnabled = Updates.InstalledUninstaller() != null;

            // Refresh only while the window can be seen; a minimized window costs nothing.
            refreshTimer = new DispatcherTimer(DispatcherPriority.Background) { Interval = RefreshInterval };
            refreshTimer.Tick += delegate { Refresh(); };
            Window.Loaded += delegate { Refresh(); refreshTimer.Start(); };
            Window.Activated += delegate { Refresh(); };
            Window.StateChanged += delegate { OnStateChanged(); };
            Window.Closed += delegate { refreshTimer.Stop(); };
        }

        T Find<T>(string name) where T : class { return (T)Window.FindName(name); }

        void OnStateChanged()
        {
            if (Window.WindowState == WindowState.Minimized)
            {
                refreshTimer.Stop();
                using (Process self = Process.GetCurrentProcess()) EmptyWorkingSet(self.Handle);
            }
            else
            {
                Refresh();
                refreshTimer.Start();
            }
        }

        void Guarded(Action action)
        {
            try { action(); }
            catch (Exception e)
            {
                if (!IsExpected(e)) throw;
                MessageBox.Show(Window, e.Message, "Rare Replay", MessageBoxButton.OK, MessageBoxImage.Warning);
            }
        }

        // Failures a person can act on (network, files, a missing program); anything else is a bug and crashes loudly.
        static bool IsExpected(Exception e)
        {
            return e is IOException || e is UnauthorizedAccessException || e is System.Net.WebException ||
                   e is System.ComponentModel.Win32Exception || e is ArgumentException || e is InvalidOperationException;
        }

        void Refresh()
        {
            string json = Nvidia.ReadSettings();
            capture.Update();
            bool? replayOn = Nvidia.ReplayState(json, capture);
            bool guardOn = Guard.IsRunning();

            ShowReplayState(replayOn, guardOn);
            Find<Button>("PowerButton").Content = guardOn ? "Mettre en pause" : "Reprendre";
            Find<Button>("EnableNowButton").IsEnabled = replayOn == false;
            Find<TextBlock>("HotkeyValue").Text = Nvidia.HotkeyLabel(Nvidia.ReadHotkey(json));
            Find<TextBlock>("CountValue").Text = DescribeReEnables();

            updatingStartupBox = true;
            Find<CheckBox>("StartupBox").IsChecked = IsStartupEnabled();
            updatingStartupBox = false;
        }

        void ShowReplayState(bool? replayOn, bool guardOn)
        {
            string heading, value;
            if (replayOn == true) { heading = "Instant Replay actif"; value = "ON"; }
            else if (replayOn == false) { heading = "Instant Replay coupé"; value = "OFF"; }
            else { heading = "En attente de l'app NVIDIA"; value = "—"; }

            string status;
            if (!guardOn) status = "Protection en pause jusqu'au prochain démarrage";
            else if (replayOn == false) status = "Réactivation en cours…";
            else status = "Protégé : réactivé tout seul si NVIDIA le coupe";

            Find<TextBlock>("StatusHeading").Text = heading;
            Find<TextBlock>("Status").Text = status;
            Find<TextBlock>("StateValue").Text = value;
            Find<Ellipse>("StateDot").Fill = replayOn == true ? Brushes.White : OffInk;
        }

        static string DescribeReEnables()
        {
            string[] lines;
            try
            {
                if (!File.Exists(Guard.LogFile)) return "Aucune";
                using (var stream = new FileStream(Guard.LogFile, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                using (var reader = new StreamReader(stream))
                    lines = reader.ReadToEnd().Split(new[] { '\r', '\n' }, StringSplitOptions.RemoveEmptyEntries);
            }
            catch (IOException) { return "—"; }

            DateTime[] times = lines
                .Where(l => l.EndsWith(Guard.ReEnabledMarker, StringComparison.Ordinal) && l.Length >= 19)
                .Select(l => { DateTime t; return DateTime.TryParse(l.Substring(0, 19), out t) ? t : DateTime.MinValue; })
                .Where(t => t != DateTime.MinValue)
                .ToArray();
            if (times.Length == 0) return "Aucune";

            DateTime last = times.Max();
            int today = times.Count(t => t.Date == DateTime.Today);
            string when = last.Date == DateTime.Today ? last.ToString("HH:mm") : last.ToString("dd/MM HH:mm");
            return today + " aujourd'hui  ·  dernière " + when;
        }

        void ToggleGuard()
        {
            if (Guard.IsRunning())
            {
                Guard.Stop();
                for (int i = 0; i < 20 && Guard.IsRunning(); i++) Thread.Sleep(50);
            }
            else
            {
                Guard.Start();
                for (int i = 0; i < 20 && !Guard.IsRunning(); i++) Thread.Sleep(50);
            }
            Refresh();
        }

        void EnableNow()
        {
            string json = Nvidia.ReadSettings();
            capture.Update();
            if (Nvidia.ReplayState(json, capture) != false) return;
            Nvidia.PressHotkey(Nvidia.ReadHotkey(json));
        }

        static bool IsStartupEnabled()
        {
            using (RegistryKey run = Registry.CurrentUser.OpenSubKey(Guard.RunKey))
                return run != null && run.GetValue(Guard.RunValue) != null;
        }

        void SetStartup(bool enabled)
        {
            if (updatingStartupBox) return;
            using (RegistryKey run = Registry.CurrentUser.CreateSubKey(Guard.RunKey))
            {
                if (enabled) run.SetValue(Guard.RunValue, "\"" + Guard.Exe + "\"");
                else run.DeleteValue(Guard.RunValue, false);
            }
        }

        async Task UpdateClicked()
        {
            var button = Find<Button>("CheckUpdates");
            var message = Find<TextBlock>("UpdateMessage");
            button.IsEnabled = false;
            message.Visibility = Visibility.Visible;
            try
            {
                if (availableUpdate == null)
                {
                    message.Text = "Recherche d'une mise à jour…";
                    availableUpdate = await Task.Run(() => Updates.Latest());
                    if (availableUpdate == null)
                    {
                        message.Text = "Rare Replay est à jour.";
                        return;
                    }
                    button.Content = "Installer la version " + availableUpdate.Version;
                    message.Text = "La version " + availableUpdate.Version + " est disponible.";
                    return;
                }

                message.Text = "Téléchargement et vérification…";
                var release = availableUpdate;
                using (var package = await Task.Run(() => new Updates.Package(release)))
                {
                    using (Process self = Process.GetCurrentProcess()) package.Launch(self.Id);
                }
                Application.Current.Shutdown(); // the installer waits for this window, then reopens it
            }
            catch (Exception e)
            {
                if (!IsExpected(e)) throw;
                message.Text = e.Message;
            }
            finally
            {
                button.IsEnabled = true;
            }
        }

        void Uninstall()
        {
            string uninstaller = Updates.InstalledUninstaller();
            if (uninstaller == null) throw new IOException("Le désinstalleur est introuvable. Réinstalle Rare Replay.");
            Find<ToggleButton>("InfoButton").IsChecked = false;
            Updates.Start(uninstaller, "");
            Window.Close(); // the uninstaller needs this window closed
        }
    }
}
