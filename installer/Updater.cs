// Self-updater: checks the public GitHub repo's latest release, downloads BureauPhysXSetup.exe, verifies its size
// and SHA-256 against the release asset's digest, then replaces the running exe and restarts it.
//
// Replacement: the running exe can't overwrite itself, so the downloaded copy (in %TEMP%\BureauPhysXSetup_update) is
// started with "--install-update <target> <pid>": it waits until the old process has exited, copies itself over the
// target (elevated once via UAC if the folder isn't writable), starts the target with "--updated <tempdir>" and exits.
// The restarted installer deletes the temp folder (only that exact folder).
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Net;
using System.Reflection;
using System.Security.Cryptography;
using System.Threading;
using System.Web.Script.Serialization;

[assembly: AssemblyTitle("The Bureau GPU PhysX & Graphics Setup")]
[assembly: AssemblyProduct("BureauPhysXSetup")]
[assembly: AssemblyVersion("2.1.1.0")]
[assembly: AssemblyFileVersion("2.1.1.0")]

static class Updater {
  const string Api = "https://api.github.com/repos/RetardedRooster/bureau-physx-rtx50-fix/releases/latest";
  const string AssetName = "BureauPhysXSetup.exe";
  public static string PretendVersion;   // "--pretend-version x.y.z" (testing: makes the current release look newer)

  public class Release { public Version Ver; public string Tag, Url, Sha256, Page; public long Size; }

  static Version Norm(Version v) { return new Version(v.Major, v.Minor, Math.Max(0, v.Build)); }

  public static Version Current {
    get { return Norm(PretendVersion != null ? new Version(PretendVersion) : Assembly.GetExecutingAssembly().GetName().Version); }
  }
  public static string CurrentText { get { return "v" + Current.ToString(3); } }

