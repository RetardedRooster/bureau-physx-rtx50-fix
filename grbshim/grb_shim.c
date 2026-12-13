// GRB shim for The Bureau (32-bit): stands in for GRBCHECKED_1_1_api2_x86.dll, loads NVIDIA's
// GRB_1_x86.dll (GRB SDK 1.1 release build with sm_52 PTX, copied next to it) and forwards every
// export to it. GrbCreatePhysicsSDK's NxUserOutputStream is wrapped, so GRB's error / assert /
// print messages - which the game swallows - land in grb_shim.log next to the DLL.
// No CRT: kernel32 only. Built by bureau/grbshim/build.sh (NDK clang + lld-link).

typedef unsigned int u32;
typedef int BOOL;
typedef void* HANDLE;
typedef void* HMODULE;
#define WINAPI __stdcall
#define THISCALL __attribute__((thiscall))

__declspec(dllimport) HMODULE WINAPI LoadLibraryA(const char*);
__declspec(dllimport) void* WINAPI GetProcAddress(HMODULE, const char*);
__declspec(dllimport) HANDLE WINAPI CreateFileA(const char*, u32, u32, void*, u32, u32, HANDLE);
__declspec(dllimport) BOOL WINAPI WriteFile(HANDLE, const void*, u32, u32*, void*);
__declspec(dllimport) u32 WINAPI GetModuleFileNameA(HMODULE, char*, u32);
__declspec(dllimport) u32 WINAPI GetTickCount(void);
__declspec(dllimport) u32 WINAPI GetCurrentThreadId(void);
__declspec(dllimport) void WINAPI InitializeCriticalSection(void*);
__declspec(dllimport) void WINAPI EnterCriticalSection(void*);
__declspec(dllimport) void WINAPI LeaveCriticalSection(void*);
__declspec(dllimport) u32 WINAPI GetLastError(void);
__declspec(dllimport) BOOL WINAPI MoveFileExA(const char*, const char*, u32);
__declspec(dllimport) HANDLE WINAPI GetStdHandle(u32);
__declspec(dllimport) BOOL WINAPI SetStdHandle(u32, HANDLE);
__declspec(dllimport) void* WINAPI VirtualAlloc(void*, u32, u32, u32);
__declspec(dllimport) BOOL WINAPI VirtualFree(void*, u32, u32);
__declspec(dllimport) BOOL WINAPI CloseHandle(HANDLE);

int _fltused = 0;   // no CRT: the linker wants this once floating point is used
void* memset(void* d, int c, u32 n) { unsigned char* p = d; while (n--) *p++ = (unsigned char)c; return d; }
void* memcpy(void* d, const void* s, u32 n) { unsigned char* p = d; const unsigned char* q = s; while (n--) *p++ = *q++; return d; }
static char* scpy(char* d, const char* s) { while ((*d = *s++)) d++; return d; }
static char* fmt_u(char* o, u32 v, u32 base, int width) {
  char t[16]; int n = 0;
  do { u32 d = v % base; t[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10); v /= base; } while (v);
  while (n < width) t[n++] = '0';
  while (n) *o++ = t[--n];
  return o;
}
static char* vfmt(char* o, const char* f, __builtin_va_list ap) {
  while (*f) {
    if (*f != '%') { *o++ = *f++; continue; }
    f++;
    int width = 0;
    while (*f >= '0' && *f <= '9') width = width * 10 + (*f++ - '0');
    char c = *f++;
    if (c == 's') { const char* s = __builtin_va_arg(ap, const char*); if (!s) s = "(null)"; for (int i = 0; s[i] && i < 1500; i++) *o++ = s[i]; }
    else if (c == 'd') { int v = __builtin_va_arg(ap, int); if (v < 0) { *o++ = '-'; v = -v; } o = fmt_u(o, (u32)v, 10, width); }
    else if (c == 'u') o = fmt_u(o, __builtin_va_arg(ap, u32), 10, width);
    else if (c == 'x') o = fmt_u(o, __builtin_va_arg(ap, u32), 16, width);
    else *o++ = c;
  }
  *o = 0;
  return o;
}

__declspec(dllimport) u32 WINAPI GetEnvironmentVariableA(const char*, char*, u32);
static char g_dir[600];
static HANDLE g_log;
static unsigned char g_cs[64];
static HMODULE g_real;

static void plog(const char* f, ...) {
  char buf[2048];
  __builtin_va_list ap;
  __builtin_va_start(ap, f);
  char* o = buf;
  o = fmt_u(o, GetTickCount(), 10, 0); *o++ = ' ';
  o = fmt_u(o, GetCurrentThreadId(), 10, 0); *o++ = ' ';
  o = vfmt(o, f, ap);
  __builtin_va_end(ap);
  *o++ = '\r'; *o++ = '\n';
  EnterCriticalSection(g_cs);
  if (g_log && g_log != (HANDLE)(long)-1) { u32 w; WriteFile(g_log, buf, (u32)(o - buf), &w, 0); }
  LeaveCriticalSection(g_cs);
}

