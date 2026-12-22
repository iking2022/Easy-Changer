using System;
using System.IO;
using System.Text;
using System.Text.RegularExpressions;
using System.Collections.Generic;
using System.Linq;
using Microsoft.Win32;

namespace EasyChangerSetup
{
    // Track source spans so unrelated VDF data, escaping, indentation and comments survive.
    internal sealed class Vdf
    {
        internal sealed class Entry
        {
            public string Name, Value;
            public int Start, From, End;
            public List<Entry> Children;
            public Entry Child(string name)
            {
                if (Children == null) throw Bad();
                var matches = Children.Where(e => string.Equals(e.Name, name, StringComparison.OrdinalIgnoreCase)).ToArray();
                if (matches.Length > 1) throw Bad();
                return matches.FirstOrDefault();
            }
        }

        readonly string text;
        int pos;
        public readonly Entry Root;
        public Vdf(string s)
        {
            text = s;
            if (s.StartsWith("\uFEFF", StringComparison.Ordinal)) pos++;
            Root = new Entry { Children = Read(0) };
        }
        static Exception Bad() { return new InvalidDataException("Не удалось однозначно прочитать настройки Steam. Файл оставлен без изменений."); }
        void Skip()
        {
            while (pos < text.Length)
            {
                if (char.IsWhiteSpace(text[pos])) { pos++; continue; }
                if (text[pos] != '/' || pos + 1 >= text.Length || text[pos + 1] != '/') return;
                while (pos < text.Length && text[pos] != '\n') pos++;
            }
        }
        string Token()
        {
            if (pos == text.Length) throw Bad();
            if (text[pos] != '"')
            {
                int start = pos;
                while (pos < text.Length && !char.IsWhiteSpace(text[pos]) && "{}\"".IndexOf(text[pos]) < 0) pos++;
                if (pos == start) throw Bad();
                return text.Substring(start, pos - start);
            }
            pos++;
            var result = new StringBuilder();
            while (pos < text.Length)
            {
                char c = text[pos++];
                if (c == '"') return result.ToString();
                if (c == '\\' && pos < text.Length && (text[pos] == '\\' || text[pos] == '"')) c = text[pos++];
                result.Append(c);
            }
            throw Bad();
        }
        List<Entry> Read(int depth)
        {
            if (depth > 100) throw Bad();
            var items = new List<Entry>();
            for (;;)
            {
                Skip();
                if (pos == text.Length || text[pos] == '}')
                {
                    if ((pos == text.Length) != (depth == 0)) throw Bad();
                    if (depth > 0) pos++;
                    return items;
                }
                var e = new Entry { Start = pos, Name = Token() };
                Skip();
                e.From = pos;
                if (pos < text.Length && text[pos] == '{') { pos++; e.Children = Read(depth + 1); }
                else e.Value = Token();
                e.End = pos;
                items.Add(e);
            }
        }

        const string App = "1422450";
        Entry Steam()
        {
            Entry current = Root;
            foreach (var name in new[] { "UserLocalConfigStore", "Software", "Valve", "Steam" })
            {
                current = current.Child(name);
                if (current == null) throw Bad();
            }
            return current;
        }
        Entry Options()
        {
            var apps = Steam().Child("apps");
            var game = apps == null ? null : apps.Child(App);
            var entry = game == null ? null : game.Child("LaunchOptions");
            if (entry != null && entry.Children != null) throw Bad();
            return entry;
        }
        public string Launch
        {
            get { var e = Options(); return e == null ? null : e.Value; }
        }
        static string Quote(string value) { return "\"" + value.Replace("\\", "\\\\").Replace("\"", "\\\"") + "\""; }

        public string WithLaunch(string value)
        {
            var e = Options();
            if (e != null)
            {
                if (value != null) return text.Substring(0, e.From) + Quote(value) + text.Substring(e.End);
                int start = e.Start, end = e.End;
                while (start > 0 && (text[start - 1] == '\t' || text[start - 1] == ' ')) start--;
                if (start > 0 && text[start - 1] == '\n')
                {
                    start--;
                    if (start > 0 && text[start - 1] == '\r') start--;
                }
                else start = e.Start;
                return text.Remove(start, end - start);
            }
            if (value == null) return text;
            var parent = Steam();
            var missing = new List<string>();
            foreach (var key in new[] { "Apps", App })
            {
                var node = missing.Count == 0 ? parent.Child(key) : null;
                if (node == null) missing.Add(key);
                else parent = node;
            }
            if (parent.Children == null) throw Bad();
            var nl = text.Contains("\r\n") ? "\r\n" : "\n";
            int line = text.LastIndexOf('\n', parent.Start) + 1;
            var indent = Regex.Match(text.Substring(line, parent.Start - line), @"^[ \t]*").Value;
            var result = new StringBuilder();
            var tab = indent + "\t";
            foreach (var key in missing)
            {
                result.Append(nl + tab + Quote(key) + nl + tab + "{");
                tab += "\t";
            }
            result.Append(nl + tab + "\"LaunchOptions\"\t\t" + Quote(value));
            for (int i = 0; i < missing.Count; i++)
            {
                tab = tab.Substring(0, tab.Length - 1);
                result.Append(nl + tab + "}");
            }
            return text.Insert(parent.From + 1, result.ToString());
        }
    }

