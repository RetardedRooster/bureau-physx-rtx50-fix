// Optional diagnostic logging (included from nvcuda_proxy.c).
//
// Off by default. On when the file "bureau_diag_on" exists next to the proxy (the setup program's
// "Diagnostic logging" switch writes it). Then each game session gets its own folder
//   <game>\BureauFixLogs\<YYYY-MM-DD_HH-MM-SS>\
// with nvcuda.log (this proxy: module replacement, CUDA call rates and in-call times, GPU kernel
// samples, the turbulence launch sequence, exceptions, and a performance line every 2 s: fps,
// longest frame, busiest threads, 32-bit address space), grb_shim.log (the GRB shim finds the folder
// through the BUREAU_DIAG_DIR environment variable), system.txt and a copy of XEngine.ini.
// Off: only the short bureau_cuda.log next to the proxy, as before.

#define PROXY_VERSION "2.3.1"

__declspec(dllimport) HANDLE WINAPI CreateToolhelp32Snapshot(u32, u32);
__declspec(dllimport) BOOL WINAPI Thread32First(HANDLE, void*);
__declspec(dllimport) BOOL WINAPI Thread32Next(HANDLE, void*);
__declspec(dllimport) HANDLE WINAPI OpenThread(u32, BOOL, u32);
__declspec(dllimport) BOOL WINAPI GetThreadTimes(HANDLE, u64*, u64*, u64*, u64*);
__declspec(dllimport) u32 WINAPI VirtualQuery(const void*, void*, u32);
__declspec(dllimport) BOOL WINAPI K32GetProcessMemoryInfo(HANDLE, void*, u32);
__declspec(dllimport) HANDLE WINAPI GetCurrentProcess(void);
__declspec(dllimport) u32 WINAPI GetCurrentProcessId(void);
__declspec(dllimport) void WINAPI GetLocalTime(unsigned short*);
__declspec(dllimport) void WINAPI GetSystemTimeAsFileTime(u64*);
__declspec(dllimport) HANDLE WINAPI CreateThread(void*, u32, u32 (WINAPI*)(void*), void*, u32, u32*);
__declspec(dllimport) void WINAPI Sleep(u32);
__declspec(dllimport) BOOL WINAPI CopyFileA(const char*, const char*, BOOL);
__declspec(dllimport) BOOL WINAPI SetEnvironmentVariableA(const char*, const char*);

// g_diag: declared in nvcuda_proxy.c
static char g_diag_dir[700];       // session folder, with trailing backslash
static volatile u32 g_frames;      // Present calls
static volatile u32 g_frame_max_q; // longest frame in the current window (QPC ticks, 10 MHz)
static u32 g_frame_last_q;

static char* fmt2(char* o, u32 v) { *o++ = (char)('0' + v / 10 % 10); *o++ = (char)('0' + v % 10); return o; }

// Decides diag mode and, if on, creates the session folder. Returns the log path to use.
static void diag_init(char* log_path) {
  char flag[700]; scpy(scpy(flag, g_dir), "bureau_diag_on");
  g_diag = GetFileAttributesA(flag) != INVALID_FILE_ATTRIBUTES;
  if (!g_diag) {
    char prev[700]; scpy(scpy(prev, g_dir), "bureau_cuda_prev.log"); scpy(scpy(log_path, g_dir), "bureau_cuda.log");
    MoveFileExA(log_path, prev, 1);
    return;
  }
  // game root = proxy folder without "Binaries\Win32\"
  char root[600]; scpy(root, g_dir);
  u32 n = slen(root);
  const char* tail = "binaries\\win32\\"; u32 tl = slen(tail);
  if (n > tl) {
    int same = 1;
    for (u32 i = 0; i < tl; i++) { char c = root[n - tl + i]; if (c >= 'A' && c <= 'Z') c += 32; if (c != tail[i]) same = 0; }
    if (same) root[n - tl] = 0;
  }
  char* o = scpy(scpy(g_diag_dir, root), "BureauFixLogs");
  CreateDirectoryA(g_diag_dir, 0);
  unsigned short st[8]; GetLocalTime(st);   // year, month, dow, day, hour, minute, second, ms
  *o++ = '\\'; o = fmt_u(o, st[0], 10, 4); *o++ = '-'; o = fmt2(o, st[1]); *o++ = '-'; o = fmt2(o, st[3]);
  *o++ = '_'; o = fmt2(o, st[4]); *o++ = '-'; o = fmt2(o, st[5]); *o++ = '-'; o = fmt2(o, st[6]); *o = 0;
  CreateDirectoryA(g_diag_dir, 0);
  *o++ = '\\'; *o = 0;
  SetEnvironmentVariableA("BUREAU_DIAG_DIR", g_diag_dir);
  scpy(scpy(log_path, g_diag_dir), "nvcuda.log");
  char src[700], dst[700];
  scpy(scpy(src, root), "XGame\\Config\\XEngine.ini"); scpy(scpy(dst, g_diag_dir), "XEngine.ini");
  CopyFileA(src, dst, 0);
}

