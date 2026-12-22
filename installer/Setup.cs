using System;
using System.IO;
using System.Text;
using System.Text.RegularExpressions;
using System.Linq;
using System.Collections.Generic;
using System.Reflection;
using System.Security.Cryptography;

namespace EasyChangerSetup
{
    // Stage each replacement on its destination volume. Roll back only our own files.
    internal sealed class Changes : IDisposable
    {
        readonly List<Action> undo = new List<Action>();
        readonly List<string> backups = new List<string>();
        bool complete;

        static void Clean(string file)
        {
            try { File.Delete(file); }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }
        public void PutIfChanged(string path, byte[] bytes)
        {
            if (File.Exists(path) && new FileInfo(path).Length == bytes.Length &&
                File.ReadAllBytes(path).SequenceEqual(bytes)) return;
            Put(path, bytes);
        }
        public void Put(string path, byte[] bytes, byte[] expected = null)
        {
            string dir = Path.GetDirectoryName(path);
            Directory.CreateDirectory(dir);
            if ((File.GetAttributes(dir) & FileAttributes.ReparsePoint) != 0 ||
                (File.Exists(path) && (File.GetAttributes(path) & FileAttributes.ReparsePoint) != 0))
                throw new IOException("Символические ссылки в папке установки не поддерживаются.");
            string temp = Path.Combine(dir, ".easy-" + Guid.NewGuid().ToString("N") + ".tmp");
            // Windows keeps the running image locked until exit. Reserve one backup
            // for self-updates instead of leaving a new locked file on every upgrade.
            string old = String.Equals(path, Assembly.GetExecutingAssembly().Location, StringComparison.OrdinalIgnoreCase)
                ? path + ".previous" : temp + ".old";
            try
            {
                using (var stream = new FileStream(temp, FileMode.CreateNew, FileAccess.Write, FileShare.None))
                {
                    stream.Write(bytes, 0, bytes.Length);
                    stream.Flush(true);
                }
                if (expected != null && !File.ReadAllBytes(path).SequenceEqual(expected))
                    throw new IOException("Steam изменил настройки. Закрой Steam и повтори установку.");
                if (File.Exists(path))
                {
                    File.Replace(temp, path, old);
                    backups.Add(old);
                    undo.Add(delegate { File.Replace(old, path, null); });
                }
                else
                {
                    File.Move(temp, path);
                    undo.Add(delegate { File.Delete(path); });
                }
            }
            finally { Clean(temp); }
        }
        public void Commit() { complete = true; }
        public void Dispose()
        {
            if (complete) { foreach (var old in backups) Clean(old); return; }
            Exception problem = null;
            for (int i = undo.Count - 1; i >= 0; i--)
            {
                try { undo[i](); }
                catch (Exception ex) { problem = ex; }
            }
            if (problem != null) throw new IOException("Не удалось полностью отменить установку. " + problem.Message);
        }
    }

    internal static class Setup
    {
        public static readonly UTF8Encoding Utf8 = new UTF8Encoding(false, true);
        public static string ReadConfig(string path) { return Utf8.GetString(File.ReadAllBytes(path)); }
        public static string DefaultFolder
        {
            get { return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "easychanger"); }
        }

        // Only generated files directly in these directories are disposable.
        // Keep the filters in sync with CleanCacheFiles in the catalog.
        public static string ClearCache(string path)
        {
            string root = Folder(path);
            if (!File.Exists(Path.Combine(root, "skinmod_boot.exe")) ||
                !File.Exists(Path.Combine(root, "skinmod.dll")))
                throw new IOException("Выбери папку установленного easychanger.");

            var rules = new Dictionary<string, string> {
                { @"data\cache", @"(heroes[.]json|mod_[0-9]+[.]json|hero_[0-9]+[.]png|thumb_[0-9]+[.]jpg|mod_[0-9]+_[0-9]+[.]jpg)([.]tmp)?" },
                { @"data\cache\downloads", @"[0-9]+[.](zip|rar|7z|vpk)[.]part" },
                { @"data\resources\panorama\images\skinmod\previews", @"((hero|thumb)_[0-9]+|mod_[0-9]+_[0-9]+)[.]vtex_c([.]tmp)?" }
            };
            long bytes = 0;
            int removed = 0, skipped = 0;
            foreach (var rule in rules)
            {
                var dir = root;
                bool available = true;
                foreach (string part in rule.Key.Split('\\'))
                {
                    dir = Path.Combine(dir, part);
                    if (!Directory.Exists(dir)) { available = false; break; }
                    if ((File.GetAttributes(dir) & FileAttributes.ReparsePoint) != 0)
                    {
                        available = false;
                        skipped++;
                        break;
                    }
                }
                if (!available) continue;
                var pattern = new Regex(@"\A" + rule.Value + @"\z");
                foreach (var file in new DirectoryInfo(dir).EnumerateFiles())
                {
                    if (!pattern.IsMatch(file.Name)) continue;
                    if ((file.Attributes & FileAttributes.ReparsePoint) != 0) { skipped++; continue; }
                    try
                    {
                        long length = file.Length;
                        file.Delete();
                        bytes += length;
                        removed++;
                    }
                    catch (IOException) { skipped++; }
                    catch (UnauthorizedAccessException) { skipped++; }
                }
            }
            if (removed == 0 && skipped == 0) return "Кэш уже пуст";
            string summary = String.Format("Удалено файлов {0} · освобождено {1:0.0} МБ", removed, bytes / 1048576.0);
            return skipped > 0 ? summary + " · пропущено " + skipped : summary;
        }