// ---- forwarded exports ----
// Every export except GrbCreatePhysicsSDK is a plain jump through g_fns[i] (thunks in grb_thunks.S).
void* g_fns[16];
static const char* const k_names[] = {
  "AgPmDestroySourceConnection", "AgPmEventEnabled", "AgPmEventLoggingEnabled", "AgPmSubmitEvent",
  "GrbAllocateableFree", "GrbAllocateableMalloc", "GrbAllocateableMallocDEBUG", "GrbCreatePhysicsSDK",
  "GrbFree", "GrbGetPhysicsSDK", "GrbMalloc", "GrbMallocDEBUG", "GrbReleasePhysicsSDK" };
enum { kNum = 13, kCreate = 7 };

// ---- NxUserOutputStream wrapper (PhysX 2.8 layout: reportError, reportAssertViolation, print) ----
typedef void (THISCALL *fn_reportError)(void*, int, const char*, const char*, int);
typedef int (THISCALL *fn_reportAssert)(void*, const char*, const char*, int);
typedef void (THISCALL *fn_print)(void*, const char*);
typedef struct { void** vt; void* inner; } OutStream;

static THISCALL void os_reportError(OutStream* s, int code, const char* msg, const char* file, int line) {
  plog("GRB reportError code=%d: %s (%s:%d)", code, msg, file, line);
  ((fn_reportError)(*(void***)s->inner)[0])(s->inner, code, msg, file, line);
}
static THISCALL int os_reportAssert(OutStream* s, const char* msg, const char* file, int line) {
  plog("GRB ASSERT: %s (%s:%d)", msg, file, line);
  return ((fn_reportAssert)(*(void***)s->inner)[1])(s->inner, msg, file, line);
}
static THISCALL void os_print(OutStream* s, const char* msg) {
  // GRB prints "frame N ----" every simulation step: neither logged nor forwarded (per-frame cost, log size).
  // Used instead for a timing stat: steps per 5 s and the longest gap between two steps (stalls).
  const char* m = msg;
  while (m && *m == '\n') m++;   // the message is "\nframe N ----\n"
  if (m && m[0] == 'f' && m[1] == 'r' && m[2] == 'a' && m[3] == 'm' && m[4] == 'e' && m[5] == ' ') {
    static u32 last, t0, steps, maxgap;
    u32 now = GetTickCount();
    if (last && now - last > maxgap) maxgap = now - last;
    if (last && now - last >= 40) plog("hitch: %u ms between GRB steps (ended at tick %u)", now - last, now);   // one step per frame
    last = now; steps++;
    if (!t0) t0 = now;
    if (now - t0 >= 5000) { plog("GRB steps: %u in %u ms (%u/s), longest gap %u ms", steps, now - t0, steps * 1000 / (now - t0), maxgap); t0 = now; steps = 0; maxgap = 0; }
    { static u32 seen; extern u32 g_e19_bad, g_e19_last, g_e19_cap; if (g_e19_bad != seen) { seen = g_e19_bad; plog("list walk: bad index stopped (%u so far, last %x, capacity %u)", seen, g_e19_last, g_e19_cap); } }
    return;
  }
  if (msg && (msg[0] == 0 || (msg[0] == '\n' && msg[1] == 0))) return;
  plog("GRB print: %s", msg);
  ((fn_print)(*(void***)s->inner)[2])(s->inner, msg);
}
static void* g_os_vt[3] = { (void*)os_reportError, (void*)os_reportAssert, (void*)os_print };
static OutStream g_os;

typedef void* (*fn_create)(u32, u32, u32, u32, u32, u32, u32, u32);
// cdecl, the caller pops: forwarding 8 words is safe whatever the real argument count (5 seen).
void* hk_GrbCreatePhysicsSDK(u32 a1, u32 a2, u32 a3, u32 a4, u32 a5, u32 a6, u32 a7, u32 a8) {
  u32* desc = (u32*)a5;
  plog("GrbCreatePhysicsSDK(version=%x, %x, allocator=%x, out=%x, desc=%x [%x %x %x %x %x %x %x %x])", a1, a2, a3, a4, a5,
       desc ? desc[0] : 0, desc ? desc[1] : 0, desc ? desc[2] : 0, desc ? desc[3] : 0,
       desc ? desc[4] : 0, desc ? desc[5] : 0, desc ? desc[6] : 0, desc ? desc[7] : 0);
  u32 out = a4;
  if (a4) { g_os.vt = g_os_vt; g_os.inner = (void*)a4; out = (u32)&g_os; }
  void* r = ((fn_create)g_fns[kCreate])(a1, a2, a3, out, a5, a6, a7, a8);
  plog("GrbCreatePhysicsSDK -> %x", (u32)r);
  return r;
}

