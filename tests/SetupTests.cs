using System;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Drawing;
using System.Windows.Forms;
using System.Threading.Tasks;
using EasyChangerSetup;

internal static class SetupTests
{
    static int checks;
    static void Check(bool ok, string error)
    {
        if (!ok) throw new Exception(error);
        checks++;
    }
    static void Reject(Action action)
    {
        try { action(); } catch { checks++; return; }
        throw new Exception("Invalid input accepted");
    }
    const string Head = "\"UserLocalConfigStore\" { \"Software\" { \"Valve\" { \"Steam\" { \"apps\" { ";
    const string Tail = " \"4100\" { \"LaunchOptions\" \"--keep\" } } } } } \"Apps\" { \"1422450\" \"untouched\" } }";
    const string Key = "\"1422450\" { ";
    const string Old = "-novid -console";
    const string Example = Head + Key + "\"LaunchOptions\" \"" + Old + "\" } " + Tail;

    static Package CheckRelease(bool signed)
    {
        var current = new Version(ReleaseInfo.Version);
        Check(Package.Newer(current, 2, current, 1), "newer build with same version");
        Check(!Package.Newer(current, 2, current, 2), "same release");
        Check(!Package.Newer(current, 1, current, 2), "older build");
        Check(Package.Newer(new Version("1.10.0"), 1, new Version("1.9.9"), 9), "numeric version order");
        Check(!Package.Newer(new Version("1.9.9"), 9, new Version("1.10.0"), 1), "reject version downgrade");
        Func<string, int, Task<byte[]>> unexpected = delegate { throw new Exception("unexpected download"); };
        Reject(delegate { Package.Check(new byte[1025], unexpected).GetAwaiter().GetResult(); });
        Reject(delegate { Package.Check(Setup.Utf8.GetBytes("broken"), unexpected).GetAwaiter().GetResult(); });
        if (!signed) return Package.Local();

        var manifest = File.ReadAllBytes(@"build\setup\EasyChanger-Update.txt");
        var installer = File.ReadAllBytes(@"build\setup\EasyChanger-Setup.exe");
        Check(Package.Check(manifest, unexpected).GetAwaiter().GetResult() == null, "skip current build");
        var changed = Setup.Utf8.GetBytes(Setup.Utf8.GetString(manifest).Replace(ReleaseInfo.Version, "999.0.0"));
        int requests = 0;
        Func<string,int,Task<byte[]>> download = (path, limit) => {
            requests++;
            Check(path == "download/v"+ReleaseInfo.Version+"/"+Updates.SetupName && limit == installer.Length, "tagged installer");
            return Task.FromResult(installer);
        };
        Reject(delegate { Package.Check(changed, download, 0).GetAwaiter().GetResult(); });
        Check(requests == 0, "reject unsigned changes before download");
        Reject(delegate { Package.Check(manifest, (p,n)=>Task.FromResult(new byte[1]), 0).GetAwaiter().GetResult(); });
        Reject(delegate { Package.Check(manifest, (p,n)=>Task.FromResult(new byte[n]), 0).GetAwaiter().GetResult(); });
        Reject(delegate { Package.Check(manifest, unexpected, 0).GetAwaiter().GetResult(); });
        var update = Package.Check(manifest, download, 0).GetAwaiter().GetResult();
        Check(requests == 1 && update.Installer.SequenceEqual(installer) && update.Build == ReleaseInfo.Build,
            "verify signed release and load embedded files");
        return update;
    }

