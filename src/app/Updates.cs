// Updates from the GitHub releases of rare-replay, like every Rare app: the installer is downloaded only
// from GitHub over HTTPS, its size and SHA-256 must match what GitHub published, then it runs silently.
using System;
using System.Diagnostics;
using System.IO;
using System.Net;
using System.Reflection;
using System.Security.Cryptography;
using System.Text.RegularExpressions;
using System.Web.Script.Serialization;
using Microsoft.Win32;

namespace RareReplay
{
    static class Updates
    {
        const string Repo = "1600miai-cmyk/rare-replay";
        const string UninstallKey = @"Software\Microsoft\Windows\CurrentVersion\Uninstall\RareReplay";
        const int MaximumInstallerBytes = 16 * 1024 * 1024;
        const int MaximumReleaseJsonChars = 512 * 1024;
        public static readonly Version CurrentVersion = new Version(Assembly.GetExecutingAssembly().GetName().Version.ToString(3));

        public sealed class Asset
        {
            public string name { get; set; }
            public long size { get; set; }
            public string digest { get; set; }
        }

        public sealed class Release
        {
            public string tag_name { get; set; }
            public Asset[] assets { get; set; }
            internal Version Version;
            internal Asset Installer;
        }

        /// <summary>The newer release, or null when this version is the latest.</summary>
        public static Release Latest()
        {
            var request = Request("https://api.github.com/repos/" + Repo + "/releases/latest");
            request.AllowAutoRedirect = false;
            request.Accept = "application/vnd.github+json";
            try
            {
                using (var response = request.GetResponse())
                using (var input = response.GetResponseStream())
                using (var reader = new StreamReader(input))
                {
                    var buffer = new char[MaximumReleaseJsonChars + 1];
                    int read = reader.ReadBlock(buffer, 0, buffer.Length);
                    if (read > MaximumReleaseJsonChars) throw new InvalidDataException("La réponse de GitHub est trop grande.");
                    return ParseRelease(new string(buffer, 0, read), CurrentVersion);
                }
            }
            catch (WebException error)
            {
                using (var response = error.Response as HttpWebResponse)
                    if (response != null && response.StatusCode == HttpStatusCode.NotFound)
                        throw new IOException("Aucune version publiée de Rare Replay n'est disponible.");
                throw new IOException("GitHub ne répond pas. Vérifie ta connexion.");
            }
        }

        internal static Release ParseRelease(string json, Version current)
        {
            var release = new JavaScriptSerializer { MaxJsonLength = MaximumReleaseJsonChars }.Deserialize<Release>(json);
            Version version;
            if (release == null || String.IsNullOrEmpty(release.tag_name) || release.tag_name[0] != 'v' ||
                !Version.TryParse(release.tag_name.Substring(1), out version) || version.Build < 0 ||
                version.Revision != -1 || release.tag_name != "v" + version)
                throw new InvalidDataException("La version publiée sur GitHub est invalide.");
            if (version <= current) return null;

            string expected = "RareReplay-Setup-" + version + ".exe";
            foreach (var asset in release.assets ?? new Asset[0])
            {
                if (asset != null && asset.name == expected && asset.size > 0 && asset.size <= MaximumInstallerBytes &&
                    Regex.IsMatch(asset.digest ?? "", @"\Asha256:[0-9a-fA-F]{64}\z"))
                {
                    release.Version = version;
                    release.Installer = asset;
                    return release;
                }
            }
            throw new InvalidDataException("La version publiée ne contient pas d'installeur vérifiable.");
        }

        static HttpWebRequest Request(string url)
        {
            ServicePointManager.SecurityProtocol = SecurityProtocolType.Tls12;
            var request = WebRequest.CreateHttp(url);
            request.UserAgent = "RareReplay/" + CurrentVersion;
            request.Timeout = request.ReadWriteTimeout = 15000;
            return request;
        }