// ---- cudart imports of GRB_1 (IAT patch): host/device allocations and device properties ----
__declspec(dllimport) BOOL WINAPI VirtualProtect(void*, u32, u32, u32*);
#define CUDART __stdcall
typedef int (CUDART *fn_hostAlloc)(void**, u32, u32);
typedef int (CUDART *fn_hostDevPtr)(void**, void*, u32);
typedef int (CUDART *fn_malloc)(void**, u32);
typedef int (CUDART *fn_props)(unsigned char*, int);
static fn_hostAlloc r_hostAlloc; static fn_hostDevPtr r_hostDevPtr; static fn_malloc r_malloc; static fn_props r_props;
// Pinned scene heap from our own address range. Every GRB scene (one per level/area load) asks for one big block of
// page-locked, GPU-mapped host memory (cudaHostAlloc, 512 MB with ApexGRBGPUMemSceneSize 383). In the 32-bit game the
// 4 GB address space fragments over a long session, and on a later level load no contiguous 512 MB is left: GRB fails
// ("Can't allocate non-pagable host memory") and ~14 s later the engine stops with a fatal error (seen 2026-12-06 after
// 70 minutes). So big requests are served from regions reserved here once (the first at GRB load, while the address
// space is still clean), page-locked with cudaHostRegister for that scene and unregistered on cudaFreeHost; the region
// stays reserved for the next scene. Tested on RTX 50 (32-bit): register / device pointer / data both ways / unregister,
// and register again in a new context, also when the old context ended without an unregister.
typedef int (CUDART *fn_freeHost)(void*);
typedef int (CUDART *fn_hostReg)(void*, u32, u32);
typedef int (CUDART *fn_hostUnreg)(void*);
typedef int (CUDART *fn_lastErr)(void);
static fn_freeHost r_freeHost; static fn_hostReg p_hostReg; static fn_hostUnreg p_hostUnreg; static fn_lastErr p_lastErr;
enum { kPinRegion = 512u << 20, kPinMin = 32u << 20, kPinMax = 3 };
static struct { unsigned char* base; int committed, used; } g_pin[kPinMax];
static void* pin_take(u32 size, u32 flags) {
  if (size < kPinMin || size > kPinRegion || !p_hostReg || !p_hostUnreg) return 0;
  for (int i = 0; i < kPinMax; i++) {
    if (g_pin[i].used) continue;
    if (!g_pin[i].base) {
      g_pin[i].base = (unsigned char*)VirtualAlloc(0, kPinRegion, 0x2000 /*MEM_RESERVE*/, 0x04);
      plog("pinned heap: region %d reserved at %x", i, (u32)g_pin[i].base);
      if (!g_pin[i].base) continue;
    }
    if (!g_pin[i].committed) {
      if (!VirtualAlloc(g_pin[i].base, kPinRegion, 0x1000 /*MEM_COMMIT*/, 0x04)) { plog("pinned heap: commit of region %d failed (%u)", i, GetLastError()); continue; }
      g_pin[i].committed = 1;
    }
    u32 rs = (size + 0xffffu) & ~0xffffu;
    int e = p_hostReg(g_pin[i].base, rs, flags & 3 /*Portable | Mapped*/);
    plog("pinned heap: region %d (%x) registered for %u MB, flags %x = %d", i, (u32)g_pin[i].base, rs >> 20, flags & 3, e);
    if (e == 0) { g_pin[i].used = 1; return g_pin[i].base; }
    if (p_lastErr) p_lastErr();   // clear the sticky error, GRB checks cudaGetLastError after its launches
  }
  return 0;
}
static int CUDART w_hostAlloc(void** p, u32 size, u32 flags) {
  void* own = p ? pin_take(size, flags) : 0;
  if (own) { *p = own; plog("cudaHostAlloc(size=%u (%u MB), flags=%x) = 0 ptr=%x (pinned heap)", size, size >> 20, flags, (u32)own); return 0; }
  int r = r_hostAlloc(p, size, flags);
  plog("cudaHostAlloc(size=%u (%u MB), flags=%x) = %d ptr=%x", size, size >> 20, flags, r, (r == 0 && p) ? (u32)*p : 0);
  return r;
}
static int CUDART w_freeHost(void* ptr) {
  for (int i = 0; i < kPinMax; i++)
    if (g_pin[i].used && g_pin[i].base == ptr) {
      int e = p_hostUnreg(ptr);
      if (e && p_lastErr) p_lastErr();   // the scene's context may already be gone: nothing left to unregister
      g_pin[i].used = 0;
      plog("cudaFreeHost(%x): region %d unregistered = %d, kept for the next scene", (u32)ptr, i, e);
      return 0;
    }
  return r_freeHost(ptr);
}
static int CUDART w_hostDevPtr(void** d, void* h, u32 flags) {
  int r = r_hostDevPtr(d, h, flags);
  plog("cudaHostGetDevicePointer(host=%x) = %d dev=%x", (u32)h, r, (r == 0 && d) ? (u32)*d : 0);
  return r;
}
static int CUDART w_malloc(void** p, u32 size) {
  int r = r_malloc(p, size);
  static int n; if (r || ++n <= 30) plog("cudaMalloc(size=%u (%u MB)) = %d ptr=%x", size, size >> 20, r, (r == 0 && p) ? (u32)*p : 0);
  return r;
}
static int CUDART w_props(unsigned char* pr, int dev) {
  int r = r_props(pr, dev);
  if (r == 0 && pr) plog("cudaGetDeviceProperties(%d) = 0: %s totalGlobalMem=%u cc=%d.%d canMapHostMemory=%d",
                         dev, (const char*)pr, *(u32*)(pr + 260), *(int*)(pr + 316), *(int*)(pr + 320), *(int*)(pr + 348));
  else plog("cudaGetDeviceProperties(%d) = %d", dev, r);
  return r;
}
static int streq(const char* a, const char* b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static int istreq(const char* a, const char* b) {
  for (;; a++, b++) { char x = *a, y = *b; if (x >= 'A' && x <= 'Z') x += 32; if (y >= 'A' && y <= 'Z') y += 32; if (x != y) return 0; if (!x) return 1; }
}
static void patch_cudart_imports(unsigned char* base) {
  unsigned char* nt = base + *(u32*)(base + 0x3c);
  u32 imp_rva = *(u32*)(nt + 0x80);   // optional header data directory 1 (import table), PE32
  for (u32* d = (u32*)(base + imp_rva); d[3]; d += 5) {
    if (!istreq((const char*)(base + d[3]), "cudart32_65.dll")) continue;
    u32* names = (u32*)(base + (d[0] ? d[0] : d[4]));
    u32* iat = (u32*)(base + d[4]);
    for (int i = 0; names[i]; i++) {
      if (names[i] & 0x80000000u) continue;
      const char* nm = (const char*)(base + names[i] + 2);
      void* w = 0; void** slot = 0;
      if (streq(nm, "cudaHostAlloc")) { slot = (void**)&r_hostAlloc; w = (void*)w_hostAlloc; }
      else if (streq(nm, "cudaHostGetDevicePointer")) { slot = (void**)&r_hostDevPtr; w = (void*)w_hostDevPtr; }
      else if (streq(nm, "cudaMalloc")) { slot = (void**)&r_malloc; w = (void*)w_malloc; }
      else if (streq(nm, "cudaGetDeviceProperties")) { slot = (void**)&r_props; w = (void*)w_props; }
      else if (streq(nm, "cudaFreeHost")) { slot = (void**)&r_freeHost; w = (void*)w_freeHost; }
      if (!w) continue;
      *slot = (void*)iat[i];
      u32 old; VirtualProtect(&iat[i], 4, 0x04 /*PAGE_READWRITE*/, &old); iat[i] = (u32)w; VirtualProtect(&iat[i], 4, old, &old);
      plog("patched GRB import %s", nm);
    }
  }
  // pinned heap: cudart's register functions (GRB itself does not import them) and the first region, reserved now
  HMODULE rt = LoadLibraryA("cudart32_65.dll");   // already loaded as GRB_1's import
  if (rt) {
    p_hostReg = (fn_hostReg)GetProcAddress(rt, "cudaHostRegister");
    p_hostUnreg = (fn_hostUnreg)GetProcAddress(rt, "cudaHostUnregister");
    p_lastErr = (fn_lastErr)GetProcAddress(rt, "cudaGetLastError");
  }
  if (p_hostReg && p_hostUnreg && r_freeHost) {
    g_pin[0].base = (unsigned char*)VirtualAlloc(0, kPinRegion, 0x2000 /*MEM_RESERVE*/, 0x04);
    plog("pinned heap: region 0 reserved at %x (512 MB)", (u32)g_pin[0].base);
  } else {
    plog("pinned heap: not available (cudaHostRegister %d, cudaFreeHost import %d)", p_hostReg != 0, r_freeHost != 0);
    p_hostReg = 0;   // without all of them: GRB's own cudaHostAlloc as before
  }
}

// ---- crash guard: GRB_1 +0xe19ba ----
// A loop in GRB walks a linked list (next = [[edi+4][i] + 0x6f8]) and stores into a mirrored host array at
// [esi] + i*4. Sometimes (rarely, after long play) the next index is garbage (e.g. 0xbe9dab46) and the store
// lands outside the array -> access violation, game crash (seen 2026-11-29 and 2026-12-13, in builds with and
// without our grid builder). The hook checks the index against the array's capacity ([esi+0x48]) before the store
// and ends the walk (jumps to the loop exit +0xe19ce) when it is out of range; counted and logged.
u32 g_e19_back, g_e19_exit, g_e19_bad, g_e19_last, g_e19_cap;
__attribute__((naked)) static void e19_stub(void) {
  __asm__ volatile(
    "movl (%esi), %eax\n\t"           // displaced: mov eax,[esi]; mov ecx,[ebp+8]; mov word [esi+8],1
    "movl 8(%ebp), %ecx\n\t"
    "movw $1, 8(%esi)\n\t"
    "cmpl 0x48(%esi), %ebx\n\t"       // index < capacity (unsigned)?
    "jae 1f\n\t"
    "jmp *_g_e19_back\n\t"            // -> +0xe19ba: the store
    "1:\n\t"
    "movl %ebx, _g_e19_last\n\t"
    "pushl %eax\n\t" "movl 0x48(%esi), %eax\n\t" "movl %eax, _g_e19_cap\n\t" "popl %eax\n\t"
    "lock incl _g_e19_bad\n\t"
    "jmp *_g_e19_exit\n\t");          // -> +0xe19ce: after the loop
}
static const unsigned char k_e19_orig[14] = { 0x8b, 0x06, 0x8b, 0x4d, 0x08, 0x66, 0xc7, 0x46, 0x08, 0x01, 0x00, 0x89, 0x0c, 0x98 };
static void hook_list_walk(unsigned char* base) {
  unsigned char* p = base + 0xe19af;
  for (int i = 0; i < 14; i++) if (p[i] != k_e19_orig[i]) { plog("list-walk guard: unexpected bytes, skipped"); return; }
  g_e19_back = (u32)(base + 0xe19ba); g_e19_exit = (u32)(base + 0xe19ce);
  u32 old;
  VirtualProtect(p, 11, 0x40, &old);
  p[0] = 0xE9; *(u32*)(p + 1) = (u32)e19_stub - (u32)(p + 5);
  for (int i = 5; i < 11; i++) p[i] = 0x90;
  VirtualProtect(p, 11, old, &old);
  plog("list-walk guard installed at %x", (u32)p);
}

static const unsigned char k_grid_prologue[7] ={ 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xC0, 0xA1 };   // GRB_1 +0xd6980
// ---- grid ----
// The GRB thread rebuilds the scene's static-mesh grid (GRB_1 +0xd6980, stdcall: grid arrays a1..a4, merged vertices,
// merged triangles, cell size) whenever its static shapes change (caller +0xf8959, flag [ebp+0xb]). In The Bureau APEX
// adds/releases static shapes one per frame as the player moves (a release only sets the shape's triangles to -1 in
// place), and every change rebuilds the whole 263k-triangle grid: 15-60 ms, up to ~50 in a row, the main thread waits
// -> stutter. Layout (from dumps of real builds): mesh elements are 16 bytes (vertex xyz + pad; triangle i0 i1 i2 +
// shape id, all -1 = released slot); a spatial hash of 2^18 buckets, bucket = (x&63) | (y&63)<<6 | (z&63)<<12 of the
// integer cell (floor(coord / cell size)); a1[b] = entry count, a2[b] = first entry (exclusive prefix sum), a3[e] =
// triangle index, a4[e] = cell x,y,z (3 ints), entries grouped by bucket and in triangle order within a bucket. GRB puts
// a triangle into every cell of its bounding box that its plane touches; we put it into every cell of its (slightly
// grown) bounding box - a superset, the collision step tests the real triangle, ~8% more entries.
// So: an unchanged mesh keeps the old grid; any other change is rebuilt here with a two-pass counting sort (a few ms).
// GRB's own builder is used when our arrays would not fit (capacity +0x48) and for the first build, which also checks
// that our grid contains every entry of GRB's (else we fall back to GRB's builder for good).
// Mirrored array: +0 host data, +8 host valid, +9 device valid, +0x48 capacity, +0x4c count.
typedef void (__stdcall *fn_grid)(u32, u32, u32, u32, u32, u32, u32);
static unsigned char g_tramp[16];
static u32 g_skip, g_built, g_fast, g_slow;
static int g_fb_big, g_fb_retries;   // the last fast_build gave up on a triangle with too many cells (not a builder error)
static int g_fast_state;   // 0 = not verified yet, 1 = verified, -1 = disabled
static struct { u32 out[4], cell, nt, nv; int valid; } g_gc;
static u32 *g_prev_t, *g_prev_v, g_prev_tcap, g_prev_vcap;   // the mesh the current grid was built from
static u32* g_cur;                                             // 2^18 bucket cursors
enum { NB = 1 << 18 };
static const long long kHangCells = 100000000;          // ~1 s of GRB's builder for one triangle
static struct { u32 idx, w[4]; } g_hidden[64];
static u32 g_hide_logs;
static int ifloor(float f) { int i = (int)f; return (f < (float)i) ? i - 1 : i; }
static float u2f(u32 u) { union { u32 u; float f; } x; x.u = u; return x.f; }

// Count (fill == 0) or fill the entries of one triangle; returns the number of cells, or -1 if too many.
static int tri_cells(const u32* V, u32 nv, const u32* tr, float inv, float eps, int* box) {
  u32 i0 = tr[0], i1 = tr[1], i2 = tr[2];
  if (i0 >= nv || i1 >= nv || i2 >= nv) return 0;    // released (-1) or invalid
  const float* p0 = (const float*)(V + i0 * 4); const float* p1 = (const float*)(V + i1 * 4); const float* p2 = (const float*)(V + i2 * 4);
  for (int c = 0; c < 3; c++) {
    float mn = p0[c], mx = p0[c];
    if (p1[c] < mn) mn = p1[c]; if (p1[c] > mx) mx = p1[c];
    if (p2[c] < mn) mn = p2[c]; if (p2[c] > mx) mx = p2[c];
    box[c] = ifloor((mn - eps) * inv); box[c + 3] = ifloor((mx + eps) * inv);
  }
  long long n = ((long long)box[3] - box[0] + 1) * ((long long)box[4] - box[1] + 1) * ((long long)box[5] - box[2] + 1);
  if (n > kHangCells) return -2;   // pathological (level-bounds box): left out, exactly like hidden from GRB's builder
  return n > 200000 ? -1 : (int)n;
}
// Builds the grid into the given host buffers. Returns the entry count, or 0 when it does not fit / is not possible.
static u32 fast_build(u32* c1, u32* s2, u32* e3, u32* e4, u32 cap, u32* need, const u32* V, u32 nv, const u32* T, u32 nt, float cell) {
  float inv = 1.0f / cell, eps = cell * 0.001f;
  g_fb_big = 0;
  int box[6];
  for (u32 b = 0; b < NB; b++) c1[b] = 0;
  u32 total = 0;
  for (u32 i = 0; i < nt; i++) {
    int n = tri_cells(V, nv, T + i * 4, inv, eps, box);
    if (n == -2) continue;
    if (n < 0) { g_fb_big = 1; return 0; }
    if (!n) continue;
    total += (u32)n;
    for (int x = box[0]; x <= box[3]; x++) for (int y = box[1]; y <= box[4]; y++) for (int z = box[2]; z <= box[5]; z++)
      c1[(x & 63) | ((y & 63) << 6) | ((z & 63) << 12)]++;
  }
  if (need) *need = total;
  if (total > cap) return 0;
  u32 run = 0;
  for (u32 b = 0; b < NB; b++) { s2[b] = run; g_cur[b] = run; run += c1[b]; }
  for (u32 i = 0; i < nt; i++) {
    if (tri_cells(V, nv, T + i * 4, inv, eps, box) <= 0) continue;
    for (int x = box[0]; x <= box[3]; x++) for (int y = box[1]; y <= box[4]; y++) for (int z = box[2]; z <= box[5]; z++) {
      u32 e = g_cur[(x & 63) | ((y & 63) << 6) | ((z & 63) << 12)]++;
      e3[e] = i; e4[e * 3] = (u32)x; e4[e * 3 + 1] = (u32)y; e4[e * 3 + 2] = (u32)z;
    }
  }
  return total;
}
// Every (triangle, cell) entry of GRB's grid must be in ours (bucket b: GRB's entries are a subset of ours, both in
// triangle order -> merge walk).
static u32 verify(const u32* gc, const u32* gs, const u32* g3, const u32* g4, const u32* mc, const u32* ms, const u32* m3, const u32* m4) {
  u32 missing = 0;
  for (u32 b = 0; b < NB; b++) {
    u32 j = ms[b], je = ms[b] + mc[b];
    for (u32 k = gs[b], ke = gs[b] + gc[b]; k < ke; k++) {
      while (j < je && !(m3[j] == g3[k] && m4[j * 3] == g4[k * 3] && m4[j * 3 + 1] == g4[k * 3 + 1] && m4[j * 3 + 2] == g4[k * 3 + 2]) && m3[j] <= g3[k]) j++;
      if (j < je && m3[j] == g3[k] && m4[j * 3] == g4[k * 3] && m4[j * 3 + 1] == g4[k * 3 + 1] && m4[j * 3 + 2] == g4[k * 3 + 2]) j++;
      else missing++;
    }
  }
  return missing;
}
// GRB's own mirrored-array realloc (GRB_1 +0x37d00 for 4-byte, +0x39200 for 12-byte elements): esi = array,
// cdecl (new bytes, bytes to copy); reallocates the host and device buffers, returns al != 0 on success. The caller
// then sets the capacity (+0x48) itself.
static u32 g_grb_base;
static const unsigned char k_realloc_prologue[8] = { 0x55, 0x8B, 0xEC, 0x8B, 0x06, 0x83, 0xEC, 0x08 };
__attribute__((naked)) static int grb_realloc(u32 fn, u32* arr, u32 new_bytes, u32 copy_bytes) {
  __asm__ volatile(
    "pushl %esi\n\t" "pushl %edi\n\t" "pushl %ebx\n\t"
    "movl 20(%esp), %esi\n\t"      // arr
    "movl 16(%esp), %eax\n\t"      // fn
    "pushl 28(%esp)\n\t"           // copy_bytes
    "pushl 28(%esp)\n\t"           // new_bytes (shifted by the push)
    "call *%eax\n\t"
    "addl $8, %esp\n\t"
    "movzbl %al, %eax\n\t"
    "popl %ebx\n\t" "popl %edi\n\t" "popl %esi\n\t"
    "ret\n\t");
}
static int grow(u32* arr, u32 off, u32 elem, u32 n) {
  unsigned char* f = (unsigned char*)(g_grb_base + off);
  for (int i = 0; i < 8; i++) if (f[i] != k_realloc_prologue[i]) return 0;
  if (!grb_realloc((u32)f, arr, n * elem, 0) || !arr[0]) return 0;
  arr[0x48 / 4] = n;
  return 1;
}
static void* big_alloc(u32 n) { return VirtualAlloc(0, n + 16, 0x3000, 0x04); }
static void big_free(void* p) { if (p) VirtualFree(p, 0, 0x8000); }

void __stdcall hk_grid(u32 a1, u32 a2, u32 a3, u32 a4, u32 verts, u32 tris, u32 cell) {
  u32* v = (u32*)verts; u32* t = (u32*)tris;
  u32 nv = v ? v[0x4c / 4] : 0, nt = t ? t[0x4c / 4] : 0;
  u32* V = v ? (u32*)v[0] : 0; u32* T = t ? (u32*)t[0] : 0;
  u32* A[4] = { (u32*)a1, (u32*)a2, (u32*)a3, (u32*)a4 };
  int usable = V && T && nv && nt && A[0] && A[1] && A[2] && A[3];
  if (!g_cur) g_cur = (u32*)big_alloc(NB * 4);
  // unchanged mesh, same target -> keep the grid
  if (usable && g_gc.valid && g_gc.cell == cell && g_gc.nt == nt && g_gc.nv == nv &&
      g_gc.out[0] == a1 && g_gc.out[1] == a2 && g_gc.out[2] == a3 && g_gc.out[3] == a4) {
    int same = 1;
    for (u32 i = 0; i < nv * 4 && same; i++) if (V[i] != g_prev_v[i]) same = 0;
    for (u32 i = 0; i < nt * 4 && same; i++) if (T[i] != g_prev_t[i]) same = 0;
    if (same) { g_skip++; if (g_skip <= 20 || (g_skip % 100) == 0) plog("grid: unchanged mesh, kept (%u kept, %u fast, %u GRB)", g_skip, g_fast, g_slow); return; }
  }
  u32 t0 = GetTickCount(), entries = 0;
  float fcell = u2f(cell);
  int fast = usable && g_cur && g_fast_state == 1 && A[0][0] && A[1][0] && A[2][0] && A[3][0] &&
             A[0][0x48 / 4] >= NB && A[1][0x48 / 4] >= NB && fcell > 0.0f;
  if (fast) {
    u32 cap = A[2][0x48 / 4] < A[3][0x48 / 4] ? A[2][0x48 / 4] : A[3][0x48 / 4], need = 0;
    entries = fast_build((u32*)A[0][0], (u32*)A[1][0], (u32*)A[2][0], (u32*)A[3][0], cap, &need, V, nv, T, nt, fcell);
    if (!entries && need > cap) {   // grow the entry arrays with GRB's own realloc (25% headroom), then build again
      u32 n = need + need / 4;
      if (grow(A[2], 0x37d00, 4, n) && grow(A[3], 0x39200, 12, n)) {
        plog("grid: entry arrays grown %u -> %u", cap, n);
        entries = fast_build((u32*)A[0][0], (u32*)A[1][0], (u32*)A[2][0], (u32*)A[3][0], n, 0, V, nv, T, nt, fcell);
      } else plog("grid: growing the entry arrays failed (need %u, capacity %u)", need, cap);
    }
    if (!entries) fast = 0;
    else {
      A[0][0x4c / 4] = NB; A[1][0x4c / 4] = NB; A[2][0x4c / 4] = entries; A[3][0x4c / 4] = entries;
      for (int i = 0; i < 4; i++) *(unsigned short*)((unsigned char*)A[i] + 8) = 1;   // host valid, device stale -> upload
      g_fast++;
    }
  }
  if (!fast) {
    // GRB's builder walks every cell of a triangle's bounding box; a pathological triangle (seen on a level load: a
    // 12-triangle mesh, endless loading screen) never finishes. Such triangles are hidden from it (all four words -1 =
    // released slot, which it skips) and put back afterwards: they get no debris collision, everything else is unchanged.
    u32 nhide = 0;
    if (usable && fcell > 0.0f) {
      float inv = 1.0f / fcell;
      for (u32 i = 0; i < nt && nhide < 64; i++) {
        u32* tr = T + i * 4;
        if (tr[0] >= nv || tr[1] >= nv || tr[2] >= nv) continue;
        long long n = 1;
        int lo[3], hi[3];
        for (int c = 0; c < 3; c++) {
          float a = u2f(V[tr[0] * 4 + c]), b = u2f(V[tr[1] * 4 + c]), d = u2f(V[tr[2] * 4 + c]);
          float mn = a < b ? a : b, mx = a > b ? a : b;
          if (d < mn) mn = d; if (d > mx) mx = d;
          float fl = mn * inv, fh = mx * inv;
          if (!(fl > -1e9f && fh < 1e9f)) { lo[c] = hi[c] = 0; continue; }   // non-finite / out of int range: GRB sees 1 cell
          lo[c] = ifloor(fl); hi[c] = ifloor(fh);
          n *= (long long)(hi[c] - lo[c] + 1);
        }
        if (n > kHangCells) {
          g_hidden[nhide].idx = i;
          for (int k = 0; k < 4; k++) { g_hidden[nhide].w[k] = tr[k]; tr[k] = 0xffffffffu; }
          nhide++;
          if (++g_hide_logs <= 24) plog("grid: triangle %u of %u hidden from GRB's builder (%u M cells: %d..%d, %d..%d, %d..%d)", i, nt, (u32)(n >> 20),
               lo[0], hi[0], lo[1], hi[1], lo[2], hi[2]);
        }
      }
    }
    ((fn_grid)(void*)g_tramp)(a1, a2, a3, a4, verts, tris, cell);
    for (u32 h = 0; h < nhide; h++) for (int k = 0; k < 4; k++) T[g_hidden[h].idx * 4 + k] = g_hidden[h].w[k];
    g_slow++;
    // first large GRB build: check that our builder covers it
    if (g_fast_state == 0 && usable && nt > 1000 && A[2][0] && fcell > 0.0f) {
      u32 n3 = A[2][0x4c / 4], cap = n3 * 2 + 65536;
      u32 *c1 = big_alloc(NB * 4), *s2 = big_alloc(NB * 4), *e3 = big_alloc(cap * 4), *e4 = big_alloc(cap * 12);
      u32 t1 = GetTickCount();
      u32 m = (c1 && s2 && e3 && e4) ? fast_build(c1, s2, e3, e4, cap, 0, V, nv, T, nt, fcell) : 0;
      u32 ms = GetTickCount() - t1;
      u32 missing = m ? verify((u32*)A[0][0], (u32*)A[1][0], (u32*)A[2][0], (u32*)A[3][0], c1, s2, e3, e4) : 0xffffffffu;
      g_fast_state = (m && missing == 0) ? 1 : (!m && g_fb_big && ++g_fb_retries < 8) ? 0 : -1;   // a big triangle: check again on a later mesh (up to 8 times)
      plog("grid: own builder check on %u tris: GRB %u entries, ours %u in %u ms, missing %u -> %s (capacity %u/%u)",
           nt, n3, m, ms, missing, g_fast_state == 1 ? "using our builder" : "keeping GRB's builder", A[2][0x48 / 4], A[3][0x48 / 4]);
      big_free(c1); big_free(s2); big_free(e3); big_free(e4);
    }
  }
  g_built++;
  // snapshot of the mesh this grid was built from
  g_gc.valid = 0;
  if (usable) {
    if (g_prev_tcap < nt) { big_free(g_prev_t); g_prev_t = big_alloc(nt * 16); g_prev_tcap = g_prev_t ? nt : 0; }
    if (g_prev_vcap < nv) { big_free(g_prev_v); g_prev_v = big_alloc(nv * 16); g_prev_vcap = g_prev_v ? nv : 0; }
    if (g_prev_t && g_prev_v) { memcpy(g_prev_t, T, nt * 16); memcpy(g_prev_v, V, nv * 16); g_gc.valid = A[0][0x4c / 4] != 0; }
  }
  for (int i = 0; i < 4; i++) g_gc.out[i] = (u32)A[i];
  g_gc.cell = cell; g_gc.nt = nt; g_gc.nv = nv;
  if (g_built <= 30 || (g_built % 50) == 0)
    plog("grid: rebuilt %u tris %s in %u ms (%u entries; %u fast, %u GRB, %u kept)", nt, fast ? "by us" : "by GRB",
         GetTickCount() - t0, fast ? entries : A[2][0x4c / 4], g_fast, g_slow, g_skip);
}
static void hook_grid(unsigned char* base) {
  g_grb_base = (u32)base;
  unsigned char* p = base + 0xd6980;
  for (int i = 0; i < 7; i++) if (p[i] != k_grid_prologue[i]) { plog("grid hook: unexpected bytes, skipped"); return; }
  u32 old;
  // trampoline: the 6 displaced prologue bytes (push ebp; mov ebp,esp; and esp,-0x40), then jmp back
  memcpy(g_tramp, p, 6); g_tramp[6] = 0xE9; *(u32*)(g_tramp + 7) = (u32)(p + 6) - (u32)(g_tramp + 11);
  VirtualProtect(g_tramp, sizeof(g_tramp), 0x40 /*PAGE_EXECUTE_READWRITE*/, &old);
  VirtualProtect(p, 6, 0x40, &old);
  p[0] = 0xE9; *(u32*)(p + 1) = (u32)hk_grid - (u32)(p + 5); p[5] = 0x90;
  VirtualProtect(p, 6, old, &old);
  plog("grid cache hook installed at %x", (u32)p);
}

BOOL WINAPI DllMain(HMODULE self, u32 reason, void* reserved) {
  (void)reserved;
  if (reason != 1) return 1;
  InitializeCriticalSection(g_cs);
  u32 n = GetModuleFileNameA(self, g_dir, sizeof(g_dir) - 1);
  while (n && g_dir[n - 1] != '\\') n--;
  g_dir[n] = 0;
  char path[700], prev[700];
  // diagnostic logging (set by the nvcuda proxy): this session's folder under <game>\BureauFixLogs
  if (GetEnvironmentVariableA("BUREAU_DIAG_DIR", prev, 600) - 1u < 599u) scpy(scpy(path, prev), "grb_shim.log");
  else {
    scpy(scpy(path, g_dir), "grb_shim.log");
    scpy(scpy(prev, g_dir), "grb_shim_prev.log");
    MoveFileExA(path, prev, 1 /*MOVEFILE_REPLACE_EXISTING*/);   // keep the previous run (e.g. the one that crashed)
  }
  g_log = CreateFileA(path, 0x40000000u, 1u, 0, 2u, 0, 0);
  scpy(scpy(path, g_dir), "GRB_1_x86.dll");
  // GRB_1's static CRT takes the process stdout/stderr handles at load and printf's "frame N" every step.
  // In the game those handle values could point at our log file: give it NUL while it initialises.
  HANDLE nul = CreateFileA("NUL", 0x40000000u, 3u, 0, 3u, 0, 0);
  HANDLE old_out = GetStdHandle((u32)-11), old_err = GetStdHandle((u32)-12);
  if (nul != (HANDLE)(long)-1) { SetStdHandle((u32)-11, nul); SetStdHandle((u32)-12, nul); }
  g_real = LoadLibraryA(path);
  if (nul != (HANDLE)(long)-1) { SetStdHandle((u32)-11, old_out); SetStdHandle((u32)-12, old_err); }   // nul stays open for GRB
  if (!g_real) { plog("FATAL: cannot load %s (error %u)", path, GetLastError()); return 0; }
  u32 missing = 0;
  for (u32 i = 0; i < kNum; i++) { g_fns[i] = GetProcAddress(g_real, k_names[i]); if (!g_fns[i]) missing++; }
  plog("GRB shim loaded: %s, %u exports (%u missing)", path, kNum, missing);
  patch_cudart_imports((unsigned char*)g_real);
  hook_grid((unsigned char*)g_real);
  hook_list_walk((unsigned char*)g_real);
  return missing ? 0 : 1;
}
