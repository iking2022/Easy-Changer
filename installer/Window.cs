using System;
using System.IO;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Windows.Forms;
using System.Reflection;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;

[assembly: AssemblyTitle("easychanger — установка")]
[assembly: AssemblyProduct("easychanger")]
[assembly: AssemblyVersion(EasyChangerSetup.ReleaseInfo.Version + ".0")]

namespace EasyChangerSetup
{
    internal sealed class Window : Form
    {
        static readonly Color Bg = Color.FromArgb(8,18,14), Bar = Color.FromArgb(18,31,25),
            Card = Color.FromArgb(25,42,34), Accent = Color.FromArgb(25,206,132),
            Ink = Color.FromArgb(243,248,245), Muted = Color.FromArgb(166,187,177),
            Red = Color.FromArgb(255,154,139), Border = Color.FromArgb(48,70,59);

        readonly ComboBox profiles = new ComboBox();
        readonly TextBox folder = new TextBox(), line = new TextBox();
        readonly Label note, updateStatus;
        readonly CheckBox automatic = new CheckBox();
        readonly Button install, restore, browse, refresh, clearCache;
        readonly string steam;
        bool busy, checking;
        Package update;
        Profile Selected { get { return profiles.SelectedItem as Profile; } }

        public Window(string steamPath)
        {
            steam = steamPath;
            Text = "easychanger  ·  Установка";
            Font = new Font("Segoe UI", 10f);
            BackColor = Bg;
            ForeColor = Ink;
            AutoScaleDimensions = new SizeF(96,96);
            AutoScaleMode = AutoScaleMode.Dpi;
            StartPosition = FormStartPosition.CenterScreen;
            FormBorderStyle = FormBorderStyle.FixedSingle;
            MaximizeBox = false;
            ClientSize = new Size(636, 624);
            Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath);