static void diag_write_file(const char* name, const char* text) {
  char path[800]; scpy(scpy(path, g_diag_dir), name);
  HANDLE f = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, 0, CREATE_ALWAYS, 0, 0);
  if (f == INVALID_HANDLE) return;
  u32 w; WriteFile(f, text, slen(text), &w, 0); CloseHandle(f);
}

// ---- frame counter: IDXGISwapChain::Present, through the swap-chain vtable (shared by all swap chains of
// that class in dxgi.dll). The game creates its swap chain after its CUDA context, so when the context is made
// (d3d_watch) CreateSwapChain is hooked on the DXGI factory behind the game's own device, and Present on the swap
// chain that comes out. No throw-away device or window is created: up to 2.3.0 one was, and a game with this
// logging on overflowed its stack at that point on a user's PC.
typedef long (WINAPI* fn_present)(void*, u32, u32);
static fn_present r_present;
static long WINAPI w_present(void* sc, u32 sync, u32 flags) {
  u32 q = qpc32();
  if (g_frame_last_q) { u32 d = q - g_frame_last_q; if (d > g_frame_max_q) g_frame_max_q = d; }
  g_frame_last_q = q; g_frames++;
  return r_present(sc, sync, flags);
}
typedef long (WINAPI* fn_csc)(void*, void*, void*, void**);
typedef long (WINAPI* fn_qi)(void*, const void*, void**);
typedef long (WINAPI* fn_getadapter)(void*, void**);
static fn_csc r_csc;
static long WINAPI w_csc(void* f, void* dev, void* desc, void** out) {
  long hr = r_csc(f, dev, desc, out);
  if (hr >= 0 && out && *out && !r_present) {
    hook_slot(*(void***)*out, 8, (void*)w_present, (void**)&r_present);
    plog("diag: frame counter installed (Present %x)", (u32)r_present);
  }
  return hr;
}
static void diag_hook_present(void* device) {
  static const u32 iid_dxgidevice[4] = { 0x54ec77fa, 0x44e61377, 0xfd88328c, 0x4cc8445f };   // IDXGIDevice
  static const u32 iid_factory[4] = { 0x7b7166ec, 0x44ae21c7, 0xaec91ab2, 0x69e31a32 };      // IDXGIFactory
  void *dx = 0, *ad = 0, *fa = 0;
  ((fn_qi)(*(void***)device)[0])(device, iid_dxgidevice, &dx);
  if (dx) ((fn_getadapter)(*(void***)dx)[7])(dx, &ad);          // GetAdapter
  if (ad) ((fn_qi)(*(void***)ad)[6])(ad, iid_factory, &fa);     // GetParent
  if (fa) hook_slot(*(void***)fa, 10, (void*)w_csc, (void**)&r_csc);
  else plog("diag: frame counter unavailable (no DXGI factory)");
  if (fa) ((fn_release)(*(void***)fa)[2])(fa);
  if (ad) ((fn_release)(*(void***)ad)[2])(ad);
  if (dx) ((fn_release)(*(void***)dx)[2])(dx);
}

