// nvcuda.dll proxy for The Bureau: XCOM Declassified (32-bit).
//
// Placed next to TheBureau.exe, it is loaded instead of the system nvcuda.dll. Every export
// jumps to the real driver (C:\Windows\SysWOW64\nvcuda.dll) through thunks.S; a few are hooked:
//  - cuModuleLoadDataEx / cuModuleLoadData: logs the module (owner DLL, image kind, size, hash),
//    dumps it once to cuda_dump\<hash>.bin and, if cuda_ptx\<hash>.ptx exists, loads that PTX
//    instead (the game's modules only contain sm_10..sm_30 SASS, which post-Kepler GPUs reject).
//  - cuModuleGetFunction/TexRef/SurfRef/Global, cuDeviceComputeCapability: logged with results.
// Log: bureau_cuda.log next to the DLL, or with diagnostic logging on, <game>\BureauFixLogs\<session>\ (diag.c).
// No CRT: only kernel32.

typedef unsigned int u32;
typedef unsigned long long u64;
typedef int BOOL;
typedef void* HANDLE;
typedef void* HMODULE;
typedef int CUresult;
#define WINAPI __stdcall
#define CUDAAPI __stdcall

__declspec(dllimport) HMODULE WINAPI LoadLibraryA(const char*);
__declspec(dllimport) void* WINAPI GetProcAddress(HMODULE, const char*);
__declspec(dllimport) HANDLE WINAPI CreateFileA(const char*, u32, u32, void*, u32, u32, HANDLE);
__declspec(dllimport) BOOL WINAPI WriteFile(HANDLE, const void*, u32, u32*, void*);
__declspec(dllimport) BOOL WINAPI ReadFile(HANDLE, void*, u32, u32*, void*);
__declspec(dllimport) u32 WINAPI GetFileSize(HANDLE, u32*);
__declspec(dllimport) BOOL WINAPI CloseHandle(HANDLE);
__declspec(dllimport) u32 WINAPI GetModuleFileNameA(HMODULE, char*, u32);
__declspec(dllimport) BOOL WINAPI GetModuleHandleExA(u32, const void*, HMODULE*);
__declspec(dllimport) u32 WINAPI GetFileAttributesA(const char*);
__declspec(dllimport) BOOL WINAPI CreateDirectoryA(const char*, void*);
__declspec(dllimport) void* WINAPI VirtualAlloc(void*, u32, u32, u32);
__declspec(dllimport) BOOL WINAPI VirtualFree(void*, u32, u32);
__declspec(dllimport) u32 WINAPI GetTickCount(void);
__declspec(dllimport) u32 WINAPI GetCurrentThreadId(void);
__declspec(dllimport) BOOL WINAPI MoveFileExA(const char*, const char*, u32);
__declspec(dllimport) void WINAPI InitializeCriticalSection(void*);
__declspec(dllimport) void WINAPI EnterCriticalSection(void*);
__declspec(dllimport) void WINAPI LeaveCriticalSection(void*);

#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#define FILE_SHARE_READ 1u
#define CREATE_ALWAYS 2u
#define OPEN_EXISTING 3u
#define INVALID_FILE_ATTRIBUTES 0xFFFFFFFFu
#define INVALID_HANDLE ((HANDLE)(long)-1)

// ---- tiny libc ----
void* memset(void* d, int c, u32 n) { unsigned char* p = d; while (n--) *p++ = (unsigned char)c; return d; }
void* memcpy(void* d, const void* s, u32 n) { unsigned char* p = d; const unsigned char* q = s; while (n--) *p++ = *q++; return d; }
static u32 slen(const char* s) { u32 n = 0; while (s[n]) n++; return n; }
static char* scpy(char* d, const char* s) { while ((*d = *s++)) d++; return d; }

// Minimal formatter: %s %d %u %x %08x %c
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
    if (c == 's') { const char* s = __builtin_va_arg(ap, const char*); o = scpy(o, s ? s : "(null)"); }
    else if (c == 'd') { int v = __builtin_va_arg(ap, int); if (v < 0) { *o++ = '-'; v = -v; } o = fmt_u(o, (u32)v, 10, width); }
    else if (c == 'u') o = fmt_u(o, __builtin_va_arg(ap, u32), 10, width);
    else if (c == 'x') o = fmt_u(o, __builtin_va_arg(ap, u32), 16, width);
    else if (c == 'c') *o++ = (char)__builtin_va_arg(ap, int);
    else *o++ = c;
  }
  *o = 0;
  return o;
}

static char g_dir[600];          // directory of this DLL, with trailing backslash
static int g_diag;                // diagnostic logging (diag.c)
static HANDLE g_log = 0;
static unsigned char g_cs[64];   // CRITICAL_SECTION (24 bytes on x86)
static HMODULE g_real = 0;
void* g_real_fns[1024];          // filled for thunks.S, index = order in nvcuda_exports.txt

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
  if (g_log && g_log != INVALID_HANDLE) { u32 w; WriteFile(g_log, buf, (u32)(o - buf), &w, 0); }
  LeaveCriticalSection(g_cs);
}

static const char* module_of(const void* addr, char* out, u32 cap) {
  HMODULE m = 0;
  out[0] = 0;
  if (GetModuleHandleExA(4 /*FROM_ADDRESS*/ | 2 /*UNCHANGED_REFCOUNT*/, addr, &m) && m) {
    char path[600]; u32 n = GetModuleFileNameA(m, path, sizeof(path));
    const char* b = path; for (u32 i = 0; i < n; i++) if (path[i] == '\\') b = path + i + 1;
    u32 l = slen(b); if (l >= cap) l = cap - 1; memcpy(out, b, l); out[l] = 0;
  }
  return out;
}

static void* mod_base(const void* addr) {
  HMODULE m = 0; GetModuleHandleExA(4 | 2, addr, &m); return (void*)m;
}
static const char* rw_desc(u32 kind) { return kind == 0 ? " reading " : kind == 1 ? " writing " : " executing "; }

// "module+0xoffset" for a code address.
static char* addr_desc(char* o, u32 addr) {
  HMODULE m = 0;
  if (GetModuleHandleExA(4 | 2, (const void*)addr, &m) && m) {
    char name[128]; module_of((const void*)addr, name, sizeof(name));
    o = scpy(o, name); *o++ = '+'; *o++ = '0'; *o++ = 'x';
    o = fmt_u(o, addr - (u32)m, 16, 0);
  } else { *o++ = '?'; *o++ = '0'; *o++ = 'x'; o = fmt_u(o, addr, 16, 8); }
  *o = 0;
  return o;
}