        public static string Folder(string input)
        {
            string path = input.Trim().Trim('"');
            if (!System.Text.RegularExpressions.Regex.IsMatch(path, @"^[A-Za-z]:[\\/]") ||
                path.Contains("%") || path.Substring(2).Contains(":") || path.Contains("\""))
                throw new IOException(@"Выбери папку на локальном диске, например D:\easychanger.");
            path = Path.GetFullPath(path).TrimEnd('\\');
            if (path.Length == 2) path += @"\easychanger";
            if (path.Length > 135) throw new IOException("Выбери более короткий путь для файлов скинов.");
            if (File.Exists(path)) throw new IOException("Вместо папки выбран файл.");
            if (Directory.Exists(path))
            {
                if ((File.GetAttributes(path) & FileAttributes.ReparsePoint) != 0)
                    throw new IOException("Выбери обычную папку без перенаправления.");
                if (Directory.EnumerateFileSystemEntries(path).Any() &&
                    !(File.Exists(Path.Combine(path, "skinmod_boot.exe")) && File.Exists(Path.Combine(path, "skinmod.dll"))))
                    throw new IOException("Выбери пустую папку или папку, где уже установлен easychanger.");
            }
            return path;
        }

        static byte[] Resource(Assembly source, string name)
        {
            using (var input = source.GetManifestResourceStream(name))
            using (var buf = new MemoryStream())
            {
                if (input == null) throw new InvalidDataException("Пакет установки неполный.");
                input.CopyTo(buf);
                return buf.ToArray();
            }
        }
        internal static void Extract(string folder, Changes tx, Package package)
        {
            Updates.CheckVersion(folder, package);
            var lines = Encoding.ASCII.GetString(Resource(package.Resources, "payload.list")).Split(new[] {'\r','\n'}, StringSplitOptions.RemoveEmptyEntries);
            var names = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            using (var sha = SHA256.Create())
            foreach (var line in lines)
            {
                var pair = line.Split('|');
                if (pair.Length != 2 || !Regex.IsMatch(pair[0], @"\A(?:(?:assets|tools)/)?[A-Za-z0-9_-]+\.[A-Za-z0-9]+\z") ||
                    !names.Add(pair[0]) || pair[0].Equals(Updates.SetupName, StringComparison.OrdinalIgnoreCase) ||
                    pair[0].Equals(Updates.StateName, StringComparison.OrdinalIgnoreCase))
                    throw new InvalidDataException("Ошибка списка файлов установщика.");
                byte[] blob = Resource(package.Resources, pair[0]);
                string hash = BitConverter.ToString(sha.ComputeHash(blob)).Replace("-", "");
                if (hash != pair[1]) throw new InvalidDataException("Повреждён файл " + pair[0]);
                string path = Path.Combine(folder, pair[0].Replace('/', '\\'));
                tx.PutIfChanged(path, blob);
            }
            if (!names.Contains("skinmod_boot.exe") || !names.Contains("skinmod.dll"))
                throw new InvalidDataException("Пакет установки неполный.");
        }

        // Only the launch line is retained. Never copy a Steam account's full config into the install.
        static byte[] Backup(string before, string after)
        {
            using (var stream = new MemoryStream())
            using (var w = new BinaryWriter(stream, Utf8))
            {
                w.Write(after);
                w.Write(before != null);
                if (before != null) w.Write(before);
                w.Flush();
                return stream.ToArray();
            }
        }

        public static string Restore(Profile p, string backup)
        {
            if (p.Existing == null) throw new InvalidOperationException("Для этого профиля easychanger не настроен.");
            if (File.Exists(backup))
            {
                using (var r = new BinaryReader(File.OpenRead(backup), Utf8))
                {
                    if (r.ReadString() == p.Launch) return r.ReadBoolean() ? r.ReadString() : null;
                }
            }
            // If arguments have changed since install, keep the user's latest flags.
            var args = LaunchOptions.Remove(p.Launch);
            return args.Length > 0 ? args : null;
        }

        public static void Apply(Profile p, string path, string backup, bool restore, Action checkClosed,
                                 Package package = null, bool autoUpdate = true)
        {
            checkClosed();
            byte[] original = File.ReadAllBytes(p.FileName);
            var cfg = new Vdf(Utf8.GetString(original));
            if (cfg.Launch != p.Launch) throw new IOException("Параметры запуска изменились. Обнови список профилей.");
            string folder = restore ? null : Folder(path);
            string next = restore ? Restore(p, backup) : LaunchOptions.Compose(p.Launch, folder);
            using (var tx = new Changes())
            {
                if (!restore)
                {
                    if (package == null) package = Package.Local();
                    Extract(folder, tx, package);
                }
                if (next != p.Launch)
                {
                    var updated = cfg.WithLaunch(next);
                    if (new Vdf(updated).Launch != next) throw new InvalidDataException("Не удалось проверить параметры запуска.");
                    if (!restore) tx.Put(backup, Backup(p.Launch, next));
                    checkClosed();
                    tx.Put(p.FileName, Utf8.GetBytes(updated), original);
                    if (ReadConfig(p.FileName) != updated) throw new IOException("Ошибка проверки сохранённых параметров.");
                }
                if (!restore) Updates.WriteState(folder, tx, package, autoUpdate);
                tx.Commit();
            }
            p.Launch = next;
        }
    }
}