// ---- system info
typedef CUresult (CUDAAPI* fn_cdv)(int*);
typedef CUresult (CUDAAPI* fn_cdg)(int*, int);
typedef CUresult (CUDAAPI* fn_cdn)(char*, int, int);
typedef CUresult (CUDAAPI* fn_cdm)(u32*, int);
typedef CUresult (CUDAAPI* fn_cdcc)(int*, int*, int);
typedef long (WINAPI* fn_rtlver)(u32*);
static void diag_system_info(void) {
  char t[2048], *o = scpy(t, "The Bureau fix diagnostics, proxy " PROXY_VERSION "\r\n");
  u32 ver[70] = { 276 };   // OSVERSIONINFOW
  fn_rtlver rv = (fn_rtlver)GetProcAddress(LoadLibraryA("ntdll.dll"), "RtlGetVersion");
  if (rv && !rv(ver)) { o = scpy(o, "Windows "); o = fmt_u(o, ver[1], 10, 0); *o++ = '.'; o = fmt_u(o, ver[2], 10, 0); *o++ = '.'; o = fmt_u(o, ver[3], 10, 0); o = scpy(o, "\r\n"); }
  u32 brand[13] = { 0 };
  for (u32 i = 0; i < 3; i++) {
    u32 a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000002 + i), "c"(0));
    brand[i * 4] = a; brand[i * 4 + 1] = b; brand[i * 4 + 2] = c; brand[i * 4 + 3] = d;
  }
  const char* bs = (const char*)brand; while (*bs == ' ') bs++;
  o = scpy(o, "CPU: "); o = scpy(o, bs); o = scpy(o, "\r\n");
  int dv = 0; fn_cdv gv = (fn_cdv)GetProcAddress(g_real, "cuDriverGetVersion");
  if (gv && !gv(&dv)) { o = scpy(o, "CUDA driver API: "); o = fmt_u(o, dv / 1000, 10, 0); *o++ = '.'; o = fmt_u(o, dv % 1000 / 10, 10, 0); o = scpy(o, "\r\n"); }
  fn_cdg dg = (fn_cdg)GetProcAddress(g_real, "cuDeviceGet");
  fn_cdn dn = (fn_cdn)GetProcAddress(g_real, "cuDeviceGetName");
  fn_cdm dm = (fn_cdm)GetProcAddress(g_real, "cuDeviceTotalMem_v2");
  fn_cdcc dc = (fn_cdcc)GetProcAddress(g_real, "cuDeviceComputeCapability");
  fn_cuDeviceGetAttribute da = (fn_cuDeviceGetAttribute)GetProcAddress(g_real, "cuDeviceGetAttribute");
  int dev = 0;
  if (dg && dn && !dg(&dev, 0)) {
    char name[128] = { 0 }; dn(name, 127, dev);
    o = scpy(o, "GPU: "); o = scpy(o, name);
    int ma = 0, mi = 0; if (dc && !dc(&ma, &mi, dev)) { o = scpy(o, ", compute "); o = fmt_u(o, ma, 10, 0); *o++ = '.'; o = fmt_u(o, mi, 10, 0); }
    int sm = 0; if (da && !da(&sm, 16, dev)) { o = scpy(o, ", "); o = fmt_u(o, sm, 10, 0); o = scpy(o, " SMs (at most "); o = fmt_u(o, g_max_sm, 10, 0); o = scpy(o, " reported to the game)"); }
    u32 mem = 0; if (dm && !dm(&mem, dev)) { o = scpy(o, ", "); o = fmt_u(o, mem >> 20, 10, 0); o = scpy(o, " MB"); }
    o = scpy(o, "\r\n");
  }
  o = scpy(o, "fake compute capability for the game: "); o = scpy(o, g_fake_cc ? "on" : "off"); o = scpy(o, "\r\n");
  static const char* flags[] = { "alloc_pool_off", "reg_cache_off", "tex_cache_off", "rhi_cache_off", "turb_streams_on", "d3d_rates_off" };
  for (u32 i = 0; i < sizeof(flags) / sizeof(flags[0]); i++) {
    char p[700]; scpy(scpy(p, g_dir), flags[i]);
    if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) { o = scpy(o, "switch file present: "); o = scpy(o, flags[i]); o = scpy(o, "\r\n"); }
  }
  *o = 0;
  diag_write_file("system.txt", t);
}