            var header = PanelAt(0,0,636,72,Bar);
            var logo = new PictureBox { Location = new Point(24,18), Size = new Size(36,36), BackColor = Bar };
            logo.Paint += delegate(object sender, PaintEventArgs e) {
                var g=e.Graphics;
                g.SmoothingMode=SmoothingMode.AntiAlias;
                g.ScaleTransform(logo.Width/36f, logo.Height/36f);
                using (var pen=new Pen(Accent,2.4f)) {
                    g.DrawPolygon(pen,new[]{new Point(18,3),new Point(33,11),new Point(18,19),new Point(3,11)});
                    for(int i=18;i<=25;i+=7) g.DrawLines(pen,new[]{new Point(3,i),new Point(18,i+8),new Point(33,i)});
                }
            };
            header.Controls.Add(logo);
            Caption(header,"easychanger",72,12,270,45,17,true,Ink);
            var badge=Caption(header,"DEADLOCK   /   " + ReleaseInfo.Version,390,16,219,40,9,true,Accent);
            badge.TextAlign=ContentAlignment.MiddleRight;
            PanelAt(0,72,636,1,Border);
            Caption(this,"Профиль Steam",26,88,578,25,11,true,Ink);
            profiles.SetBounds(26,121,472,36);
            profiles.Font = new Font("Segoe UI",10.5f);
            profiles.DropDownStyle = ComboBoxStyle.DropDownList;
            profiles.FlatStyle = FlatStyle.Flat;
            profiles.BackColor = Card;
            profiles.ForeColor = Ink;
            profiles.DrawMode = DrawMode.OwnerDrawFixed;
            profiles.ItemHeight = 30;
            profiles.DrawItem += delegate(object sender, DrawItemEventArgs e) {
                if (e.Index < 0) return;
                var area = e.Bounds;
                using(var brush = new SolidBrush((e.State & DrawItemState.Selected) != 0 ? Color.FromArgb(27,65,47) : Card))
                    e.Graphics.FillRectangle(brush, area);
                area.Inflate(-7,0);
                TextRenderer.DrawText(e.Graphics,profiles.Items[e.Index].ToString(),profiles.Font,area,Ink,
                    TextFormatFlags.VerticalCenter | TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix | TextFormatFlags.SingleLine);
            };
            Controls.Add(profiles);
            refresh=ActionButton(this,"Обновить",508,120,102,36,false);
            Caption(this,"Папка установки",26,169,578,25,11,true,Ink);
            var input = PanelAt(26,201,472,37,Card);
            Input(folder, input, 10,8,452,23,Card,Ink);
            browse = ActionButton(this,"Обзор…",508,201,102,37,false);
            Caption(this,"Параметры запуска Deadlock",26,250,578,25,11,true,Ink);
            var preview = PanelAt(26,283,584,62,Bar);
            line.Multiline = true;
            line.ReadOnly = true;
            line.TextChanged += delegate {
                var needed=TextRenderer.MeasureText(line.Text,line.Font,new Size(line.ClientSize.Width,Int32.MaxValue),
                    TextFormatFlags.WordBreak | TextFormatFlags.NoPrefix);
                line.ScrollBars=needed.Height>line.ClientSize.Height?ScrollBars.Vertical:ScrollBars.None;
            };
            Input(line,preview,10,9,564,45,Bar,Accent);
            Caption(this,"Steam запустит игру через easychanger. Загрузчик подключит мод к Deadlock.\nИзменится только выбранный профиль. Прежняя строка сохранится для отката.",
                26,352,584,54,9.5f,false,Muted);
            automatic.Text = "Автоматически обновлять easychanger после выхода из игры";
            automatic.Checked = true;
            automatic.FlatStyle = FlatStyle.Flat;
            automatic.SetBounds(29,410,580,27);
            Controls.Add(automatic);
            updateStatus=Caption(this,"Версия " + ReleaseInfo.Version,26,438,584,26,9.5f,false,Muted);
            note=Caption(this,"",26,474,584,57,10,false,Accent);
            PanelAt(0,542,636,1,Border);
            var footer = PanelAt(0,543,636,81,Bar);
            restore = ActionButton(footer,"Вернуть запуск",26,19,150,42,false);
            clearCache = ActionButton(footer,"Очистить кэш",185,19,135,42,false);
            clearCache.Click += delegate { Clean(); };
            var cancel = ActionButton(footer,"Отмена",329,19,97,42,false);
            install = ActionButton(footer,"Установить",435,19,175,42,true);
            cancel.Click += delegate { Close(); };
            CancelButton=cancel;
            refresh.Click += delegate { LoadProfiles(); };
            profiles.SelectedIndexChanged += delegate { ResetFolder(); };
            folder.TextChanged += delegate {
                try { automatic.Checked = Updates.Enabled(Setup.Folder(folder.Text)); }
                catch { automatic.Checked = true; }
                Preview();
            };
            browse.Click += delegate {
                using (var dlg = new FolderBrowserDialog()) {
                    dlg.Description="Выбери диск или родительскую папку для easychanger";
                    dlg.SelectedPath=Directory.Exists(folder.Text)?folder.Text:"";
                    if (dlg.ShowDialog(this)!=DialogResult.OK) return;
                    string path=dlg.SelectedPath;
                    folder.Text=File.Exists(Path.Combine(path,"skinmod_boot.exe")) ||
                         String.Equals(Path.GetFileName(path),"easychanger",StringComparison.OrdinalIgnoreCase)
                         ? path : Path.Combine(path,"easychanger");
                }
            };
            install.Click += delegate { Run(false); };
            restore.Click += delegate { Run(true); };
        }

