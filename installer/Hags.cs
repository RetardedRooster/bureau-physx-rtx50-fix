// Hardware-accelerated GPU scheduling (HAGS). With HAGS on, the GPU PhysX smoke scenes run noticeably slower in this
// game (CUDA work waits behind rendering). Windows reads the setting only at boot (dxgkrnl), so it cannot be switched
// for the game alone or without a restart: the installer shows the state and can switch it (UAC + restart).
//  - Active now: D3DKMTQueryAdapterInfo(KMTQAITYPE_WDDM_2_7_CAPS) – HwSchSupported / HwSchEnabled bits.
//  - Next boot:  HKLM\SYSTEM\CurrentControlSet\Control\GraphicsDrivers  HwSchMode (2 = on, 1 = off, missing = default).
//  - The value found before the first change is kept in %APPDATA%\BureauPhysXSetup\hags_orig.txt (Uninstall offers it back).
using System;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using Microsoft.Win32;

static class Hags {
  const string Key = @"SYSTEM\CurrentControlSet\Control\GraphicsDrivers";
  const string Value = "HwSchMode";

  [StructLayout(LayoutKind.Sequential)] struct AdapterInfo { public uint hAdapter; public uint LuidLow; public int LuidHigh; public uint NumOfSources; public int bPrecise; }
  [StructLayout(LayoutKind.Sequential)] struct EnumAdapters2 { public uint NumAdapters; public IntPtr pAdapters; }
  [StructLayout(LayoutKind.Sequential)] struct QueryInfo { public uint hAdapter; public int Type; public IntPtr pData; public uint Size; }
  [StructLayout(LayoutKind.Sequential)] struct CloseAdapter { public uint hAdapter; }
  [DllImport("gdi32.dll")] static extern int D3DKMTEnumAdapters2(ref EnumAdapters2 p);
  [DllImport("gdi32.dll")] static extern int D3DKMTQueryAdapterInfo(ref QueryInfo p);
  [DllImport("gdi32.dll")] static extern int D3DKMTCloseAdapter(ref CloseAdapter p);
  const int KMTQAITYPE_WDDM_2_7_CAPS = 70;

  // Active state since boot: 1 = on, 0 = off, -1 = no adapter supports HAGS / unknown.
  public static int Active() {
    int result = -1;
    try {
      var e = new EnumAdapters2();
      if (D3DKMTEnumAdapters2(ref e) != 0 || e.NumAdapters == 0) return -1;
      int sz = Marshal.SizeOf(typeof(AdapterInfo));
      e.pAdapters = Marshal.AllocHGlobal(sz * (int)e.NumAdapters);
      IntPtr caps = Marshal.AllocHGlobal(4);
      try {
        if (D3DKMTEnumAdapters2(ref e) != 0) return -1;
        for (int i = 0; i < e.NumAdapters; i++) {
          var a = (AdapterInfo)Marshal.PtrToStructure(new IntPtr(e.pAdapters.ToInt64() + i * sz), typeof(AdapterInfo));
          Marshal.WriteInt32(caps, 0);
          var q = new QueryInfo { hAdapter = a.hAdapter, Type = KMTQAITYPE_WDDM_2_7_CAPS, pData = caps, Size = 4 };
          if (D3DKMTQueryAdapterInfo(ref q) == 0) {
            int c = Marshal.ReadInt32(caps);
            if ((c & 1) != 0) result = Math.Max(result, (c & 2) != 0 ? 1 : 0);
          }
          var cl = new CloseAdapter { hAdapter = a.hAdapter };
          D3DKMTCloseAdapter(ref cl);
        }
      } finally { Marshal.FreeHGlobal(e.pAdapters); Marshal.FreeHGlobal(caps); }
    } catch { return -1; }
    return result;
  }

