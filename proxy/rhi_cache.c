// Render-thread speed-up for TheBureau.exe (0.1.0.15143), installed in memory by the nvcuda proxy's DllMain.
//
// The D3D11 RHI caches its state objects (sampler, rasterizer?, depth-stencil, blend) in UE3 TSets keyed by the full
// D3D11_*_DESC. Their hash is a single small enum field of the desc (blend: RenderTarget[0].SrcBlend, depth-stencil:
// DepthWriteMask, sampler: Filter), so nearly all entries share a few buckets and every lookup walks a long chain doing
// 52..272-byte compares. Measured on the render thread: ~13 % of all samples (~23 % of its busy time) in these lookups.
//
// Fix: a front cache in front of each TSet::FindId: FNV-1a of the whole key -> 4096-slot direct-mapped table of
// {hash, element id}; a hit is verified with a full key compare against the set's element (same compare the game does),
// so a stale or colliding slot can only cause a miss. Misses go to the original function and fill the slot. The game's
// sets never remove entries, element ids are stable; the element array may move (read fresh every call).
// Original bytes are verified before patching; a missing match (other exe build) leaves the game untouched.
// Disable: create an empty file "rhi_cache_off" next to the DLL.

__declspec(dllimport) BOOL WINAPI VirtualProtect(void*, u32, u32, u32*);
__declspec(dllimport) HMODULE WINAPI GetModuleHandleA(const char*);
__declspec(dllimport) HANDLE WINAPI CreateToolhelp32Snapshot(u32, u32);
__declspec(dllimport) BOOL WINAPI Thread32First(HANDLE, void*);
__declspec(dllimport) BOOL WINAPI Thread32Next(HANDLE, void*);
__declspec(dllimport) HANDLE WINAPI OpenThread(u32, BOOL, u32);
__declspec(dllimport) u32 WINAPI SuspendThread(HANDLE);
__declspec(dllimport) u32 WINAPI ResumeThread(HANDLE);
__declspec(dllimport) BOOL WINAPI GetThreadContext(HANDLE, void*);
__declspec(dllimport) u32 WINAPI GetCurrentProcessId(void);
__declspec(dllimport) void WINAPI Sleep(u32);
__declspec(dllimport) BOOL WINAPI FlushInstructionCache(HANDLE, const void*, u32);
__declspec(dllimport) HANDLE WINAPI GetCurrentProcess(void);

typedef unsigned char u8;
typedef int* (__thiscall* FindFn)(void* set, int* out, const u32* key);

enum { kSlots = 4096, kCheck = 0x40 };
typedef struct {
  const char* name;
  u32 va;            // function VA at the preferred image base 0x400000
  u32 prolen;        // bytes moved to the trampoline (whole instructions, >= 5, position independent)
  u32 keysz, stride; // key bytes (compared), element stride in the TSet's sparse array
  const u8* orig;    // first kCheck bytes of the function
  FindFn tramp;
  u32 calls, hits;
  u32 tab[kSlots * 2];
} RhiSet;

static const u8 k_orig_sampler[kCheck] = {
  0x83,0xec,0x34,0x53,0x55,0x8b,0xe9,0x8b,0x55,0x38,0x56,0x57,0x85,0xd2,0x74,0x51,0x8b,0x74,0x24,0x4c,0x33,0xdb,
  0xb9,0x0d,0x00,0x00,0x00,0x8d,0x7c,0x24,0x10,0xf3,0xa5,0x8b,0x4d,0x34,0x8d,0x45,0x30,0x85,0xc9,0x0f,0x94,0xc3,
  0x4a,0x23,0x54,0x24,0x10,0xf7,0xdb,0x23,0xd8,0x0b,0xd9,0x8b,0x34,0x93,0x83,0xfe,0xff,0x74,0x22,0x8b };
static const u8 k_orig_104[kCheck] = {
  0x83,0xec,0x68,0x53,0x55,0x8b,0xe9,0x8b,0x55,0x38,0x56,0x57,0x85,0xd2,0x74,0x5b,0x8b,0xb4,0x24,0x80,0x00,0x00,
  0x00,0x33,0xdb,0xb9,0x1a,0x00,0x00,0x00,0x8d,0x7c,0x24,0x10,0xf3,0xa5,0x8b,0x4d,0x34,0x8d,0x45,0x30,0x85,0xc9,
  0x0f,0x94,0xc3,0x4a,0x23,0x54,0x24,0x5c,0xf7,0xdb,0x23,0xd8,0x0b,0xd9,0x8b,0x34,0x93,0x83,0xfe,0xff };