        Panel PanelAt(int x,int y,int w,int h,Color color)
        {
            var p=new Panel {BackColor=color};
            p.SetBounds(x,y,w,h);
            Controls.Add(p);
            return p;
        }
        static void Input(TextBox t,Control parent,int x,int y,int w,int h,Color bg,Color fg)
        {
            t.BorderStyle=BorderStyle.None;
            t.BackColor=bg;
            t.ForeColor=fg;
            t.SetBounds(x,y,w,h);
            parent.Controls.Add(t);
        }
        static Label Caption(Control parent,string text,int x,int y,int w,int h,float size,bool bold,Color color)
        {
            var l=new Label {Text=text,UseMnemonic=false,ForeColor=color,TextAlign=ContentAlignment.MiddleLeft,
                Font=new Font("Segoe UI",size,bold?FontStyle.Bold:FontStyle.Regular)};
            l.SetBounds(x,y,w,h);
            parent.Controls.Add(l);
            return l;
        }
        static Button ActionButton(Control parent,string caption,int x,int y,int w,int h,bool primary)
        {
            var b=new Button {Text=caption,FlatStyle=FlatStyle.Flat,Cursor=Cursors.Hand,
                Font=new Font("Segoe UI",10f,FontStyle.Bold),BackColor=primary?Accent:Card,ForeColor=primary?Bg:Ink};
            b.FlatAppearance.BorderColor = primary?Accent:Border;
            b.FlatAppearance.MouseOverBackColor = primary?Color.FromArgb(73,228,167):Color.FromArgb(39,70,54);
            b.SetBounds(x,y,w,h);
            parent.Controls.Add(b);
            return b;
        }
        void Status(string text,bool error)
        {
            note.ForeColor=error?Red:Accent;
            note.Text=text;
        }
        async void CheckUpdates(object sender, EventArgs args)
        {
            checking = true;
            install.Enabled = false;
            updateStatus.Text = "Проверяю обновления на GitHub…";
            var progress = new Progress<string>(text => { if (!IsDisposed && checking) updateStatus.Text = text; });
            try
            {
                update = await Updates.Latest(() => ((IProgress<string>)progress).Report("Скачиваю обновление с GitHub…"));
                if (IsDisposed) return;
                updateStatus.Text = update == null ? "Установщик актуален  ·  " + ReleaseInfo.Version :
                    "Загружена новая сборка " + update.Version + ". Она будет установлена при подтверждении.";
            }
            catch (Exception ex)
            {
                if (IsDisposed) return;
                updateStatus.ForeColor = Muted;
                updateStatus.Text = (ex is System.Net.Http.HttpRequestException || ex is TaskCanceledException ?
                    "GitHub недоступен." : "Обновление не прошло проверку.") +
                    " Доступна встроенная версия " + ReleaseInfo.Version + ".";
            }
            finally
            {
                checking = false;
                if (!IsDisposed) Preview();
            }
        }
        internal void LoadProfiles()
        {
            try
            {
                profiles.Items.Clear();
                var list = Profile.Discover(steam);
                profiles.Items.AddRange(list.ToArray());
                profiles.SelectedIndex = list.Count == 1 || list.Any(p=>p.Active) ? 0 : -1;
                ResetFolder();
            }
            catch(Exception e) { Preview(); Status(e.Message,true); }
        }
        void ResetFolder()
        {
            string existing=Selected==null?null:Selected.Existing;
            folder.Text=existing ?? Setup.DefaultFolder;
            Preview();
        }
        void Preview()
        {
            if (busy) return;
            var p=Selected;
            line.Text="";
            install.Enabled=false;
            bool configured=p!=null && p.Existing!=null;
            restore.Visible=configured;
            clearCache.Visible=false;
            install.Text = configured ? "Обновить" : "Установить";
            if(p==null)
            {
                Status(profiles.Items.Count>0?"Выбери профиль Steam.":"Профили не найдены. Войди в Steam на этом компьютере и нажми «Обновить».",true);
                return;
            }
            if(p.Problem!=null) { Status(p.Problem,true); return; }
            try
            {
                string dest=Setup.Folder(folder.Text);
                clearCache.Visible=File.Exists(Path.Combine(dest,"skinmod_boot.exe")) &&
                    File.Exists(Path.Combine(dest,"skinmod.dll"));
                line.Text=LaunchOptions.Compose(p.Launch,dest);
                install.Enabled=!checking;
                if(p.Existing!=null && !String.Equals(dest,p.Existing,StringComparison.OrdinalIgnoreCase))
                    Status("Скачанные скины и настройки останутся в прежней папке.",false);
                else if(p.Existing!=null)
                    Status("Уже настроено. Обновление сохранит скины и настройки в этой папке.",false);
                else Status("Проверь профиль и папку. После установки открой меню в игре клавишей F6.",false);
            }
            catch(Exception e) { Status(e.Message,true); }
        }

        void Clean()
        {
            if (busy) return;
            try
            {
                string path = Setup.Folder(folder.Text);
                string question = "Удалить превью, копии каталога и незавершённые загрузки?\n\n" +
                    path + "\n\nУстановленные скины, скайбоксы и настройки сохранятся.";
                if (MessageBox.Show(this, question, "Очистка кэша", MessageBoxButtons.YesNo,
                        MessageBoxIcon.Question, MessageBoxDefaultButton.Button2) != DialogResult.Yes) return;
                if (Running("deadlock")) throw new IOException("Закрой Deadlock или очисти кэш в игре на вкладке «Установленные».");
                UseWaitCursor = true;
                Status(Setup.ClearCache(path), false);
            }
            catch (Exception ex) { Status(ex.Message, true); }
            finally { UseWaitCursor = false; }
        }

