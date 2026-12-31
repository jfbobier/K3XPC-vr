using System;
using System.IO;
using System.Linq;
using System.Diagnostics;
using System.Collections.Generic;
using System.Drawing;
using System.Windows.Forms;
using System.Runtime.Versioning;
using System.Reflection;

[assembly: TargetFramework(".NETFramework,Version=v4.8", FrameworkDisplayName=".NET Framework 4.8")]
[assembly: AssemblyTitle("Killzone VR Settings")]
[assembly: AssemblyVersion("1.2.0.0")]

namespace KillzoneVR {
internal enum StereoMode { Alternating, Simultaneous, Mono }

internal sealed class Profile {
    public readonly int Game;
    public readonly string Folder;
    public string SettingsFile { get { return Path.Combine(Folder,"Local","VRSettings.ini"); } }
    public bool Available { get { return File.Exists(Path.Combine(Folder,"Play.ps1")); } }
    public readonly bool HasPointer, HasSimultaneous, HasOptics;
    internal StereoMode Stereo;
    internal int DefaultRate {
        get {
            if(Mode==0)return 60;
            bool doubleRate=Game==2 && Stereo!=StereoMode.Simultaneous;
            return (Mode==1?90:100)*(doubleRate?2:1);
        }
    }
    internal static readonly int[] Heights = {360,480,540,720,900,1080,1440,2160};
    internal static readonly int[] Widths = {640,854,960,1280,1600,1920,2560,3840};
    internal static readonly string[] Modes = {"Simulator","Headset","5090"};
    internal int[] Rates { get { return Game==2 ? new[] {30,45,60,75,90,100,120,180,200,-1} : new[]{30,45,60,75,90,100,120,-1}; } }
    internal int Mode,Height,Rate,Aim;
    internal bool FullEyes,FullWidth,AutoIPD,FitView,Swap,Mute;
    internal Profile(int g,string path) {
        Game=g;Folder=path;
        string script=Available?File.ReadAllText(Path.Combine(Folder,"Play.ps1")):"";
        HasPointer=script.Contains("KZ_VR_AIM");
        HasSimultaneous=g==2 && script.Contains("K2VR_PAIR");
        HasOptics=g==3 && script.Contains("K3VR_WIDE") && script.Contains("K3VR_AUTO_IPD") && script.Contains("KZ_VR_LENS");
        bool mono=false, simultaneous=false;
        Preset(0);Aim=HasPointer ? 1 : 0;
        if(!File.Exists(SettingsFile))return;
        foreach(var row in File.ReadAllLines(SettingsFile)) {
            var kv=row.Split('=');int n;
            if(kv.Length!=2||!Int32.TryParse(kv[1],out n))continue;
            switch(kv[0]) {
                case "Mode": if(n>=0&&n<Modes.Length) Mode=n; break;
                case "Height": if(Heights.Contains(n)) Height=n; break;
                case "Rate": if(Rates.Contains(n)) Rate=n; break;
                case "Aim": if(n>=0&&n<=2&&(n==0||HasPointer))Aim=n; break;
                case "Extra": if(Game==2)mono=n==1;else FullEyes=n==1;break;
                case "Simultaneous": simultaneous=HasSimultaneous && n==1;break;
                case "FullWidth": FullWidth=HasOptics && n==1;break;
                case "AutoIPD": AutoIPD=HasOptics && n==1;break;
                case "FitView": FitView=HasOptics && n==1;break;
                case "Swap":Swap=n==1;break;
                case "Mute":Mute=n==1;break;
            }
        }
        // Older launchers use Extra for K2 mono and K3 full-width stereo.
        if(FullEyes)FullWidth=false;
        Stereo=mono?StereoMode.Mono:simultaneous?StereoMode.Simultaneous:StereoMode.Alternating;
    }
    public void Preset(int mode) {
        Mode=mode; Height=mode==0?540:mode==1?1440:2160;
        Rate=DefaultRate;
    }
    public void Save() {
        Directory.CreateDirectory(Path.GetDirectoryName(SettingsFile));
        string temp=SettingsFile+"."+Guid.NewGuid().ToString("N")+".tmp";
        bool extra=Game==2?Stereo==StereoMode.Mono:FullEyes;
        var lines=new List<string>{"Mode="+Mode,"Height="+Height,"Rate="+Rate,"Aim="+Aim,
            "Extra="+Convert.ToInt32(extra),"Swap="+Convert.ToInt32(Swap),"Mute="+Convert.ToInt32(Mute)};
        if(HasSimultaneous)lines.Add("Simultaneous="+Convert.ToInt32(Stereo==StereoMode.Simultaneous));
        if(HasOptics){
            lines.Add("FullWidth="+Convert.ToInt32(FullWidth));
            lines.Add("AutoIPD="+Convert.ToInt32(AutoIPD));
            lines.Add("FitView="+Convert.ToInt32(FitView));
        }
        File.WriteAllLines(temp,lines);
        if(File.Exists(SettingsFile))File.Replace(temp,SettingsFile,null);else File.Move(temp,SettingsFile);
    }
    public ProcessStartInfo LaunchInfo() {
        if(!Available || (Aim!=0&&!HasPointer))throw new FileNotFoundException("Install the VR files for Killzone "+Game+" first.");
        string script=Path.Combine(Folder,"Play.ps1");
        int w=Widths[Array.IndexOf(Heights,Height)];
        var si=new ProcessStartInfo(Path.Combine(Environment.SystemDirectory,@"WindowsPowerShell\v1.0\powershell.exe"));
        si.WorkingDirectory=Directory.GetParent(Folder).FullName;
        si.UseShellExecute=false;si.CreateNoWindow=true;
        si.Arguments="-NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \""+script+"\" -Mode "+Modes[Mode]+
            " -Height "+Height+" -EyeWidth "+w+" -Rate "+Rate+
            (Swap?" -SwapEyes":"")+(Mute?" -Mute":"");
        if(Game==3 && FullEyes)si.Arguments+=" -FullEyes";
        if(HasOptics){
            if(FullWidth && !FullEyes)si.Arguments+=" -FullWidth";
            if(AutoIPD)si.Arguments+=" -AutoIPD";
            if(FitView)si.Arguments+=" -FitView";
        }
        if(Game==2 && Stereo==StereoMode.Mono)si.Arguments+=" -Mono";
        if(HasSimultaneous && Stereo==StereoMode.Simultaneous)si.Arguments+=" -Simultaneous";
        if(HasPointer)si.Arguments+=" -Aim "+new[]{"Head","Right","Left"}[Aim];
        return si;
    }
}

internal sealed class Launcher : Form {
    static Color bg=Color.FromArgb(19,22,26), panel=Color.FromArgb(37,42,48),
        ink=Color.FromArgb(245,245,243), dim=Color.FromArgb(181,188,199), orange=Color.FromArgb(255,170,85);
    readonly Profile[] profiles;
    Profile current;
    Button[] games=new Button[2],hands=new Button[3];
    Label info, hint, status;
    ComboBox runtime,resolution,fps,stereo;
    CheckBox fullEyes,autoIPD,fitView,swap,mute;
    ComboBox sampling;
    Label recenter,shortReset;
    Button save,launch;
    bool busy,updating;
    static Font Face(float pt,bool bold) { return new Font("Segoe UI",pt,bold?FontStyle.Bold:FontStyle.Regular,GraphicsUnit.Point); }
    T Add<T>(T c,int x,int y,int w,int h) where T:Control {
        c.SetBounds(x,y,w,h); Controls.Add(c);return c;
    }
    Label TextAt(string text,int x,int y,int w,int h,float pt,bool bold,Color color) {
        return Add(new Label{Text=text,TextAlign=ContentAlignment.MiddleLeft,AutoSize=false,Font=Face(pt,bold),ForeColor=color,UseMnemonic=false},x,y,w,h);
    }
    Button Key(string title,int x,int y,int w,int h,EventHandler f) {
        var b=Add(new Button{Text=title,FlatStyle=FlatStyle.Flat,Font=Face(10,true),Cursor=Cursors.Hand,UseVisualStyleBackColor=false},x,y,w,h);
        b.FlatAppearance.BorderSize=0;PaintKey(b,false);b.Click+=f;return b;
    }
    void PaintKey(Button b,bool chosen) {
        b.ForeColor=chosen?bg:ink;b.BackColor=chosen?orange:panel;
        b.FlatAppearance.MouseOverBackColor=chosen?Color.FromArgb(255,190,120):Color.FromArgb(54,61,70);
        b.FlatAppearance.MouseDownBackColor=chosen?Color.FromArgb(248,155,63):Color.FromArgb(64,70,76);
    }
    ComboBox SelectBox(string name,int x,int y,int w) {
        var c=Add(new ComboBox{AccessibleName=name,FlatStyle=FlatStyle.Flat,DropDownStyle=ComboBoxStyle.DropDownList,BackColor=panel,
            ForeColor=ink,Font=Face(11,false),DrawMode=DrawMode.OwnerDrawFixed,ItemHeight=29,IntegralHeight=true},x,y,w,36);
        c.DrawItem+=delegate(object s,DrawItemEventArgs e){
            if(e.Index<0)return;bool hover=(e.State&DrawItemState.Selected)!=0 && (e.State&DrawItemState.ComboBoxEdit)==0;
            using(var brush=new SolidBrush(hover?orange:panel))e.Graphics.FillRectangle(brush,e.Bounds);
            var r=e.Bounds;r.X+=8;r.Width-=9;
            TextRenderer.DrawText(e.Graphics,c.Items[e.Index].ToString(),e.Font,r,hover?bg:ink,TextFormatFlags.VerticalCenter|TextFormatFlags.EndEllipsis|TextFormatFlags.SingleLine);
        };return c;
    }
    CheckBox Option(string name,int x,int y,int width) {
        return Add(new CheckBox{Text=name,ForeColor=ink,Cursor=Cursors.Hand,AutoSize=false},x,y,width,30);
    }
    internal Launcher(string folder,int initial) {
        Text="Killzone VR Settings";BackColor=bg;ForeColor=ink;Font=Face(10,false);
        FormBorderStyle=FormBorderStyle.FixedSingle;MaximizeBox=false;
        AutoScaleDimensions=new SizeF(96,96);AutoScaleMode=AutoScaleMode.Dpi;
        ClientSize=new Size(654,584);StartPosition=FormStartPosition.CenterScreen;
        DoubleBuffered=true;AutoScroll=true;
        folder=new DirectoryInfo(folder).FullName.TrimEnd(Path.DirectorySeparatorChar);
        profiles=new Profile[2];
        for(int j=0;j<2;j++){
            int n=j+2;string name="K"+n+"VR";
            string local=Path.Combine(folder,name);
            string sibling=Path.Combine(Directory.GetParent(folder)==null?folder:Directory.GetParent(folder).FullName,"Killzone"+n+"_PC",name);
            string child=Path.Combine(folder,"Killzone"+n+"_PC",name);
            string path=File.Exists(Path.Combine(local,"Play.ps1"))?local:File.Exists(Path.Combine(child,"Play.ps1"))?child:sibling;
            profiles[j]=new Profile(n,path);
            if(initial==0&&path==local)initial=n;
        }
        TextAt("KILLZONE",26,13,200,38,19,true,ink);
        TextAt("OPENXR   /   VR SETTINGS",29,51,265,21,9,true,orange);
        for(int j=0;j<2;j++){
            int id=j;
            games[j]=Key("Killzone "+(j+2),330+j*151,24,144,42,delegate{LoadProfile(id);});
            games[j].Enabled=profiles[j].Available;
        }
        Add(new Panel{BackColor=panel},28,86,598,1);
        TextAt("Launch profile",28,99,270,26,10,true,dim);
        TextAt("Resolution per eye",268,99,210,26,10,true,dim);
        TextAt("Game FPS",500,99,129,26,10,true,dim);
        runtime=SelectBox("Launch profile",28,130,224);
        runtime.Items.AddRange(new object[]{"Simulator","OpenXR headset","RTX 5090 headset"});
        resolution=SelectBox("Resolution per eye",268,130,216);
        for(int i=0;i<Profile.Heights.Length;i++)resolution.Items.Add(Profile.Widths[i]+" × "+Profile.Heights[i]);
        fps=SelectBox("Game frame rate",500,130,126);
        info=TextAt("",28,171,599,39,9.5f,false,dim);
        TextAt("Aim with",28,223,360,26,10,true,dim);
        string[] labels={"Headset","Right controller","Left controller"};
        foreach(int id in new[]{1,2,0}){
            int index=id;
            hands[id]=Key(labels[id],28+202*((id+2)%3),254,194,43,delegate{current.Aim=index;RefreshChoices();});
        }
        hint=TextAt("",28,304,600,48,9.5f,false,dim);
        Add(new Panel{BackColor=panel},28,367,598,1);
        stereo=SelectBox("Stereo mode",28,377,246);
        stereo.Items.Add("Alternating stereo");
        if(profiles[0].HasSimultaneous)stereo.Items.Add("Simultaneous stereo");
        stereo.Items.Add("Mono view");
        fullEyes=Option("Full-width stereo",28,379,246);
        sampling=SelectBox("Stereo resolution",28,377,246);
        sampling.Items.AddRange(new object[]{"Packed stereo","Full-width stereo","Supersampling"});
        swap=Option("Swap eyes",306,379,153);
        mute=Option("Mute audio",482,379,142);
        autoIPD=Option("Match headset IPD",28,415,185);
        fitView=Option("Fit view and HUD to lenses",223,415,246);
        shortReset=TextAt("F7 to recenter",482,414,144,32,9,false,dim);
        recenter=TextAt("F7 resets the tracking reference. Press both controller sticks for the same action.",28,411,599,35,9,false,dim);
        status=TextAt("",28,456,598,41,9.5f,false,orange);
        Key("Defaults",28,512,116,44,delegate{
            current.Stereo=StereoMode.Alternating;
            current.Preset(current.Mode);current.Aim=current.HasPointer?1:0;
            current.FullWidth=current.AutoIPD=current.FitView=false;
            current.Swap=current.FullEyes=current.Mute=false;LoadProfile(current.Game-2);
            status.Text="Defaults restored. Choose Save or Play to keep them.";
        });
        save=Key("Save",303,512,116,44,delegate{Persist(false);});
        launch=Key("Play",430,512,196,44,delegate{Persist(true);});PaintKey(launch,true);
        AcceptButton=launch;
        runtime.SelectedIndexChanged+=delegate{
            if(updating)return;
            current.Preset(runtime.SelectedIndex);updating=true;DisplayValues();updating=false;Edited();
        };
        resolution.SelectedIndexChanged+=delegate{if(!updating){current.Height=Profile.Heights[resolution.SelectedIndex];Edited();}};
        fps.SelectedIndexChanged+=delegate{if(!updating&&fps.SelectedIndex>=0){current.Rate=current.Rates[fps.SelectedIndex];Edited();}};
        sampling.SelectedIndexChanged+=delegate{
            if(updating || !current.HasOptics)return;
            current.FullWidth=sampling.SelectedIndex==1;
            current.FullEyes=sampling.SelectedIndex==2;
            Edited();
        };
        autoIPD.CheckedChanged+=delegate{if(!updating){current.AutoIPD=autoIPD.Checked;Edited();}};
        fitView.CheckedChanged+=delegate{if(!updating){current.FitView=fitView.Checked;Edited();}};
        fullEyes.CheckedChanged+=delegate{if(!updating){current.FullEyes=fullEyes.Checked;Edited();}};
        stereo.SelectedIndexChanged+=delegate{
            if(updating || current.Game!=2 || stereo.SelectedIndex<0)return;
            bool followPreset=current.Rate==current.DefaultRate;
            current.Stereo=stereo.SelectedIndex==0?StereoMode.Alternating:
                stereo.SelectedIndex==stereo.Items.Count-1?StereoMode.Mono:StereoMode.Simultaneous;
            if(followPreset){
                current.Rate=current.DefaultRate;
                fps.SelectedIndex=Array.IndexOf(current.Rates,current.Rate);
            }
            Edited();
        };
        mute.CheckedChanged+=delegate{if(!updating){current.Mute=mute.Checked;Edited();}};
        swap.CheckedChanged+=delegate{if(!updating){current.Swap=swap.Checked;Edited();}};
        LoadProfile(initial==3 && profiles[1].Available?1:profiles[0].Available?0:1);
    }
    void DisplayValues(){
        runtime.SelectedIndex=current.Mode;
        resolution.SelectedIndex=Array.IndexOf(Profile.Heights,current.Height);
        fps.Items.Clear();foreach(int v in current.Rates)fps.Items.Add(v==-1?"Uncapped":v.ToString());
        fps.SelectedIndex=Array.IndexOf(current.Rates,current.Rate);
        stereo.Visible=current.Game==2;
        fullEyes.Visible=current.Game==3 && !current.HasOptics;
        sampling.Visible=autoIPD.Visible=fitView.Visible=shortReset.Visible=current.HasOptics;
        recenter.Visible=!current.HasOptics;
        sampling.SelectedIndex=current.FullEyes?2:current.FullWidth?1:0;
        autoIPD.Checked=current.AutoIPD;
        fitView.Checked=current.FitView;
        stereo.SelectedIndex=current.Stereo==StereoMode.Mono?stereo.Items.Count-1:(int)current.Stereo;
        fullEyes.Checked=current.FullEyes;
        mute.Checked=current.Mute;swap.Checked=current.Swap;
    }
    void LoadProfile(int i) {
        updating=true;current=profiles[i];
        for(int j=0;j<2;j++)PaintKey(games[j],i==j);
        DisplayValues();updating=false;
        save.Enabled=launch.Enabled=current.Available&&!busy;
        launch.Text="Play Killzone "+current.Game;
        hands[1].Enabled=hands[2].Enabled=current.HasPointer;
        RefreshChoices();
        status.Text=!current.Available?"Place this app next to the K2VR or K3VR folder.":current.HasPointer?
            "Play saves these settings for Killzone "+current.Game+".":"Controller engine missing. Using the original head-aim launcher.";
    }
    void Edited(){RefreshChoices();}
    void RefreshChoices(){
        for(int i=0;i<hands.Length;i++)PaintKey(hands[i],i==current.Aim);
        string trigger=current.Aim==2?"Left":"Right";
        hint.Text=current.Aim==0?"Turn your head to aim. The right trigger fires and the left trigger toggles sights.":
            "Look around freely. "+trigger+" trigger fires. The other trigger toggles sights.\r\nUse the green dot to aim on foot. Sticks keep their usual functions.";
        swap.Enabled=current.Game==3 || current.Stereo!=StereoMode.Mono;
        string rate;
        if(current.HasOptics){
            int width=Profile.Widths[Array.IndexOf(Profile.Heights,current.Height)];
            string size=(current.FullWidth||current.FullEyes?width:width/2)+" × "+(current.FullEyes?current.Height*2:current.Height);
            rate="Source per eye "+size+". "+(current.FullEyes?"Extra vertical detail. Highest GPU cost.":
                current.FullWidth?"Full horizontal detail.":"Half width, upscaled for display.");
        }
        else if(current.Game==3)rate="Native stereo. Both eyes update together.";
        else if(current.Stereo==StereoMode.Mono)rate="Mono. Both eyes receive the same view.";
        else if(current.Stereo==StereoMode.Simultaneous)
            rate=(current.Rate>0?"Up to "+current.Rate+" stereo pairs per second. ":"Both eyes update together. ")+
                "Experimental. Uses more GPU memory.";
        else rate="Alternating eyes. "+(current.Rate>0?"Up to "+(current.Rate/2.0).ToString("0.#")+" new views per eye each second.":"Each eye gets half the game rate.");
        info.Text=rate+"\r\n"+(current.Mode==0?"Uses the bundled simulator. No headset needed.":"Uses the active Windows OpenXR runtime. Frame rates are targets.");
        if(!busy)status.Text="Choose Save or Play to keep these settings for Killzone "+current.Game+".";
    }
    void Persist(bool play){
        if(busy)return;
        try {
            current.Save();status.Text="Saved for Killzone "+current.Game+".";
            if(!play)return;
            string log=Path.Combine(current.Folder,"Local","play.log");
            if(Process.GetProcessesByName("K"+current.Game+"XPC").Length>0){status.Text="Close the running game before launching again.";return;}
            var proc=new Process{StartInfo=current.LaunchInfo(),EnableRaisingEvents=true};
            proc.Exited+=delegate{
                int result=proc.ExitCode;proc.Dispose();
                if(IsDisposed||!IsHandleCreated)return;
                BeginInvoke(new Action(delegate{
                    busy=false;LoadProfile(current.Game-2);
                    status.Text=result==0?"Game closed. Settings saved.":"Launch failed. Check "+log;
                    WindowState=FormWindowState.Normal;
                }));
            };
            if(!proc.Start())throw new InvalidOperationException("Windows could not start the game.");
            busy=true;save.Enabled=launch.Enabled=false;
            status.Text="Game running. The first launch may need several minutes to prepare shaders.";
            WindowState=FormWindowState.Minimized;
        }catch(Exception ex){MessageBox.Show(this,ex.Message,Text,MessageBoxButtons.OK,MessageBoxIcon.Error);}
    }
    public static void Verify(string path,string image){
        if(!File.Exists(Path.Combine(path,".verify-launcher")))throw new Exception("Use an isolated test directory");
        using(var f=new Launcher(path,2)){
            foreach(int id in new[]{0,1}){
                f.LoadProfile(id);
                if(!f.current.Available||f.current.Aim!=1)throw new Exception("Missing engine or right default");
                foreach(int m in new[]{1,2,0}){
                    f.runtime.SelectedIndex=m;
                    foreach(int input in new[]{1,0,2}){
                        f.current.Aim=input;f.RefreshChoices();f.current.Save();
                        var saved=new Profile(id+2,f.current.Folder);
                        var s=saved.LaunchInfo();
                        if(saved.Aim!=input || !s.Arguments.Contains("-Aim "+new[]{"Head","Right","Left"}[input]) || !s.Arguments.Contains("Play.ps1"))throw new Exception("Aim persistence");
                        if(m==2&&(!s.Arguments.Contains("-EyeWidth 3840")||saved.Rate!=(id==0?200:100)))throw new Exception("Wrong 5090 preset");
                    }
                }
                f.current.Aim=1;f.current.Save();
            }
            f.LoadProfile(0);
            if(f.stereo.Items.Count!=3 || f.stereo.SelectedIndex!=0)throw new Exception("Stereo defaults");
            f.stereo.SelectedIndex=1;
            foreach(int m in new[]{0,1,2}){
                f.runtime.SelectedIndex=m;
                f.current.Save();
                var p=new Profile(2,f.current.Folder);
                if(p.Rate!=new[]{60,90,100}[m] || p.Stereo!=StereoMode.Simultaneous ||
                   !p.LaunchInfo().Arguments.Contains(" -Simultaneous") || p.LaunchInfo().Arguments.Contains(" -Mono"))
                    throw new Exception("Simultaneous preset");
            }
            f.stereo.SelectedIndex=0;
            if(f.current.Rate!=200)throw new Exception("Alternating rate");
            f.fps.SelectedIndex=Array.IndexOf(f.current.Rates,75);
            f.stereo.SelectedIndex=1;
            if(f.current.Rate!=75)throw new Exception("Lost custom rate");
            f.stereo.SelectedIndex=2;
            f.current.Save();
            var mono=new Profile(2,f.current.Folder);
            if(!mono.LaunchInfo().Arguments.Contains(" -Mono") || mono.LaunchInfo().Arguments.Contains(" -Simultaneous"))
                throw new Exception("Mono selection");
            File.WriteAllText(mono.SettingsFile,"Extra=1\r\nAim=2\r\n");
            var legacy=new Profile(2,f.current.Folder);
            if(legacy.Stereo!=StereoMode.Mono || legacy.Aim!=2)throw new Exception("Settings migration");
            f.stereo.SelectedIndex=1;
            f.LoadProfile(1);
            f.sampling.SelectedIndex=2;
            f.current.Save();
            var k3=new Profile(3,f.current.Folder);
            if(!k3.LaunchInfo().Arguments.Contains(" -FullEyes") || k3.LaunchInfo().Arguments.Contains(" -Simultaneous"))
                throw new Exception("K3 profile isolation");
            f.LoadProfile(0);
            if(f.stereo.SelectedIndex!=1)throw new Exception("Lost K2 mode on switch");
            f.runtime.SelectedIndex=1;
            f.runtime.SelectedIndex=2;
            f.current.Save();
            f.LoadProfile(1);
            f.runtime.SelectedIndex=2;
            f.autoIPD.Checked=true;f.fitView.Checked=true;
            foreach(int option in new[]{2,0,1}){
                f.sampling.SelectedIndex=option;f.current.Save();
                var updated=new Profile(3,f.current.Folder);
                string cmd=updated.LaunchInfo().Arguments;
                if(updated.Rate!=100 || !updated.HasOptics || !updated.AutoIPD || !updated.FitView ||
                    !cmd.Contains(" -AutoIPD") || !cmd.Contains(" -FitView") ||
                    cmd.Contains(" -FullWidth")!=(option==1) || cmd.Contains(" -FullEyes")!=(option==2) ||
                    cmd.Contains(" -Simultaneous"))throw new Exception("K3 optical settings");
            }
            f.LoadProfile(0);
            string k2=f.current.LaunchInfo().Arguments;
            if(k2.Contains(" -FitView") || k2.Contains(" -AutoIPD") || k2.Contains(" -FullWidth") ||
               !k2.Contains(" -Simultaneous"))throw new Exception("K2 profile isolation");
            f.LoadProfile(1);
            f.ShowInTaskbar=false;f.Opacity=0;f.Show();Application.DoEvents();f.Refresh();
            using(var bitmap=new Bitmap(f.Width,f.Height)){f.DrawToBitmap(bitmap,new Rectangle(Point.Empty,f.Size));bitmap.Save(image,System.Drawing.Imaging.ImageFormat.Png);}
        }
    }
    [STAThread] public static int Main(string[] args){
        try{
            Application.EnableVisualStyles();Application.SetCompatibleTextRenderingDefault(false);
            if(args.Length==3&&args[0]=="--verify") {Verify(args[1],args[2]);return 0;}
            Application.Run(new Launcher(AppDomain.CurrentDomain.BaseDirectory,args.Length==1&&args[0]=="--k3"?3:args.Length==1&&args[0]=="--k2"?2:0));return 0;
        } catch(Exception e){
            if(args.Length==3&&args[0]=="--verify"){File.WriteAllText(args[2]+".err",e.ToString());return 1;}
            MessageBox.Show(e.Message,"Killzone VR Settings");return 1;
        }
    }
}
}
