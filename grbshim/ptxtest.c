// JIT test for the CUDA modules of a DLL (32-bit). Finds every fatbin (magic 0xBA55ED50) in the given
// file and loads it with cuModuleLoadDataEx on device 0, printing the result and the JIT logs.
// Must run as "TheBureau.exe": RTX 50 drivers expose 32-bit CUDA only to whitelisted exe names.
//   TheBureau.exe <dll> [fatbin index to dump to fatbin_<i>.bin]
typedef unsigned int u32;
typedef unsigned long long u64;
typedef int CUresult;
typedef void* HMODULE;
typedef void* HANDLE;
#define WINAPI __stdcall
#define CUDAAPI __stdcall
__declspec(dllimport) HMODULE WINAPI LoadLibraryA(const char*);
__declspec(dllimport) void* WINAPI GetProcAddress(HMODULE, const char*);
__declspec(dllimport) HANDLE WINAPI CreateFileA(const char*, u32, u32, void*, u32, u32, HANDLE);
__declspec(dllimport) int WINAPI ReadFile(HANDLE, void*, u32, u32*, void*);
__declspec(dllimport) int WINAPI WriteFile(HANDLE, const void*, u32, u32*, void*);
__declspec(dllimport) u32 WINAPI GetFileSize(HANDLE, u32*);
__declspec(dllimport) int WINAPI CloseHandle(HANDLE);
__declspec(dllimport) void* WINAPI VirtualAlloc(void*, u32, u32, u32);
__declspec(dllimport) HANDLE WINAPI GetStdHandle(u32);
__declspec(dllimport) char* WINAPI GetCommandLineA(void);
__declspec(dllimport) void WINAPI ExitProcess(u32);

void* memset(void* d, int c, u32 n) { unsigned char* p = d; while (n--) *p++ = (unsigned char)c; return d; }
static u32 slen(const char* s) { u32 n = 0; while (s[n]) n++; return n; }
static void out(const char* s) { u32 w; WriteFile(GetStdHandle((u32)-11), s, slen(s), &w, 0); }
static void outu(u32 v, int hex) { char t[16]; int n = 0; do { u32 d = v % (hex ? 16 : 10); t[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10); v /= hex ? 16 : 10; } while (v); char o[17]; int k = 0; while (n) o[k++] = t[--n]; o[k] = 0; out(o); }

typedef CUresult (CUDAAPI *f_init)(u32);
typedef CUresult (CUDAAPI *f_devget)(int*, int);
typedef CUresult (CUDAAPI *f_ctx)(void**, u32, int);
typedef CUresult (CUDAAPI *f_load)(void**, const void*, u32, int*, void**);
typedef CUresult (CUDAAPI *f_attr)(int*, int, int);

void mainCRTStartup(void) {
  char* cl = GetCommandLineA();
  // argv[1]: skip program name (possibly quoted)
  char* p = cl; if (*p == '"') { p++; while (*p && *p != '"') p++; if (*p) p++; } else { while (*p && *p != ' ') p++; }
  while (*p == ' ') p++;
  char path[600]; int k = 0;
  if (*p == '"') { p++; while (*p && *p != '"') path[k++] = *p++; if (*p) p++; } else { while (*p && *p != ' ') path[k++] = *p++; }
  path[k] = 0;
  while (*p == ' ') p++;
  int dump = -1; if (*p >= '0' && *p <= '9') { dump = 0; while (*p >= '0' && *p <= '9') dump = dump * 10 + (*p++ - '0'); }

  HMODULE cu = LoadLibraryA("C:\\Windows\\SysWOW64\\nvcuda.dll");
  if (!cu) { out("no nvcuda\n"); ExitProcess(1); }
  f_init init = (f_init)GetProcAddress(cu, "cuInit");
  f_devget devget = (f_devget)GetProcAddress(cu, "cuDeviceGet");
  f_ctx ctx = (f_ctx)GetProcAddress(cu, "cuCtxCreate_v2");
  f_load load = (f_load)GetProcAddress(cu, "cuModuleLoadDataEx");
  f_attr attr = (f_attr)GetProcAddress(cu, "cuDeviceGetAttribute");
  CUresult r = init(0); out("cuInit = "); outu(r, 0); out("\n");
  int dev = 0; r = devget(&dev, 0); out("cuDeviceGet = "); outu(r, 0); out("\n");
  int ma = 0, mi = 0; attr(&ma, 75, dev); attr(&mi, 76, dev); out("cc "); outu(ma, 0); out("."); outu(mi, 0); out("\n");
  void* c = 0; r = ctx(&c, 0x1c, dev); out("cuCtxCreate(0x1c) = "); outu(r, 0); out("\n");

  HANDLE f = CreateFileA(path, 0x80000000u, 1, 0, 3, 0, 0);
  if (f == (HANDLE)(long)-1) { out("cannot open "); out(path); out("\n"); ExitProcess(1); }
  u32 n = GetFileSize(f, 0); unsigned char* b = VirtualAlloc(0, n + 16, 0x3000, 4); u32 got; ReadFile(f, b, n, &got, 0); CloseHandle(f);
  static char elog[65536], ilog[65536];
  int idx = 0, bad = 0;
  if (k > 4 && path[k - 4] == '.' && path[k - 3] == 'p' && path[k - 2] == 't' && path[k - 1] == 'x') {   // PTX text file
    b[got] = 0;
    elog[0] = 0;
    int opts[2] = {5, 6}; void* vals[2] = {elog, (void*)sizeof(elog)};
    void* mod = 0;
    r = load(&mod, b, 2, opts, vals);
    out(path); out(" -> "); outu(r, 0); out("\n");
    if (r && elog[0]) { out("  error log: "); out(elog); out("\n"); }
    ExitProcess(r ? 2 : 0);
  }
  for (u32 i = 0; i + 16 <= n; i += 4) {
    if (*(u32*)(b + i) != 0xBA55ED50u) continue;
    u32 size = 16 + (u32)*(u64*)(b + i + 8);
    if (size > n - i) continue;
    elog[0] = ilog[0] = 0;
    int opts[4] = {5, 6, 3, 4};   // ERROR_LOG_BUFFER, ..._SIZE, INFO_LOG_BUFFER, ..._SIZE
    void* vals[4] = {elog, (void*)sizeof(elog), ilog, (void*)sizeof(ilog)};
    void* mod = 0;
    r = load(&mod, b + i, 4, opts, vals);
    out("fatbin "); outu(idx, 0); out(" @0x"); outu(i, 1); out(" size "); outu(size, 0); out(" -> "); outu(r, 0); out("\n");
    if (r) { bad++; if (elog[0]) { out("  error log: "); out(elog); out("\n"); } }
    if (dump == idx) {
      char fn[32] = "fatbin_"; int q = 7; char t[8]; int m = 0; u32 v = idx; do { t[m++] = '0' + v % 10; v /= 10; } while (v); while (m) fn[q++] = t[--m];
      fn[q++] = '.'; fn[q++] = 'b'; fn[q++] = 'i'; fn[q++] = 'n'; fn[q] = 0;
      HANDLE o = CreateFileA(fn, 0x40000000u, 0, 0, 2, 0, 0); u32 w; WriteFile(o, b + i, size, &w, 0); CloseHandle(o);
    }
    idx++;
    i += size - 4;
  }
  out("total "); outu(idx, 0); out(" fatbins, failed "); outu(bad, 0); out("\n");
  ExitProcess(0);
}
