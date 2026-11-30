// GPU debris (APEX GRB) for The Bureau.
//
// The game's own GRBCHECKED_1_1_api2_x86.dll cannot run on any GPU newer than Kepler (only sm_10-sm_30 code, and it
// needs cudart32_50_35.dll, which the game does not ship). NVIDIA's PhysX System Software has a 2021 rebuild of the
// same GRB SDK 1.1 (Engine\07022E82A068\GRB_1_x86.dll, made for Batman: Arkham Origins, which asks for the very same
// "GRBCHECKED_1_1_api2" module) with sm_52 PTX. Two things keep it from working here:
//  1. 8 of its 22 PTX modules no longer compile with today's ptxas: "cvta.<space>.u32 %r, symbol;" ("Argument 1 of
//     instruction 'cvt': must be register"). Fixed here: "mov.u32 %r, symbol; cvta.<space>.u32 %r, %r;" (same
//     result). The fixed fatbin keeps only the PTX entry (the old sm_30..sm_52 SASS is useless on these GPUs), so it
//     fits in place of the original; the PTX is LZ4-compressed like NVIDIA's.
//  2. Its host heap (= ApexGRBGPUMemSceneSize, 128 MB) overflows with the game's level meshes ("Out of host heap
//     memory!") -> 383 MB scene / 128 MB temp. APEX Destructible loads GRB only if scene + temp < 512 MB
//     (cmp 0x200 at APEX_DestructibleCHECKED_x86.dll 0x10064fd2), otherwise it silently stays on the CPU.
// The fixed DLL is written next to the game as GRB_1_x86.dll; GRBCHECKED_1_1_api2_x86.dll becomes our small shim
// (bureau/grbshim) that loads it and logs GRB's messages to grb_shim.log. No NVIDIA file is redistributed.
using System;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;

static class Grb {
  public const string NvidiaGrb = @"C:\Program Files (x86)\NVIDIA Corporation\PhysX\Engine\07022E82A068\GRB_1_x86.dll";
  public const string GameName = "GRBCHECKED_1_1_api2_x86.dll";
  public const string FixedName = "GRB_1_x86.dll";
  public const string BackupDir = "_orig_grb";
  const string ShimMarker = "GRB shim loaded";
  public const int SceneMB = 383, TempMB = 128, OrigSceneMB = 128, OrigTempMB = 128;

  public static bool Available() { return File.Exists(NvidiaGrb); }

  public static bool IsInstalled(string game) {
    var bin = Setup.BinDir(game);
    var shim = Path.Combine(bin, GameName);
    return File.Exists(Path.Combine(bin, FixedName)) && File.Exists(shim) && IsShim(shim);
  }
  static bool IsShim(string path) {
    var b = File.ReadAllBytes(path);
    return b.Length < 200000 && Encoding.ASCII.GetString(b).Contains(ShimMarker);
  }

  public static void Install(string game, Action<string> log) {
    var bin = Setup.BinDir(game);
    if (!Available()) throw new Exception(L.F("Nem található az NVIDIA GRB-modulja:\n{0}\n\nTelepítsd az NVIDIA PhysX System Software-t.", NvidiaGrb));
    if (!File.Exists(Path.Combine(bin, "cudart32_65.dll")))
      throw new Exception(L.T("Hiányzik a cudart32_65.dll a játék mellől (a PhysXCore-frissítés teszi fel) – előbb a PhysX telepítése kell."));
    var shim = Path.Combine(bin, GameName);
    var bak = Path.Combine(bin, BackupDir);
    if (File.Exists(shim) && !IsShim(shim) && !File.Exists(Path.Combine(bak, GameName))) {
      Directory.CreateDirectory(bak);
      File.Copy(shim, Path.Combine(bak, GameName));
    }
    int fatbins, fixes;
    var fixedDll = PatchFatbins(File.ReadAllBytes(NvidiaGrb), out fatbins, out fixes);
    if (fatbins == 0) throw new Exception(L.T("Az NVIDIA GRB-modulja nem a várt változat (nincs javítandó GPU-kód)."));
    File.WriteAllBytes(Path.Combine(bin, FixedName), fixedDll);
    log(L.F("GRB: az NVIDIA GRB-modulja javítva ({0} GPU-modul, {1} utasítás) → {2}", fatbins, fixes, FixedName));
    using (var s = System.Reflection.Assembly.GetExecutingAssembly().GetManifestResourceStream(GameName))
    using (var f = File.Create(shim)) s.CopyTo(f);
    SetIni(game, true, log);
    log(L.T("GPU-s törmelék bekapcsolva."));
  }