  // Registry value for the next boot: 2 = on, 1 = off, 0 = not set (Windows default).
  public static int Configured() {
    try {
      using (var k = RegistryKey.OpenBaseKey(RegistryHive.LocalMachine, RegistryView.Registry64).OpenSubKey(Key)) {
        var v = k == null ? null : k.GetValue(Value);
        return v is int ? (int)v : 0;
      }
    } catch { return 0; }
  }

  static string SettingsDir { get { return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "BureauPhysXSetup"); } }
  static string OrigFile { get { return Path.Combine(SettingsDir, "hags_orig.txt"); } }
  public static int SavedOriginal() {
    try { return File.Exists(OrigFile) ? int.Parse(File.ReadAllText(OrigFile).Trim()) : -1; } catch { return -1; }
  }

  // One line for the PhysX tab, and whether it is a warning (HAGS on, or a change waiting for a restart).
  public static string StateText(out bool warn) {
    int act = Active(), cfg = Configured();
    warn = false;
    if (act < 0) return L.T("Hardveres GPU-ütemezés (HAGS): nem támogatott vagy ismeretlen.");
    bool next = cfg == 0 ? act == 1 : cfg == 2;
    if (next != (act == 1)) {
      warn = true;
      return next ? L.T("HAGS: most ki van kapcsolva, újraindítás után BE lesz kapcsolva.")
                  : L.T("HAGS: most be van kapcsolva, újraindítás után KI lesz kapcsolva.");
    }
    if (act == 1) { warn = true; return L.T("HAGS be van kapcsolva – ezzel a játék GPU-s PhysX-szel lassabb. Kikapcsolás ajánlott."); }
    return L.T("HAGS ki van kapcsolva (ajánlott ehhez a játékhoz).");
  }

  // True if the next boot will have HAGS on.
  public static bool NextBootOn() { int cfg = Configured(); return cfg == 0 ? Active() == 1 : cfg == 2; }

  // Elevated helper: "--hags <errfile> <1|2|0>" (0 = delete the value = Windows default).
  public static int HelperMode(string[] args) {
    try {
      int v = int.Parse(args[2]);
      using (var k = RegistryKey.OpenBaseKey(RegistryHive.LocalMachine, RegistryView.Registry64).OpenSubKey(Key, true)) {
        if (v == 0) k.DeleteValue(Value, false); else k.SetValue(Value, v, RegistryValueKind.DWord);
      }
      return 0;
    } catch (Exception ex) {
      try { File.WriteAllText(args[1], ex.Message); } catch { }
      return 1;
    }
  }

  // Writes HwSchMode (UAC). The value before our first change is remembered.
  public static void Set(int value) {
    if (SavedOriginal() < 0) {
      Directory.CreateDirectory(SettingsDir);
      File.WriteAllText(OrigFile, Configured().ToString());
    }
    var err = Path.Combine(Path.GetTempPath(), "bureau_hags_err.txt");
    if (File.Exists(err)) File.Delete(err);
    var psi = new System.Diagnostics.ProcessStartInfo(Assembly.GetExecutingAssembly().Location,
                                                      "--hags \"" + err + "\" " + value) {
      Verb = "runas", UseShellExecute = true, WindowStyle = System.Diagnostics.ProcessWindowStyle.Hidden };
    System.Diagnostics.Process p;
    try { p = System.Diagnostics.Process.Start(psi); }
    catch (System.ComponentModel.Win32Exception) { throw new Exception(L.T("A rendszergazdai jóváhagyás elmaradt, a HAGS-beállítás nem változott.")); }
    p.WaitForExit();
    if (p.ExitCode != 0) throw new Exception(L.F("A HAGS-beállítás írása nem sikerült: {0}", File.Exists(err) ? File.ReadAllText(err) : L.F("kód {0}", p.ExitCode)));
    if (Configured() != value) throw new Exception(L.T("A HAGS-beállítás írása után sem olvasható vissza."));
  }

  public static void ForgetOriginal() { try { File.Delete(OrigFile); } catch { } }
}