static const u8 k_orig_depth[kCheck] = {
  0x83,0xec,0x34,0x53,0x55,0x8b,0xe9,0x8b,0x55,0x38,0x56,0x57,0x85,0xd2,0x74,0x51,0x8b,0x74,0x24,0x4c,0x33,0xdb,
  0xb9,0x0d,0x00,0x00,0x00,0x8d,0x7c,0x24,0x10,0xf3,0xa5,0x8b,0x4d,0x34,0x8d,0x45,0x30,0x85,0xc9,0x0f,0x94,0xc3,
  0x4a,0x23,0x54,0x24,0x14,0xf7,0xdb,0x23,0xd8,0x0b,0xd9,0x8b,0x34,0x93,0x83,0xfe,0xff,0x74,0x22,0x8b };
static const u8 k_orig_blend[kCheck] = {
  0x55,0x8b,0xec,0x83,0xe4,0xf8,0x81,0xec,0x14,0x01,0x00,0x00,0x53,0x8b,0xd1,0x8b,0x42,0x38,0x56,0x57,0x85,0xc0,
  0x74,0x5c,0x8b,0x75,0x0c,0x8d,0x42,0x30,0x33,0xdb,0xb9,0x44,0x00,0x00,0x00,0x8d,0x7c,0x24,0x10,0xf3,0xa5,0x8b,
  0x48,0x04,0x85,0xc9,0x0f,0x94,0xc3,0xf7,0xdb,0x23,0xd8,0x8b,0x42,0x38,0x48,0x23,0x44,0x24,0x1c,0x0b };

static RhiSet g_rhi[4] = {
  { "sampler", 0x15e6fc0, 5, 0x34, 0x40, k_orig_sampler },
  { "state104", 0x15e7050, 5, 0x68, 0x74, k_orig_104 },
  { "depthstencil", 0x15e70e0, 5, 0x34, 0x40, k_orig_depth },
  { "blend", 0x15e7170, 6, 0x110, 0x11c, k_orig_blend },
};

static int* rhi_find(RhiSet* s, void* set, int* out, const u32* key) {
  u32 n = s->keysz >> 2, h = 2166136261u;
  for (u32 i = 0; i < n; i++) h = (h ^ key[i]) * 16777619u;
  u32* e = &s->tab[((h ^ (h >> 15)) & (kSlots - 1)) * 2];
  if (++s->calls == 0x1000000) {   // every ~16M lookups: hit rate to the log
    plog("rhi cache %s: %u%% hits", s->name, (u32)((u64)s->hits * 100 / s->calls));
    s->calls = s->hits = 0;
  }
  if (e[0] == h) {
    u32 id = e[1];
    if (id < ((u32*)set)[1]) {   // TSparseArray: +0 data, +4 count
      const u32* el = (const u32*)(*(u8**)set + id * s->stride);
      u32 i = 0;
      while (i < n && el[i] == key[i]) i++;
      if (i == n) { s->hits++; *out = (int)id; return out; }
    }
  }
  s->tramp(set, out, key);
  if (*out != -1) { e[1] = (u32)*out; e[0] = h; }
  return out;
}

// thiscall(set, out, key) with "ret 8" == fastcall(ecx, edx, out, key) with callee cleanup.
static int* __fastcall rhi_hk0(void* set, void* edx, int* out, const u32* key) { (void)edx; return rhi_find(&g_rhi[0], set, out, key); }
static int* __fastcall rhi_hk1(void* set, void* edx, int* out, const u32* key) { (void)edx; return rhi_find(&g_rhi[1], set, out, key); }
static int* __fastcall rhi_hk2(void* set, void* edx, int* out, const u32* key) { (void)edx; return rhi_find(&g_rhi[2], set, out, key); }
static int* __fastcall rhi_hk3(void* set, void* edx, int* out, const u32* key) { (void)edx; return rhi_find(&g_rhi[3], set, out, key); }
static void* const k_rhi_hooks[4] = { (void*)rhi_hk0, (void*)rhi_hk1, (void*)rhi_hk2, (void*)rhi_hk3 };