  public static void Uninstall(string game, Action<string> log) {
    var bin = Setup.BinDir(game);
    var shim = Path.Combine(bin, GameName);
    var orig = Path.Combine(bin, BackupDir, GameName);
    if (File.Exists(orig)) { File.Copy(orig, shim, true); Directory.Delete(Path.Combine(bin, BackupDir), true); }
    else if (File.Exists(shim) && IsShim(shim)) log(L.T("GRB: nincs mentett eredeti – a Steam fájlellenőrzése visszaállítja."));
    foreach (var f in new[] { FixedName, "grb_shim.log", "grb_shim_prev.log" }) { var p = Path.Combine(bin, f); if (File.Exists(p)) File.Delete(p); }
    SetIni(game, false, log);
    log(L.T("GPU-s törmelék kikapcsolva, az eredeti GRB-modul visszaállítva."));
  }

  static void SetIni(string game, bool on, Action<string> log) {
    bool ro;
    bool ok = Setup.EditIni(game, t => {
      t = Setup.SetValue(t, "SystemSettings", "ApexGRBEnable", on ? "true" : "false");
      t = Setup.SetValue(t, "SystemSettings", "ApexGRBGPUMemSceneSize", (on ? SceneMB : OrigSceneMB).ToString());
      t = Setup.SetValue(t, "SystemSettings", "ApexGRBGPUMemTempDataSize", (on ? TempMB : OrigTempMB).ToString());
      return t;
    }, out ro);
    if (ok) log(on ? L.F("XEngine.ini: ApexGRBEnable=true, GRB-memória {0}/{1} MB.", SceneMB, TempMB) : L.T("XEngine.ini: ApexGRBEnable=false."));
    else log(L.T("Az XEngine.ini még nem létezik (indítsd el egyszer a játékot), a GRB-beállítás kimaradt."));
  }

  // ---- fatbin patch (same as bureau/grbshim/FatbinPtx.java "patch") ----
  static readonly Regex CvtaSym = new Regex(@"cvta\.(global|shared|const|local)\.(u32|u64)\s+(%\w+),\s*([A-Za-z_$][\w$]*)\s*;");

  public static byte[] PatchFatbins(byte[] b, out int patched, out int fixes) {
    patched = 0; fixes = 0;
    for (int bas = 0; bas + 16 <= b.Length; bas += 4) {
      if (BitConverter.ToUInt32(b, bas) != 0xBA55ED50u) continue;
      long total = BitConverter.ToInt64(b, bas + 8);
      if (total <= 0 || bas + 16 + total > b.Length) continue;
      int p = bas + 16;
      while (p < bas + 16 + total) {
        int kind = BitConverter.ToUInt16(b, p), hdr = BitConverter.ToInt32(b, p + 4);
        long size = BitConverter.ToInt64(b, p + 8);
        int eflags = BitConverter.ToInt32(b, p + 0x28);
        if (kind == 1) {
          byte[] raw = (eflags & 0x2000) != 0 ? Lz4Decode(b, p + hdr, (int)size, BitConverter.ToInt32(b, p + 0x38))
                                              : b.Skip(p + hdr).Take((int)size).ToArray();
          string ptx = Encoding.GetEncoding(28591).GetString(raw);
          int n = 0;
          string fixedPtx = CvtaSym.Replace(ptx, m => { n++; string r = m.Groups[3].Value, w = m.Groups[2].Value;
            return "mov." + w + " " + r + ", " + m.Groups[4].Value + "; cvta." + m.Groups[1].Value + "." + w + " " + r + ", " + r + ";"; });
          if (n > 0) {
            byte[] text = Encoding.GetEncoding(28591).GetBytes(fixedPtx);
            byte[] comp = Lz4Encode(text);
            if (!Lz4Decode(comp, 0, comp.Length, text.Length).SequenceEqual(text)) throw new Exception("LZ4 round trip failed");
            int padded = (comp.Length + 7) & ~7;
            if (16 + hdr + padded > 16 + total) throw new Exception("fatbin does not fit");
            byte[] eh = new byte[hdr]; Array.Copy(b, p, eh, 0, hdr);
            BitConverter.GetBytes((long)padded).CopyTo(eh, 8);
            BitConverter.GetBytes(comp.Length).CopyTo(eh, 0x10);
            BitConverter.GetBytes(eflags | 0x2000).CopyTo(eh, 0x28);
            BitConverter.GetBytes((long)text.Length).CopyTo(eh, 0x38);
            Array.Clear(b, bas + 16, (int)total);
            BitConverter.GetBytes((long)(hdr + padded)).CopyTo(b, bas + 8);
            Array.Copy(eh, 0, b, bas + 16, hdr);
            Array.Copy(comp, 0, b, bas + 16 + hdr, comp.Length);
            patched++; fixes += n;
            break;
          }
        }
        p += hdr + (int)size;
      }
      bas += (int)(16 + total) - 4;
    }
    return b;
  }