    [STAThread]
    static int Main(string[] args)
    {
        Application.EnableVisualStyles();
        string dir=Path.Combine(Path.GetTempPath(),"easychanger-"+Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(dir);
        try
        {
            if (args.Contains("--live"))
            {
                var remote = Updates.Latest(delegate {}, 0).GetAwaiter().GetResult();
                Check(remote != null && remote.Installer.SequenceEqual(File.ReadAllBytes(@"build\setup\EasyChanger-Setup.exe")),
                    "published installer matches local");
                Check(Updates.Latest(delegate { throw new Exception("duplicate download"); }).GetAwaiter().GetResult() == null,
                    "current release does not download again");
                Console.WriteLine("PASS: verified the published release and same-version update check.");
                return 0;
            }
            var package = CheckRelease(args.Contains("--signed"));
            string dest = Path.Combine(dir,"Моды с пробелами");
            string flags = LaunchOptions.Compose(Old,dest);
            Check(flags=="\""+dest+"\\skinmod_boot.exe\" %command% "+Old,"quote arguments");
            Check(LaunchOptions.Compose(flags,dest)==flags,"idempotence");
            Check(LaunchOptions.Compose("%command% "+Old,dest)==flags,"explicit command");
            Check(LaunchOptions.Compose(flags,dir)==LaunchOptions.Compose(Old,dir),"change folder");
            Check(LaunchOptions.Remove(flags)==Old,"restore flags");
            Check(LaunchOptions.InstalledAt(flags)==dest,"detect existing folder");
            Reject(delegate { LaunchOptions.Compose("other.exe %command%",dest); });
            Reject(delegate { LaunchOptions.Compose("%command% %command%",dest); });
            Reject(delegate { Setup.Folder("relative"); });
            Reject(delegate { Setup.Folder(@"C:\100%\EasyChanger"); });
            Reject(delegate { Setup.Folder(dir+@"\..\.."); });
            Reject(delegate { new Vdf(Head+"}"); });
            Reject(delegate { new Vdf(Head+Key+"LaunchOptions a LaunchOptions b }"+Tail).WithLaunch(flags); });
            string bom="\uFEFF// comment\r\n"+Example.Replace("apps","aPps").Replace("LaunchOptions","launchoptions");
            string quoted=@"-map ""my map"" -test C:\Файл";
            foreach (var original in new[]{bom,Example,Head+Tail,Head+Key+"// test\n}"+Tail,
                        "\"UserLocalConfigStore\"{ Software { Valve { Steam {} } } }"})
            {
                var set = new Vdf(original).WithLaunch(quoted);
                Check(new Vdf(set).Launch==quoted,"VDF round trip");
                Check(new Vdf(new Vdf(set).WithLaunch(null)).Launch==null,"remove");
                if(original.Contains("untouched")) Check(set.Contains("untouched") && set.Contains("--keep"),"unrelated settings");
            }
            string a=Path.Combine(dir,"userdata","123456","config","localconfig.vdf");
            string b=Path.Combine(dir,"userdata","654321","config","localconfig.vdf");
            Directory.CreateDirectory(Path.GetDirectoryName(a));
            Directory.CreateDirectory(Path.GetDirectoryName(b));
            Directory.CreateDirectory(Path.Combine(dir,"config"));
            File.WriteAllText(Path.Combine(dir,"config","loginusers.vdf"),
                "users { 76561197960389184 { PersonaName \"Player One\" } 76561197960920049 { PersonaName \"Player Two\" } }");
            File.WriteAllText(a,bom,Setup.Utf8);
            File.WriteAllText(b,Head+Key+"\r\n\t\"Playtime\" \"5\"\r\n}"+Tail,Setup.Utf8);
            var profiles=Profile.Discover(dir);
            Check(profiles.Count==2,"profile detection");
            var user=profiles.Single(p=>p.Id=="123456");
            Check(user.Name=="Player One","display name");
            var other=profiles.Single(p=>p.Id!="123456");
            var otherConfig=File.ReadAllBytes(b);
            string backup=Path.Combine(dir,"backups","previous.bin");
            string saved=Path.Combine(dest,"data","config.json");
            var noop=new Action(delegate {});
            Setup.Apply(user,dest,backup,false,noop);
            Check(new Vdf(Setup.ReadConfig(a)).Launch==flags,"install flags");
            Check(File.ReadAllBytes(b).SequenceEqual(otherConfig),"second profile unchanged");
            Check(!Directory.Exists(Path.GetDirectoryName(saved)),"no personal data");
            var release=Assembly.LoadFile(Path.GetFullPath(@"build\setup\EasyChanger-Setup.exe"));
            Check(release.GetManifestResourceNames().Length==12,"payload count");
            foreach(var name in release.GetManifestResourceNames())
            {
                if (name=="payload.list") continue;
                using(var data=release.GetManifestResourceStream(name))
                using(var bytes=new MemoryStream())
                {
                    data.CopyTo(bytes);
                    Check(File.ReadAllBytes(Path.Combine(dest,name)).SequenceEqual(bytes.ToArray()),"installed "+name);
                }
            }
            Directory.CreateDirectory(Path.GetDirectoryName(saved));
            File.WriteAllText(saved,"test preferences");
            var same=File.ReadAllBytes(a);
            Setup.Apply(user,dest,backup,false,noop);
            Check(File.ReadAllBytes(a).SequenceEqual(same),"repeat launch not duplicated");
            Check(File.ReadAllText(saved)=="test preferences","preferences preserved");
            string dataRoot = Path.Combine(dest,"data");
            var state = Path.Combine(dest,Updates.StateName);
            var installedSetup = Path.Combine(dest,Updates.SetupName);
            var installedBoot = Path.Combine(dest,"skinmod_boot.exe");
            Check(Updates.Enabled(dest) && File.Exists(installedSetup), "updater installed and enabled");
            Setup.Apply(user,dest,backup,false,noop,null,false);
            Check(!Updates.Enabled(dest), "disable launcher update");
            File.WriteAllText(installedBoot,"old launcher");
            Updates.Apply(dest,package,noop);
            Check(File.ReadAllText(installedBoot)=="old launcher","respect opt-out");
            File.WriteAllText(state,"on\n"+ReleaseInfo.Version+"\n1");
            int runningChecks=0;
            Reject(delegate { Updates.Apply(dest,package,delegate { if (++runningChecks==2) throw new IOException("game reopened"); }); });
            Check(runningChecks==2 && File.ReadAllText(installedBoot)=="old launcher","rollback if game reopened");
            Check(File.ReadAllText(state).EndsWith("\n1"),"rollback keeps build number");
            Updates.Apply(dest,package,noop);
            Check(File.ReadAllBytes(installedBoot).SequenceEqual(File.ReadAllBytes(@"dist\skinmod_boot.exe")), "update launcher");
            Check(File.ReadAllBytes(installedSetup).SequenceEqual(package.Installer), "update installed setup");
            Check(File.ReadAllText(saved)=="test preferences" && File.ReadAllBytes(a).SequenceEqual(same),"update preserves profile and settings");
            var correctState=File.ReadAllText(state);
            File.WriteAllText(state,"on\n"+ReleaseInfo.Version+"\n"+(ReleaseInfo.Build+1));
            Reject(delegate { Updates.Apply(dest,package,noop); });
            Reject(delegate { Setup.Apply(user,dest,backup,false,noop); });
            File.WriteAllText(state,correctState);
            string preview = @"resources\panorama\images\skinmod\previews\";
            string[] disposable = {
                @"cache\heroes.json", @"cache\hero_33311.png", @"cache\mod_684741_0.jpg.tmp",
                @"cache\mod_684741.json", @"cache\thumb_684741.jpg", @"cache\downloads\123.7z.part",
                preview + "mod_684741_0.vtex_c", preview + "thumb_684741.vtex_c.tmp"
            };
            string[] permanent = {
                @"cache\packages\skin\download.zip", @"cache\packages\skin\manifest.json",
                @"cache\personal.jpg", @"cache\downloads\123.7z", @"cache\downloads\notes.part",
                @"resources\panorama\images\easychanger\tile_0.vtex_c", preview + "other.vtex_c"
            };
            foreach (var file in disposable.Concat(permanent))
            {
                var name = Path.Combine(dataRoot,file);
                Directory.CreateDirectory(Path.GetDirectoryName(name));
                File.WriteAllText(name,"sample");
            }
            Setup.ClearCache(dest);
            Check(File.ReadAllText(state)==correctState, "cache cleanup preserves updater preferences");
            Check(disposable.All(f=>!File.Exists(Path.Combine(dataRoot,f))),"temporary cache removed");
            Check(permanent.All(f=>File.ReadAllText(Path.Combine(dataRoot,f))=="sample"),"preserve packages and unrelated files");
            Check(Setup.ClearCache(dest)=="Кэш уже пуст","empty cache");
            Check(File.ReadAllText(saved)=="test preferences" && File.ReadAllBytes(a).SequenceEqual(same),"cleanup preserves settings");
            Reject(delegate { Setup.ClearCache(dir); });
            Setup.Apply(user,null,backup,true,noop);
            Check(Setup.ReadConfig(a)==bom,"undo including BOM and CRLF");
            Setup.Apply(other,dest,backup,false,noop);
            Setup.Apply(other,null,backup,true,noop);
            Check(File.ReadAllBytes(b).SequenceEqual(otherConfig),"no launch option before install");

            // Simulate an interrupted update and a Steam rewrite just before publishing.
            var boot=Path.Combine(dest,"skinmod_boot.exe");
            File.WriteAllText(boot,"old version");
            string newText=bom+" // updated";
            int calls=0;
            Reject(delegate {
                Setup.Apply(user,dest,backup,false,delegate { if(++calls==2) File.WriteAllText(a,newText,Setup.Utf8); });
            });
            Check(File.ReadAllText(boot)=="old version","rollback previous files");
            Check(Setup.ReadConfig(a)==newText,"keep concurrent edits");
            Check(File.ReadAllText(saved)=="test preferences","keep data after failure");
            File.WriteAllText(a,bom,Setup.Utf8);
            Setup.Apply(user,dest,backup,false,noop);
            Check(File.ReadAllBytes(boot).SequenceEqual(File.ReadAllBytes(@"dist\skinmod_boot.exe")),"repair");
            user.Launch+=" -high";
            Check(Setup.Restore(user,backup)==Old+" -high","preserve newly edited flags");
            File.WriteAllText(a,Example,Setup.Utf8);
            using(var win=new Window(dir))
            {
                win.LoadProfiles();
                var combo=win.Controls.OfType<ComboBox>().Single();
                combo.SelectedIndex=profiles.FindIndex(p=>p.Id=="123456");
                var box=win.Controls.OfType<Panel>().SelectMany(p=>p.Controls.OfType<TextBox>()).Single(t=>!t.ReadOnly);
                box.Text=dest;
                win.ShowInTaskbar=false;
                win.StartPosition=FormStartPosition.Manual;
                win.Location=new Point(-16000,-16000);
                win.Show();
                Check(win.Controls.OfType<Panel>().SelectMany(panel=>panel.Controls.OfType<Button>())
                    .Any(button=>button.Text=="Очистить кэш" && button.Visible),"cleanup button for existing installations");
                Application.DoEvents();
                using(var bmp=new Bitmap(win.Width,win.Height))
                {
                    win.DrawToBitmap(bmp,new Rectangle(0,0,bmp.Width,bmp.Height));
                    bmp.Save(@"build\setup\preview.png",System.Drawing.Imaging.ImageFormat.Png);
                }
                win.Hide();
            }
            Console.WriteLine("PASS: "+checks+" checks including install, repair, rollback, profile isolation and payload.");
            return 0;
        }
        catch(Exception ex) { Console.Error.WriteLine(ex.ToString()); return 1; }
        finally { Directory.Delete(dir,true); }
    }
}