// Crash diagnostics: log access violations / illegal instructions with the faulting address and
// the code addresses found on the stack (heuristic backtrace). First 8 only (some are handled).
__declspec(dllimport) void* WINAPI AddVectoredExceptionHandler(u32, long (WINAPI*)(void*));
__declspec(dllimport) BOOL WINAPI IsBadReadPtr(const void*, u32);
// code addresses found on the stack from esp up (heuristic backtrace)
static void log_stack(u32 esp) {
  static char line[1500];   // static: little stack is left after a stack overflow
  u32 stack_top; __asm__ volatile("movl %%fs:4, %0" : "=r"(stack_top));
  char* o = scpy(line, "  stack:");
  int found = 0;
  for (u32 p = esp; p + 4 <= stack_top && p < esp + 0x4000 && found < 16; p += 4) {
    u32 v = *(u32*)p;
    HMODULE m = 0;
    if (v > 0x10000 && GetModuleHandleExA(4 | 2, (const void*)v, &m) && m) {
      *o++ = ' '; o = addr_desc(o, v); found++;
    }
  }
  plog("%s", line);
}
static long WINAPI on_exception(void* pointers) {
  u32* ep = (u32*)pointers;
  u32* rec = (u32*)ep[0];
  unsigned char* ctx = (unsigned char*)ep[1];
  u32 code = rec[0];
  // OutputDebugString raises DBG_PRINTEXCEPTION_C (A) / DBG_PRINTEXCEPTION_WIDE_C (W): params len, ptr.
  if ((code == 0x40010006u || code == 0x4001000Au) && rec[4] >= 2) {
    static volatile long dbg_count;
    if (++dbg_count <= 400) {
      char line[1024]; char* o = line; o = scpy(o, "DEBUG ");
      u32 len = rec[5]; if (len > 900) len = 900;
      if (code == 0x40010006u) { const char* s = (const char*)rec[6]; for (u32 i = 0; i < len && s[i]; i++) *o++ = (s[i] == '\r' || s[i] == '\n') ? ' ' : s[i]; }
      else { const unsigned short* s = (const unsigned short*)rec[6]; for (u32 i = 0; i < len && s[i]; i++) *o++ = (s[i] < 128 && s[i] != '\r' && s[i] != '\n') ? (char)s[i] : ' '; }
      *o = 0; plog("%s", line);
    }
    return 0;
  }
  if (code == 0xE06D7363u) {   // C++ exception
    static volatile long cxx_count;
    if (++cxx_count <= 20) { char line[300]; char* o = line; o = scpy(o, "C++ exception thrown from "); addr_desc(o, rec[3]); plog("%s", line); }
    return 0;
  }
  if (code != 0xC0000005u && code != 0xC000001Du && code != 0xC0000096u) {
    // Anything else (UE3 appError raises its own codes, e.g. 1): log code, address and the first parameters once
    // per code - thread-naming (0x406D1388) and breakpoint/single-step are skipped.
    static u32 seen_codes[32]; static volatile long nseen;
    if (code == 0x406D1388u || code == 0x80000003u || code == 0x80000004u) return 0;
    for (long i = 0; i < nseen; i++) if (seen_codes[i] == code) return 0;
    if (nseen < 32) seen_codes[nseen++] = code;
    char line[600]; char* o = line; o = scpy(o, "EXCEPTION code "); o = fmt_u(o, code, 16, 8); o = scpy(o, " at "); o = addr_desc(o, rec[3]);
    o = scpy(o, " flags="); o = fmt_u(o, rec[1], 16, 0); o = scpy(o, " nparams="); o = fmt_u(o, rec[4], 10, 0);
    for (u32 i = 0; i < rec[4] && i < 4; i++) { *o++ = ' '; o = fmt_u(o, rec[5 + i], 16, 8); }
    *o = 0; plog("%s", line);
    if (code == 0xC00000FDu) log_stack(*(u32*)(ctx + 0xC4));   // stack overflow: what was recursing
    return 0;
  }
  static volatile long count;
  if (++count > 8) return 0;
  u32 eip = *(u32*)(ctx + 0xB8), esp = *(u32*)(ctx + 0xC4);
  char line[1500]; char* o = line;
  o = scpy(o, "EXCEPTION "); o = fmt_u(o, code, 16, 8); o = scpy(o, " at "); o = addr_desc(o, eip);
  if (code == 0xC0000005u) { o = scpy(o, rw_desc(rec[5])); o = fmt_u(o, rec[6], 16, 8); }
  o = scpy(o, " eax="); o = fmt_u(o, *(u32*)(ctx + 0xB0), 16, 8);
  o = scpy(o, " ecx="); o = fmt_u(o, *(u32*)(ctx + 0xAC), 16, 8);
  o = scpy(o, " edx="); o = fmt_u(o, *(u32*)(ctx + 0xA8), 16, 8);
  o = scpy(o, " esi="); o = fmt_u(o, *(u32*)(ctx + 0xA0), 16, 8);
  o = scpy(o, " edi="); o = fmt_u(o, *(u32*)(ctx + 0x9C), 16, 8);
  plog("%s", line);
  // Objects behind the general registers (and [esi+0x18], the call site of crash #1): vtable owner.
  {
    static const int regoff[] = {0xB0, 0xAC, 0xA8, 0xA4, 0xA0, 0x9C, 0xB4};  // eax ecx edx ebx esi edi ebp
    static const char* regname[] = {"eax", "ecx", "edx", "ebx", "esi", "edi", "ebp"};
    for (int i = 0; i < 8; i++) {
      u32 obj = i < 7 ? *(u32*)(ctx + regoff[i]) : 0;
      const char* nm = i < 7 ? regname[i] : "[esi+18]";
      if (i == 7) { u32 esi = *(u32*)(ctx + 0xA0); if (IsBadReadPtr((void*)(esi + 0x18), 4)) continue; obj = *(u32*)(esi + 0x18); }
      if (obj < 0x10000 || IsBadReadPtr((void*)obj, 4)) continue;
      u32 vt = *(u32*)obj;
      if (vt < 0x10000 || IsBadReadPtr((void*)vt, 16)) continue;
      o = line; o = scpy(o, "  "); o = scpy(o, nm); o = scpy(o, "="); o = fmt_u(o, obj, 16, 8);
      o = scpy(o, " vtable="); o = addr_desc(o, vt); o = scpy(o, " [");
      for (int k = 0; k < 4; k++) { if (k) *o++ = ' '; o = addr_desc(o, ((u32*)vt)[k]); }
      *o++ = ']'; *o = 0;
      plog("%s", line);
    }
  }
  log_stack(esp);
  return 0;   // continue search: the game's own handlers still run
}

// ---- export table plumbing (names in nvcuda_exports.txt order, generated) ----
#include "exports.inc"   // static const char* const k_exports[]; enum { kNumExports = ... };

#define REAL(name) ((fn_##name)GetProcAddress(g_real, #name))

// ---- module image helpers ----
static u32 image_size(const void* img, const char** kind) {
  const u32* w = (const u32*)img;
  if (w[0] == 0xBA55ED50u) { *kind = "fatbin"; return 16 + (u32)(*(const u64*)(w + 2)); }
  if (w[0] == 0x464C457Fu) {   // ELF32 cubin: size = shoff + shnum*shentsize
    const unsigned char* e = img; *kind = "cubin";
    u32 shoff = *(const u32*)(e + 0x20); u32 shentsize = *(const unsigned short*)(e + 0x2e);
    u32 shnum = *(const unsigned short*)(e + 0x30);
    return shoff + shnum * shentsize;
  }
  if (w[0] == 0x466243b1u) { *kind = "fatbin-wrapper"; return 0; }
  *kind = "ptx?"; return slen((const char*)img) + 1;
}
static u32 fnv1a(const void* p, u32 n) {
  const unsigned char* b = p; u32 h = 2166136261u;
  for (u32 i = 0; i < n; i++) { h ^= b[i]; h *= 16777619u; }
  return h;
}
static void hexname(char* o, const char* sub, u32 h, const char* ext) {
  o = scpy(o, g_dir); o = scpy(o, sub); *o++ = '\\';
  o = fmt_u(o, h, 16, 8); scpy(o, ext);
}
static void* read_file(const char* path, u32* size) {
  HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
  if (f == INVALID_HANDLE) return 0;
  u32 n = GetFileSize(f, 0);
  char* buf = VirtualAlloc(0, n + 1, 0x3000, 4);
  u32 r = 0; ReadFile(f, buf, n, &r, 0); CloseHandle(f);
  buf[r] = 0; *size = r;
  return buf;
}

typedef CUresult (CUDAAPI* fn_cuModuleLoadDataEx)(void**, const void*, u32, int*, void**);
typedef CUresult (CUDAAPI* fn_cuModuleLoadData)(void**, const void*);
typedef CUresult (CUDAAPI* fn_cuModuleGetFunction)(void**, void*, const char*);
typedef CUresult (CUDAAPI* fn_cuModuleGetTexRef)(void**, void*, const char*);
typedef CUresult (CUDAAPI* fn_cuModuleGetSurfRef)(void**, void*, const char*);
typedef CUresult (CUDAAPI* fn_cuModuleGetGlobal_v2)(u32*, u32*, void*, const char*);
typedef CUresult (CUDAAPI* fn_cuDeviceComputeCapability)(int*, int*, int);

static CUresult load_common(void** mod, const void* image, u32 nopt, int* opts, void** vals, const void* caller) {
  char owner[128]; module_of(caller, owner, sizeof(owner));
  const char* kind; u32 size = image_size(image, &kind);
  u32 h = size ? fnv1a(image, size) : 0;
  char path[700];
  if (size) {
    hexname(path, "cuda_dump", h, ".bin");
    if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) {
      HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
      if (f != INVALID_HANDLE) { u32 w; WriteFile(f, image, size, &w, 0); CloseHandle(f); }
    }
  }
  fn_cuModuleLoadDataEx real = REAL(cuModuleLoadDataEx);
  // Replacement PTX?
  hexname(path, "cuda_ptx", h, ".ptx");
  u32 psize = 0; char* ptx = size ? read_file(path, &psize) : 0;
  if (ptx) {
    static char errlog[8192]; errlog[0] = 0;
    int o[3] = {5 /*CU_JIT_ERROR_LOG_BUFFER*/, 6 /*..._SIZE_BYTES*/, 0};
    void* v[3] = {errlog, (void*)sizeof(errlog), 0};
    CUresult r = real(mod, ptx, 2, o, v);
    plog("LOAD %s %s size=%u hash=%08x -> REPLACED by cuda_ptx\\%08x.ptx (%u bytes) = %d mod=%x%s%s",
         owner, kind, size, h, h, psize, r, mod ? (u32)*mod : 0, errlog[0] ? " jitlog: " : "", errlog);
    VirtualFree(ptx, 0, 0x8000);
    if (r == 0) return 0;
  }
  CUresult r = real(mod, image, nopt, opts, vals);
  plog("LOAD %s %s size=%u hash=%08x nopt=%u = %d mod=%x", owner, kind, size, h, nopt, r, (r == 0 && mod) ? (u32)*mod : 0);
  return r;
}