        /// <summary>The uninstaller Windows lists for Rare Replay, only if it sits in this program's folder.</summary>
        public static string InstalledUninstaller()
        {
            using (var key = Registry.CurrentUser.OpenSubKey(UninstallKey))
            {
                string command = key == null ? null : key.GetValue("UninstallString") as string;
                if (String.IsNullOrEmpty(command)) return null;
                string path = command.Trim().Trim('"');
                string folder = AppDomain.CurrentDomain.BaseDirectory.TrimEnd('\\', '/');
                try
                {
                    if (!String.Equals(Path.GetDirectoryName(path), folder, StringComparison.OrdinalIgnoreCase)) return null;
                }
                catch (ArgumentException) { return null; }                 // not a path at all
                catch (PathTooLongException) { return null; }
                if (!path.EndsWith(".exe", StringComparison.OrdinalIgnoreCase)) return null;
                return File.Exists(path) ? path : null;
            }
        }

        // The hosts GitHub serves release files from, and nothing else on githubusercontent.com.
        static readonly string[] AssetHosts = { "github.com", "objects.githubusercontent.com", "release-assets.githubusercontent.com" };

        /// <summary>Removes installers that earlier updates downloaded: they cannot delete themselves while running.</summary>
        public static void CleanOldDownloads()
        {
            try
            {
                foreach (var dir in Directory.GetDirectories(Path.GetTempPath(), "RareReplay-*"))
                {
                    if (Directory.GetLastWriteTimeUtc(dir) > DateTime.UtcNow.AddMinutes(-10)) continue;
                    try { Directory.Delete(dir, true); }
                    catch (IOException) { }
                    catch (UnauthorizedAccessException) { }
                }
            }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }

        /// <summary>A downloaded installer, checked against GitHub's size and SHA-256, held open until it runs.</summary>
        internal sealed class Package : IDisposable
        {
            readonly string folder, path;
            FileStream verified;
            bool launched;

            public Package(Release release)
            {
                var asset = release.Installer;
                folder = Path.Combine(Path.GetTempPath(), "RareReplay-" + Guid.NewGuid().ToString("N"));
                path = Path.Combine(folder, asset.name);
                Directory.CreateDirectory(folder);
                try
                {
                    var request = Request("https://github.com/" + Repo + "/releases/download/" + release.tag_name + "/" + asset.name);
                    using (var response = request.GetResponse())
                    {
                        var uri = response.ResponseUri;
                        if (uri.Scheme != Uri.UriSchemeHttps || Array.IndexOf(AssetHosts, uri.Host.ToLowerInvariant()) < 0)
                            throw new InvalidDataException("L'installeur ne provient pas de GitHub.");
                        using (var input = response.GetResponseStream())
                        using (var output = new FileStream(path, FileMode.CreateNew, FileAccess.Write, FileShare.None))
                        {
                            var buffer = new byte[32768];
                            int count;
                            while ((count = input.Read(buffer, 0, buffer.Length)) != 0)
                            {
                                if (output.Position + count > asset.size)
                                    throw new InvalidDataException("La taille de l'installeur est incorrecte.");
                                output.Write(buffer, 0, count);
                            }
                            if (output.Position != asset.size)
                                throw new InvalidDataException("Le téléchargement de l'installeur est incomplet.");
                        }
                    }
                    // Kept open without write sharing: nothing can swap the file between the check and the launch.
                    verified = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read);
                    using (var hash = SHA256.Create())
                    {
                        string digest = "sha256:" + BitConverter.ToString(hash.ComputeHash(verified)).Replace("-", "");
                        if (!String.Equals(digest, asset.digest, StringComparison.OrdinalIgnoreCase))
                            throw new InvalidDataException("L'empreinte de l'installeur est incorrecte.");
                    }
                }
                catch
                {
                    Dispose();
                    throw;
                }
            }

            public void Launch(int pid)
            {
                Start(path, "/S /UPDATEPID=" + pid);
                launched = true;
            }

            public void Dispose()
            {
                if (verified != null) verified.Dispose();
                if (launched) return;
                try
                {
                    File.Delete(path);
                    Directory.Delete(folder);
                }
                catch (IOException) { }
                catch (UnauthorizedAccessException) { }
            }
        }

        public static void Start(string executable, string arguments)
        {
            var info = new ProcessStartInfo(executable, arguments)
            {
                UseShellExecute = false,
                WorkingDirectory = Environment.SystemDirectory          // never a folder others can write to
            };
            using (var process = Process.Start(info))
                if (process == null) throw new IOException("Rare Replay n'a pas pu lancer " + Path.GetFileName(executable) + ".");
        }
    }
}
