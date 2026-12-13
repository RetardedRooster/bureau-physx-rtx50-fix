// "Diagnostics" tab: optional logging + bug report.
//
// The switch writes / removes Binaries\Win32\bureau_diag_on. With it, the nvcuda proxy and the GRB shim log each game
// session into <game>\BureauFixLogs\<date_time>\ (see proxy/diag.c). Nothing is sent anywhere automatically: "Create bug
// report" zips the latest sessions (user name and profile path replaced) onto the desktop, and - only if the user agrees
// - opens the project's GitHub "new issue" page, where the user attaches the zip.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Text;
using System.Windows.Forms;

static class Diag {
  public const string Flag = "bureau_diag_on";
  public const string LogsDir = "BureauFixLogs";
  public const string IssueUrl = "https://github.com/RetardedRooster/bureau-physx-rtx50-fix/issues/new";

  public static bool Enabled(string game) { return game != null && File.Exists(Path.Combine(Setup.BinDir(game), Flag)); }
  public static void SetEnabled(string game, bool on) {
    var p = Path.Combine(Setup.BinDir(game), Flag);
    if (on) File.WriteAllBytes(p, new byte[0]);
    else if (File.Exists(p)) File.Delete(p);
  }
  public static string Logs(string game) { return Path.Combine(game, LogsDir); }

  public static DirectoryInfo[] Sessions(string game) {
    var d = new DirectoryInfo(Logs(game));
    if (!d.Exists) return new DirectoryInfo[0];
    return d.GetDirectories().OrderByDescending(x => x.Name).ToArray();
  }
  public static long Size(DirectoryInfo d) { return d.GetFiles("*", SearchOption.AllDirectories).Sum(f => f.Length); }

  // Text with the Windows user name / profile path replaced (logs contain paths).
  static string Anonymize(string t) {
    var prof = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
    if (!string.IsNullOrEmpty(prof)) t = t.Replace(prof, "%USERPROFILE%").Replace(prof.ToLowerInvariant(), "%USERPROFILE%");
    var user = Environment.UserName;
    if (!string.IsNullOrEmpty(user) && user.Length >= 3) t = t.Replace(user, "<user>");
    var pc = Environment.MachineName;
    if (!string.IsNullOrEmpty(pc) && pc.Length >= 3) t = t.Replace(pc, "<pc>");
    return t;
  }

  static string StateText(string game) {
    var sb = new StringBuilder();
    sb.AppendLine("Setup: " + Updater.CurrentText);
    var bin = Setup.BinDir(game);
    sb.AppendLine("GPU PhysX installed: " + Setup.IsInstalled(game));
    sb.AppendLine("GPU debris (GRB): " + Grb.IsInstalled(game));
    var core = Setup.PhysXCoreState(game); if (core != null) sb.AppendLine(core);
    var dp = Setup.DriverProfileState(); if (dp != null) sb.AppendLine(dp);
    sb.AppendLine("Particles: " + Setup.ReadParticles(game) + "%");
    int i, s; Setup.ReadDebris(game, out i, out s); sb.AppendLine("Debris limits: " + i + " / " + s);
    foreach (var f in new[] { "nvcuda.dll", "GRBCHECKED_1_1_api2_x86.dll", "GRB_1_x86.dll", "PhysXCore.dll", "cudart32_65.dll", "TheBureau.exe" }) {
      var p = Path.Combine(bin, f);
      if (!File.Exists(p)) { sb.AppendLine(f + ": missing"); continue; }
      var v = FileVersionInfo.GetVersionInfo(p);
      sb.AppendLine(f + ": " + new FileInfo(p).Length + " bytes, version " + v.FileVersion);
    }
    var ptx = Path.Combine(bin, "cuda_ptx");
    sb.AppendLine("cuda_ptx files: " + (Directory.Exists(ptx) ? Directory.GetFiles(ptx).Length : 0));
    foreach (var f in new[] { "cuda_fake_cc", "alloc_pool_off", "reg_cache_off", "tex_cache_off", "rhi_cache_off", "turb_streams_on" })
      if (File.Exists(Path.Combine(bin, f))) sb.AppendLine("switch file: " + f);
    sb.AppendLine("Monitor: " + Setup.PhysicalScreen().Width + "x" + Setup.PhysicalScreen().Height);
    sb.AppendLine("OS: " + Environment.OSVersion + (Environment.Is64BitOperatingSystem ? " 64-bit" : ""));
    return sb.ToString();
  }