__declspec(noinline) CUresult CUDAAPI hk_cuModuleLoadDataEx(void** mod, const void* image, u32 nopt, int* opts, void** vals) {
  return load_common(mod, image, nopt, opts, vals, __builtin_return_address(0));
}
__declspec(noinline) CUresult CUDAAPI hk_cuModuleLoadData(void** mod, const void* image) {
  return load_common(mod, image, 0, 0, 0, __builtin_return_address(0));
}
static void fn_name(void* f, const char* name, int turb);
static int strcmp_n(const char* a, const char* b, int n) { for (int i = 0; i < n; i++) { if (a[i] != b[i]) return 1; if (!a[i]) return 0; } return 0; }
static int strcmp_s(const char* a, const char* b);
CUresult CUDAAPI hk_cuModuleGetFunction(void** f, void* m, const char* name) {
  CUresult r = REAL(cuModuleGetFunction)(f, m, name);
  if (r == 0 && f && *f && name) {
    char owner[128]; module_of(__builtin_return_address(0), owner, sizeof(owner));
    int turb = 0; for (const char* q = owner; *q; q++) if (q[0] == 'T' && !strcmp_n(q, "TurbulenceFS", 12)) turb = 1;
    // FieldSampler's grid kernels fill each turbulence actor's external-velocity grid and start its chain
    if (!strcmp_s(name, "clearGridKernel") || !strcmp_s(name, "fieldSamplerGridKernel")) turb = 1;
    fn_name(*f, name, turb);
  }
  plog("  getFunction mod=%x %s = %d", (u32)m, name, r);
  return r;
}
CUresult CUDAAPI hk_cuModuleGetTexRef(void** t, void* m, const char* name) {
  CUresult r = REAL(cuModuleGetTexRef)(t, m, name);
  plog("  getTexRef mod=%x %s = %d", (u32)m, name, r);
  return r;
}
CUresult CUDAAPI hk_cuModuleGetSurfRef(void** t, void* m, const char* name) {
  CUresult r = REAL(cuModuleGetSurfRef)(t, m, name);
  plog("  getSurfRef mod=%x %s = %d", (u32)m, name, r);
  return r;
}
CUresult CUDAAPI hk_cuModuleGetGlobal_v2(u32* p, u32* sz, void* m, const char* name) {
  CUresult r = REAL(cuModuleGetGlobal_v2)(p, sz, m, name);
  plog("  getGlobal mod=%x %s = %d size=%u", (u32)m, name, r, (r == 0 && sz) ? *sz : 0);
  return r;
}
// The game (TheBureau.exe, PhysX3Gpu) rejects unknown architectures before loading any module:
// report Kepler 3.0, the newest architecture its cubins were built for.
// Enabled only when a file named "cuda_fake_cc" sits next to the DLL.
static int g_fake_cc = 0;
// Not for cudart (only GRB / PhysXCore use it): their modules have sm_52 PTX, and cudart picks the
// image by the reported compute capability - with "3.0" GRB failed with cudaErrorInvalidPtx (78).
static int fake_for(const void* caller) {
  if (!g_fake_cc) return 0;
  char o[128]; module_of(caller, o, sizeof(o));
  return !(o[0] == 'c' && o[1] == 'u' && o[2] == 'd' && o[3] == 'a' && o[4] == 'r' && o[5] == 't');
}
// Highest number of streaming multiprocessors (SMs) reported to the game / PhysX3Gpu / APEX (not to cudart).
// APEX sizes its kernel grids from the SM count, but NVIDIA's published APEX 1.4 source has a per-block random number
// table of only 32 entries (RandStateHelpers.h: "numBlocks = 32; //Max Multiprocessor count"). With the real count of
// an RTX 5080 (84) most of the reactor's particles were missing. 32 is the most that fits that table, and works.
// Another limit can be set with a text file named "cuda_sm_count" next to the DLL that holds the number (1..255).
static int g_max_sm = 32;
#define FAKE_MAJOR 3
#define FAKE_MINOR 0
CUresult CUDAAPI hk_cuDeviceComputeCapability(int* major, int* minor, int dev) {
  char owner[128]; module_of(__builtin_return_address(0), owner, sizeof(owner));
  CUresult r = REAL(cuDeviceComputeCapability)(major, minor, dev);
  plog("computeCapability(%d) from %s = %d -> real %d.%d, reported %d.%d", dev, owner, r,
       major ? *major : -1, minor ? *minor : -1, g_fake_cc ? FAKE_MAJOR : (major ? *major : -1), g_fake_cc ? FAKE_MINOR : (minor ? *minor : -1));
  if (r == 0 && fake_for(__builtin_return_address(0))) { if (major) *major = FAKE_MAJOR; if (minor) *minor = FAKE_MINOR; }
  return r;
}
typedef CUresult (CUDAAPI* fn_cuDeviceGetAttribute)(int*, int, int);
CUresult CUDAAPI hk_cuDeviceGetAttribute(int* v, int attr, int dev) {
  CUresult r = REAL(cuDeviceGetAttribute)(v, attr, dev);
  int real = (r == 0 && v) ? *v : -1;
  int fk = (r == 0 && v && (attr == 75 || attr == 76)) ? fake_for(__builtin_return_address(0)) : 0;
  if (fk && attr == 75) *v = FAKE_MAJOR;   // CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MAJOR
  if (fk && attr == 76) *v = FAKE_MINOR;   // ..._MINOR
  if (r == 0 && v && attr == 16 && *v > g_max_sm && fake_for(__builtin_return_address(0)))
    *v = g_max_sm;                         // CU_DEVICE_ATTRIBUTE_MULTIPROCESSOR_COUNT
  static unsigned char seen[256];
  char owner[128]; module_of(__builtin_return_address(0), owner, sizeof(owner));
  unsigned char bit = (owner[0] == 'c' && owner[1] == 'u' && owner[2] == 'd') ? 2 : 1;   // cudart vs everyone else
  if (attr >= 0 && attr < 256 && !(seen[attr] & bit)) {
    seen[attr] |= bit;
    plog("getAttribute(%d) from %s = %d -> real %d, reported %d", attr, owner, r, real, v ? *v : -1);
  }
  return r;
}
typedef CUresult (CUDAAPI* fn_cuCtxCreate_v2)(void**, u32, int);
static void diag_start(void);
static void diag_hook_present(void* device);
CUresult CUDAAPI hk_cuCtxCreate_v2(void** ctx, u32 flags, int dev) {
  char owner[128]; module_of(__builtin_return_address(0), owner, sizeof(owner));
  CUresult r = REAL(cuCtxCreate_v2)(ctx, flags, dev);
  if (r == 0) diag_start();
  plog("ctxCreate flags=%x dev=%d from %s = %d", flags, dev, owner, r);
  return r;
}
// Launch failures: log the first few per error code.
typedef CUresult (CUDAAPI* fn_cuLaunchGridAsync)(void*, int, int, void*);
typedef CUresult (CUDAAPI* fn_cuLaunchGrid)(void*, int, int);
// ---- per-second rates (diagnostics for frame-time work): tracked CUDA calls, kernel launches, D3D11 resource
// creation / Map(DISCARD) on the game's device. Every 5 s one "rates/s:" line, only while calls happen.
static volatile u32 g_launches, g_d3d_buf, g_d3d_buf_kb, g_d3d_tex, g_d3d_srv, g_d3d_map, g_d3d_mapdisc;
static u32 g_rate_t0;
static u32 g_prev_launch_seq;
static u32 g_tr_prev[64], g_prev_launch, g_prev_buf, g_prev_bufkb, g_prev_tex, g_prev_srv, g_prev_map, g_prev_mapd;
static void rate_tick(void);
static volatile u32 g_tex_hits;
// per-kernel launch counts (names from cuModuleGetFunction): the top ones per window go into the rates line
enum { kFn = 1024 };
typedef struct { void* f; char name[56]; u32 n, pn; u32 blocks, pblocks; char turb; } FnEnt;
static FnEnt g_fn[kFn];
static FnEnt* fn_slot(void* f) {
  u32 h = ((u32)f >> 4) * 2654435761u >> 22;   // 10 bits
  for (u32 k = 0; k < kFn; k++) { FnEnt* e = &g_fn[(h + k) & (kFn - 1)]; if (e->f == f || !e->f) return e; }
  return 0;
}
static void fn_name(void* f, const char* name, int turb) {
  EnterCriticalSection(g_cs);
  FnEnt* e = fn_slot(f);
  if (e) { e->f = f; e->turb = (char)turb; u32 i = 0; for (; name[i] && i < sizeof(e->name) - 1; i++) e->name[i] = name[i]; e->name[i] = 0; }
  LeaveCriticalSection(g_cs);
}
// one-shot sequence capture: once launches exceed 8000/s, the next 1500 launches and event syncs are recorded
// (thread, function, grid, time) and written to the log, to see the per-frame structure.
typedef unsigned short u16;
static int strcmp_s(const char* a, const char* b) { while (*a && *a == *b) { a++; b++; } return *a - *b; }
static u32 qpc32(void);
enum { kSeq = 6000 };
typedef struct { u32 t, tid; void* f; u16 w, h; u32 a, b; } SeqEnt;
static SeqEnt g_seq[kSeq];
static volatile long g_seq_n = -1;   // -1 = armed later, >= 0 = recording
static void* g_seq_st;   // stream of the launch being recorded (capture is effectively single-threaded)
static void seq_add(void* f, int w, int h) {
  if (g_seq_n < 0) return;
  long i = __sync_fetch_and_add(&g_seq_n, 1);
  if (i < kSeq) { g_seq[i].t = qpc32(); g_seq[i].tid = GetCurrentThreadId(); g_seq[i].f = f; g_seq[i].w = (u16)w; g_seq[i].h = (u16)h; g_seq[i].b = (u32)g_seq_st; }
}
static void seq_param(u32 kind, void* f, u32 off, u32 val) {   // kind 3 = seti, 4 = setf (bits), 5 = setv (first word)
  if (g_seq_n < 0) return;
  long i = __sync_fetch_and_add(&g_seq_n, 1);
  if (i < kSeq) { SeqEnt* e = &g_seq[i]; e->t = qpc32(); e->tid = GetCurrentThreadId(); e->f = (void*)kind; e->w = 0; e->h = 0; e->a = (u32)f; e->b = val | 0; e->w = (u16)off; }
}
typedef CUresult (CUDAAPI* fn_cuParamSeti)(void*, int, u32);
typedef CUresult (CUDAAPI* fn_cuParamSetf)(void*, int, u32);
typedef CUresult (CUDAAPI* fn_cuParamSetv)(void*, int, void*, u32);
CUresult CUDAAPI hk_cuParamSeti(void* f, int off, u32 v) { seq_param(3, f, off, v); return REAL(cuParamSeti)(f, off, v); }
CUresult CUDAAPI hk_cuParamSetf(void* f, int off, u32 v) { seq_param(4, f, off, v); return REAL(cuParamSetf)(f, off, v); }
CUresult CUDAAPI hk_cuParamSetv(void* f, int off, void* p, u32 n) { seq_param(5, f, off, p && n >= 4 ? *(u32*)p : 0); return REAL(cuParamSetv)(f, off, p, n); }
static void fn_count(void* f, int w, int h) {
  FnEnt* e = fn_slot(f);   // racy but harmless counters
  if (e) { if (!e->f) e->f = f; e->n++; e->blocks += (u32)(w * h); }
  seq_add(f, w, h);
}
static char* fn_top(char* o, char* end) {
  o = scpy(o, " | top kernels:");
  for (int t = 0; t < 8; t++) {
    FnEnt* best = 0; u32 bd = 0;
    for (int i = 0; i < kFn; i++) { u32 d = g_fn[i].n - g_fn[i].pn; if (g_fn[i].f && d > bd) { bd = d; best = &g_fn[i]; } }
    if (!best || o > end - 100) break;
    u32 bl = best->blocks - best->pblocks;
    *o++ = ' '; o = scpy(o, best->name[0] ? best->name : "?"); *o++ = '='; o = fmt_u(o, bd / 5, 10, 0);
    *o++ = '/'; o = fmt_u(o, bl / bd, 10, 0);
    best->pn = best->n; best->pblocks = best->blocks;
  }
  for (int i = 0; i < kFn; i++) { g_fn[i].pn = g_fn[i].n; g_fn[i].pblocks = g_fn[i].blocks; }
  return o;
}
static void launch_result(const char* api, void* f, CUresult r) {
  static u32 ok_count, fail_count;
  g_launches++; rate_tick();
  if (r == 0) { if (++ok_count == 1 || ok_count == 1000 || ok_count == 100000) plog("%s: %u successful launches", api, ok_count); return; }
  if (++fail_count <= 20) plog("%s func=%x FAILED = %d", api, (u32)f, r);
}
static u32 qpc32(void);
int _fltused = 0x9875;
// GPU-side sampling (every 256th launch): events before/after the kernel and before the next launch on the same
// stream -> kernel time on the GPU and the idle gap until the next kernel starts. Plus CPU time inside the launch call.
typedef CUresult (CUDAAPI* fn_evc)(void**, u32);
typedef CUresult (CUDAAPI* fn_evr)(void*, void*);
typedef CUresult (CUDAAPI* fn_evq)(void*);
typedef CUresult (CUDAAPI* fn_eve)(float*, void*, void*);
static struct { int state; u32 tid; void* stream; void* ctx; void* ev[3]; void* f; } g_gs;
static u32 g_gs_n, g_gs_k_us, g_gs_gap_us, g_gs_gap_max, g_launch_cpu_qpc, g_launch_cpu_n;
static fn_evc p_evc; static fn_evr p_evr; static fn_evq p_evq; static fn_eve p_eve;
static void* cur_ctx_any(void);
static void gs_before(void* stream) {
  if (!g_diag) return;
  if (!p_evc) {
    p_evc = (fn_evc)GetProcAddress(g_real, "cuEventCreate"); p_evr = (fn_evr)GetProcAddress(g_real, "cuEventRecord");
    p_evq = (fn_evq)GetProcAddress(g_real, "cuEventQuery"); p_eve = (fn_eve)GetProcAddress(g_real, "cuEventElapsedTime");
  }
  if (!p_evc || !p_evr || !p_evq || !p_eve) return;
  u32 tid = GetCurrentThreadId();
  if (g_gs.state == 0) {
    if ((g_launches & 255) != 0) return;
    void* ctx = cur_ctx_any();
    if (ctx != g_gs.ctx) { g_gs.ctx = ctx; g_gs.ev[0] = g_gs.ev[1] = g_gs.ev[2] = 0;   // (old events leak with the old context)
      for (int i = 0; i < 3; i++) if (p_evc(&g_gs.ev[i], 0)) { g_gs.ctx = 0; return; } }
    if (p_evr(g_gs.ev[0], stream)) return;
    g_gs.tid = tid; g_gs.stream = stream; g_gs.state = 1;
  } else if (g_gs.state == 2 && g_gs.tid == tid && g_gs.stream == stream) {
    if (p_evr(g_gs.ev[2], stream)) { g_gs.state = 0; return; }
    g_gs.state = 3;
  } else if (g_gs.state == 3 && g_gs.tid == tid) {
    if (p_evq(g_gs.ev[2]) != 0) return;   // not done yet
    float k = 0, gap = 0;
    if (!p_eve(&k, g_gs.ev[0], g_gs.ev[1]) && !p_eve(&gap, g_gs.ev[1], g_gs.ev[2])) {
      u32 ku = (u32)(int)(k * 1000.0f), gu = (u32)(int)(gap * 1000.0f);
      g_gs_n++; g_gs_k_us += ku; g_gs_gap_us += gu; if (gu > g_gs_gap_max) g_gs_gap_max = gu;
    }
    g_gs.state = 0;
  }
}
static void gs_after(void* stream) {
  if (g_gs.state == 1 && g_gs.tid == GetCurrentThreadId() && g_gs.stream == stream) {
    if (p_evr(g_gs.ev[1], stream)) { g_gs.state = 0; return; }
    g_gs.state = 2;
  }
}
// ---- parallel turbulence actors ----
// APEX TurbulenceFS simulates each smoke volume (actor) with its own chain of ~72 tiny kernels (6-64 blocks), all
// on the legacy NULL stream, one actor after the other: the GPU is mostly idle and the chain takes 6-10 ms per frame
// with 2-4 actors. The actors are independent (own grids), and each chain starts with clearGridKernel. Here each
// actor's chain goes to its own blocking side stream (round robin over 4). Legacy NULL-stream semantics keep it
// correct: side-stream work waits for earlier NULL-stream work, and any later NULL-stream operation (the next
// non-turbulence kernel, memcpy, event record, ...) waits for all side-stream work.
// Only applied when the turbulence launches are on the NULL stream. Enable: file "turb_streams_on" (off by default).
enum { kTsCtx = 8, kTsStreams = 4 };
typedef CUresult (CUDAAPI* fn_stc)(void**, u32);
static struct { void* ctx; void* st[kTsStreams]; int cur, ok; } g_ts[kTsCtx];
static int g_ts_state;
static volatile u32 g_ts_redirected;
static void* ts_stream(FnEnt* e, void* stream) {
  if (!e || !e->turb) return stream;
  if (!g_ts_state) {
    // opt-in: no measurable gain in the game (the GPU time-slices CUDA against the renderer), and particle
    // field-sampler kernels of the turbulence module would race with the other actors' grids
    char path[700]; scpy(scpy(path, g_dir), "turb_streams_on");
    g_ts_state = GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES ? 1 : -1;
    plog("parallel turbulence streams: %s", g_ts_state > 0 ? "on" : "off");
  }
  if (g_ts_state < 0) return stream;
  if (stream) { static int once; if (!once) { once = 1; plog("turbulence launches on stream %x: not redirected", (u32)stream); } return stream; }
  void* ctx = cur_ctx_any(); if (!ctx) return stream;
  int k = 0;
  for (; k < kTsCtx; k++) if (g_ts[k].ctx == ctx) break;
  if (k == kTsCtx) {
    for (k = 0; k < kTsCtx && g_ts[k].ctx; k++) {}
    if (k == kTsCtx) return stream;
    g_ts[k].ctx = ctx; g_ts[k].ok = 1; g_ts[k].cur = 0;
    fn_stc c = (fn_stc)GetProcAddress(g_real, "cuStreamCreate");
    for (int i = 0; i < kTsStreams; i++) if (!c || c(&g_ts[k].st[i], 0)) g_ts[k].ok = 0;
    plog("parallel turbulence streams for context %x: %s", (u32)ctx, g_ts[k].ok ? "created" : "FAILED");
  }
  if (!g_ts[k].ok) return stream;
  if (e->name[0] == 'c' && !strcmp_s(e->name, "clearGridKernel")) g_ts[k].cur = (g_ts[k].cur + 1) % kTsStreams;   // next actor
  g_ts_redirected++;
  return g_ts[k].st[g_ts[k].cur];
}
static void ts_ctx_gone(void* ctx) { for (int k = 0; k < kTsCtx; k++) if (g_ts[k].ctx == ctx) g_ts[k].ctx = 0; }
CUresult CUDAAPI hk_cuLaunchGridAsync(void* f, int w, int h, void* stream) {
  stream = ts_stream(fn_slot(f), stream);
  g_seq_st = stream; fn_count(f, w, h); gs_before(stream);
  u32 q0 = qpc32(); CUresult r = REAL(cuLaunchGridAsync)(f, w, h, stream); g_launch_cpu_qpc += qpc32() - q0; g_launch_cpu_n++;
  gs_after(stream); launch_result("launchGridAsync", f, r); return r;
}
CUresult CUDAAPI hk_cuLaunchGrid(void* f, int w, int h) {
  void* st = ts_stream(fn_slot(f), 0);
  g_seq_st = st;
  if (st) {   // redirected: same launch, asynchronously on the side stream
    fn_count(f, w, h); gs_before(st);
    u32 q0 = qpc32(); CUresult r = REAL(cuLaunchGridAsync)(f, w, h, st); g_launch_cpu_qpc += qpc32() - q0; g_launch_cpu_n++;
    gs_after(st); launch_result("launchGrid", f, r); return r;
  }
  fn_count(f, w, h); gs_before(0);
  u32 q0 = qpc32(); CUresult r = REAL(cuLaunchGrid)(f, w, h); g_launch_cpu_qpc += qpc32() - q0; g_launch_cpu_n++;
  gs_after(0); launch_result("launchGrid", f, r); return r;
}

