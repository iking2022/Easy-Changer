using System;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;

namespace EasyChangerSetup
{
    // A version can be republished. Compare the build number only within one version.
    internal sealed class Package
    {
        internal readonly Version Version;
        internal readonly long Build;
        internal readonly Assembly Resources;
        internal readonly byte[] Installer;

        internal static Package Local()
        {
            var current = Assembly.GetExecutingAssembly();
            return new Package(new Version(ReleaseInfo.Version), ReleaseInfo.Build, current, File.ReadAllBytes(current.Location));
        }

        Package(Version version, long build, Assembly resources, byte[] installer)
        {
            Version = version;
            Build = build;
            Resources = resources;
            Installer = installer;
        }

        internal static bool Newer(Version version, long build, Version installed, long installedBuild)
        {
            return version > installed || (version == installed && build > installedBuild);
        }

        internal const int Limit = 32 * 1024 * 1024;

        // The signed part has exactly five ASCII lines with LF separators and no final LF.
        internal static async Task<Package> Check(byte[] manifest, Func<string, int, Task<byte[]>> download,
                                                  long installedBuild = ReleaseInfo.Build)
        {
            if (manifest.Length > 1024) throw new InvalidDataException();
            var parts = Setup.Utf8.GetString(manifest).Split('\n');
            if (parts.Length != 6 || parts[0] != "EasyChanger-v1") throw new InvalidDataException();
            byte[] message = Setup.Utf8.GetBytes(String.Join("\n", parts, 0, 5));
            using (var key = CngKey.Import(Convert.FromBase64String(ReleaseInfo.PublicKey), CngKeyBlobFormat.EccPublicBlob))
            using (var verifier = new ECDsaCng(key))
            using (var sha = SHA256.Create())
            {
                if (!verifier.VerifyHash(sha.ComputeHash(message), Convert.FromBase64String(parts[5])))
                    throw new InvalidDataException("Подпись обновления не совпадает.");
                if (!Regex.IsMatch(parts[1], @"\A[0-9]+\.[0-9]+\.[0-9]+\z")) throw new InvalidDataException();
                var version = new Version(parts[1]);
                long build = Int64.Parse(parts[2], NumberStyles.None, CultureInfo.InvariantCulture);
                int length = Int32.Parse(parts[3], NumberStyles.None, CultureInfo.InvariantCulture);
                if (length <= 0 || length > Limit || build <= 0) throw new InvalidDataException();
                if (!Newer(version, build, new Version(ReleaseInfo.Version), installedBuild)) return null;

                byte[] exe = await download("download/v" + version + "/" + Updates.SetupName, length).ConfigureAwait(false);
                if (exe.Length != length || BitConverter.ToString(sha.ComputeHash(exe)).Replace("-", "") != parts[4])
                    throw new InvalidDataException("Файл обновления повреждён.");
                // Read embedded resources only. Do not execute the downloaded entry point.
                var resources = Assembly.ReflectionOnlyLoad(exe);
                if (resources.GetName().Version.ToString(3) != version.ToString())
                    throw new InvalidDataException("Версия установщика не совпадает.");
                return new Package(version, build, resources, exe);
            }
        }
    }

    internal static class Updates
    {
        internal const string SetupName = "EasyChanger-Setup.exe";
        internal const string StateName = "easychanger.update";
        internal const string MutexName = @"Local\EasyChangerSetup";
        const string ReleaseRoot = "https://github.com/iking2022/Easy-Changer/releases/";
        static readonly string[] Hosts = { "github.com", "release-assets.githubusercontent.com",
            "objects.githubusercontent.com", "github-releases.githubusercontent.com" };