  static void AddText(ZipArchive z, string name, string text) {
    var e = z.CreateEntry(name);
    using (var w = new StreamWriter(e.Open(), new UTF8Encoding(false))) w.Write(Anonymize(text));
  }

  // Zips the newest `count` sessions + the base logs + the install state. Returns the zip path.
  public static string CreateReport(string game, int count) {
    var desk = Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory);
    var zip = Path.Combine(desk, "BureauFix_report_" + DateTime.Now.ToString("yyyy-MM-dd_HH-mm-ss") + ".zip");
    var bin = Setup.BinDir(game);
    using (var fs = File.Create(zip))
    using (var z = new ZipArchive(fs, ZipArchiveMode.Create)) {
      AddText(z, "install_state.txt", StateText(game));
      foreach (var f in new[] { "bureau_cuda.log", "bureau_cuda_prev.log", "grb_shim.log", "grb_shim_prev.log" }) {
        var p = Path.Combine(bin, f);
        if (File.Exists(p)) AddText(z, "base_logs/" + f, ReadShared(p));
      }
      var ini = Setup.IniPath(game);
      if (File.Exists(ini)) AddText(z, "XEngine.ini", ReadShared(ini));
      foreach (var d in Sessions(game).Take(count))
        foreach (var f in d.GetFiles())
          if (f.Length < 64L << 20) AddText(z, "sessions/" + d.Name + "/" + f.Name, ReadShared(f.FullName));
    }
    return zip;
  }
  static string ReadShared(string path) {   // the game may still be writing the log
    using (var s = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
    using (var r = new StreamReader(s, Encoding.Default)) return r.ReadToEnd();
  }

  public static string IssueLink(string zipName) {
    var title = "Bug report (" + Updater.CurrentText + ")";
    var body = "**What happened** (crash, low fps, missing effects, …):\n\n\n" +
               "**Where in the game** (mission / place, roughly when):\n\n\n" +
               "**Report file:** please drag `" + zipName + "` (on your desktop) into this box.\n";
    return IssueUrl + "?title=" + Uri.EscapeDataString(title) + "&body=" + Uri.EscapeDataString(body);
  }
}

class DiagTab {
  readonly Func<string> game; readonly Action<string> log; readonly Form owner;
  readonly CheckBox enable = new CheckBox();
  readonly Label state = new Label();
  readonly Button open = new Button(), report = new Button(), clear = new Button();
  readonly NumericUpDown count = new NumericUpDown();