        static bool Running(string name)
        {
            var all = Process.GetProcessesByName(name);
            foreach (var proc in all) proc.Dispose();
            return all.Length>0;
        }
        internal static void CheckGameClosed()
        {
            if(Running("deadlock") || Running("skinmod_boot"))
                throw new IOException("Закрой Deadlock и повтори установку.");
        }
        static void CheckClosed()
        {
            CheckGameClosed();
            if(Running("steam")) throw new IOException("Выйди из Steam через меню «Steam → Выход» и повтори попытку.");
        }
        void Run(bool undo)
        {
            var p=Selected;
            if (p==null || busy || (!undo && checking)) return;
            string backup=Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "EasyChangerSetup","backups",p.Id+".bin");
            try
            {
                if (undo)
                {
                    string old=Setup.Restore(p,backup);
                    string info=String.IsNullOrEmpty(old)?"Пустая строка":old;
                    if(MessageBox.Show(this,"Вернуть параметры запуска для "+p.Name+"?\n\n"+info+
                        "\n\nФайлы мода и скачанные скины останутся на диске.",Text,MessageBoxButtons.YesNo,
                        MessageBoxIcon.Question,MessageBoxDefaultButton.Button2)!=DialogResult.Yes) return;
                }
                if(Running("deadlock")) throw new IOException("Закрой Deadlock и повтори попытку.");
                if(Running("steam"))
                {
                    if(MessageBox.Show(this,"Для сохранения настроек нужно выйти из Steam. Загрузки могут приостановиться.\n\nЗавершить Steam и продолжить?",
                        Text,MessageBoxButtons.YesNo,MessageBoxIcon.Question,MessageBoxDefaultButton.Button2)!=DialogResult.Yes) return;
                    string exe=Path.Combine(steam,"steam.exe");
                    if(!File.Exists(exe)) throw new IOException("Закрой Steam через «Steam → Выход» и повтори попытку.");
                    using(var s=Process.Start(new ProcessStartInfo(exe,"-shutdown"){UseShellExecute=false,WorkingDirectory=steam})) {}
                    busy=true;
                    Status("Ожидаю завершения Steam…",false);
                    automatic.Enabled=profiles.Enabled=folder.Enabled=browse.Enabled=refresh.Enabled=restore.Enabled=install.Enabled=false;
                    var timer=new System.Windows.Forms.Timer {Interval=500};
                    int ticks=0;
                    timer.Tick+=delegate {
                        if (!IsDisposed && Running("steam") && ++ticks<100) return;
                        timer.Stop();timer.Dispose();
                        if (IsDisposed) return;
                        automatic.Enabled=profiles.Enabled=folder.Enabled=browse.Enabled=refresh.Enabled=restore.Enabled=install.Enabled=true;
                        Install(p,backup,undo);
                    };
                    timer.Start();
                    return;
                }
                Install(p,backup,undo);
            }
            catch(Exception ex) { busy=false;Status(ex.Message,true); }
        }
        void Install(Profile p,string backup,bool undo)
        {
            try
            {
                busy=true;
                UseWaitCursor=true;
                Setup.Apply(p,folder.Text,backup,undo,CheckClosed,update,automatic.Checked);
                UseWaitCursor=false;
                MessageBox.Show(this,undo?"Параметры запуска Deadlock восстановлены.":"Готово! Запусти Deadlock из Steam с профилем "+p.Name+".\n\nF6 открывает меню easychanger.",
                    Text,MessageBoxButtons.OK,MessageBoxIcon.Information);
                Close();
            }
            catch(Exception ex) { Status(ex.Message,true); }
            finally { busy=false;UseWaitCursor=false; }
        }

        [STAThread]
        static void Main(string[] args)
        {
            if (args.Length == 1 && args[0] == "--after-game")
            {
                try { Updates.AfterGame(); }
                catch (Exception ex) { Trace.WriteLine(ex.Message); }
                return;
            }
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            bool first;
            using (var guard = new Mutex(true,Updates.MutexName,out first))
            {
                if (!first) { MessageBox.Show("Установщик уже открыт.","easychanger"); return; }
                try
                {
                    var win=new Window(Profile.SteamFolder());
                    win.LoadProfiles();
                    win.Shown += win.CheckUpdates;
                    Application.Run(win);
                }
                catch(Exception e) { MessageBox.Show(e.Message,"easychanger",MessageBoxButtons.OK,MessageBoxIcon.Error); }
            }
        }
    }
}