        static async Task<byte[]> Download(string path, int limit)
        {
            using (var client = new HttpClient(new HttpClientHandler { AllowAutoRedirect = false }))
            using (var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(limit == 1024 ? 6 : 60)))
            {
                client.MaxResponseContentBufferSize = limit;
                client.DefaultRequestHeaders.UserAgent.ParseAdd("EasyChanger/" + ReleaseInfo.Version);
                client.DefaultRequestHeaders.CacheControl = new System.Net.Http.Headers.CacheControlHeaderValue { NoCache = true };
                Uri url = new Uri(ReleaseRoot + path);
                for (int hop = 0; hop < 5; hop++)
                {
                    if (url.Scheme != Uri.UriSchemeHttps || !url.IsDefaultPort || !Hosts.Contains(url.Host))
                        throw new InvalidDataException("Недопустимый адрес обновления.");
                    using (var response = await client.GetAsync(url, deadline.Token).ConfigureAwait(false))
                    {
                        if ((int)response.StatusCode >= 300 && (int)response.StatusCode < 400 && response.Headers.Location != null)
                        {
                            url = new Uri(url, response.Headers.Location);
                            continue;
                        }
                        response.EnsureSuccessStatusCode();
                        return await response.Content.ReadAsByteArrayAsync().ConfigureAwait(false);
                    }
                }
            }
            throw new InvalidDataException("Слишком много перенаправлений.");
        }

        internal static async Task<Package> Latest(Action onDownload, long installedBuild = ReleaseInfo.Build)
        {
            ServicePointManager.SecurityProtocol |= SecurityProtocolType.Tls12;
            var manifest = await Download("latest/download/EasyChanger-Update.txt", 1024).ConfigureAwait(false);
            return await Package.Check(manifest, (path, limit) => {
                onDownload();
                return Download(path, limit);
            }, installedBuild).ConfigureAwait(false);
        }

        internal static bool Enabled(string folder)
        {
            var path = Path.Combine(folder, StateName);
            if (!File.Exists(path)) return true;
            return File.ReadLines(path).FirstOrDefault() == "on";
        }

        internal static void CheckVersion(string folder, Package package)
        {
            string path = Path.Combine(folder, StateName);
            if (!File.Exists(path)) return;
            var lines = File.ReadAllLines(path);
            if (lines.Length != 3 || (lines[0] != "on" && lines[0] != "off"))
                throw new InvalidDataException("Повреждены настройки обновления.");
            if (Package.Newer(new Version(lines[1]), Int64.Parse(lines[2], CultureInfo.InvariantCulture),
                              package.Version, package.Build))
                throw new IOException("Уже установлена более новая сборка. Открой установщик из папки easychanger.");
        }

        internal static void WriteState(string folder, Changes tx, Package package, bool enabled)
        {
            string state = (enabled ? "on" : "off") + "\n" + package.Version + "\n" + package.Build.ToString(CultureInfo.InvariantCulture);
            tx.PutIfChanged(Path.Combine(folder, StateName), Encoding.ASCII.GetBytes(state));
            tx.PutIfChanged(Path.Combine(folder, SetupName), package.Installer);
        }

        static bool Installed(string folder)
        {
            return File.Exists(Path.Combine(folder, StateName)) && Enabled(folder) &&
                File.Exists(Path.Combine(folder, "skinmod_boot.exe")) && File.Exists(Path.Combine(folder, "skinmod.dll"));
        }

        // Launched after the game exits. No command-line paths or Steam profile changes.
        internal static void AfterGame()
        {
            string folder = Setup.Folder(AppDomain.CurrentDomain.BaseDirectory);
            if (!Installed(folder)) return;
            var package = Latest(delegate { }).GetAwaiter().GetResult();
            if (package == null) return;
            bool first;
            using (var guard = new Mutex(true, MutexName, out first))
            {
                if (!first || !Installed(folder)) return;
                Apply(folder, package, Window.CheckGameClosed);
            }
        }

        internal static void Apply(string folder, Package package, Action checkGameClosed)
        {
            folder = Setup.Folder(folder);
            if (!Installed(folder)) return;
            checkGameClosed();
            using (var tx = new Changes())
            {
                Setup.Extract(folder, tx, package);
                checkGameClosed();
                WriteState(folder, tx, package, true);
                tx.Commit();
            }
        }
    }
}