  public DiagTab(TabPage tab, Form owner, Func<string> game, Action<string> log) {
    this.game = game; this.log = log; this.owner = owner;
    var intro = new Label {
      Text = L.T("Ha valami nem működik (összeomlás, alacsony fps, hiányzó effektek), kapcsold be a diagnosztikai naplózást, " +
                 "játssz a hibás részig, majd készíts hibajelentést. A napló minden játékindításkor új mappába kerül a játék " +
                 "mappájában (BureauFixLogs): fps, szálak és memória, GPU-s PhysX- és törmelékadatok, hibák. Kicsit lassíthatja a játékot."),
      Location = new Point(10, 8), Size = new Size(564, 84) };
    var privacy = new Label {
      Text = L.T("Semmi sem kerül el automatikusan. A hibajelentés egy zip-fájl az asztalon (a Windows-felhasználónév és a gépnév " +
                 "kicserélve); azt te csatolod a GitHub-hibajelentéshez, ha szeretnéd."),
      Location = new Point(10, 96), Size = new Size(564, 40), ForeColor = SystemColors.GrayText };
    enable.Text = L.T("Diagnosztikai naplózás bekapcsolva"); enable.Location = new Point(10, 142); enable.Size = new Size(400, 24);
    state.Location = new Point(10, 170); state.Size = new Size(564, 40);
    var cl = new Label { Text = L.T("A jelentésbe kerülő legutóbbi játékindítások:"), Location = new Point(10, 218), Size = new Size(300, 22), TextAlign = ContentAlignment.MiddleLeft };
    count.Minimum = 1; count.Maximum = 20; count.Value = 3; count.Location = new Point(314, 218); count.Size = new Size(60, 23);
    report.Text = L.T("Hibajelentés készítése"); report.Location = new Point(10, 252); report.Size = new Size(190, 32);
    open.Text = L.T("Naplómappa megnyitása"); open.Location = new Point(206, 252); open.Size = new Size(180, 32);
    clear.Text = L.T("Naplók törlése"); clear.Location = new Point(392, 252); clear.Size = new Size(150, 32);
    var hint = new Label {
      Text = L.T("A naplózás csak telepített GPU PhysX-javítással működik (a proxy írja). A kapcsoló a következő játékindítástól érvényes."),
      Location = new Point(10, 296), Size = new Size(564, 40), ForeColor = SystemColors.GrayText };
    tab.Controls.AddRange(new Control[] { intro, privacy, enable, state, cl, count, report, open, clear, hint });

    enable.CheckedChanged += (s, e) => {
      var g = game(); if (g == null || enable.Checked == Diag.Enabled(g)) return;
      try { Diag.SetEnabled(g, enable.Checked); log(enable.Checked ? L.T("Diagnosztikai naplózás bekapcsolva (a következő játékindítástól).") : L.T("Diagnosztikai naplózás kikapcsolva.")); }
      catch (Exception ex) { log(L.F("HIBA: {0}", ex.Message)); }
      Refresh();
    };
    open.Click += (s, e) => {
      var g = game(); if (g == null) return;
      Directory.CreateDirectory(Diag.Logs(g));
      Process.Start("explorer.exe", "\"" + Diag.Logs(g) + "\"");
    };
    report.Click += (s, e) => MakeReport();
    clear.Click += (s, e) => {
      var g = game(); if (g == null) return;
      var ses = Diag.Sessions(g);
      if (ses.Length == 0) return;
      if (MessageBox.Show(owner, L.F("Törlöm a(z) {0} naplómappát ({1})? Ez nem vonható vissza.", ses.Length, Diag.Logs(g)),
                          L.T("Naplók törlése"), MessageBoxButtons.YesNo, MessageBoxIcon.Warning) != DialogResult.Yes) return;
      int n = 0;
      foreach (var d in ses) try { d.Delete(true); n++; } catch { }
      log(L.F("{0} naplómappa törölve.", n));
      Refresh();
    };
    Refresh();
  }

  void MakeReport() {
    var g = game(); if (g == null) return;
    try {
      var zip = Diag.CreateReport(g, (int)count.Value);
      log(L.F("Hibajelentés: {0}", zip));
      Process.Start("explorer.exe", "/select,\"" + zip + "\"");
      if (MessageBox.Show(owner, L.T("A hibajelentés elkészült az asztalon. Megnyissam a GitHub hibabejelentő oldalát? " +
                                     "Ott írd le a hibát, és húzd a zip-fájlt a szövegmezőbe. (GitHub-fiók kell hozzá.)"),
                          L.T("Hibajelentés"), MessageBoxButtons.YesNo, MessageBoxIcon.Question) == DialogResult.Yes)
        Process.Start(Diag.IssueLink(Path.GetFileName(zip)));
    } catch (Exception ex) { log(L.F("HIBA: {0}", ex.Message)); }
  }

  public void Refresh() {
    var g = game();
    bool ok = g != null;
    enable.Enabled = open.Enabled = report.Enabled = clear.Enabled = count.Enabled = ok;
    if (!ok) { state.Text = ""; return; }
    enable.Checked = Diag.Enabled(g);
    var ses = Diag.Sessions(g);
    long size = ses.Sum(d => Diag.Size(d));
    state.Text = ses.Length == 0 ? L.T("Még nincs napló.")
               : L.F("{0} naplózott játékindítás, {1:0.0} MB. Legutóbbi: {2}", ses.Length, size / 1048576.0, ses[0].Name);
    state.ForeColor = SystemColors.ControlText;
  }
}