  static string SettingsDir() {
    return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "BureauPhysXSetup");
  }
  public static bool AutoCheck {
    get { try { return File.ReadAllText(Path.Combine(SettingsDir(), "autoupdate.txt")).Trim() != "0"; } catch { return true; } }
    set { try { Directory.CreateDirectory(SettingsDir()); File.WriteAllText(Path.Combine(SettingsDir(), "autoupdate.txt"), value ? "1" : "0"); } catch { } }
  }

  static WebClient Client() {
    ServicePointManager.SecurityProtocol = (SecurityProtocolType)3072;   // TLS 1.2 (.NET 4 default is older)
    var wc = new WebClient();
    wc.Headers[HttpRequestHeader.UserAgent] = "BureauPhysXSetup-updater";
    return wc;
  }

  // Latest published release, or null if it has no installer asset. Throws on network errors.
  public static Release Latest() {
    string json;
    using (var wc = Client()) {
      wc.Headers[HttpRequestHeader.Accept] = "application/vnd.github+json";
      json = wc.DownloadString(Api);
    }
    var o = (Dictionary<string, object>)new JavaScriptSerializer().DeserializeObject(json);
    var tag = (string)o["tag_name"];
    Version v;
    if (!Version.TryParse(tag.TrimStart('v', 'V'), out v)) return null;
    foreach (var a0 in (object[])o["assets"]) {
      var a = (Dictionary<string, object>)a0;
      if (!string.Equals((string)a["name"], AssetName, StringComparison.OrdinalIgnoreCase)) continue;
      object d; a.TryGetValue("digest", out d);
      var dig = d as string;
      return new Release {
        Ver = Norm(v), Tag = tag, Url = (string)a["browser_download_url"], Size = Convert.ToInt64(a["size"]),
        Sha256 = dig != null && dig.StartsWith("sha256:") ? dig.Substring(7).ToLowerInvariant() : null,
        Page = o.ContainsKey("html_url") ? (string)o["html_url"] : null };
    }
    return null;
  }

  public static bool IsNewer(Release r) { return r != null && r.Ver > Current; }

  public static string UpdateDir { get { return Path.Combine(Path.GetTempPath(), "BureauPhysXSetup_update"); } }

  // Downloads and verifies the new installer; returns its path. progress: 0..100.
  public static string Download(Release r, Action<int> progress) {
    if (!r.Url.StartsWith("https://github.com/RetardedRooster/bureau-physx-rtx50-fix/releases/download/", StringComparison.Ordinal))
      throw new Exception("unexpected download URL: " + r.Url);
    if (r.Sha256 == null) throw new Exception(L.T("A kiadáshoz nincs SHA-256 ellenőrzőösszeg – a frissítés nem ellenőrizhető."));
    var dir = UpdateDir;
    if (Directory.Exists(dir)) Directory.Delete(dir, true);
    Directory.CreateDirectory(dir);
    var path = Path.Combine(dir, AssetName);
    var done = new ManualResetEvent(false);
    Exception err = null;
    using (var wc = Client()) {
      wc.DownloadProgressChanged += (s, e) => { if (progress != null) progress(e.ProgressPercentage); };
      wc.DownloadFileCompleted += (s, e) => { err = e.Error; done.Set(); };
      wc.DownloadFileAsync(new Uri(r.Url), path);
      done.WaitOne();
    }
    if (err != null) throw err;
    var len = new FileInfo(path).Length;
    if (len != r.Size) { File.Delete(path); throw new Exception(L.F("Hibás méret: {0} bájt ({1} helyett).", len, r.Size)); }
    string h;
    using (var f = File.OpenRead(path)) using (var sha = SHA256.Create())
      h = BitConverter.ToString(sha.ComputeHash(f)).Replace("-", "").ToLowerInvariant();
    if (h != r.Sha256) { File.Delete(path); throw new Exception(L.T("Az SHA-256 ellenőrzőösszeg nem egyezik – a letöltött fájl törölve.")); }
    return path;
  }

  // Called from the running (old) installer: hands over to the downloaded copy, which replaces us after we exit.
  public static void StartInstall(string newExe) {
    var target = Assembly.GetExecutingAssembly().Location;
    Process.Start(new ProcessStartInfo(newExe,
      "--install-update \"" + target + "\" " + Process.GetCurrentProcess().Id) { UseShellExecute = false });
  }

  // "--install-update <target> <pid> [--copy-only]" mode of the downloaded copy.
  public static int InstallMode(string[] args) {
    var target = args[1];
    int pid; int.TryParse(args[2], out pid);
    bool copyOnly = args.Length > 3 && args[3] == "--copy-only";
    var self = Assembly.GetExecutingAssembly().Location;
    try { using (var p = Process.GetProcessById(pid)) p.WaitForExit(30000); } catch (ArgumentException) { }
    Exception last = null;
    for (int i = 0; i < 40; i++) {   // the old exe may stay locked briefly after its process ended
      try { File.Copy(self, target, true); last = null; break; }
      catch (UnauthorizedAccessException ex) { last = ex; break; }
      catch (IOException ex) { last = ex; Thread.Sleep(250); }
    }
    if (last is UnauthorizedAccessException && !copyOnly) {
      // Folder not writable (e.g. Program Files): one elevated copy, then continue here unelevated.
      try {
        var p = Process.Start(new ProcessStartInfo(self, "--install-update \"" + target + "\" 0 --copy-only") { UseShellExecute = true, Verb = "runas" });
        p.WaitForExit();
        last = p.ExitCode == 0 ? null : new Exception("elevated copy failed");
      } catch (Exception ex) { last = ex; }
    }
    if (copyOnly) return last == null ? 0 : 1;
    if (last != null) {
      System.Windows.Forms.MessageBox.Show(L.F("A frissítés nem sikerült: {0}\n\nAz új telepítő itt található:\n{1}", last.Message, self),
        "BureauPhysXSetup", System.Windows.Forms.MessageBoxButtons.OK, System.Windows.Forms.MessageBoxIcon.Error);
      return 1;
    }
    if (Environment.GetEnvironmentVariable("BUREAU_UPDATE_NORESTART") == "1") return 0;   // testing: no window
    Process.Start(new ProcessStartInfo(target, "--updated \"" + Path.GetDirectoryName(self) + "\"") { UseShellExecute = false });
    return 0;
  }

  // "--updated <dir>" in the restarted installer: remove the temp copy (only our own update folder).
  public static void Cleanup(string dir) {
    if (!string.Equals(Path.GetFullPath(dir).TrimEnd('\\'), Path.GetFullPath(UpdateDir).TrimEnd('\\'), StringComparison.OrdinalIgnoreCase)) return;
    new Thread(() => {
      for (int i = 0; i < 40; i++) {
        try { if (Directory.Exists(dir)) Directory.Delete(dir, true); return; } catch { Thread.Sleep(250); }
      }
    }) { IsBackground = true }.Start();
  }
}