  static byte[] Lz4Decode(byte[] src, int off, int len, int usize) {
    var o = new byte[usize];
    int ip = off, end = off + len, op = 0;
    while (ip < end && op < usize) {
      int tok = src[ip++], lit = tok >> 4;
      if (lit == 15) { int x; do { x = src[ip++]; lit += x; } while (x == 255); }
      for (int k = 0; k < lit && op < usize; k++) o[op++] = src[ip++];
      if (ip >= end || op >= usize) break;
      int moff = src[ip] | (src[ip + 1] << 8); ip += 2;
      int ml = tok & 15;
      if (ml == 15) { int x; do { x = src[ip++]; ml += x; } while (x == 255); }
      ml += 4;
      for (int k = 0; k < ml && op < usize; k++, op++) o[op] = o[op - moff];
    }
    if (op != usize) Array.Resize(ref o, op);
    return o;
  }

  static byte[] Lz4Encode(byte[] src) {
    var o = new MemoryStream(src.Length / 2);
    int n = src.Length, anchor = 0, ip = 0, limit = n - 12;
    var table = new int[1 << 16]; for (int i = 0; i < table.Length; i++) table[i] = -1;
    while (ip < limit) {
      uint v = (uint)(src[ip] | src[ip + 1] << 8 | src[ip + 2] << 16 | src[ip + 3] << 24);
      int h = (int)((v * 2654435761u) >> 16);
      int r = table[h]; table[h] = ip;
      if (r >= 0 && ip - r <= 65535 && src[r] == src[ip] && src[r + 1] == src[ip + 1] && src[r + 2] == src[ip + 2] && src[r + 3] == src[ip + 3]) {
        int ml = 4;
        while (ip + ml < n - 5 && src[r + ml] == src[ip + ml]) ml++;
        Emit(o, src, anchor, ip - anchor, ip - r, ml);
        ip += ml; anchor = ip;
      } else ip++;
    }
    Emit(o, src, anchor, n - anchor, 0, 0);
    return o.ToArray();
  }
  static void Emit(MemoryStream o, byte[] src, int lit, int litLen, int off, int ml) {
    int mlc = ml == 0 ? 0 : ml - 4;
    o.WriteByte((byte)((Math.Min(litLen, 15) << 4) | Math.Min(mlc, 15)));
    if (litLen >= 15) { int r = litLen - 15; while (r >= 255) { o.WriteByte(255); r -= 255; } o.WriteByte((byte)r); }
    o.Write(src, lit, litLen);
    if (ml == 0) return;
    o.WriteByte((byte)(off & 0xff)); o.WriteByte((byte)(off >> 8));
    if (mlc >= 15) { int r = mlc - 15; while (r >= 255) { o.WriteByte(255); r -= 255; } o.WriteByte((byte)r); }
  }
}