    internal static class LaunchOptions
    {
        static readonly Regex Own = new Regex(@"^\s*(?:""(?<exe>[a-z]:\\[^""]*\\skinmod_boot\.exe)""|(?<exe>[a-z]:\\[^\s""]*\\skinmod_boot\.exe))\s+%command%(?=\s|$)\s*",
            RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);

        public static string InstalledAt(string value)
        {
            var m = Own.Match(value ?? "");
            return m.Success ? Path.GetDirectoryName(m.Groups["exe"].Value) : null;
        }
        public static string Remove(string value) { return Own.Replace(value ?? "", "", 1); }
        public static string Compose(string value, string folder)
        {
            var args = Remove(value).Trim();
            if (args.IndexOf("%command%", StringComparison.OrdinalIgnoreCase) >= 0)
            {
                if (!Regex.IsMatch(args, @"^%command%(\s|$)", RegexOptions.IgnoreCase) ||
                    args.IndexOf("%command%", 9, StringComparison.OrdinalIgnoreCase) >= 0)
                    throw new InvalidOperationException("В Steam уже указан другой запускатель. Проверь параметры запуска Deadlock.");
                args = args.Substring(9).TrimStart();
            }
            if (args.IndexOf("skinmod_boot.exe", StringComparison.OrdinalIgnoreCase) >= 0)
                throw new InvalidOperationException("В параметрах уже есть другая команда easychanger. Проверь её в Steam.");
            return "\"" + Path.Combine(folder, "skinmod_boot.exe") + "\" %command%" + (args.Length == 0 ? "" : " " + args);
        }
    }

    internal sealed class Profile
    {
        public string Id, Name, FileName, Launch, Problem;
        public bool Active;
        public string Existing { get { return LaunchOptions.InstalledAt(Launch); } }
        public override string ToString()
        {
            return Name + "   ·   " + Id + (Active ? "   ·   последний" : "") +
                (Existing == null ? "" : "   ·   настроен");
        }

        public static string SteamFolder()
        {
            var path = Registry.GetValue(@"HKEY_CURRENT_USER\Software\Valve\Steam", "SteamPath", null) as string;
            if (String.IsNullOrEmpty(path)) path = Registry.GetValue(@"HKEY_LOCAL_MACHINE\SOFTWARE\WOW6432Node\Valve\Steam", "InstallPath", null) as string;
            if (String.IsNullOrEmpty(path)) path = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86), "Steam");
            return Path.GetFullPath(path);
        }
        public static List<Profile> Discover(string root)
        {
            var names = new Dictionary<string, string>();
            var current = Registry.GetValue(@"HKEY_CURRENT_USER\Software\Valve\Steam\ActiveProcess", "ActiveUser", null);
            var recent = current is int ? unchecked((uint)(int)current).ToString() : "0";
            string login = Path.Combine(root, "config", "loginusers.vdf");
            if (File.Exists(login))
            {
                var users = new Vdf(File.ReadAllText(login)).Root.Child("users");
                if (users != null && users.Children != null)
                foreach (var entry in users.Children)
                {
                    long sid;
                    if (!long.TryParse(entry.Name, out sid) || entry.Children == null) continue;
                    string id = (sid - 76561197960265728L).ToString();
                    var label = entry.Child("PersonaName");
                    names[id] = label == null ? "Steam" : label.Value;
                    var last = entry.Child("MostRecent");
                    if (recent == "0" && last != null && last.Value == "1") recent = id;
                }
            }
            var list = new List<Profile>();
            string data = Path.Combine(root, "userdata");
            if (!Directory.Exists(data)) return list;
            foreach (var dir in Directory.GetDirectories(data))
            {
                string id = Path.GetFileName(dir);
                if (!Regex.IsMatch(id, @"^[1-9][0-9]{0,9}$")) continue;
                if (names.Count > 0 && !names.ContainsKey(id) && id != recent) continue;
                string file = Path.Combine(dir, "config", "localconfig.vdf");
                if (!File.Exists(file)) continue;
                var profile = new Profile { Id = id, FileName = file, Active = id == recent,
                    Name = names.ContainsKey(id) ? names[id] : "Steam" };
                try { profile.Launch = new Vdf(Setup.ReadConfig(file)).Launch; }
                catch (Exception ex) { profile.Problem = ex.Message; }
                list.Add(profile);
            }
            return list.OrderByDescending(p => p.Active).ThenByDescending(p => p.Existing != null).ThenBy(p => p.Name).ToList();
        }
    }
}