// Graphics interop / array plumbing (the path from simulation results to rendering): every failure
// (first 20 per function) and the first 6 successes per function, with caller and raw arguments.
#define MAX_TRACKED 64
static const char* g_tr_name[MAX_TRACKED];
static u32 g_tr_ok[MAX_TRACKED], g_tr_fail[MAX_TRACKED];
static u32 g_tr_time[MAX_TRACKED], g_tr_ptime[MAX_TRACKED];   // time inside the call, QPC ticks (10 MHz)
static volatile u32 g_map_time;
__declspec(dllimport) int __stdcall QueryPerformanceCounter(void*);
static u32 qpc32(void) { long long t; QueryPerformanceCounter((void*)&t); return (u32)t; }
static void note_call_t(const char* name, CUresult r, const void* caller, u32 a, u32 b, u32 c, u32 d, u32 qt);
static void note_call(const char* name, CUresult r, const void* caller, u32 a, u32 b, u32 c, u32 d) {
  note_call_t(name, r, caller, a, b, c, d, 0);
}
static void note_call_t(const char* name, CUresult r, const void* caller, u32 a, u32 b, u32 c, u32 d, u32 qt) {
  rate_tick();
  int i = 0;
  EnterCriticalSection(g_cs);
  for (; i < MAX_TRACKED && g_tr_name[i] && g_tr_name[i] != name; i++) {}
  if (i < MAX_TRACKED && !g_tr_name[i]) g_tr_name[i] = name;
  u32 n = 0;
  if (i < MAX_TRACKED) { n = r == 0 ? ++g_tr_ok[i] : ++g_tr_fail[i]; g_tr_time[i] += qt; }
  LeaveCriticalSection(g_cs);
  if ((r == 0 && n <= 6) || (r != 0 && n <= 20)) {
    char owner[128]; module_of(caller, owner, sizeof(owner));
    plog("%s%s(%x, %x, %x, %x) from %s = %d", r ? "FAIL " : "", name, a, b, c, d, owner, r);
  }
}
#define TRACK1(fn) typedef CUresult (CUDAAPI* fn_##fn)(u32); \
  __declspec(noinline) CUresult CUDAAPI hk_##fn(u32 a) { u32 q0 = qpc32(); CUresult r = REAL(fn)(a); \
    note_call_t(#fn, r, __builtin_return_address(0), a, 0, 0, 0, qpc32() - q0); return r; }
#define TRACK2(fn) typedef CUresult (CUDAAPI* fn_##fn)(u32, u32); \
  __declspec(noinline) CUresult CUDAAPI hk_##fn(u32 a, u32 b) { u32 q0 = qpc32(); CUresult r = REAL(fn)(a, b); \
    note_call_t(#fn, r, __builtin_return_address(0), a, b, 0, 0, qpc32() - q0); return r; }
#define TRACK3(fn) typedef CUresult (CUDAAPI* fn_##fn)(u32, u32, u32); \
  __declspec(noinline) CUresult CUDAAPI hk_##fn(u32 a, u32 b, u32 c) { u32 q0 = qpc32(); CUresult r = REAL(fn)(a, b, c); \
    note_call_t(#fn, r, __builtin_return_address(0), a, b, c, 0, qpc32() - q0); return r; }
#define TRACK4(fn) typedef CUresult (CUDAAPI* fn_##fn)(u32, u32, u32, u32); \
  __declspec(noinline) CUresult CUDAAPI hk_##fn(u32 a, u32 b, u32 c, u32 d) { u32 q0 = qpc32(); CUresult r = REAL(fn)(a, b, c, d); \
    note_call_t(#fn, r, __builtin_return_address(0), a, b, c, d, qpc32() - q0); return r; }
TRACK3(cuGraphicsD3D10RegisterResource)
TRACK3(cuGraphicsD3D9RegisterResource)
TRACK3(cuGraphicsGLRegisterBuffer)
TRACK3(cuGraphicsMapResources)
TRACK3(cuGraphicsUnmapResources)
TRACK2(cuGraphicsResourceSetMapFlags)
TRACK3(cuGraphicsResourceGetMappedPointer_v2)
TRACK4(cuGraphicsSubResourceGetMappedArray)
// cuD3D11CtxCreate_v2(pctx, pdev, flags, ID3D11Device*): the game's D3D11 device -> count its resource creation
static void d3d_watch(void* device);
typedef CUresult (CUDAAPI* fn_cuD3D11CtxCreate_v2)(u32, u32, u32, u32);
__declspec(noinline) CUresult CUDAAPI hk_cuD3D11CtxCreate_v2(u32 a, u32 b, u32 c, u32 d) {
  CUresult r = REAL(cuD3D11CtxCreate_v2)(a, b, c, d);
  note_call("cuD3D11CtxCreate_v2", r, __builtin_return_address(0), a, b, c, d);
  if (d) d3d_watch((void*)d);
  return r;
}
TRACK4(cuD3D10CtxCreate_v2)
TRACK4(cuD3D9CtxCreate_v2)
TRACK2(cuMemcpy2DAsync_v2)
TRACK2(cuArray3DGetDescriptor_v2)
TRACK3(cuSurfRefSetArray)
TRACK3(cuTexRefSetArray)
typedef CUresult (CUDAAPI* fn_cuMemcpyHtoDAsync_v2)(u32, const void*, u32, void*);
CUresult CUDAAPI hk_cuMemcpyHtoDAsync_v2(u32 dst, const void* src, u32 n, void* st) {
  if (g_seq_n >= 0) {   // launch-sequence capture: where the uploads sit in the turbulence chains, and on which stream
    long i = __sync_fetch_and_add(&g_seq_n, 1);
    if (i < kSeq) { SeqEnt* e = &g_seq[i]; e->t = qpc32(); e->tid = GetCurrentThreadId(); e->f = (void*)6; e->a = dst; e->b = (u32)st; e->w = (u16)(n > 65535 ? 65535 : n); e->h = 0; }
  }
  u32 q0 = qpc32(); CUresult r = REAL(cuMemcpyHtoDAsync_v2)(dst, src, n, st);
  note_call_t("cuMemcpyHtoDAsync_v2", r, __builtin_return_address(0), dst, (u32)src, n, (u32)st, qpc32() - q0); return r;
}
TRACK4(cuMemcpyDtoHAsync_v2)
TRACK3(cuMemHostAlloc)
TRACK2(cuMemAllocHost)
TRACK3(cuMemHostRegister)
TRACK3(cuMemHostRegister_v2)
TRACK3(cuMemHostGetDevicePointer_v2)
TRACK1(cuStreamSynchronize)
TRACK2(cuStreamCreate)
TRACK2(cuEventCreate)
TRACK2(cuEventRecord)
TRACK1(cuEventQuery)
typedef CUresult (CUDAAPI* fn_cuEventSynchronize)(u32);
CUresult CUDAAPI hk_cuEventSynchronize(u32 ev) {
  seq_add((void*)1, 0, 0);
  u32 q0 = qpc32(); CUresult r = REAL(cuEventSynchronize)(ev);
  u32 q = qpc32() - q0; seq_add((void*)2, (int)(q / 10 > 65535 ? 65535 : q / 10), 0);   // marker: wait in us
  note_call_t("cuEventSynchronize", r, __builtin_return_address(0), ev, 0, 0, 0, q);
  return r;
}
TRACK4(cuMemsetD32Async)
TRACK4(cuTexRefSetAddress_v2)
TRACK3(cuTexRefSetFormat)

// ---- allocation pools ----
// The game's own GPU-effect code allocates and frees ~12 page-locked host blocks (1.3 MB + 848 B) and ~6 device
// blocks every frame (measured: cuMemAllocHost_v2 ~700/s, cuMemAlloc_v2 ~355/s). Every page-locked allocation is a
// kernel round trip (D3DKMT CreateAllocation/DestroyAllocation): ~15 % of the render thread's time. Freed blocks are
// kept here (per context and exact size) and handed out again on the next request of the same size; a context's
// blocks are dropped when it is destroyed. Only blocks from cuMemAllocHost_v2 / cuMemAlloc_v2 are pooled.
// Disable: create an empty file "alloc_pool_off" next to the DLL.
typedef CUresult (CUDAAPI* fn_cuMemAllocHost_v2)(void**, u32);
typedef CUresult (CUDAAPI* fn_cuMemFreeHost)(void*);
typedef CUresult (CUDAAPI* fn_cuMemAlloc_v2)(u32*, u32);
typedef CUresult (CUDAAPI* fn_cuMemFree_v2)(u32);
typedef CUresult (CUDAAPI* fn_cuCtxDestroy_v2)(void*);
typedef CUresult (CUDAAPI* fn_cuCtxDestroy)(void*);
typedef CUresult (CUDAAPI* fn_cuCtxGetCurrent)(void**);
typedef CUresult (CUDAAPI* fn_ev_create)(void**, u32);
typedef CUresult (CUDAAPI* fn_ev_record)(void*, void*);
typedef CUresult (CUDAAPI* fn_ev_sync)(void*);
static fn_ev_create g_evc; static fn_ev_record g_evr; static fn_ev_sync g_evs;
enum { kPoolMin = 256, kPoolMaxBlock = 32u << 20, kLive = 2048, kFree = 512 };
typedef struct { u32 ptr, size; void* ctx; void* ev; } PoolEnt;   // ev: recorded at free, waited on before reuse
typedef struct { PoolEnt live[kLive]; PoolEnt fr[kFree]; int nlive, nfree; u32 free_bytes, cap_bytes; u32 hits, misses; } Pool;
static Pool g_hpool = { .cap_bytes = 128u << 20 }, g_dpool = { .cap_bytes = 256u << 20 };
static int g_pool_state;   // 0 = not checked, 1 = on, -1 = off
static fn_cuCtxGetCurrent g_ctxcur;
static int pool_on(void) {
  if (!g_pool_state) {
    char path[700]; scpy(scpy(path, g_dir), "alloc_pool_off");
    g_pool_state = GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES ? -1 : 1;
    g_ctxcur = (fn_cuCtxGetCurrent)GetProcAddress(g_real, "cuCtxGetCurrent");
    g_evc = (fn_ev_create)GetProcAddress(g_real, "cuEventCreate");
    g_evr = (fn_ev_record)GetProcAddress(g_real, "cuEventRecord");
    g_evs = (fn_ev_sync)GetProcAddress(g_real, "cuEventSynchronize");
    if (!g_ctxcur || !g_evc || !g_evr || !g_evs) g_pool_state = -1;
    plog("allocation pools: %s", g_pool_state > 0 ? "on" : "off");
  }
  return g_pool_state > 0;
}
static void* cur_ctx(void) { void* c = 0; if (g_ctxcur) g_ctxcur(&c); return c; }
// take a free block of this size/context (0 = none)
static u32 pool_take(Pool* p, u32 size, void* ctx, void** ev) {
  for (int i = p->nfree - 1; i >= 0; i--)
    if (p->fr[i].size == size && p->fr[i].ctx == ctx) {
      u32 ptr = p->fr[i].ptr; *ev = p->fr[i].ev; p->free_bytes -= size;
      p->fr[i] = p->fr[--p->nfree];
      return ptr;
    }
  return 0;
}
static void pool_live_add(Pool* p, u32 ptr, u32 size, void* ctx, void* ev) {
  if (p->nlive < kLive) { PoolEnt* e = &p->live[p->nlive++]; e->ptr = ptr; e->size = size; e->ctx = ctx; e->ev = ev; }
}
// 1 = kept in the pool (caller must not free it), 0 = not ours / no room
static int pool_give(Pool* p, u32 ptr) {
  for (int i = p->nlive - 1; i >= 0; i--)
    if (p->live[i].ptr == ptr) {
      PoolEnt e = p->live[i]; p->live[i] = p->live[--p->nlive];
      if (p->nfree >= kFree || p->free_bytes + e.size > p->cap_bytes || cur_ctx() != e.ctx) return 0;
      // the real free would wait for the GPU work using the block: mark the point instead, waited for on reuse
      if (!e.ev && g_evc(&e.ev, 2 /*DISABLE_TIMING*/)) e.ev = 0;
      if (!e.ev || g_evr(e.ev, 0)) return 0;
      p->fr[p->nfree++] = e; p->free_bytes += e.size; return 1;
    }
  return 0;
}
static void pool_drop_ctx(Pool* p, void* ctx) {
  for (int i = p->nfree - 1; i >= 0; i--) if (p->fr[i].ctx == ctx) { p->free_bytes -= p->fr[i].size; p->fr[i] = p->fr[--p->nfree]; }
  for (int i = p->nlive - 1; i >= 0; i--) if (p->live[i].ctx == ctx) p->live[i] = p->live[--p->nlive];
}
CUresult CUDAAPI hk_cuMemAllocHost_v2(void** pp, u32 size) {
  if (pp && size >= kPoolMin && size <= kPoolMaxBlock && pool_on()) {
    void* ctx = cur_ctx();
    void* ev = 0;
    EnterCriticalSection(g_cs); u32 ptr = pool_take(&g_hpool, size, ctx, &ev); if (ptr) { pool_live_add(&g_hpool, ptr, size, ctx, ev); g_hpool.hits++; } LeaveCriticalSection(g_cs);
    if (ptr) { if (ev) g_evs(ev); *pp = (void*)ptr; return 0; }
    CUresult r = REAL(cuMemAllocHost_v2)(pp, size);
    note_call("cuMemAllocHost_v2", r, __builtin_return_address(0), (u32)pp, size, 0, 0);
    if (r == 0) { EnterCriticalSection(g_cs); pool_live_add(&g_hpool, (u32)*pp, size, ctx, 0); g_hpool.misses++; LeaveCriticalSection(g_cs); }
    return r;
  }
  CUresult r = REAL(cuMemAllocHost_v2)(pp, size);
  note_call("cuMemAllocHost_v2", r, __builtin_return_address(0), (u32)pp, size, 0, 0);
  return r;
}
CUresult CUDAAPI hk_cuMemFreeHost(void* p) {
  if (p && g_pool_state > 0) {
    EnterCriticalSection(g_cs); int kept = pool_give(&g_hpool, (u32)p); LeaveCriticalSection(g_cs);
    if (kept) return 0;
  }
  CUresult r = REAL(cuMemFreeHost)(p);
  note_call("cuMemFreeHost", r, __builtin_return_address(0), (u32)p, 0, 0, 0);
  return r;
}
CUresult CUDAAPI hk_cuMemAlloc_v2(u32* dp, u32 size) {
  if (dp && size >= kPoolMin && size <= kPoolMaxBlock && pool_on()) {
    void* ctx = cur_ctx();
    void* ev = 0;
    EnterCriticalSection(g_cs); u32 ptr = pool_take(&g_dpool, size, ctx, &ev); if (ptr) { pool_live_add(&g_dpool, ptr, size, ctx, ev); g_dpool.hits++; } LeaveCriticalSection(g_cs);
    if (ptr) { if (ev) g_evs(ev); *dp = ptr; return 0; }
    CUresult r = REAL(cuMemAlloc_v2)(dp, size);
    note_call("cuMemAlloc_v2", r, __builtin_return_address(0), (u32)dp, size, 0, 0);
    if (r == 0) { EnterCriticalSection(g_cs); pool_live_add(&g_dpool, *dp, size, ctx, 0); g_dpool.misses++; LeaveCriticalSection(g_cs); }
    return r;
  }
  CUresult r = REAL(cuMemAlloc_v2)(dp, size);
  note_call("cuMemAlloc_v2", r, __builtin_return_address(0), (u32)dp, size, 0, 0);
  return r;
}
CUresult CUDAAPI hk_cuMemFree_v2(u32 d) {
  if (d && g_pool_state > 0) {
    EnterCriticalSection(g_cs); int kept = pool_give(&g_dpool, d); LeaveCriticalSection(g_cs);
    if (kept) return 0;
  }
  return REAL(cuMemFree_v2)(d);
}
// ---- interop registration cache ----
// Every frame (6x) the game's GPU-effect code registers a texture with CUDA, then tries to register a second resource,
// which the driver always rejects (first INVALID_VALUE, then INVALID_HANDLE), and unregisters the first one again.
// Measured ~350 ms per second inside these calls. Kept here: a successful registration survives the game's
// Unregister and is handed back on the next Register of the same resource with the same flags; a rejected
// (resource, flags) pair returns its error without asking the driver again (retried every 4096th time). Cached
// resources hold one D3D reference, so their address cannot be reused by another object meanwhile.
// Disable: create an empty file "reg_cache_off" next to the DLL.
typedef CUresult (CUDAAPI* fn_cuGraphicsD3D11RegisterResource)(void**, void*, u32);
typedef CUresult (CUDAAPI* fn_cuGraphicsUnregisterResource)(void*);
enum { kRegMax = 64 };
typedef struct { void* res; u32 flags; void* ctx; void* handle; CUresult err; int in_use; u32 tries; } RegEnt;
static RegEnt g_reg[kRegMax];
static int g_nreg, g_reg_state;
static volatile u32 g_reg_hits, g_reg_fail_hits;
typedef u32 (WINAPI* fn_iref)(void*);
static void res_addref(void* r) { ((fn_iref)(*(void***)r)[1])(r); }
static void res_release(void* r) { ((fn_iref)(*(void***)r)[2])(r); }
static void* cur_ctx_any(void) {
  static fn_cuCtxGetCurrent f;
  if (!f) f = (fn_cuCtxGetCurrent)GetProcAddress(g_real, "cuCtxGetCurrent");
  void* c = 0; if (f) f(&c); return c;
}
static void reg_describe(void* res, CUresult err) {
  u32 type = 0; ((void (WINAPI*)(void*, u32*))(*(void***)res)[7])(res, &type);   // ID3D11Resource::GetType
  u32 d[11] = {0}; ((void (WINAPI*)(void*, u32*))(*(void***)res)[10])(res, d);   // GetDesc (buffer or texture)
  plog("register rejected (%d): resource %x type %u desc %u %u %u %u %u %u %u %u %u %u %u", err, (u32)res, type,
       d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7], d[8], d[9], d[10]);
}
CUresult CUDAAPI hk_cuGraphicsD3D11RegisterResource(void** out, void* res, u32 flags) {
  u32 q0 = qpc32();
  if (!g_reg_state) {
    char path[700]; scpy(scpy(path, g_dir), "reg_cache_off");
    g_reg_state = GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES ? -1 : 1;
    plog("interop registration cache: %s", g_reg_state > 0 ? "on" : "off");
  }
  if (g_reg_state > 0 && out && res) {
    void* ctx = cur_ctx_any();
    EnterCriticalSection(g_cs);
    for (int i = 0; i < g_nreg; i++) {
      RegEnt* e = &g_reg[i];
      if (e->res != res || e->flags != flags || e->ctx != ctx) continue;
      if (e->err) {
        if ((++e->tries & 4095) != 0) { CUresult r = e->err; g_reg_fail_hits++; LeaveCriticalSection(g_cs); return r; }
        break;   // retry this time for real
      }
      if (!e->in_use) { e->in_use = 1; *out = e->handle; g_reg_hits++; LeaveCriticalSection(g_cs); return 0; }
      break;
    }
    LeaveCriticalSection(g_cs);
  }
  CUresult r = REAL(cuGraphicsD3D11RegisterResource)(out, res, flags);
  note_call_t("cuGraphicsD3D11RegisterResource", r, __builtin_return_address(0), (u32)out, (u32)res, flags, 0, qpc32() - q0);
  if (g_reg_state > 0 && out && res) {
    void* ctx = cur_ctx_any();
    EnterCriticalSection(g_cs);
    int i = 0;
    for (; i < g_nreg; i++) if (g_reg[i].res == res && g_reg[i].flags == flags && g_reg[i].ctx == ctx) break;
    int found = i < g_nreg;
    if (found) {   // a retried failure (or the same resource registered twice)
      if (r) g_reg[i].err = r;
      else { g_reg[i].err = 0; g_reg[i].handle = *out; g_reg[i].in_use = 1; }
    } else {
      if (g_nreg == kRegMax)   // full: drop an entry the game is not using (same context only, so the real call is valid)
        for (int k = 0; k < g_nreg; k++)
          if ((g_reg[k].err || !g_reg[k].in_use) && g_reg[k].ctx == ctx) {
            if (!g_reg[k].err) REAL(cuGraphicsUnregisterResource)(g_reg[k].handle);
            res_release(g_reg[k].res); g_reg[k] = g_reg[--g_nreg]; break;
          }
    }
    if (!found && g_nreg < kRegMax) {
      RegEnt* e = &g_reg[g_nreg++]; e->res = res; e->flags = flags; e->ctx = ctx; e->err = r; e->tries = 0;
      e->handle = r ? 0 : *out; e->in_use = r ? 0 : 1;
      res_addref(res);
      if (r) { LeaveCriticalSection(g_cs); reg_describe(res, r); return r; }
    }
    LeaveCriticalSection(g_cs);
  }
  return r;
}
CUresult CUDAAPI hk_cuGraphicsUnregisterResource(void* h) {
  u32 q0 = qpc32();
  if (h && g_reg_state > 0) {
    EnterCriticalSection(g_cs);
    for (int i = 0; i < g_nreg; i++)
      if (!g_reg[i].err && g_reg[i].handle == h && g_reg[i].in_use) { g_reg[i].in_use = 0; LeaveCriticalSection(g_cs); return 0; }
    LeaveCriticalSection(g_cs);
  }
  CUresult r = REAL(cuGraphicsUnregisterResource)(h);
  note_call_t("cuGraphicsUnregisterResource", r, __builtin_return_address(0), (u32)h, 0, 0, 0, qpc32() - q0);
  return r;
}
static void reg_ctx_gone(void* ctx) {
  // the context's registrations go with it; drop our D3D references
  EnterCriticalSection(g_cs);
  for (int i = g_nreg - 1; i >= 0; i--)
    if (g_reg[i].ctx == ctx) { res_release(g_reg[i].res); g_reg[i] = g_reg[--g_nreg]; }
  LeaveCriticalSection(g_cs);
}

static void pool_ctx_gone(void* ctx) {
  // destroying the context frees all its memory: just forget the pooled and tracked blocks
  EnterCriticalSection(g_cs); pool_drop_ctx(&g_hpool, ctx); pool_drop_ctx(&g_dpool, ctx); LeaveCriticalSection(g_cs);
}
CUresult CUDAAPI hk_cuCtxDestroy_v2(void* ctx) { ts_ctx_gone(ctx); if (g_reg_state > 0) reg_ctx_gone(ctx); if (g_pool_state > 0) pool_ctx_gone(ctx); return REAL(cuCtxDestroy_v2)(ctx); }
CUresult CUDAAPI hk_cuCtxDestroy(void* ctx) { ts_ctx_gone(ctx); if (g_reg_state > 0) reg_ctx_gone(ctx); if (g_pool_state > 0) pool_ctx_gone(ctx); return REAL(cuCtxDestroy)(ctx); }

static char* put_rate(char* o, const char* name, u32 delta, u32 dt) {
  if (!delta) return o;
  *o++ = ' '; o = scpy(o, name); *o++ = '=';
  return fmt_u(o, delta < 4000000u ? delta * 1000 / dt : delta / (dt / 1000), 10, 0);
}
static void rate_tick(void) {
  static volatile long busy;
  if (!g_diag) return;   // rates, GPU samples, kernel lists and the launch-sequence capture: diagnostic mode only
  u32 now = GetTickCount();
  if (!g_rate_t0) { g_rate_t0 = now; return; }
  if (now - g_rate_t0 < 5000 || __sync_lock_test_and_set(&busy, 1)) return;
  u32 dt = now - g_rate_t0; g_rate_t0 = now;
  char line[1400], *o = scpy(line, "rates/s:");
  for (int i = 0; i < MAX_TRACKED && g_tr_name[i]; i++) {
    u32 t = g_tr_ok[i] + g_tr_fail[i];
    if (o < line + 1200) o = put_rate(o, g_tr_name[i], t - g_tr_prev[i], dt);
    g_tr_prev[i] = t;
  }
  { // milliseconds per second spent inside the calls (only >= 1)
    char* m = scpy(o, " | in-call ms/s:"); int any = 0;
    for (int i = 0; i < MAX_TRACKED && g_tr_name[i]; i++) {
      u32 d = g_tr_time[i] - g_tr_ptime[i]; g_tr_ptime[i] = g_tr_time[i];
      u32 ms10 = d / (dt);   // QPC 10 MHz: ticks / ms_window = (0.1 us per ms) -> ms/s * 10
      if (ms10 >= 10 && m < line + 1300) { *m++ = ' '; m = scpy(m, g_tr_name[i]); *m++ = '='; m = fmt_u(m, ms10 / 10, 10, 0); any = 1; }
    }
    { static u32 pm; u32 d = g_map_time - pm; pm = g_map_time; u32 ms10 = d / dt;
      if (ms10 >= 10) { m = scpy(m, " Map="); m = fmt_u(m, ms10 / 10, 10, 0); any = 1; } }
    if (any) o = m;
  }
  u32 v;
  v = g_launches; o = put_rate(o, "launches", v - g_prev_launch, dt); g_prev_launch = v;
  v = g_d3d_buf; o = put_rate(o, "CreateBuffer", v - g_prev_buf, dt); g_prev_buf = v;
  v = g_d3d_buf_kb; o = put_rate(o, "CreateBuffer_KB", v - g_prev_bufkb, dt); g_prev_bufkb = v;
  v = g_d3d_tex; o = put_rate(o, "CreateTexture2D", v - g_prev_tex, dt); g_prev_tex = v;
  v = g_d3d_srv; o = put_rate(o, "CreateSRV", v - g_prev_srv, dt); g_prev_srv = v;
  v = g_d3d_map; o = put_rate(o, "Map", v - g_prev_map, dt); g_prev_map = v;
  v = g_d3d_mapdisc; o = put_rate(o, "Map_discard", v - g_prev_mapd, dt); g_prev_mapd = v;
  { static u32 pa, pb; v = g_reg_hits; o = put_rate(o, "reg_cache_hits", v - pa, dt); pa = v; v = g_reg_fail_hits; o = put_rate(o, "reg_fail_cached", v - pb, dt); pb = v; }
  { static u32 pr; v = g_ts_redirected; o = put_rate(o, "turb_redirected", v - pr, dt); pr = v; }
  { static u32 pt; v = g_tex_hits; o = put_rate(o, "tex_cache_hits", v - pt, dt); pt = v; }
  { static u32 ph, pd; v = g_hpool.hits; o = put_rate(o, "pool_host_hits", v - ph, dt); ph = v; v = g_dpool.hits; o = put_rate(o, "pool_dev_hits", v - pd, dt); pd = v; }
  *o = 0;
  plog("%s", line);
  if (g_gs_n || g_launch_cpu_n) {
    char gl[200], *g = scpy(gl, "gpu samples: n="); g = fmt_u(g, g_gs_n, 10, 0);
    if (g_gs_n) { g = scpy(g, " kernel_us="); g = fmt_u(g, g_gs_k_us / g_gs_n, 10, 0); g = scpy(g, " gap_us="); g = fmt_u(g, g_gs_gap_us / g_gs_n, 10, 0);
      g = scpy(g, " gap_max_us="); g = fmt_u(g, g_gs_gap_max, 10, 0); }
    if (g_launch_cpu_n) { g = scpy(g, " launch_cpu_us="); g = fmt_u(g, g_launch_cpu_qpc / g_launch_cpu_n / 10, 10, 0); }
    *g = 0; plog("%s", gl);
    g_gs_n = g_gs_k_us = g_gs_gap_us = g_gs_gap_max = 0; g_launch_cpu_qpc = g_launch_cpu_n = 0;
  }
  { static int done;
    u32 ld = g_launches - g_prev_launch_seq; g_prev_launch_seq = g_launches;
    u32 relax = 0;   // only once the turbulence solver runs hard (not during loading)
    for (int i = 0; i < kFn; i++) if (g_fn[i].f && g_fn[i].name[0] == 'M' && !strcmp_s(g_fn[i].name, "MultigridPressure3DDeviceF_relax")) relax += g_fn[i].n - g_fn[i].pn;   // the module may be loaded more than once
    if (!done && g_seq_n < 0 && ld / (dt / 1000 + 1) > 8000 && relax > 5000) g_seq_n = 0;
    else if (!done && g_seq_n >= kSeq) {
      done = 1; u32 t0 = g_seq[0].t;
      for (int i = 0; i < kSeq; i++) {
        const char* nm = "?"; FnEnt* e = fn_slot(g_seq[i].f); if (e && e->name[0]) nm = e->name;
        if (g_seq[i].f == (void*)6) { plog("seq %u %u  HtoDAsync dst=%x n=%u stream=%x", (g_seq[i].t - t0) / 10, g_seq[i].tid, g_seq[i].a, g_seq[i].w, g_seq[i].b); continue; }
        if ((u32)g_seq[i].f >= 3 && (u32)g_seq[i].f <= 5) {
          FnEnt* pe = fn_slot((void*)g_seq[i].a); const char* pn = pe && pe->name[0] ? pe->name : "?";
          plog("seq %u %u  param%c %s +%u = %x", (g_seq[i].t - t0) / 10, g_seq[i].tid, "ifv"[(u32)g_seq[i].f - 3], pn, g_seq[i].w, g_seq[i].b);
          continue;
        }
        if (g_seq[i].f == (void*)1) nm = "<eventSync begin>";
        if (g_seq[i].f == (void*)2) nm = "<eventSync end, waited us:>";
        plog("seq %u %u %s %u %u s=%x", (g_seq[i].t - t0) / 10, g_seq[i].tid, nm, g_seq[i].w, g_seq[i].h, g_seq[i].b);
      }
    }
  }
  { char kl[900]; char* k = fn_top(kl, kl + sizeof(kl)); *k = 0; if (k - kl > 16) plog("%s", kl + 3); }   // name=launches/s / avg blocks
  __sync_lock_release(&busy);
}

// D3D11 vtable counters (ID3D11Device: 3 CreateBuffer, 5 CreateTexture2D, 7 CreateShaderResourceView,
// 40 GetImmediateContext; ID3D11DeviceContext: 14 Map). The game's calls are passed through unchanged.
typedef long (WINAPI* fn_d3d4)(void*, void*, void*, void*);
typedef long (WINAPI* fn_map)(void*, void*, u32, u32, u32, void*);
typedef void (WINAPI* fn_getctx)(void*, void**);
typedef u32 (WINAPI* fn_release)(void*);
static fn_d3d4 r_cbuf, r_ctex, r_csrv; static fn_map r_map;
static long WINAPI w_cbuf(void* s, void* desc, void* init, void* out) { g_d3d_buf++; if (desc) g_d3d_buf_kb += *(u32*)desc >> 10; rate_tick(); return r_cbuf(s, desc, init, out); }
static void hook_slot(void** vt, int i, void* w, void** real);
// ---- texture cache ----
// The game's GPU-effect code also creates and releases ~6 textures per frame (CreateTexture2D ~370/s, each a kernel
// allocation). Textures created without initial data are tracked (we hold one extra reference); when the game's last
// reference goes (refcount back to our 1), the texture is parked, and a later CreateTexture2D with a byte-identical
// D3D11_TEXTURE2D_DESC and no initial data gets it back instead of a new allocation (contents of a fresh texture are
// undefined anyway). Parked/tracked textures are also re-checked on each create (references the runtime dropped later).
// Disable: create an empty file "tex_cache_off" next to the DLL.
typedef struct { void* tex; u32 desc[11]; } TexEnt;
enum { kTexLive = 96, kTexFree = 48 };
static TexEnt g_tlive[kTexLive], g_tfree[kTexFree];
static int g_ntlive, g_ntfree, g_tex_state;
typedef u32 (WINAPI* fn_ref)(void*);
static fn_ref r_trel, r_taddref;
static int desc_eq(const u32* a, const u32* b) { for (int i = 0; i < 11; i++) if (a[i] != b[i]) return 0; return 1; }
// caller holds g_cs: live entry i whose only reference is ours -> park it (or destroy it when the park is full)
static void tex_park(int i) {
  TexEnt e = g_tlive[i]; g_tlive[i] = g_tlive[--g_ntlive];
  if (g_ntfree < kTexFree) g_tfree[g_ntfree++] = e; else r_trel(e.tex);
}
static u32 WINAPI w_trel(void* p) {
  u32 r = r_trel(p);
  if (r == 1) {
    EnterCriticalSection(g_cs);
    for (int i = g_ntlive - 1; i >= 0; i--) if (g_tlive[i].tex == p) { tex_park(i); break; }
    LeaveCriticalSection(g_cs);
  }
  return r;
}
static long WINAPI w_ctex(void* s, void* desc, void* init, void* out) {
  g_d3d_tex++; rate_tick();
  if (!g_tex_state) {
    char path[700]; scpy(scpy(path, g_dir), "tex_cache_off");
    g_tex_state = GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES ? -1 : 1;
    plog("texture cache: %s", g_tex_state > 0 ? "on" : "off");
  }
  // only single-mip textures: the mipmapped ones are streamed level textures (BC formats, kept for long)
  int cacheable = g_tex_state > 0 && desc && !init && out && ((const u32*)desc)[2] == 1;
  if (cacheable && r_trel) {
    EnterCriticalSection(g_cs);
    for (int i = g_ntlive - 1; i >= 0; i--) {   // references the runtime let go since the last check
      r_taddref(g_tlive[i].tex);
      if (r_trel(g_tlive[i].tex) == 1) tex_park(i);
    }
    for (int i = g_ntfree - 1; i >= 0; i--)
      if (desc_eq(g_tfree[i].desc, (const u32*)desc)) {
        TexEnt e = g_tfree[i]; g_tfree[i] = g_tfree[--g_ntfree];
        if (g_ntlive < kTexLive) g_tlive[g_ntlive++] = e;
        r_taddref(e.tex);   // the game's reference (ours stays)
        LeaveCriticalSection(g_cs);
        *(void**)out = e.tex; g_tex_hits++;
        return 0;
      }
    LeaveCriticalSection(g_cs);
  }
  { // diagnostics: the first 120 creates that the cache could not serve, and why
    static volatile long nlog;
    if (g_tex_state > 0 && desc && ((const u32*)desc)[2] == 1 && nlog < 120) {
      nlog++;
      const u32* d = (const u32*)desc; char owner[128]; module_of(__builtin_return_address(0), owner, sizeof(owner));
      plog("tex miss: %ux%u mips=%u arr=%u fmt=%u ms=%u usage=%u bind=%x cpu=%x misc=%x init=%s from %s+%x; live=%d parked=%d",
           d[0], d[1], d[2], d[3], d[4], d[5], d[7], d[8], d[9], d[10], init ? "yes" : "no", owner,
           (u32)__builtin_return_address(0) - (u32)mod_base(__builtin_return_address(0)), g_ntlive, g_ntfree);
    }
  }
  long hr = r_ctex(s, desc, init, out);
  if (hr == 0 && cacheable && *(void**)out) {
    void* t = *(void**)out;
    if (!r_trel) {   // hook the texture class's Release once (all textures share the vtable)
      void** tv = *(void***)t;
      r_taddref = (fn_ref)tv[1];
      hook_slot(tv, 2, (void*)w_trel, (void**)&r_trel);
    }
    EnterCriticalSection(g_cs);
    if (g_ntlive < kTexLive) {
      TexEnt* e = &g_tlive[g_ntlive++]; e->tex = t;
      for (int i = 0; i < 11; i++) e->desc[i] = ((const u32*)desc)[i];
      r_taddref(t);   // our reference
    }
    LeaveCriticalSection(g_cs);
  }
  return hr;
}
static long WINAPI w_csrv(void* s, void* res, void* desc, void* out) { g_d3d_srv++; rate_tick(); return r_csrv(s, res, desc, out); }
static long WINAPI w_map(void* s, void* res, u32 sub, u32 type, u32 flags, void* m) {
  g_d3d_map++; if (type == 4 /*WRITE_DISCARD*/) g_d3d_mapdisc++; rate_tick();
  u32 q0 = qpc32(); long hr = r_map(s, res, sub, type, flags, m); g_map_time += qpc32() - q0;
  return hr;
}
__declspec(dllimport) BOOL WINAPI VirtualProtect(void*, u32, u32, u32*);
static void hook_slot(void** vt, int i, void* w, void** real) {
  if (*real) return;
  u32 old; VirtualProtect(&vt[i], 4, 0x04, &old); *real = vt[i]; vt[i] = w; VirtualProtect(&vt[i], 4, old, &old);
}
static void d3d_watch(void* device) {
  static int done; if (done) return; done = 1;
  diag_start();
  char path[700]; scpy(scpy(path, g_dir), "d3d_rates_off");
  if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) return;
  void** vt = *(void***)device;
  hook_slot(vt, 3, (void*)w_cbuf, (void**)&r_cbuf);
  hook_slot(vt, 5, (void*)w_ctex, (void**)&r_ctex);
  hook_slot(vt, 7, (void*)w_csrv, (void**)&r_csrv);
  void* ctx = 0; ((fn_getctx)vt[40])(device, &ctx);
  if (ctx) { hook_slot(*(void***)ctx, 14, (void*)w_map, (void**)&r_map); ((fn_release)(*(void***)ctx)[2])(ctx); }
  if (g_diag) diag_hook_present(device);
  plog("d3d11 counters installed on device %x (context %x)", (u32)device, (u32)ctx);
}

#include "rhi_cache.c"
#include "diag.c"

BOOL WINAPI DllMain(HMODULE self, u32 reason, void* reserved) {
  (void)reserved;
  if (reason != 1) return 1;
  InitializeCriticalSection(g_cs);
  u32 n = GetModuleFileNameA(self, g_dir, sizeof(g_dir) - 1);
  while (n && g_dir[n - 1] != '\\') n--;
  g_dir[n] = 0;
  char path[700];
  diag_init(path);
  g_log = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, 0, CREATE_ALWAYS, 0, 0);
  scpy(scpy(path, g_dir), "cuda_fake_cc"); g_fake_cc = GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
  scpy(scpy(path, g_dir), "cuda_sm_count");
  if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) {
    u32 size = 0; char* t = read_file(path, &size); int n2 = 0;
    if (t) { for (u32 i = 0; i < size && i < 8 && t[i] >= '0' && t[i] <= '9'; i++) n2 = n2 * 10 + (t[i] - '0'); VirtualFree(t, 0, 0x8000); }
    if (n2 >= 1 && n2 <= 255) g_max_sm = n2;
  }
  g_real = LoadLibraryA("C:\\Windows\\SysWOW64\\nvcuda.dll");
  if (!g_real) { plog("FATAL: cannot load real nvcuda.dll"); return 0; }
  u32 missing = 0;
  for (u32 i = 0; i < kNumExports; i++) {
    g_real_fns[i] = GetProcAddress(g_real, k_exports[i]);
    if (!g_real_fns[i]) missing++;
  }
  plog("nvcuda proxy " PROXY_VERSION " loaded, %u exports forwarded (%u missing), fake_cc=%d, diagnostics=%d, dir=%s", kNumExports, missing, g_fake_cc, g_diag, g_dir);
  AddVectoredExceptionHandler(1, on_exception);
  rhi_cache_install();
  return 1;
}