// ---- performance line every 2 s (address space every 10 s)
typedef long (WINAPI* fn_ntqit)(HANDLE, u32, void*, u32, u32*);
enum { kThr = 256 };
static struct { u32 tid; u64 t; u32 start; } g_thr[kThr];
static u32 WINAPI diag_thread(void* arg) {
  (void)arg;
  diag_system_info();
  fn_ntqit qit = (fn_ntqit)GetProcAddress(LoadLibraryA("ntdll.dll"), "NtQueryInformationThread");
  u32 pid = GetCurrentProcessId(), ticks = 0;
  u64 wall0; GetSystemTimeAsFileTime(&wall0);
  u32 frames0 = g_frames;
  for (;;) {
    Sleep(2000);
    u64 wall; GetSystemTimeAsFileTime(&wall);
    u32 dw = (u32)(wall - wall0); wall0 = wall;   // 100 ns
    if (!dw) continue;
    char line[1400], *o = scpy(line, "perf:");
    u32 fr = g_frames - frames0; frames0 = g_frames;
    u32 fmax = g_frame_max_q; g_frame_max_q = 0;
    if (r_present) { o = scpy(o, " fps="); o = fmt_u(o, dw >= 100 ? fr * 100000u / (dw / 100) : 0, 10, 0); o = scpy(o, " longest_frame_ms="); o = fmt_u(o, fmax / 10000, 10, 0); }
    // busiest threads
    u32 best_tid[6] = { 0 }, best_pct[6] = { 0 }, best_start[6] = { 0 };
    HANDLE snap = CreateToolhelp32Snapshot(4 /*TH32CS_SNAPTHREAD*/, 0);
    if (snap != INVALID_HANDLE) {
      u32 te[7] = { 28 };
      for (BOOL ok = Thread32First(snap, te); ok; ok = Thread32Next(snap, te)) {
        if (te[3] != pid) continue;
        u32 tid = te[2];
        HANDLE h = OpenThread(0x40 /*QUERY_INFORMATION*/, 0, tid);
        if (!h) continue;
        u64 c, e, k, u; u32 start = 0;
        if (GetThreadTimes(h, &c, &e, &k, &u)) {
          int slot = -1, freeslot = -1;
          for (int i = 0; i < kThr; i++) { if (g_thr[i].tid == tid) { slot = i; break; } if (!g_thr[i].tid && freeslot < 0) freeslot = i; }
          if (slot < 0 && freeslot >= 0) {
            slot = freeslot; g_thr[slot].tid = tid; g_thr[slot].t = k + u;
            if (qit) qit(h, 9 /*ThreadQuerySetWin32StartAddress*/, &start, 4, 0);
            g_thr[slot].start = start;
          } else if (slot >= 0) {
            u32 pct = (u32)(k + u - g_thr[slot].t) / (dw / 100 ? dw / 100 : 1); g_thr[slot].t = k + u;
            for (int j = 0; j < 6; j++) if (pct > best_pct[j]) {
              for (int m = 5; m > j; m--) { best_pct[m] = best_pct[m - 1]; best_tid[m] = best_tid[m - 1]; best_start[m] = best_start[m - 1]; }
              best_pct[j] = pct; best_tid[j] = tid; best_start[j] = g_thr[slot].start; break;
            }
          }
        }
        CloseHandle(h);
      }
      CloseHandle(snap);
    }
    o = scpy(o, " | threads %cpu:");
    for (int j = 0; j < 6 && best_pct[j] >= 3; j++) {
      *o++ = ' '; o = fmt_u(o, best_tid[j], 10, 0); *o++ = '=';
      o = fmt_u(o, best_pct[j], 10, 0); *o++ = '('; o = addr_desc(o, best_start[j]); *o++ = ')';
    }
    u32 pmc[11] = { 44 };
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), pmc, 44)) { o = scpy(o, " | private_mb="); o = fmt_u(o, pmc[10] >> 20, 10, 0); }
    if (++ticks % 5 == 1) {   // 32-bit address space: free total and largest free block
      u32 free_total = 0, free_max = 0, a = 0x10000, mbi[7];
      while (a < 0xFFFE0000u && VirtualQuery((void*)a, mbi, 28) == 28 && mbi[3]) {
        if (mbi[4] == 0x10000 /*MEM_FREE*/) { free_total += mbi[3]; if (mbi[3] > free_max) free_max = mbi[3]; }
        u32 next = mbi[0] + mbi[3]; if (next <= a) break; a = next;
      }
      o = scpy(o, " | address_space_free_mb="); o = fmt_u(o, free_total >> 20, 10, 0);
      o = scpy(o, " largest_free_mb="); o = fmt_u(o, free_max >> 20, 10, 0);
    }
    *o = 0;
    plog("%s", line);
  }
  return 0;
}
static void diag_start(void) {
  static volatile long started;
  if (!g_diag || __sync_lock_test_and_set(&started, 1)) return;
  CreateThread(0, 0, diag_thread, 0, 0, 0);
}