// Suspend every other thread of the process; returns how many were suspended (handles in hs).
static u32 rhi_suspend_others(HANDLE* hs, u32 cap) {
  struct { u32 size, usage, tid, pid; int base, delta; u32 flags; } te;
  u32 n = 0, me = GetCurrentThreadId(), pid = GetCurrentProcessId();
  HANDLE snap = CreateToolhelp32Snapshot(4 /*TH32CS_SNAPTHREAD*/, 0);
  if (snap == (HANDLE)-1) return 0;
  te.size = sizeof(te);
  for (BOOL ok = Thread32First(snap, &te); ok && n < cap; ok = Thread32Next(snap, &te)) {
    if (te.pid != pid || te.tid == me) continue;
    HANDLE t = OpenThread(0x0002 | 0x0008 /*SUSPEND_RESUME | GET_CONTEXT*/, 0, te.tid);
    if (!t) continue;
    if (SuspendThread(t) == 0xFFFFFFFF) { CloseHandle(t); continue; }
    hs[n++] = t;
  }
  CloseHandle(snap);
  return n;
}

static void rhi_cache_install(void) {
  char path[700];
  scpy(scpy(path, g_dir), "rhi_cache_off");
  if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) { plog("rhi cache: disabled (rhi_cache_off)"); return; }
  u8* base = (u8*)GetModuleHandleA(0);
  u8* fn[4];
  for (int i = 0; i < 4; i++) {
    fn[i] = base + (g_rhi[i].va - 0x400000);
    if (IsBadReadPtr(fn[i], kCheck)) { plog("rhi cache: %s not readable, not installed", g_rhi[i].name); return; }
    for (int k = 0; k < kCheck; k++)
      if (fn[i][k] != g_rhi[i].orig[k]) { plog("rhi cache: unknown exe build (%s differs at +%u), not installed", g_rhi[i].name, k); return; }
  }
  u8* tr = (u8*)VirtualAlloc(0, 4096, 0x3000 /*COMMIT|RESERVE*/, 0x40 /*EXECUTE_READWRITE*/);
  if (!tr) { plog("rhi cache: VirtualAlloc failed"); return; }
  for (int i = 0; i < 4; i++) {   // trampoline: the moved prologue, then jmp back
    u8* t = tr + i * 32;
    for (u32 k = 0; k < g_rhi[i].prolen; k++) t[k] = fn[i][k];
    t[g_rhi[i].prolen] = 0xE9;
    *(u32*)(t + g_rhi[i].prolen + 1) = (u32)(fn[i] + g_rhi[i].prolen) - (u32)(t + g_rhi[i].prolen + 5);
    g_rhi[i].tramp = (FindFn)t;
  }
  // Patch with all other threads stopped and none of them inside a prologue being replaced.
  static HANDLE hs[1024];
  u32 n = 0;
  for (int tries = 0; ; tries++) {
    n = rhi_suspend_others(hs, 1024);
    int busy = 0;
    static u8 ctx[716];
    for (u32 t = 0; t < n && !busy; t++) {
      *(u32*)ctx = 0x10001;   // CONTEXT_CONTROL
      if (!GetThreadContext(hs[t], ctx)) continue;
      u32 eip = *(u32*)(ctx + 0xB8);
      for (int i = 0; i < 4; i++) if (eip > (u32)fn[i] && eip < (u32)fn[i] + g_rhi[i].prolen) busy = 1;
    }
    if (!busy) break;
    for (u32 t = 0; t < n; t++) { ResumeThread(hs[t]); CloseHandle(hs[t]); }
    if (tries >= 50) { plog("rhi cache: a thread stayed inside a hooked prologue, not installed"); return; }
    Sleep(1);
  }
  for (int i = 0; i < 4; i++) {
    u32 old;
    VirtualProtect(fn[i], 8, 0x40, &old);
    fn[i][0] = 0xE9;
    *(u32*)(fn[i] + 1) = (u32)k_rhi_hooks[i] - (u32)(fn[i] + 5);
    for (u32 k = 5; k < g_rhi[i].prolen; k++) fn[i][k] = 0x90;
    VirtualProtect(fn[i], 8, old, &old);
    FlushInstructionCache(GetCurrentProcess(), fn[i], 8);
  }
  for (u32 t = 0; t < n; t++) { ResumeThread(hs[t]); CloseHandle(hs[t]); }
  plog("rhi cache: installed on 4 state-cache lookups (sampler, state104, depthstencil, blend), %u threads paused", n);
}
