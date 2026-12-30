#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include "../ground-shader-fix/dxil_mesh_pack.h"
#include "../ground-shader-fix/dxil_store_sink.h"
#include "../ground-shader-fix/dxil_wpack.h"

/*
 * D3D12 Enhanced Barriers Translation Shim for Apple D3DMetal 3.0 (CrossOver 26.3)
 *
 * Apple D3DMetal 3.0 already implements ID3D12Device10 (CreateCommittedResource3,
 * CreatePlacedResource2, CreateReservedResource2 + D3D12BarrierLayoutToD3D12ResourceState)
 * and ID3D12GraphicsCommandList7, EXCEPT:
 *   1. CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12) reports EnhancedBarriersSupported = FALSE.
 *   2. ID3D12GraphicsCommandList7::Barrier() is a no-op stub.
 *
 * This shim intercepts D3D12CreateDevice via IAT/GetProcAddress, hooks the real D3DMetal
 * COM vtable slots (preserving native COM pointer identity everywhere), enables
 * EnhancedBarriersSupported, logs all D3D12_FEATURE queries, and translates
 * ID3D12GraphicsCommandList7::Barrier() into ID3D12GraphicsCommandList::ResourceBarrier().
 */

#ifndef D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES
#define D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES 0xffffffffU
#endif

/* Exact verified COM vtable slot indices from mingw-w64 d3d12.h */
#define SLOT_DEV_CREATE_COMMAND_QUEUE  8
#define SLOT_DEV_CREATE_GRAPHICS_PSO   10
#define SLOT_DEV_CREATE_COMPUTE_PSO    11
#define SLOT_DEV_CREATE_COMMAND_LIST   12
#define SLOT_DEV_CHECK_FEATURE_SUPPORT 13
#define SLOT_DEV_GET_REMOVED_REASON    37
#define SLOT_DEV_CREATE_COMMAND_SIGNATURE 41
#define SLOT_DEV2_CREATE_PIPELINE_STATE 47
#define SLOT_DEV4_CREATE_COMMAND_LIST1 51
#define SLOT_Q_EXECUTE_COMMAND_LISTS   10
#define SLOT_Q_SIGNAL                  14
#define SLOT_Q_WAIT                    15
#define SLOT_CMD_CLOSE                 9
#define SLOT_CMD_RESET                 10
#define SLOT_CMD_DRAW_INSTANCED        12
#define SLOT_CMD_DRAW_INDEXED_INSTANCED 13
#define SLOT_CMD_DISPATCH              14
#define SLOT_CMD_SET_PIPELINE_STATE    25
#define SLOT_CMD_RESOURCE_BARRIER      26
#define SLOT_CMD_EXECUTE_INDIRECT      59
#define SLOT_CMD6_DISPATCH_MESH        79
#define SLOT_CMD7_BARRIER              80

static const GUID kIID_ID3D12Device10 = {
    0x517f8718, 0xaa66, 0x49f9, {0xb0, 0x2b, 0xa7, 0xab, 0x89, 0xc0, 0x60, 0x31}
};
static const GUID kIID_ID3D12GraphicsCommandList7 = {
    0xdd171223, 0x8b61, 0x4769, {0x90, 0xe3, 0x16, 0x0c, 0xcd, 0xe4, 0xe2, 0xc1}
};

typedef HRESULT (WINAPI *PFN_D3D12CreateDevice)(
    IUnknown *pAdapter,
    D3D_FEATURE_LEVEL MinimumFeatureLevel,
    REFIID riid,
    void **ppDevice
);

typedef HRESULT (WINAPI *PFN_D3D12EnableExperimentalFeatures)(
    UINT NumFeatures,
    const IID *pIIDs,
    void *pConfigurationStructs,
    UINT *pConfigurationStructSizes
);
static const GUID kD3D12ExperimentalShaderModels = {
    0x76f5573e, 0xf13a, 0x40f5, {0xb2, 0x97, 0x81, 0xce, 0x9e, 0x18, 0x93, 0x3f}
};

typedef FARPROC (WINAPI *PFN_GetProcAddress)(HMODULE hModule, LPCSTR lpProcName);
typedef BOOL (WINAPI *PFN_GetProcessMemoryInfo)(HANDLE Process, PPROCESS_MEMORY_COUNTERS ppsmemCounters, DWORD cb);
typedef BOOL (WINAPI *PFN_UnmapViewOfFile2)(HANDLE Process, PVOID BaseAddress, ULONG UnmapFlags);
typedef SHORT (WINAPI *PFN_GetAsyncKeyState)(int vKey);
typedef struct {
    DWORD dwPacketNumber;
    struct {
        WORD wButtons;
        BYTE bLeftTrigger;
        BYTE bRightTrigger;
        SHORT sThumbLX;
        SHORT sThumbLY;
        SHORT sThumbRX;
        SHORT sThumbRY;
    } Gamepad;
} SHIM_XINPUT_STATE;
typedef DWORD (WINAPI *PFN_XInputGetState)(DWORD dwUserIndex, SHIM_XINPUT_STATE *pState);

/* System V AMD64 ABI signatures for D3DMetal.framework internal encoder functions */
typedef void (__attribute__((sysv_abi)) *PFN_D3DM_EncodeCmd)(void *enc, void *cmd);
typedef void *(__attribute__((sysv_abi)) *PFN_D3DM_GetRenderEncoder)(void *enc, uint8_t b, uint32_t u1, uint32_t u2);

typedef HRESULT (STDMETHODCALLTYPE *PFN_CheckFeatureSupport)(
    ID3D12Device *This,
    D3D12_FEATURE Feature,
    void *pFeatureSupportData,
    UINT FeatureSupportDataSize
);

typedef HRESULT (STDMETHODCALLTYPE *PFN_CreateCommandList)(
    ID3D12Device *This,
    UINT nodeMask,
    D3D12_COMMAND_LIST_TYPE type,
    ID3D12CommandAllocator *pCommandAllocator,
    ID3D12PipelineState *pInitialState,
    REFIID riid,
    void **ppCommandList
);

typedef HRESULT (STDMETHODCALLTYPE *PFN_CreateCommandList1)(
    ID3D12Device4 *This,
    UINT nodeMask,
    D3D12_COMMAND_LIST_TYPE type,
    D3D12_COMMAND_LIST_FLAGS flags,
    REFIID riid,
    void **ppCommandList
);

typedef HRESULT (STDMETHODCALLTYPE *PFN_CreatePipelineState)(
    ID3D12Device2 *This,
    const D3D12_PIPELINE_STATE_STREAM_DESC *pDesc,
    REFIID riid,
    void **ppPipelineState
);

typedef HRESULT (STDMETHODCALLTYPE *PFN_CreateGraphicsPSO)(
    ID3D12Device *This,
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC *pDesc,
    REFIID riid,
    void **ppPipelineState
);

typedef HRESULT (STDMETHODCALLTYPE *PFN_CreateComputePSO)(
    ID3D12Device *This,
    const D3D12_COMPUTE_PIPELINE_STATE_DESC *pDesc,
    REFIID riid,
    void **ppPipelineState
);

typedef HRESULT (STDMETHODCALLTYPE *PFN_CreateCommandSignature)(
    ID3D12Device *This,
    const D3D12_COMMAND_SIGNATURE_DESC *pDesc,
    ID3D12RootSignature *pRootSignature,
    REFIID riid,
    void **ppCommandSignature
);

typedef void (STDMETHODCALLTYPE *PFN_DrawInstanced)(
    ID3D12GraphicsCommandList *This,
    UINT VertexCountPerInstance,
    UINT InstanceCount,
    UINT StartVertexLocation,
    UINT StartInstanceLocation
);

typedef void (STDMETHODCALLTYPE *PFN_DrawIndexedInstanced)(
    ID3D12GraphicsCommandList *This,
    UINT IndexCountPerInstance,
    UINT InstanceCount,
    UINT StartIndexLocation,
    INT BaseVertexLocation,
    UINT StartInstanceLocation
);

typedef void (STDMETHODCALLTYPE *PFN_Dispatch)(
    ID3D12GraphicsCommandList *This,
    UINT ThreadGroupCountX,
    UINT ThreadGroupCountY,
    UINT ThreadGroupCountZ
);

typedef void (STDMETHODCALLTYPE *PFN_SetPipelineState)(
    ID3D12GraphicsCommandList *This,
    ID3D12PipelineState *pPipelineState
);

typedef void (STDMETHODCALLTYPE *PFN_ExecuteIndirect)(
    ID3D12GraphicsCommandList *This,
    ID3D12CommandSignature *pCommandSignature,
    UINT MaxCommandCount,
    ID3D12Resource *pArgumentBuffer,
    UINT64 ArgumentBufferOffset,
    ID3D12Resource *pCountBuffer,
    UINT64 CountBufferOffset
);

typedef void (STDMETHODCALLTYPE *PFN_ResourceBarrier)(
    ID3D12GraphicsCommandList *This,
    UINT NumBarriers,
    const D3D12_RESOURCE_BARRIER *pBarriers
);

typedef HRESULT (STDMETHODCALLTYPE *PFN_CreateCommandQueue)(
    ID3D12Device *This,
    const D3D12_COMMAND_QUEUE_DESC *desc,
    REFIID riid,
    void **command_queue
);

typedef void (STDMETHODCALLTYPE *PFN_ExecuteCommandLists)(
    ID3D12CommandQueue *This,
    UINT command_list_count,
    ID3D12CommandList *const *command_lists
);

typedef HRESULT (STDMETHODCALLTYPE *PFN_QueueSignal)(
    ID3D12CommandQueue *This,
    ID3D12Fence *fence,
    UINT64 value
);

typedef HRESULT (STDMETHODCALLTYPE *PFN_QueueWait)(
    ID3D12CommandQueue *This,
    ID3D12Fence *fence,
    UINT64 value
);

typedef HRESULT (STDMETHODCALLTYPE *PFN_CmdClose)(ID3D12GraphicsCommandList *This);
typedef HRESULT (STDMETHODCALLTYPE *PFN_CmdReset)(
    ID3D12GraphicsCommandList *This,
    ID3D12CommandAllocator *allocator,
    ID3D12PipelineState *initial_state
);
typedef void (STDMETHODCALLTYPE *PFN_DispatchMesh)(
    ID3D12GraphicsCommandList6 *This,
    UINT x, UINT y, UINT z
);

typedef void (STDMETHODCALLTYPE *PFN_Barrier)(
    ID3D12GraphicsCommandList7 *This,
    UINT32 NumBarrierGroups,
    const D3D12_BARRIER_GROUP *pBarrierGroups
);

static CRITICAL_SECTION g_lock;
static FILE *g_log = NULL;
static PFN_D3D12CreateDevice g_orig_D3D12CreateDevice = NULL;
static PFN_GetProcAddress g_orig_GetProcAddress = NULL;
static PFN_GetProcessMemoryInfo g_orig_GetProcessMemoryInfo = NULL;
static PFN_UnmapViewOfFile2 g_orig_UnmapViewOfFile2 = NULL;
static PFN_GetAsyncKeyState g_orig_GetAsyncKeyState = NULL;
static PFN_XInputGetState g_orig_XInputGetState = NULL;
static PFN_D3DM_EncodeCmd g_orig_EncodeDispatchMesh = NULL;
static PFN_D3DM_EncodeCmd g_orig_EncodeExecuteIndirect = NULL;
static PFN_D3DM_GetRenderEncoder g_orig_GetRenderEncoder = NULL;
static volatile LONG64 g_skipped_noop_mesh_draws = 0;
static volatile LONG64 g_skipped_noop_ei_draws = 0;
static volatile LONG64 g_skipped_noop_compute_ei = 0;
static ID3D12Device *g_primary_device = NULL;
static int g_d3dmetal_mesh_checked = 0;
static int g_d3dmetal_mesh_patched = 0;
static int g_d3dmetal_ver = 0; /* 3 = D3DMetal 3.0, 4 = D3DMetal 4.0b4 MTL, 41 = D3DMetal 4.0b4 MPL (Metal 4) */
static int g_native_enhanced_barriers = 0; /* 1 when real OPTIONS12.EnhancedBarriersSupported == TRUE */
static int g_force_emu_eb = 0; /* GTA6_FORCE_EMU_EB=1 forces 2-pass emulation even when native EB exists */
static int g_shim_stats = 1; /* Detailed counters and shader IDs, never the watchdog. */
static int g_shim_fast_path = 1; /* GTA6_SHIM_FAST_PATH=0 re-enables hot-path CommandList hooks */
static int g_dxbc_hash_fix = 1;  /* GTA6_DXBC_HASH_FIX=0 disables DXBC zero-HASH mutation (auto-off on Mullion) */
static int g_dxbc_hash_fix_explicit = 0;
static volatile LONG64 g_native_eb_calls = 0;
static int g_auto_start_enabled = 0;
static int g_mesh_pack_enabled = 1; /* GTA6_MESH_PACK=0 disables DXIL mesh output repacking */
static int g_global_alias_all = 0;  /* GTA6_GLOBAL_ALIAS_ALL=1 forces TYPE_ALIASING on all GLOBAL barriers */
static int g_narrow_copy_alias = 0; /* GTA6_NARROW_COPY_ALIAS=1 narrows read-only copy/pure CS UAV barriers */
static volatile LONG64 g_narrowed_barriers = 0;
static int g_gpu_stall_abort_s = 10; /* GTA6_GPU_STALL_ABORT_S: self-terminate << 40s macOS WindowServer watchdog */
static volatile LONG64 g_ms_pso_seen = 0;
static volatile LONG64 g_pso_create_calls = 0;
static volatile LONG64 g_check_feature_calls = 0;
static volatile LONG64 g_ms_pso_packed = 0;
static volatile LONG64 g_ms_pso_calls_patched = 0;

static void shim_log(const char *fmt, ...);

/* Exceptions by faulting address. Every trap costs a full Rosetta + Wine round trip, so
 * the report shows which instruction sites are worth patching natively. */
#define EXC_SLOTS 512u
static struct { volatile LONG64 rip; volatile LONG code; volatile LONG n; LONG last; } g_exc[EXC_SLOTS];
static volatile LONG64 g_exc_total = 0;
static void exc_count(DWORD code, LONG64 rip) {
    InterlockedIncrement64(&g_exc_total);
    uint32_t h = (uint32_t)(((uint64_t)rip * 0x9E3779B97F4A7C15ULL) >> 55);
    for (uint32_t k = 0; k < 16; ++k) {
        uint32_t i = (h + k) % EXC_SLOTS;
        LONG64 cur = g_exc[i].rip;
        if (cur == 0) {
            cur = InterlockedCompareExchange64(&g_exc[i].rip, rip, 0);
            if (cur == 0) { g_exc[i].code = (LONG)code; cur = rip; }
        }
        if (cur == rip) { InterlockedIncrement(&g_exc[i].n); return; }
    }
}
static BYTE *g_title_base = NULL;
static void exc_report(void) {
    LONG d[8] = {0}; uint32_t w[8] = {0}; int sites = 0;
    for (uint32_t i = 0; i < EXC_SLOTS; ++i) {
        if (!g_exc[i].rip) continue;
        LONG n = g_exc[i].n, dn = n - g_exc[i].last; g_exc[i].last = n; sites++;
        for (int j = 0; j < 8; ++j) if (dn > d[j]) {
            for (int k = 7; k > j; --k) { d[k] = d[k-1]; w[k] = w[k-1]; }
            d[j] = dn; w[j] = i; break;
        }
    }
    shim_log("EXC: total=%lld sites=%d", (long long)g_exc_total, sites);
    for (int j = 0; j < 8 && d[j] > 0; ++j)
        shim_log("EXC:   +%ld code=0x%08lx rip=0x%llx title%+lld", (long)d[j], (unsigned long)g_exc[w[j]].code,
                 (unsigned long long)g_exc[w[j]].rip, (long long)(g_exc[w[j]].rip - (LONG64)(uintptr_t)g_title_base));
}
static volatile LONG64 g_ms_pso_dead_zeroed = 0;
static volatile LONG64 g_ms_pso_elems_pruned = 0;
static volatile LONG64 g_ms_pso_sunk = 0;
static volatile LONG64 g_ms_pso_stores_sunk = 0;
static volatile LONG64 g_ms_pso_wpacked = 0;
static volatile LONG64 g_ms_pso_wpack_donors = 0;
static volatile LONG64 g_ms_pso_xpc_noop = 0;
static volatile LONG64 g_ms_pso_passb_retries = 0;
static int g_mesh_sink_enabled = 1;  /* GTA6_MESH_SINK=0 disables lossless dxil_sink_mesh_stores */
static int g_mesh_wpack_enabled = 1; /* GTA6_MESH_WPACK=0 disables lossless >32KB dxil_wpack_ms_ps retry */
static int g_mesh_trim_level = 0;  /* GTA6_MESH_TRIM=0 (lossless Pass A), 1..2 (Pass B) */
static int g_mesh_passb_retry = 0; /* GTA6_MESH_PASSB_RETRY=1 enables trim=1..2 retry on isNoOp (off by default to avoid 3x XPC crash storms) */
static ULONGLONG g_auto_start_t0 = 0;
static volatile LONG g_auto_start_taps = 0;
static BYTE *g_vodka_base = NULL;
static volatile LONG64 g_unmap_view2_calls = 0;
static volatile LONG64 g_unmap_view2_preserve = 0;
static HMODULE g_d3d12_mod = NULL;

#define SHADOW_VTBL_SLOTS 256

typedef struct {
    void **orig_vtbl;
    void *shadow_vtbl[SHADOW_VTBL_SLOTS];
    PFN_CreateCommandQueue orig_create_q;
    PFN_CreateGraphicsPSO orig_create_gpso;
    PFN_CreateComputePSO orig_create_cpso;
    PFN_CheckFeatureSupport orig_check;
    PFN_CreateCommandList orig_create_cl;
    PFN_CreateCommandSignature orig_create_cmdsig;
    PFN_CreatePipelineState orig_create_pso;
    PFN_CreateCommandList1 orig_create_cl1;
    int has_dev4;
} HookedDevVtbl;

typedef struct {
    void **orig_vtbl;
    void *shadow_vtbl[SHADOW_VTBL_SLOTS];
    PFN_ExecuteCommandLists orig_ecl;
    PFN_QueueSignal orig_signal;
    PFN_QueueWait orig_wait;
} HookedQueueVtbl;

typedef struct {
    void **orig_vtbl;
    void *shadow_vtbl[SHADOW_VTBL_SLOTS];
    PFN_CmdClose orig_close;
    PFN_CmdReset orig_reset;
    PFN_DrawInstanced orig_draw;
    PFN_DrawIndexedInstanced orig_draw_indexed;
    PFN_Dispatch orig_dispatch;
    PFN_SetPipelineState orig_set_pso;
    PFN_ExecuteIndirect orig_exec_indirect;
    PFN_DispatchMesh orig_dispatch_mesh;
    PFN_Barrier orig_barrier;
} HookedCmdVtbl;

#define MAX_HOOKED_VTBLS 32
static HookedDevVtbl g_dev_vtbls[MAX_HOOKED_VTBLS];
static int g_num_dev_vtbls = 0;
static HookedQueueVtbl g_queue_vtbls[MAX_HOOKED_VTBLS];
static int g_num_queue_vtbls = 0;
static HookedCmdVtbl g_cmd_vtbls[MAX_HOOKED_VTBLS];
static int g_num_cmd_vtbls = 0;

/*
 * Zero-recompile Scene #2 GPU-hang bisection & shader identity tracker:
 *   GTA6_BISECT_SKIP_MASK: bitmask of command families to skip once Scene #2 arms
 *     0x01 = Dispatch (Compute)
 *     0x02 = ExecuteIndirect (all)
 *     0x04 = DispatchMesh
 *     0x08 = DrawInstanced + DrawIndexedInstanced
 *     0x10 = ExecuteIndirect (Compute PSO bound only)
 *     0x20 = ExecuteIndirect (Graphics/Mesh PSO bound only)
 *   GTA6_BISECT_HMIN / GTA6_BISECT_HMAX: 32-bit FNV-1a main-shader hash range [min..max]
 *   GTA6_BISECT_LOG_FAM: family bitmask to dump unique Scene #2 PSOs on stall/survival
 *   GTA6_BISECT_IMMEDIATE=1: arm on first 100 mesh draws instead of waiting for Scene #2 fade
 *   GTA6_SKIP_H32: single exact main-shader h32 to skip on ALL frames (for surgical 1-shader fix)
 *   GTA6_DUMP_H32: dump raw DXBC bytecode of exact main-shader h32 next to shim log
 */
#define PSO_TABLE_SIZE 16384
#define CL_TABLE_SIZE  8192
#define SIG_TABLE_SIZE 256

typedef struct {
    void *volatile pso;
    uint32_t h32;
    uint32_t ps_h32;
    uint32_t main_len;
    uint32_t ps_len;
    char stage; /* 'C', 'M', 'G' */
    volatile LONG s2_hits;
    volatile LONG s2_skips;
    volatile LONG s2_fam;
    uint32_t last_a0;
    uint32_t last_a1;
    uint32_t last_a2;
} PsoTrackEntry;

typedef struct {
    void *volatile cl;
    void *volatile pso;
} ClPsoEntry;

typedef struct {
    void *volatile sig;
    uint32_t byte_stride;
    uint32_t num_args;
    uint32_t primary_arg_type;
    uint32_t has_root_sig;
    volatile LONG64 total_calls;
    volatile LONG64 s2_calls;
    volatile LONG64 counted_calls;
    volatile LONG64 max_gt1_calls;
    volatile LONG64 max_gt25_calls;
    volatile LONG max_seen_count;
} SigTrackEntry;

static PsoTrackEntry g_pso_table[PSO_TABLE_SIZE];
static ClPsoEntry g_cl_pso_table[CL_TABLE_SIZE];
static SigTrackEntry g_sig_table[SIG_TABLE_SIZE];
static volatile LONG g_pso_tracked_count = 0;
static volatile LONG g_sig_tracked_count = 0;
static volatile LONG g_cl_table_used = 0;
static volatile LONG64 g_cl_table_evicts = 0;
static volatile LONG64 g_cl_table_misses = 0;
static volatile LONG64 g_ei_total_calls = 0;
static volatile LONG64 g_ei_by_type[12]; /* 0..10 = D3D12_INDIRECT_ARGUMENT_TYPE, 11 = unknown */
static volatile LONG64 g_ei_max1 = 0;
static volatile LONG64 g_ei_max2_25 = 0;
static volatile LONG64 g_ei_max_gt25 = 0;
static volatile LONG64 g_ei_counted = 0;
static volatile LONG64 g_ei_untracked_pso = 0;

static uint32_t g_bisect_skip_mask = 0;
static uint32_t g_bisect_log_fam = 0;
static uint32_t g_bisect_hmin = 0x00000000u;
static uint32_t g_bisect_hmax = 0xFFFFFFFFu;
static int g_bisect_immediate = 0;
static uint32_t g_skip_h32 = 0;
static uint32_t g_dump_h32 = 0;
static volatile LONG g_dump_done = 0;
static volatile LONG g_scene2_armed = 0;
static ULONGLONG g_scene2_armed_ms = 0;
static volatile LONG64 g_bisect_total_skips = 0;
static volatile LONG64 g_s2_dispatch_calls = 0;
static volatile LONG64 g_s2_ei_calls = 0;
static volatile LONG64 g_s2_mesh_calls = 0;
static volatile LONG64 g_s2_draw_calls = 0;

static uint32_t fnv1a_32_bytes(const void *data, size_t len) {
    if (!data || len == 0) return 0u;
    const uint8_t *p = (const uint8_t *)data;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; ++i) {
        h ^= (uint32_t)p[i];
        h *= 16777619u;
    }
    return h ? h : 1u;
}

static size_t ptr_hash(void *p) {
    uintptr_t x = (uintptr_t)p;
    x ^= x >> 16;
    x *= 0x45d9f3bU;
    x ^= x >> 16;
    return (size_t)x;
}

static void maybe_dump_shader_dxbc(uint32_t h32, char stage, const void *bytes, size_t len) {
    if (!g_dump_h32 || h32 != g_dump_h32 || !bytes || len < 32u) return;
    if (InterlockedCompareExchange(&g_dump_done, 1, 0) != 0) return;
    char path[MAX_PATH];
    if (GetEnvironmentVariableA("GTA6_EB_SHIM_LOG", path, sizeof(path)) == 0) {
        strcpy(path, "C:\\d3d12_eb_shim.log");
    }
    char *slash = strrchr(path, '\\');
    char *fslash = strrchr(path, '/');
    if (fslash && (!slash || fslash > slash)) slash = fslash;
    char outpath[MAX_PATH];
    if (slash) {
        size_t dir_len = (size_t)(slash - path + 1);
        if (dir_len + 32 < sizeof(outpath)) {
            memcpy(outpath, path, dir_len);
            snprintf(outpath + dir_len, sizeof(outpath) - dir_len, "dump_%c_%08x.dxbc", stage, (unsigned)h32);
        } else {
            return;
        }
    } else {
        snprintf(outpath, sizeof(outpath), "dump_%c_%08x.dxbc", stage, (unsigned)h32);
    }
    FILE *f = fopen(outpath, "wb");
    if (f) {
        fwrite(bytes, 1, len, f);
        fclose(f);
        /* Note: cannot call shim_log yet before shim_log is defined; handled by caller */
    }
}

static void pso_register(void *pso, char stage, const void *main_bc, size_t main_len, const void *ps_bc, size_t ps_len) {
    /* Only the diagnostic command-list hooks consume this table. */
    if (!pso || !g_shim_stats) return;
    uint32_t h32 = fnv1a_32_bytes(main_bc, main_len);
    uint32_t ps_h32 = fnv1a_32_bytes(ps_bc, ps_len);
    maybe_dump_shader_dxbc(h32, stage, main_bc, main_len);
    if (g_dump_h32 && ps_h32 == g_dump_h32) {
        maybe_dump_shader_dxbc(ps_h32, 'P', ps_bc, ps_len);
    }
    size_t mask = PSO_TABLE_SIZE - 1u;
    size_t idx = ptr_hash(pso) & mask;
    for (size_t step = 0; step < 128u; ++step) {
        PsoTrackEntry *e = &g_pso_table[(idx + step) & mask];
        void *cur = e->pso;
        if (cur == pso || cur == NULL) {
            if (cur == NULL) {
                void *prev = InterlockedCompareExchangePointer((PVOID volatile *)&e->pso, pso, NULL);
                if (prev != NULL && prev != pso) continue;
                if (prev == NULL) InterlockedIncrement(&g_pso_tracked_count);
            }
            e->stage = stage;
            e->h32 = h32;
            e->ps_h32 = ps_h32;
            e->main_len = (uint32_t)main_len;
            e->ps_len = (uint32_t)ps_len;
            return;
        }
    }
}

static PsoTrackEntry *pso_lookup(void *pso) {
    if (!pso) return NULL;
    size_t mask = PSO_TABLE_SIZE - 1u;
    size_t idx = ptr_hash(pso) & mask;
    for (size_t step = 0; step < 128u; ++step) {
        PsoTrackEntry *e = &g_pso_table[(idx + step) & mask];
        void *cur = e->pso;
        if (cur == pso) return e;
        if (cur == NULL) return NULL;
    }
    return NULL;
}

static const char *indirect_arg_type_name(uint32_t t) {
    switch (t) {
        case 0:  return "DRAW";
        case 1:  return "DRAW_INDEXED";
        case 2:  return "DISPATCH";
        case 3:  return "VB_VIEW";
        case 4:  return "IB_VIEW";
        case 5:  return "CONSTANT";
        case 6:  return "CBV";
        case 7:  return "SRV";
        case 8:  return "UAV";
        case 9:  return "DISPATCH_RAYS";
        case 10: return "DISPATCH_MESH";
        default: return "UNKNOWN";
    }
}

static void sig_register(void *sig, uint32_t byte_stride, uint32_t num_args, uint32_t primary_arg_type, uint32_t has_root_sig) {
    if (!sig) return;
    size_t mask = SIG_TABLE_SIZE - 1u;
    size_t idx = ptr_hash(sig) & mask;
    for (size_t step = 0; step < 64u; ++step) {
        SigTrackEntry *e = &g_sig_table[(idx + step) & mask];
        void *cur = e->sig;
        if (cur == sig || cur == NULL) {
            if (cur == NULL) {
                void *prev = InterlockedCompareExchangePointer((PVOID volatile *)&e->sig, sig, NULL);
                if (prev != NULL && prev != sig) continue;
                if (prev == NULL) InterlockedIncrement(&g_sig_tracked_count);
            }
            e->byte_stride = byte_stride;
            e->num_args = num_args;
            e->primary_arg_type = primary_arg_type;
            e->has_root_sig = has_root_sig;
            return;
        }
    }
}

static SigTrackEntry *sig_lookup(void *sig) {
    if (!sig) return NULL;
    size_t mask = SIG_TABLE_SIZE - 1u;
    size_t idx = ptr_hash(sig) & mask;
    for (size_t step = 0; step < 64u; ++step) {
        SigTrackEntry *e = &g_sig_table[(idx + step) & mask];
        void *cur = e->sig;
        if (cur == sig) return e;
        if (cur == NULL) return NULL;
    }
    return NULL;
}

static void cl_set_pso(void *cl, void *pso) {
    if (!cl) return;
    size_t mask = CL_TABLE_SIZE - 1u;
    size_t idx = ptr_hash(cl) & mask;
    for (size_t step = 0; step < 64u; ++step) {
        ClPsoEntry *e = &g_cl_pso_table[(idx + step) & mask];
        void *cur = e->cl;
        if (cur == cl) {
            e->pso = pso;
            return;
        }
        if (cur == NULL) {
            void *prev = InterlockedCompareExchangePointer((PVOID volatile *)&e->cl, cl, NULL);
            if (prev == NULL || prev == cl) {
                if (prev == NULL) InterlockedIncrement(&g_cl_table_used);
                e->pso = pso;
                return;
            }
        }
    }
    /* Probe window full (stale freed CLs): evict home bucket instead of dropping tracking */
    ClPsoEntry *ev = &g_cl_pso_table[idx];
    InterlockedExchangePointer((PVOID volatile *)&ev->cl, cl);
    ev->pso = pso;
    InterlockedIncrement64(&g_cl_table_evicts);
}

static void *cl_get_pso(void *cl) {
    if (!cl) return NULL;
    size_t mask = CL_TABLE_SIZE - 1u;
    size_t idx = ptr_hash(cl) & mask;
    for (size_t step = 0; step < 64u; ++step) {
        ClPsoEntry *e = &g_cl_pso_table[(idx + step) & mask];
        void *cur = e->cl;
        if (cur == cl) return e->pso;
        if (cur == NULL) {
            InterlockedIncrement64(&g_cl_table_misses);
            return NULL;
        }
    }
    InterlockedIncrement64(&g_cl_table_misses);
    return NULL;
}

/* Returns 1 if this command should be skipped by bisection/surgical hash filter */
static int bisect_check_and_record(void *cl, uint32_t fam_bit, uint32_t a0, uint32_t a1, uint32_t a2) {
    int armed = (g_scene2_armed != 0);
    if (!armed && !g_skip_h32) return 0;

    void *pso = cl_get_pso(cl);
    PsoTrackEntry *pe = pso_lookup(pso);
    uint32_t h32 = pe ? pe->h32 : 0u;

    if (g_skip_h32 && h32 == g_skip_h32) {
        if (pe) InterlockedIncrement(&pe->s2_skips);
        InterlockedIncrement64(&g_bisect_total_skips);
        return 1;
    }
    if (!armed) return 0;

    if (fam_bit & 0x01u) InterlockedIncrement64(&g_s2_dispatch_calls);
    else if (fam_bit & 0x32u) InterlockedIncrement64(&g_s2_ei_calls);
    else if (fam_bit & 0x04u) InterlockedIncrement64(&g_s2_mesh_calls);
    else if (fam_bit & 0x08u) InterlockedIncrement64(&g_s2_draw_calls);

    if (pe) {
        InterlockedIncrement(&pe->s2_hits);
        pe->s2_fam |= (LONG)fam_bit;
        pe->last_a0 = a0;
        pe->last_a1 = a1;
        pe->last_a2 = a2;
    }

    uint32_t eff_fam = fam_bit;
    if (fam_bit == 0x02u && pe) {
        eff_fam |= (pe->stage == 'C') ? 0x10u : 0x20u;
    }
    if ((g_bisect_skip_mask & eff_fam) != 0u) {
        int in_range = (g_bisect_hmin == 0u && g_bisect_hmax == 0xFFFFFFFFu)
                       ? 1
                       : (h32 >= g_bisect_hmin && h32 <= g_bisect_hmax);
        if (in_range) {
            if (pe) InterlockedIncrement(&pe->s2_skips);
            InterlockedIncrement64(&g_bisect_total_skips);
            return 1;
        }
    }
    return 0;
}

static volatile LONG64 g_barrier_calls = 0;
static volatile LONG64 g_emitted_transitions = 0;
static volatile LONG64 g_emitted_uavs = 0;
static volatile LONG64 g_emitted_aliasing = 0;
static volatile LONG64 g_emitted_ind_trans = 0;
static volatile LONG64 g_skipped_barriers = 0;
static volatile LONG64 g_global_bar_cnt = 0;
static volatile LONG64 g_global_bar_alias = 0;
static volatile LONG64 g_global_bar_uav = 0;
static volatile LONG64 g_rt_bar_cnt = 0;
static volatile LONG64 g_buf_bar_total = 0;
static volatile LONG64 g_buf_bar_to_ind = 0;
static volatile LONG64 g_buf_bar_noacc_to_ind = 0;
static volatile LONG64 g_buf_bar_copy_to_ind = 0;
static volatile LONG64 g_buf_bar_uav_to_ind = 0;
static volatile LONG64 g_buf_bar_copy_dst = 0;
static volatile LONG64 g_buf_bar_uav = 0;
static volatile LONG g_ind_bar_logged = 0;
static volatile LONG g_glob_bar_logged = 0;
static volatile LONG g_cmdsig_logged = 0;
static volatile LONG64 g_ecl_calls = 0;
static volatile LONG64 g_q_signal_calls = 0;
static volatile LONG64 g_q_wait_calls = 0;
static volatile LONG64 g_cmd_close_calls = 0;
static volatile LONG64 g_cmd_reset_calls = 0;
static volatile LONG64 g_dispatch_mesh_calls = 0;
static volatile LONG g_big_ecl_logged = 0;

#define MAX_INFLIGHT 64
typedef struct {
    volatile LONG active;
    DWORD tid;
    const char *op;
    uint64_t arg0;
    uint64_t arg1;
    ULONGLONG start_ms;
    ULONGLONG last_warn_ms;
} InFlightCall;

static InFlightCall g_inflight[MAX_INFLIGHT];
static volatile LONG g_monitor_started = 0;
static volatile LONG g_monitor_stop = 0;

#define QEVENT_RING_SIZE 128
typedef struct {
    LONG64 seq;
    ULONGLONG ts_ms;
    DWORD tid;
    char op; /* 'E'=ECL, 'S'=Signal, 'W'=Wait */
    void *q;
    void *arg_ptr; /* fence ptr or NULL */
    uint64_t val;  /* lists count or fence value */
    uint64_t extra;/* dt_ms or GetCompletedValue() */
    uint64_t extra2;/* skip_mesh_delta for 'E', 0 otherwise */
} QEventRec;

static QEventRec g_qevents[QEVENT_RING_SIZE];
static volatile LONG64 g_qevent_seq = 0;

#define MAX_TRACKED_FENCES 64
typedef struct {
    ID3D12Fence *fence;
    void *last_sig_q;
    uint64_t last_sig_val;
    uint64_t last_sig_comp;
    LONG64 sig_count;
    void *last_wait_q;
    uint64_t last_wait_val;
    uint64_t last_wait_comp;
    LONG64 wait_count;
    ULONGLONG last_touch_ms;
} TrackedFence;

static TrackedFence g_tracked_fences[MAX_TRACKED_FENCES];
static volatile LONG g_num_tracked_fences = 0;

static void record_qevent(char op, void *q, void *arg_ptr, uint64_t val, uint64_t extra, uint64_t extra2) {
    LONG64 s = InterlockedIncrement64(&g_qevent_seq);
    QEventRec *r = &g_qevents[(size_t)(s - 1) & (QEVENT_RING_SIZE - 1)];
    r->seq = s;
    r->ts_ms = GetTickCount64();
    r->tid = GetCurrentThreadId();
    r->op = op;
    r->q = q;
    r->arg_ptr = arg_ptr;
    r->val = val;
    r->extra = extra;
    r->extra2 = extra2;
}

static TrackedFence *track_fence(ID3D12Fence *fence) {
    if (!fence) return NULL;
    LONG n = g_num_tracked_fences;
    for (LONG i = 0; i < n && i < MAX_TRACKED_FENCES; ++i) {
        if (g_tracked_fences[i].fence == fence) return &g_tracked_fences[i];
    }
    EnterCriticalSection(&g_lock);
    n = g_num_tracked_fences;
    for (LONG i = 0; i < n && i < MAX_TRACKED_FENCES; ++i) {
        if (g_tracked_fences[i].fence == fence) {
            LeaveCriticalSection(&g_lock);
            return &g_tracked_fences[i];
        }
    }
    TrackedFence *tf = NULL;
    if (n < MAX_TRACKED_FENCES) {
        tf = &g_tracked_fences[n];
        memset(tf, 0, sizeof(*tf));
        tf->fence = fence;
        InterlockedExchange(&g_num_tracked_fences, n + 1);
    }
    LeaveCriticalSection(&g_lock);
    return tf;
}

static uint64_t safe_fence_completed(ID3D12Fence *fence) {
    if (!fence || !fence->lpVtbl || !fence->lpVtbl->GetCompletedValue) return 0xDEADDEADULL;
    return fence->lpVtbl->GetCompletedValue(fence);
}

static int inflight_enter(const char *op, uint64_t arg0, uint64_t arg1) {
    DWORD tid = GetCurrentThreadId();
    int base = (int)(tid % MAX_INFLIGHT);
    for (int i = 0; i < MAX_INFLIGHT; ++i) {
        int idx = (base + i) % MAX_INFLIGHT;
        if (InterlockedCompareExchange(&g_inflight[idx].active, 1, 0) == 0) {
            g_inflight[idx].tid = tid;
            g_inflight[idx].op = op;
            g_inflight[idx].arg0 = arg0;
            g_inflight[idx].arg1 = arg1;
            g_inflight[idx].start_ms = GetTickCount64();
            g_inflight[idx].last_warn_ms = 0;
            return idx;
        }
    }
    return -1;
}

static void inflight_leave(int idx) {
    if (idx >= 0 && idx < MAX_INFLIGHT) {
        g_inflight[idx].op = NULL;
        InterlockedExchange(&g_inflight[idx].active, 0);
    }
}

static void shim_log(const char *fmt, ...) {
    EnterCriticalSection(&g_lock);
    if (!g_log) {
        char path[MAX_PATH];
        DWORD n = GetEnvironmentVariableA("GTA6_EB_SHIM_LOG", path, sizeof(path));
        if (n == 0 || n >= sizeof(path)) {
            lstrcpynA(path, "C:\\d3d12_eb_shim.log", sizeof(path));
        }
        g_log = fopen(path, "a");
    }
    if (g_log) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        fprintf(g_log, "[%02u:%02u:%02u.%03u] [EB-SHIM] ",
                st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        va_list ap;
        va_start(ap, fmt);
        vfprintf(g_log, fmt, ap);
        va_end(ap);
        fputc('\n', g_log);
        fflush(g_log);
    }
    LeaveCriticalSection(&g_lock);
}

#include "audio_cushion.h"

static const char *feature_name(UINT f) {
    switch (f) {
        case 0:  return "D3D12_OPTIONS";
        case 1:  return "ARCHITECTURE";
        case 2:  return "FEATURE_LEVELS";
        case 3:  return "FORMAT_SUPPORT";
        case 4:  return "MULTISAMPLE_QUALITY_LEVELS";
        case 5:  return "FORMAT_INFO";
        case 6:  return "GPU_VIRTUAL_ADDRESS_SUPPORT";
        case 7:  return "SHADER_MODEL";
        case 8:  return "D3D12_OPTIONS1";
        case 10: return "PROTECTED_RESOURCE_SESSION_SUPPORT";
        case 12: return "ROOT_SIGNATURE";
        case 16: return "ARCHITECTURE1";
        case 18: return "D3D12_OPTIONS2";
        case 19: return "SHADER_CACHE";
        case 20: return "COMMAND_QUEUE_PRIORITY";
        case 21: return "D3D12_OPTIONS3";
        case 22: return "EXISTING_HEAPS";
        case 23: return "D3D12_OPTIONS4";
        case 24: return "SERIALIZATION";
        case 25: return "HEAP_SERIALIZATION";
        case 27: return "D3D12_OPTIONS5";
        case 28: return "DISPLAYABLE";
        case 30: return "D3D12_OPTIONS6";
        case 31: return "QUERY_META_COMMAND";
        case 32: return "D3D12_OPTIONS7";
        case 33: return "PROTECTED_RESOURCE_SESSION_TYPE_COUNT";
        case 34: return "PROTECTED_RESOURCE_SESSION_TYPES";
        case 36: return "D3D12_OPTIONS8";
        case 37: return "D3D12_OPTIONS9";
        case 39: return "D3D12_OPTIONS10";
        case 40: return "D3D12_OPTIONS11";
        case 41: return "D3D12_OPTIONS12";
        case 42: return "D3D12_OPTIONS13";
        case 43: return "D3D12_OPTIONS14";
        case 44: return "D3D12_OPTIONS15";
        case 45: return "D3D12_OPTIONS16";
        case 46: return "D3D12_OPTIONS17";
        case 47: return "D3D12_OPTIONS18";
        case 48: return "D3D12_OPTIONS19";
        case 49: return "D3D12_OPTIONS20";
        case 50: return "PREDICATION";
        case 51: return "PLACED_RESOURCE_SUPPORT_INFO";
        case 52: return "HARDWARE_COPY";
        case 53: return "D3D12_OPTIONS21";
        default: return "UNKNOWN";
    }
}

/*
 * Matches Apple D3DMetal 3.0's own D3D12BarrierLayoutToD3D12ResourceState() table
 * (verified at __TEXT:__const offset 0x3041e8 in D3DMetal.framework 3.0).
 */
static D3D12_RESOURCE_STATES layout_to_state(D3D12_BARRIER_LAYOUT layout) {
    static const UINT32 kTable[29] = {
        0x00000ac3u, /*  1: GENERIC_READ */
        0x00000004u, /*  2: RENDER_TARGET */
        0x00000008u, /*  3: UNORDERED_ACCESS */
        0x00000010u, /*  4: DEPTH_STENCIL_WRITE */
        0x00000020u, /*  5: DEPTH_STENCIL_READ */
        0x000000c0u, /*  6: SHADER_RESOURCE */
        0x00000800u, /*  7: COPY_SOURCE */
        0x00000400u, /*  8: COPY_DEST */
        0x00002000u, /*  9: RESOLVE_SOURCE */
        0x00001000u, /* 10: RESOLVE_DEST */
        0x01000000u, /* 11: SHADING_RATE_SOURCE */
        0x00010000u, /* 12: VIDEO_DECODE_READ */
        0x00020000u, /* 13: VIDEO_DECODE_WRITE */
        0x00040000u, /* 14: VIDEO_PROCESS_READ */
        0x00080000u, /* 15: VIDEO_PROCESS_WRITE */
        0x00200000u, /* 16: VIDEO_ENCODE_READ */
        0x00800000u, /* 17: VIDEO_ENCODE_WRITE */
        0x00000000u, /* 18: DIRECT_QUEUE_COMMON */
        0x00000ac3u, /* 19: DIRECT_QUEUE_GENERIC_READ */
        0x00000008u, /* 20: DIRECT_QUEUE_UNORDERED_ACCESS */
        0x000000c0u, /* 21: DIRECT_QUEUE_SHADER_RESOURCE */
        0x00000800u, /* 22: DIRECT_QUEUE_COPY_SOURCE */
        0x00000400u, /* 23: DIRECT_QUEUE_COPY_DEST */
        0x00000000u, /* 24: COMPUTE_QUEUE_COMMON */
        0x00000840u, /* 25: COMPUTE_QUEUE_GENERIC_READ (NON_PIXEL_SR | COPY_SRC; no PIXEL_SR on compute queue!) */
        0x00000008u, /* 26: COMPUTE_QUEUE_UNORDERED_ACCESS */
        0x00000040u, /* 27: COMPUTE_QUEUE_SHADER_RESOURCE (NON_PIXEL_SHADER_RESOURCE only!) */
        0x00000800u, /* 28: COMPUTE_QUEUE_COPY_SOURCE */
        0x00000400u  /* 29: COMPUTE_QUEUE_COPY_DEST */
    };
    UINT32 idx = (UINT32)layout - 1u;
    if (idx < 29u) {
        return (D3D12_RESOURCE_STATES)kTable[idx];
    }
    /* COMMON (0), PRESENT (0), UNDEFINED (0xFFFFFFFF), VIDEO_QUEUE_COMMON (30) -> COMMON */
    return D3D12_RESOURCE_STATE_COMMON;
}

static inline int access_has_write(D3D12_BARRIER_ACCESS a) {
    if (a == D3D12_BARRIER_ACCESS_NO_ACCESS) return 0;
    if (a == D3D12_BARRIER_ACCESS_COMMON) return 1;
    const UINT32 kWriteMask =
        D3D12_BARRIER_ACCESS_RENDER_TARGET |
        D3D12_BARRIER_ACCESS_UNORDERED_ACCESS |
        D3D12_BARRIER_ACCESS_DEPTH_STENCIL_WRITE |
        D3D12_BARRIER_ACCESS_STREAM_OUTPUT |
        D3D12_BARRIER_ACCESS_COPY_DEST |
        D3D12_BARRIER_ACCESS_RESOLVE_DEST |
        D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE |
        D3D12_BARRIER_ACCESS_VIDEO_DECODE_WRITE |
        D3D12_BARRIER_ACCESS_VIDEO_PROCESS_WRITE |
        D3D12_BARRIER_ACCESS_VIDEO_ENCODE_WRITE;
    return (((UINT32)a) & kWriteMask) != 0;
}

typedef struct {
    ID3D12GraphicsCommandList *cl;
    D3D12_RESOURCE_BARRIER buf[64];
    UINT count;
} BarrierBatch;

static inline void batch_flush(BarrierBatch *b) {
    if (b->count > 0) {
        b->cl->lpVtbl->ResourceBarrier(b->cl, b->count, b->buf);
        b->count = 0;
    }
}

static inline void batch_push(BarrierBatch *b, const D3D12_RESOURCE_BARRIER *rb) {
    if (b->count >= 64) {
        batch_flush(b);
    }
    b->buf[b->count++] = *rb;
}

/* A locked increment per transition is expensive on a shared render path.
 * Only gate the per-kind statistics. Keep actual barriers, in-flight tracking
 * and the progress counters used for auto-start and the watchdog unchanged. */
static inline void count_barrier(volatile LONG64 *counter) {
    if (g_shim_stats) InterlockedIncrement64(counter);
}

static inline void batch_push_uav(BarrierBatch *b, ID3D12Resource *res) {
    D3D12_RESOURCE_BARRIER rb;
    memset(&rb, 0, sizeof(rb));
    rb.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    rb.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    rb.UAV.pResource = res;
    batch_push(b, &rb);
    count_barrier(&g_emitted_uavs);
}

static inline void batch_push_aliasing(BarrierBatch *b, ID3D12Resource *before, ID3D12Resource *after) {
    D3D12_RESOURCE_BARRIER rb;
    memset(&rb, 0, sizeof(rb));
    rb.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
    rb.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    rb.Aliasing.pResourceBefore = before;
    rb.Aliasing.pResourceAfter = after;
    batch_push(b, &rb);
    count_barrier(&g_emitted_aliasing);
}

static inline void batch_push_transition(
    BarrierBatch *b,
    ID3D12Resource *res,
    UINT subresource,
    D3D12_RESOURCE_STATES before,
    D3D12_RESOURCE_STATES after
) {
    D3D12_RESOURCE_BARRIER rb;
    memset(&rb, 0, sizeof(rb));
    rb.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    rb.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    rb.Transition.pResource = res;
    rb.Transition.Subresource = subresource;
    rb.Transition.StateBefore = before;
    rb.Transition.StateAfter = after;
    batch_push(b, &rb);
    count_barrier(&g_emitted_transitions);
}

static inline D3D12_RESOURCE_STATES buffer_access_to_before_state(D3D12_BARRIER_ACCESS a) {
    if (a == D3D12_BARRIER_ACCESS_COMMON || a == D3D12_BARRIER_ACCESS_NO_ACCESS) {
        return D3D12_RESOURCE_STATE_COMMON;
    }
    if (a & D3D12_BARRIER_ACCESS_COPY_DEST) {
        return D3D12_RESOURCE_STATE_COPY_DEST;
    }
    if (a & D3D12_BARRIER_ACCESS_UNORDERED_ACCESS) {
        return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    }
    if (a & D3D12_BARRIER_ACCESS_COPY_SOURCE) {
        return D3D12_RESOURCE_STATE_COPY_SOURCE;
    }
    return D3D12_RESOURCE_STATE_COMMON;
}

static inline int sync_needs_alias(D3D12_BARRIER_SYNC s) {
    const UINT32 kMask =
        D3D12_BARRIER_SYNC_COPY |
        D3D12_BARRIER_SYNC_RESOLVE |
        D3D12_BARRIER_SYNC_EXECUTE_INDIRECT |
        D3D12_BARRIER_SYNC_RAYTRACING |
        D3D12_BARRIER_SYNC_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO |
        D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE |
        D3D12_BARRIER_SYNC_COPY_RAYTRACING_ACCELERATION_STRUCTURE;
    return (((UINT32)s) & kMask) != 0u;
}

static inline int access_needs_alias(D3D12_BARRIER_ACCESS a) {
    if (a == D3D12_BARRIER_ACCESS_NO_ACCESS) return 0;
    const UINT32 kMask =
        D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT |
        D3D12_BARRIER_ACCESS_COPY_DEST |
        D3D12_BARRIER_ACCESS_COPY_SOURCE |
        D3D12_BARRIER_ACCESS_RESOLVE_DEST |
        D3D12_BARRIER_ACCESS_RESOLVE_SOURCE |
        D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ |
        D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE;
    return (((UINT32)a) & kMask) != 0u;
}

static inline int barrier_touches_rt(
    D3D12_BARRIER_SYNC sb,
    D3D12_BARRIER_SYNC sa,
    D3D12_BARRIER_ACCESS ab,
    D3D12_BARRIER_ACCESS aa
) {
    const UINT32 kRtSync =
        D3D12_BARRIER_SYNC_RAYTRACING |
        D3D12_BARRIER_SYNC_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO |
        D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE |
        D3D12_BARRIER_SYNC_COPY_RAYTRACING_ACCELERATION_STRUCTURE;
    const UINT32 kRtAcc =
        D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ |
        D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE;
    UINT32 s = ((UINT32)sb) | ((UINT32)sa);
    UINT32 a = ((ab == D3D12_BARRIER_ACCESS_NO_ACCESS) ? 0u : (UINT32)ab) |
               ((aa == D3D12_BARRIER_ACCESS_NO_ACCESS) ? 0u : (UINT32)aa);
    return ((s & kRtSync) != 0u) || ((a & kRtAcc) != 0u);
}

static HookedCmdVtbl *find_cmd_vtbl(void **vtbl);

static void STDMETHODCALLTYPE Hook_CommandList_Barrier(
    ID3D12GraphicsCommandList7 *This,
    UINT32 NumBarrierGroups,
    const D3D12_BARRIER_GROUP *pBarrierGroups
) {
    LONG64 call_id = InterlockedIncrement64(&g_barrier_calls);
    if (!pBarrierGroups || NumBarrierGroups == 0) {
        return;
    }
    if (g_native_enhanced_barriers && !g_force_emu_eb) {
        HookedCmdVtbl *rec = find_cmd_vtbl(*(void ***)This);
        if (rec && rec->orig_barrier) {
            InterlockedIncrement64(&g_native_eb_calls);
            rec->orig_barrier(This, NumBarrierGroups, pBarrierGroups);
            return;
        }
    }
    int if_idx = inflight_enter("CmdList::Barrier", (uint64_t)(uintptr_t)This, NumBarrierGroups);

    BarrierBatch batch;
    batch.cl = (ID3D12GraphicsCommandList *)This;
    batch.count = 0;

    /*
     * Two-pass translation tuned to Apple D3DMetal 3.0 internals:
     *   1. D3DMetal's TYPE_UAV (EnqueueGlobalBarrier type 0/1/2) silently drops barriers
     *      whenever producer was Blit/prior-CL OR consumer does not bind a UAV.
     *      TYPE_ALIASING (EnqueueGlobalBarrier type 4) bypasses BOTH UAV filters
     *      (stages=0x1f, accessMask=0x07ff), and when pResourceBefore is a D3D12Buffer
     *      (res->0x69 == 2) it skips texture-cache invalidation so active render passes
     *      stay intact. Because GlobalBarrierType=4 clears pending enc->0x2c8 transitions,
     *      we emit deduplicated TYPE_ALIASING in Pass 1 BEFORE all TYPE_TRANSITIONs!
     *   2. D3DMetal's D3D12GraphicsCommandList::ResourceBarrier (0x1660d7..0x1660ec)
     *      ONLY resets ExecuteIndirectSetup batching ([r14+0x7b8..0x7d7]) when it sees
     *      TYPE_TRANSITION with EXACT StateAfter == D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT (0x200).
     *      Without that exact transition, later ExecuteIndirect calls hoist their GPU setup
     *      kernel backwards BEFORE the Compute/Blit pass that wrote the arg/count buffer!
     */
    int need_global_alias = 0;
    int need_global_uav = 0;
    ID3D12Resource *buf_alias_res = NULL;
    ID3D12Resource *buf_uav_res = NULL;

    /* Pass 1: scan GLOBAL / BUFFER barriers + same-layout non-UAV TEXTURE write barriers */
    for (UINT32 g = 0; g < NumBarrierGroups; ++g) {
        const D3D12_BARRIER_GROUP *grp = &pBarrierGroups[g];
        if (grp->NumBarriers == 0) continue;

        if (grp->Type == D3D12_BARRIER_TYPE_GLOBAL && grp->pGlobalBarriers) {
            for (UINT32 i = 0; i < grp->NumBarriers; ++i) {
                const D3D12_GLOBAL_BARRIER *gb = &grp->pGlobalBarriers[i];
                count_barrier(&g_global_bar_cnt);
                if (barrier_touches_rt(gb->SyncBefore, gb->SyncAfter, gb->AccessBefore, gb->AccessAfter)) {
                    count_barrier(&g_rt_bar_cnt);
                }
                if (g_glob_bar_logged < 12) {
                    LONG n = InterlockedIncrement(&g_glob_bar_logged);
                    if (n <= 12) {
                        shim_log("GLOBAL-BAR #%ld: sync=0x%x->0x%x access=0x%x->0x%x",
                                 (long)n, (unsigned)gb->SyncBefore, (unsigned)gb->SyncAfter,
                                 (unsigned)gb->AccessBefore, (unsigned)gb->AccessAfter);
                    }
                }
                if (gb->AccessBefore == D3D12_BARRIER_ACCESS_NO_ACCESS &&
                    gb->AccessAfter == D3D12_BARRIER_ACCESS_NO_ACCESS &&
                    gb->SyncBefore == D3D12_BARRIER_SYNC_NONE &&
                    gb->SyncAfter == D3D12_BARRIER_SYNC_NONE) {
                    count_barrier(&g_skipped_barriers);
                    continue;
                }
                if (g_global_alias_all ||
                    sync_needs_alias(gb->SyncBefore) || sync_needs_alias(gb->SyncAfter) ||
                    access_needs_alias(gb->AccessBefore) || access_needs_alias(gb->AccessAfter)) {
                    int can_narrow_global = 0;
                    if (g_narrow_copy_alias && !g_global_alias_all &&
                        !barrier_touches_rt(gb->SyncBefore, gb->SyncAfter, gb->AccessBefore, gb->AccessAfter)) {
                        const UINT32 kIndSync = (UINT32)D3D12_BARRIER_SYNC_EXECUTE_INDIRECT;
                        const UINT32 kIndAcc  = (UINT32)D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT;
                        int touches_ind = ((((UINT32)gb->SyncBefore | (UINT32)gb->SyncAfter) & kIndSync) != 0u) ||
                                          ((((gb->AccessBefore == D3D12_BARRIER_ACCESS_NO_ACCESS ? 0u : (UINT32)gb->AccessBefore) |
                                             (gb->AccessAfter  == D3D12_BARRIER_ACCESS_NO_ACCESS ? 0u : (UINT32)gb->AccessAfter)) & kIndAcc) != 0u);
                        if (!touches_ind && !access_has_write(gb->AccessBefore) && gb->AccessBefore != D3D12_BARRIER_ACCESS_COMMON) {
                            can_narrow_global = 1;
                        }
                    }
                    if (can_narrow_global) {
                        count_barrier(&g_narrowed_barriers);
                        if (access_has_write(gb->AccessAfter)) {
                            need_global_uav = 1;
                            count_barrier(&g_global_bar_uav);
                        } else {
                            count_barrier(&g_skipped_barriers);
                        }
                    } else {
                        need_global_alias = 1;
                        count_barrier(&g_global_bar_alias);
                    }
                } else if (access_has_write(gb->AccessBefore) || access_has_write(gb->AccessAfter) ||
                           (gb->SyncBefore != D3D12_BARRIER_SYNC_NONE && gb->SyncAfter != D3D12_BARRIER_SYNC_NONE)) {
                    need_global_uav = 1;
                    count_barrier(&g_global_bar_uav);
                } else {
                    count_barrier(&g_skipped_barriers);
                }
            }
        } else if (grp->Type == D3D12_BARRIER_TYPE_BUFFER && grp->pBufferBarriers) {
            for (UINT32 i = 0; i < grp->NumBarriers; ++i) {
                const D3D12_BUFFER_BARRIER *bb = &grp->pBufferBarriers[i];
                if (!bb->pResource) {
                    count_barrier(&g_skipped_barriers);
                    continue;
                }
                count_barrier(&g_buf_bar_total);
                int is_rt = barrier_touches_rt(bb->SyncBefore, bb->SyncAfter, bb->AccessBefore, bb->AccessAfter);
                if (is_rt) count_barrier(&g_rt_bar_cnt);
                int is_to_ind = (((UINT32)bb->AccessAfter & (UINT32)D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT) != 0u) ||
                                (((UINT32)bb->SyncAfter & (UINT32)D3D12_BARRIER_SYNC_EXECUTE_INDIRECT) != 0u);
                int is_from_ind = (((UINT32)bb->AccessBefore & (UINT32)D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT) != 0u) ||
                                  (((UINT32)bb->SyncBefore & (UINT32)D3D12_BARRIER_SYNC_EXECUTE_INDIRECT) != 0u);
                if (((UINT32)bb->AccessBefore | (UINT32)bb->AccessAfter) & (UINT32)D3D12_BARRIER_ACCESS_COPY_DEST) {
                    count_barrier(&g_buf_bar_copy_dst);
                }
                if (((UINT32)bb->AccessBefore | (UINT32)bb->AccessAfter) & (UINT32)D3D12_BARRIER_ACCESS_UNORDERED_ACCESS) {
                    count_barrier(&g_buf_bar_uav);
                }
                if (is_to_ind) {
                    count_barrier(&g_buf_bar_to_ind);
                    if (bb->AccessBefore == D3D12_BARRIER_ACCESS_NO_ACCESS) {
                        count_barrier(&g_buf_bar_noacc_to_ind);
                    }
                    if ((UINT32)bb->AccessBefore & (UINT32)D3D12_BARRIER_ACCESS_COPY_DEST) {
                        count_barrier(&g_buf_bar_copy_to_ind);
                    }
                    if ((UINT32)bb->AccessBefore & (UINT32)D3D12_BARRIER_ACCESS_UNORDERED_ACCESS) {
                        count_barrier(&g_buf_bar_uav_to_ind);
                    }
                    if (!buf_alias_res) buf_alias_res = bb->pResource;
                    continue;
                }
                if (bb->AccessBefore == D3D12_BARRIER_ACCESS_NO_ACCESS &&
                    bb->AccessAfter == D3D12_BARRIER_ACCESS_NO_ACCESS) {
                    if (bb->SyncBefore != D3D12_BARRIER_SYNC_NONE &&
                        bb->SyncAfter != D3D12_BARRIER_SYNC_NONE) {
                        if (!buf_alias_res) buf_alias_res = bb->pResource;
                    } else {
                        count_barrier(&g_skipped_barriers);
                    }
                    continue;
                }
                if (g_narrow_copy_alias && !is_rt && !is_from_ind) {
                    /* Pure read->read buffer barrier (no writes, not COMMON/NO_ACCESS): skip safely */
                    if (!access_has_write(bb->AccessBefore) && !access_has_write(bb->AccessAfter) &&
                        bb->AccessBefore != D3D12_BARRIER_ACCESS_COMMON && bb->AccessAfter != D3D12_BARRIER_ACCESS_COMMON) {
                        count_barrier(&g_narrowed_barriers);
                        count_barrier(&g_skipped_barriers);
                        continue;
                    }
                    /* Pure compute-to-compute UAV->UAV buffer barrier: emit lightweight TYPE_UAV(res) */
                    if (bb->SyncBefore == D3D12_BARRIER_SYNC_COMPUTE_SHADING &&
                        bb->SyncAfter  == D3D12_BARRIER_SYNC_COMPUTE_SHADING &&
                        bb->AccessBefore == D3D12_BARRIER_ACCESS_UNORDERED_ACCESS &&
                        bb->AccessAfter  == D3D12_BARRIER_ACCESS_UNORDERED_ACCESS) {
                        count_barrier(&g_narrowed_barriers);
                        if (!buf_uav_res) buf_uav_res = bb->pResource;
                        continue;
                    }
                }
                if (is_rt || is_from_ind ||
                    sync_needs_alias(bb->SyncBefore) || sync_needs_alias(bb->SyncAfter) ||
                    access_needs_alias(bb->AccessBefore) || access_needs_alias(bb->AccessAfter) ||
                    access_has_write(bb->AccessBefore) || access_has_write(bb->AccessAfter)) {
                    if (!buf_alias_res) buf_alias_res = bb->pResource;
                } else {
                    count_barrier(&g_skipped_barriers);
                }
            }
        }
    }

    if (need_global_alias) {
        batch_push_aliasing(&batch, NULL, NULL);
    } else if (buf_alias_res) {
        batch_push_aliasing(&batch, buf_alias_res, buf_alias_res);
    } else if (need_global_uav) {
        batch_push_uav(&batch, NULL);
    } else if (buf_uav_res) {
        batch_push_uav(&batch, buf_uav_res);
    }

    /* Emit same-layout non-UAV texture write aliasing BEFORE any TYPE_TRANSITIONs */
    if (!need_global_alias) {
        for (UINT32 g = 0; g < NumBarrierGroups; ++g) {
            const D3D12_BARRIER_GROUP *grp = &pBarrierGroups[g];
            if (grp->Type != D3D12_BARRIER_TYPE_TEXTURE || !grp->pTextureBarriers) continue;
            for (UINT32 i = 0; i < grp->NumBarriers; ++i) {
                const D3D12_TEXTURE_BARRIER *tb = &grp->pTextureBarriers[i];
                if (!tb->pResource) continue;
                D3D12_RESOURCE_STATES sb = layout_to_state(tb->LayoutBefore);
                D3D12_RESOURCE_STATES sa = layout_to_state(tb->LayoutAfter);
                if (sb == sa && access_has_write(tb->AccessBefore)) {
                    int pure_uav_to_uav =
                        (((UINT32)tb->AccessBefore & (UINT32)D3D12_BARRIER_ACCESS_UNORDERED_ACCESS) != 0u) &&
                        (((UINT32)tb->AccessAfter & (UINT32)D3D12_BARRIER_ACCESS_UNORDERED_ACCESS) != 0u) &&
                        (((UINT32)tb->AccessBefore & ~(UINT32)D3D12_BARRIER_ACCESS_UNORDERED_ACCESS) == 0u);
                    if (!pure_uav_to_uav) {
                        batch_push_aliasing(&batch, tb->pResource, tb->pResource);
                    }
                }
            }
        }
    }

    /* Pass 2: emit exact INDIRECT_ARGUMENT (0x200) buffer transitions + all texture transitions */
    for (UINT32 g = 0; g < NumBarrierGroups; ++g) {
        const D3D12_BARRIER_GROUP *grp = &pBarrierGroups[g];
        if (grp->NumBarriers == 0) continue;

        if (grp->Type == D3D12_BARRIER_TYPE_BUFFER && grp->pBufferBarriers) {
            for (UINT32 i = 0; i < grp->NumBarriers; ++i) {
                const D3D12_BUFFER_BARRIER *bb = &grp->pBufferBarriers[i];
                if (!bb->pResource) continue;
                int is_to_ind = (((UINT32)bb->AccessAfter & (UINT32)D3D12_BARRIER_ACCESS_INDIRECT_ARGUMENT) != 0u) ||
                                (((UINT32)bb->SyncAfter & (UINT32)D3D12_BARRIER_SYNC_EXECUTE_INDIRECT) != 0u);
                if (is_to_ind) {
                    D3D12_RESOURCE_STATES sb = buffer_access_to_before_state(bb->AccessBefore);
                    batch_push_transition(&batch, bb->pResource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                          sb, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                    count_barrier(&g_emitted_ind_trans);
                    if (g_ind_bar_logged < 24) {
                        LONG n = InterlockedIncrement(&g_ind_bar_logged);
                        if (n <= 24) {
                            shim_log("IND-BAR #%ld: res=%p sync=0x%x->0x%x access=0x%x->0x%x emit=TRANS(0x%x->0x200)",
                                     (long)n, (void *)bb->pResource,
                                     (unsigned)bb->SyncBefore, (unsigned)bb->SyncAfter,
                                     (unsigned)bb->AccessBefore, (unsigned)bb->AccessAfter,
                                     (unsigned)sb);
                        }
                    }
                }
            }
        } else if (grp->Type == D3D12_BARRIER_TYPE_TEXTURE && grp->pTextureBarriers) {
            for (UINT32 i = 0; i < grp->NumBarriers; ++i) {
                const D3D12_TEXTURE_BARRIER *tb = &grp->pTextureBarriers[i];
                if (!tb->pResource) {
                    count_barrier(&g_skipped_barriers);
                    continue;
                }
                D3D12_RESOURCE_STATES sb = layout_to_state(tb->LayoutBefore);
                D3D12_RESOURCE_STATES sa = layout_to_state(tb->LayoutAfter);

                if (sb == sa) {
                    if (access_has_write(tb->AccessBefore)) {
                        int pure_uav_to_uav =
                            (((UINT32)tb->AccessBefore & (UINT32)D3D12_BARRIER_ACCESS_UNORDERED_ACCESS) != 0u) &&
                            (((UINT32)tb->AccessAfter & (UINT32)D3D12_BARRIER_ACCESS_UNORDERED_ACCESS) != 0u) &&
                            (((UINT32)tb->AccessBefore & ~(UINT32)D3D12_BARRIER_ACCESS_UNORDERED_ACCESS) == 0u);
                        if (pure_uav_to_uav) {
                            batch_push_uav(&batch, tb->pResource);
                        }
                        /* Non-UAV same-layout write already emitted TYPE_ALIASING in Pass 1 */
                    } else if (sb == D3D12_RESOURCE_STATE_UNORDERED_ACCESS ||
                               ((UINT32)tb->AccessAfter & (UINT32)D3D12_BARRIER_ACCESS_UNORDERED_ACCESS)) {
                        batch_push_uav(&batch, tb->pResource);
                    } else {
                        count_barrier(&g_skipped_barriers);
                    }
                    continue;
                }

                const D3D12_BARRIER_SUBRESOURCE_RANGE *sr = &tb->Subresources;
                if (sr->NumMipLevels == 0) {
                    /* IndexOrFirstMipLevel is either a direct subresource index or ALL_SUBRESOURCES (0xFFFFFFFF) */
                    batch_push_transition(&batch, tb->pResource, sr->IndexOrFirstMipLevel, sb, sa);
                } else {
                    D3D12_RESOURCE_DESC desc;
                    memset(&desc, 0, sizeof(desc));
                    tb->pResource->lpVtbl->GetDesc(tb->pResource, &desc);

                    UINT mip_levels = desc.MipLevels ? desc.MipLevels : 1u;
                    UINT array_size = (desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D)
                                      ? 1u : (desc.DepthOrArraySize ? desc.DepthOrArraySize : 1u);
                    UINT first_mip = sr->IndexOrFirstMipLevel;
                    UINT num_mips = sr->NumMipLevels;
                    if (first_mip + num_mips > mip_levels) {
                        num_mips = (first_mip < mip_levels) ? (mip_levels - first_mip) : 0u;
                    }
                    UINT first_slice = sr->FirstArraySlice;
                    UINT num_slices = sr->NumArraySlices ? sr->NumArraySlices : 1u;
                    if (first_slice + num_slices > array_size) {
                        num_slices = (first_slice < array_size) ? (array_size - first_slice) : 0u;
                    }
                    UINT first_plane = sr->FirstPlane;
                    UINT num_planes = sr->NumPlanes ? sr->NumPlanes : 1u;

                    if (first_mip == 0 && num_mips == mip_levels &&
                        first_slice == 0 && num_slices == array_size &&
                        first_plane == 0 && num_planes == 1) {
                        batch_push_transition(&batch, tb->pResource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, sb, sa);
                    } else {
                        for (UINT p = 0; p < num_planes; ++p) {
                            for (UINT a = 0; a < num_slices; ++a) {
                                for (UINT m = 0; m < num_mips; ++m) {
                                    UINT sub = (first_mip + m)
                                             + (first_slice + a) * mip_levels
                                             + (first_plane + p) * mip_levels * array_size;
                                    batch_push_transition(&batch, tb->pResource, sub, sb, sa);
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    batch_flush(&batch);
    inflight_leave(if_idx);

    if (g_shim_stats && (call_id <= 10 || (call_id % 50000) == 0)) {
        shim_log("Barrier() call #%lld (groups=%u) totals: trans=%lld ind_trans=%lld alias=%lld uav=%lld skip=%lld (glob=%lld buf=%lld to_ind=%lld[noacc=%lld copy=%lld uav=%lld])",
                 (long long)call_id, NumBarrierGroups,
                 (long long)g_emitted_transitions,
                 (long long)g_emitted_ind_trans,
                 (long long)g_emitted_aliasing,
                 (long long)g_emitted_uavs,
                 (long long)g_skipped_barriers,
                 (long long)g_global_bar_cnt,
                 (long long)g_buf_bar_total,
                 (long long)g_buf_bar_to_ind,
                 (long long)g_buf_bar_noacc_to_ind,
                 (long long)g_buf_bar_copy_to_ind,
                 (long long)g_buf_bar_uav_to_ind);
    }
}

static HookedCmdVtbl *find_cmd_vtbl(void **vtbl) {
    for (int i = 0; i < g_num_cmd_vtbls; ++i) {
        if (g_cmd_vtbls[i].shadow_vtbl == vtbl || g_cmd_vtbls[i].orig_vtbl == vtbl) {
            return &g_cmd_vtbls[i];
        }
    }
    return NULL;
}

static HookedQueueVtbl *find_queue_vtbl(void **vtbl) {
    for (int i = 0; i < g_num_queue_vtbls; ++i) {
        if (g_queue_vtbls[i].shadow_vtbl == vtbl || g_queue_vtbls[i].orig_vtbl == vtbl) {
            return &g_queue_vtbls[i];
        }
    }
    return NULL;
}

static int cmp_u32_idx(const void *a, const void *b) {
    int ia = *(const int *)a;
    int ib = *(const int *)b;
    uint32_t ha = g_pso_table[ia].h32;
    uint32_t hb = g_pso_table[ib].h32;
    if (ha < hb) return -1;
    if (ha > hb) return 1;
    return ia - ib;
}

static void dump_s2_psos(const char *tag) {
    uint32_t fam_filter = g_bisect_log_fam | g_bisect_skip_mask;
    if (fam_filter == 0u) fam_filter = 0xFFu;
    int indices[512];
    int n = 0;
    for (int i = 0; i < PSO_TABLE_SIZE; ++i) {
        if (g_pso_table[i].pso && g_pso_table[i].s2_hits > 0) {
            uint32_t pf = (uint32_t)g_pso_table[i].s2_fam;
            if ((pf & 0x02u) && g_pso_table[i].stage == 'C') pf |= 0x10u;
            if ((pf & 0x02u) && g_pso_table[i].stage != 'C') pf |= 0x20u;
            if ((pf & fam_filter) != 0u && n < 512) {
                indices[n++] = i;
            }
        }
    }
    if (n > 1) qsort(indices, (size_t)n, sizeof(int), cmp_u32_idx);
    shim_log("BISECT-PSOS[%s]: matched=%d (tracked=%ld s2_disp=%lld s2_ei=%lld s2_mesh=%lld s2_draw=%lld skips=%lld)",
             tag, n, (long)g_pso_tracked_count,
             (long long)g_s2_dispatch_calls, (long long)g_s2_ei_calls,
             (long long)g_s2_mesh_calls, (long long)g_s2_draw_calls,
             (long long)g_bisect_total_skips);
    int limit = (n > 120) ? 120 : n;
    for (int k = 0; k < limit; ++k) {
        PsoTrackEntry *e = &g_pso_table[indices[k]];
        shim_log("  S2-PSO[%d/%d] h32=0x%08x stage=%c len=%u ps=0x%08x(%u) fam=0x%x hits=%ld skips=%ld args=(%u,%u,%u)",
                 k + 1, n, (unsigned)e->h32, e->stage, (unsigned)e->main_len,
                 (unsigned)e->ps_h32, (unsigned)e->ps_len, (unsigned)e->s2_fam,
                 (long)e->s2_hits, (long)e->s2_skips,
                 (unsigned)e->last_a0, (unsigned)e->last_a1, (unsigned)e->last_a2);
    }
}

static void dump_ei_and_barrier_summary(const char *tag) {
    shim_log("EI-SUMMARY[%s]: total=%lld draw=%lld drawIdx=%lld disp=%lld mesh=%lld other=%lld | max1=%lld max2_25=%lld maxGt25=%lld counted=%lld untracked_pso=%lld | cl_tbl(used=%ld evict=%lld miss=%lld) sigs=%ld",
             tag,
             (long long)g_ei_total_calls,
             (long long)g_ei_by_type[0],
             (long long)g_ei_by_type[1],
             (long long)g_ei_by_type[2],
             (long long)g_ei_by_type[10],
             (long long)(g_ei_by_type[3] + g_ei_by_type[4] + g_ei_by_type[5] + g_ei_by_type[6] +
                         g_ei_by_type[7] + g_ei_by_type[8] + g_ei_by_type[9] + g_ei_by_type[11]),
             (long long)g_ei_max1, (long long)g_ei_max2_25, (long long)g_ei_max_gt25,
             (long long)g_ei_counted, (long long)g_ei_untracked_pso,
             (long)g_cl_table_used, (long long)g_cl_table_evicts, (long long)g_cl_table_misses,
             (long)g_sig_tracked_count);
    if (g_shim_stats) shim_log("BAR-SUMMARY[%s]: calls=%lld trans=%lld ind_trans=%lld alias=%lld uav=%lld skip=%lld | glob=%lld(alias=%lld uav=%lld) rt=%lld buf=%lld to_ind=%lld(noacc=%lld copy=%lld uav=%lld) copy_dst=%lld buf_uav=%lld",
             tag,
             (long long)g_barrier_calls, (long long)g_emitted_transitions,
             (long long)g_emitted_ind_trans, (long long)g_emitted_aliasing,
             (long long)g_emitted_uavs, (long long)g_skipped_barriers,
             (long long)g_global_bar_cnt, (long long)g_global_bar_alias, (long long)g_global_bar_uav,
             (long long)g_rt_bar_cnt, (long long)g_buf_bar_total,
             (long long)g_buf_bar_to_ind, (long long)g_buf_bar_noacc_to_ind,
             (long long)g_buf_bar_copy_to_ind, (long long)g_buf_bar_uav_to_ind,
             (long long)g_buf_bar_copy_dst, (long long)g_buf_bar_uav);
    int printed = 0;
    for (int i = 0; i < SIG_TABLE_SIZE && printed < 32; ++i) {
        SigTrackEntry *se = &g_sig_table[i];
        if (!se->sig) continue;
        printed++;
        shim_log("  CMDSIG[%d] ptr=%p type=%u(%s) stride=%u nArgs=%u root=%u | calls=%lld s2=%lld counted=%lld gt1=%lld gt25=%lld maxCnt=%ld",
                 printed, se->sig, (unsigned)se->primary_arg_type,
                 indirect_arg_type_name(se->primary_arg_type),
                 (unsigned)se->byte_stride, (unsigned)se->num_args, (unsigned)se->has_root_sig,
                 (long long)se->total_calls, (long long)se->s2_calls,
                 (long long)se->counted_calls, (long long)se->max_gt1_calls,
                 (long long)se->max_gt25_calls, (long)se->max_seen_count);
    }
}

/* Only Story's launcher supplies a private event path. It atomically publishes
 * the marker immediately before continuing the stopped game. A scheduler gap
 * alone never grants a new watchdog window. This function runs only after a
 * gap longer than the event's entire freshness window. */
static int story_resume_event(ULONGLONG *last_stamp) {
    WCHAR path[2048];
    DWORD len = GetEnvironmentVariableW(L"ETHANOL_RESUME_EVENT", path, ARRAYSIZE(path));
    if (len < 4 || len >= ARRAYSIZE(path) ||
        (path[0] != L'Z' && path[0] != L'z') || path[1] != L':' || path[2] != L'\\')
        return 0;
    WIN32_FILE_ATTRIBUTE_DATA attr;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &attr) ||
        (attr.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
        return 0;
    ULONGLONG stamp = ((ULONGLONG)attr.ftLastWriteTime.dwHighDateTime << 32)
                    | attr.ftLastWriteTime.dwLowDateTime;
    if (stamp <= *last_stamp) return 0;
    FILETIME wall;
    GetSystemTimePreciseAsFileTime(&wall);
    ULONGLONG current = ((ULONGLONG)wall.dwHighDateTime << 32) | wall.dwLowDateTime;
    if (stamp > current || current - stamp > 1500ULL * 10000ULL) return 0;
    *last_stamp = stamp;
    return 1;
}

static DWORD WINAPI Shim_StallMonitorThread(LPVOID param) {
    (void)param;
    LONG64 prev_ecl = -1;
    LONG64 prev_pso = 0;
    LONG64 prev_cfs = 0;
    LONG64 prev_mesh = 0;
    ULONGLONG ecl_unchanged_since = 0;
    ULONGLONG mesh_quiet_since = 0;
    ULONGLONG last_hb_ms = 0;
    ULONGLONG last_poll = GetTickCount64(), last_resume_stamp = 0, resume_floor = 0;
    int idle_dumped = 0;
    int survived_logged = 0;

    while (!InterlockedCompareExchange(&g_monitor_stop, 0, 0)) {
        Sleep(500);
        ULONGLONG now = GetTickCount64();
        LONG64 cur_ecl = g_ecl_calls;
        LONG64 cur_pso = g_pso_create_calls;
        LONG64 cur_cfs = g_check_feature_calls;
        LONG64 cur_mesh = g_dispatch_mesh_calls;

        if (now > last_poll && now - last_poll > 1500ULL && story_resume_event(&last_resume_stamp)) {
            resume_floor = now;
            if (ecl_unchanged_since) ecl_unchanged_since = now;
            if (mesh_quiet_since) mesh_quiet_since = now;
            prev_pso = cur_pso;
            prev_cfs = cur_cfs;
            idle_dumped = 0;
            shim_log("STORY-RESUME: acknowledged event after %llu ms monitor gap, watchdog active",
                     (unsigned long long)(now - last_poll));
        }
        last_poll = now;

        /* Arm Scene #2 cleanly during the intro->gameplay fade (zero mesh calls for >=1500 ms after Scene #1) */
        if (!g_scene2_armed) {
            if (g_bisect_immediate && cur_mesh >= 100) {
                g_scene2_armed = 1;
                g_scene2_armed_ms = now;
                shim_log("SCENE2: IMMEDIATE ARMED! (mesh=%lld ecl=%lld ei=%lld skip_mask=0x%x h32=[0x%08x..0x%08x])",
                         (long long)cur_mesh, (long long)cur_ecl, (long long)g_ei_total_calls,
                         (unsigned)g_bisect_skip_mask, (unsigned)g_bisect_hmin, (unsigned)g_bisect_hmax);
            } else {
                if (cur_mesh != prev_mesh) {
                    prev_mesh = cur_mesh;
                    mesh_quiet_since = now;
                } else if (cur_mesh >= 20000 && mesh_quiet_since > 0 && (now - mesh_quiet_since) >= 1500ULL) {
                    g_scene2_armed = 1;
                    g_scene2_armed_ms = now;
                    shim_log("SCENE2: ARMED! (mesh=%lld quiet=%llums ecl=%lld ei=%lld skip_mask=0x%x h32=[0x%08x..0x%08x])",
                             (long long)cur_mesh, (unsigned long long)(now - mesh_quiet_since),
                             (long long)cur_ecl, (long long)g_ei_total_calls,
                             (unsigned)g_bisect_skip_mask,
                             (unsigned)g_bisect_hmin, (unsigned)g_bisect_hmax);
                }
            }
        }
        if (g_scene2_armed && !survived_logged && g_scene2_armed_ms > 0 && (now - g_scene2_armed_ms) >= 18000ULL &&
            (ecl_unchanged_since == 0 || (now - ecl_unchanged_since) < 3000ULL)) {
            survived_logged = 1;
            shim_log("SCENE2-SURVIVED-18S: Scene #2 STILL ALIVE! ecl=%lld mesh=%lld ei=%lld skips=%lld",
                     (long long)cur_ecl, (long long)cur_mesh, (long long)g_ei_total_calls,
                     (long long)g_bisect_total_skips);
            dump_ei_and_barrier_summary("SURVIVED-18S");
            if (g_bisect_log_fam || g_bisect_skip_mask) {
                dump_s2_psos("SURVIVED");
            }
        }

        int in_3d = (cur_mesh > 0) || (g_shim_fast_path && g_ms_pso_seen >= 200 && cur_ecl >= 2000);
        ULONGLONG inflight_abort_ms = (g_gpu_stall_abort_s > 0)
            ? ((ULONGLONG)(in_3d ? g_gpu_stall_abort_s : (g_gpu_stall_abort_s + 10)) * 1000ULL)
            : 0ULL;
        for (int i = 0; i < MAX_INFLIGHT; ++i) {
            if (g_inflight[i].active) {
                const char *op = g_inflight[i].op;
                ULONGLONG st = g_inflight[i].start_ms;
                /* Do not touch the renderer thread's own start timestamp. */
                if (st < resume_floor) st = resume_floor;
                if (op && now >= st && (now - st) >= 3000ULL) {
                    ULONGLONG dur_ms = now - st;
                    if (g_inflight[i].last_warn_ms == 0 || (now - g_inflight[i].last_warn_ms) >= 5000ULL) {
                        g_inflight[i].last_warn_ms = now;
                        shim_log("STALL-WATCH: tid=%lu STUCK in %s for %llu ms (arg0=0x%llx arg1=0x%llx) | ecl=%lld sig=%lld wait=%lld close=%lld reset=%lld bar=%lld mesh=%lld skip_mesh=%lld skip_ei=%lld",
                                 (unsigned long)g_inflight[i].tid, op, (unsigned long long)dur_ms,
                                 (unsigned long long)g_inflight[i].arg0, (unsigned long long)g_inflight[i].arg1,
                                 (long long)cur_ecl, (long long)g_q_signal_calls, (long long)g_q_wait_calls,
                                 (long long)g_cmd_close_calls, (long long)g_cmd_reset_calls,
                                 (long long)g_barrier_calls, (long long)cur_mesh,
                                 (long long)g_skipped_noop_mesh_draws, (long long)g_skipped_noop_ei_draws);
                    }
                    if (inflight_abort_ms > 0 && dur_ms >= inflight_abort_ms) {
                        shim_log("ABORT-GUARD: tid=%lu stuck in %s for %llu ms (>= %llums limit, mesh=%lld) — self-terminating BEFORE macOS 40s WindowServer watchdog!",
                                 (unsigned long)g_inflight[i].tid, op, (unsigned long long)dur_ms,
                                 (unsigned long long)inflight_abort_ms, (long long)cur_mesh);
                        Sleep(50);
                        TerminateProcess(GetCurrentProcess(), 0xDEAD0011u);
                    }
                }
            }
        }

        if (in_3d) {
            if (last_hb_ms == 0 || (now - last_hb_ms) >= 5000ULL) {
                last_hb_ms = now;
                exc_report();
                aud_report();
                shim_log("HB3D: ecl=%lld sig=%lld wait=%lld close=%lld bar=%lld(ind=%lld alias=%lld g_uav=%lld rt=%lld) mesh=%lld ei=%lld(D=%lld DI=%lld C=%lld M=%lld cnt=%lld) skip_mesh=%lld skip_ei=%lld skip_cei=%lld ms_pack=%lld/%lld(z=%lld p=%lld sink=%lld wpack=%lld noop=%lld) bskips=%lld s2=%ld",
                         (long long)cur_ecl, (long long)g_q_signal_calls, (long long)g_q_wait_calls,
                         (long long)g_cmd_close_calls, (long long)g_barrier_calls,
                         (long long)g_emitted_ind_trans, (long long)g_emitted_aliasing,
                         (long long)g_global_bar_uav, (long long)g_rt_bar_cnt,
                         (long long)cur_mesh, (long long)g_ei_total_calls,
                         (long long)g_ei_by_type[0], (long long)g_ei_by_type[1],
                         (long long)g_ei_by_type[2], (long long)g_ei_by_type[10],
                         (long long)g_ei_counted,
                         (long long)g_skipped_noop_mesh_draws, (long long)g_skipped_noop_ei_draws,
                         (long long)g_skipped_noop_compute_ei,
                         (long long)g_ms_pso_packed, (long long)g_ms_pso_seen,
                         (long long)g_ms_pso_dead_zeroed, (long long)g_ms_pso_elems_pruned,
                         (long long)g_ms_pso_sunk, (long long)g_ms_pso_wpacked,
                         (long long)g_ms_pso_xpc_noop,
                         (long long)g_bisect_total_skips, (long)g_scene2_armed);
            }
            if (cur_ecl != prev_ecl) {
                prev_ecl = cur_ecl;
                prev_pso = cur_pso;
                prev_cfs = cur_cfs;
                ecl_unchanged_since = now;
                idle_dumped = 0;
            } else if (ecl_unchanged_since > 0) {
                ULONGLONG stall_ms = (now >= ecl_unchanged_since) ? (now - ecl_unchanged_since) : 0ULL;
                if (!idle_dumped && stall_ms >= 4000ULL) {
                    idle_dumped = 1;
                    HRESULT removed_hr = S_OK;
                    if (g_primary_device && g_primary_device->lpVtbl && g_primary_device->lpVtbl->GetDeviceRemovedReason) {
                        removed_hr = g_primary_device->lpVtbl->GetDeviceRemovedReason(g_primary_device);
                    }
                    shim_log("IDLE-STALL: ecl=%lld unchanged for %llu ms! removed=0x%08lx sig=%lld wait=%lld close=%lld bar=%lld mesh=%lld ei=%lld skip_mesh=%lld skip_ei=%lld skip_cei=%lld bskips=%lld",
                             (long long)cur_ecl, (unsigned long long)stall_ms,
                             (unsigned long)removed_hr,
                             (long long)g_q_signal_calls, (long long)g_q_wait_calls,
                             (long long)g_cmd_close_calls, (long long)g_barrier_calls, (long long)cur_mesh,
                             (long long)g_ei_total_calls,
                             (long long)g_skipped_noop_mesh_draws, (long long)g_skipped_noop_ei_draws,
                             (long long)g_skipped_noop_compute_ei, (long long)g_bisect_total_skips);
                    dump_ei_and_barrier_summary("STALL");
                    if (g_scene2_armed) {
                        dump_s2_psos("STALL");
                    }
                    LONG64 head = g_qevent_seq;
                    LONG64 first = (head > 80) ? (head - 80) : 1;
                    for (LONG64 s = first; s <= head; ++s) {
                        QEventRec r = g_qevents[(size_t)(s - 1) & (QEVENT_RING_SIZE - 1)];
                        if (r.seq != s) continue;
                        shim_log("  QEV#%lld t=-%llums tid=%lu %c q=%p ptr=%p val=%llu extra=%llu skipm=%llu",
                                 (long long)r.seq, (unsigned long long)(now >= r.ts_ms ? now - r.ts_ms : 0),
                                 (unsigned long)r.tid, r.op, r.q, r.arg_ptr,
                                 (unsigned long long)r.val, (unsigned long long)r.extra,
                                 (unsigned long long)r.extra2);
                    }
                    LONG nf = g_num_tracked_fences;
                    for (LONG fi = 0; fi < nf && fi < MAX_TRACKED_FENCES; ++fi) {
                        TrackedFence *tf = &g_tracked_fences[fi];
                        ULONGLONG age = (now >= tf->last_touch_ms) ? (now - tf->last_touch_ms) : 999999ULL;
                        /* Only query live GetCompletedValue on persistent active fences touched recently */
                        uint64_t comp = 0xFFFFFFFFFFFFFFFFULL;
                        if (age < 20000ULL && (tf->sig_count >= 5 || tf->wait_count >= 5)) {
                            comp = safe_fence_completed(tf->fence);
                        }
                        shim_log("  FENCE[%ld] %p age=%llums live_comp=%lld | sig(cnt=%lld q=%p val=%llu comp=%llu) | wait(cnt=%lld q=%p val=%llu comp=%llu)",
                                 (long)fi, (void *)tf->fence, (unsigned long long)age, (long long)comp,
                                 (long long)tf->sig_count, tf->last_sig_q, (unsigned long long)tf->last_sig_val, (unsigned long long)tf->last_sig_comp,
                                 (long long)tf->wait_count, tf->last_wait_q, (unsigned long long)tf->last_wait_val, (unsigned long long)tf->last_wait_comp);
                    }
                }
                if (g_gpu_stall_abort_s > 0 && stall_ms >= (ULONGLONG)g_gpu_stall_abort_s * 1000ULL) {
                    int stuck_fences = 0;
                    LONG first_stuck_fi = -1;
                    uint64_t first_comp = 0, first_sig = 0;
                    LONG nf = g_num_tracked_fences;
                    for (LONG fi = 0; fi < nf && fi < MAX_TRACKED_FENCES; ++fi) {
                        TrackedFence *tf = &g_tracked_fences[fi];
                        ULONGLONG age = (now >= tf->last_touch_ms) ? (now - tf->last_touch_ms) : 999999ULL;
                        if (age < 25000ULL && (tf->sig_count >= 5 || tf->wait_count >= 5) && tf->last_sig_val > 0) {
                            uint64_t comp = safe_fence_completed(tf->fence);
                            if (comp != 0xFFFFFFFFFFFFFFFFULL && comp < tf->last_sig_val) {
                                if (first_stuck_fi < 0) {
                                    first_stuck_fi = fi;
                                    first_comp = comp;
                                    first_sig = tf->last_sig_val;
                                }
                                stuck_fences++;
                            }
                        }
                    }
                    ULONGLONG hard_cap_ms = (ULONGLONG)(g_gpu_stall_abort_s + 5) * 1000ULL;
                    if (stuck_fences == 0 && (cur_pso != prev_pso || cur_cfs != prev_cfs)) {
                        prev_pso = cur_pso;
                        prev_cfs = cur_cfs;
                        ecl_unchanged_since = now;
                        idle_dumped = 0;
                        shim_log("PSO-WARMUP-ALIVE: pso_calls=%lld cfs_calls=%lld ecl=%lld stuck_fences=0 — extending stall window",
                                 (long long)cur_pso, (long long)cur_cfs, (long long)cur_ecl);
                    } else if (stuck_fences > 0 || stall_ms >= hard_cap_ms) {
                        shim_log("ABORT-GUARD: 3D GPU stall persisted %llu ms (limit=%ds hard_cap=%llums stuck_fences=%d FENCE[%ld]=%llu/%llu ecl=%lld mesh=%lld) — self-terminating BEFORE macOS 40s WindowServer watchdog!",
                                 (unsigned long long)stall_ms, g_gpu_stall_abort_s, (unsigned long long)hard_cap_ms,
                                 stuck_fences, (long)first_stuck_fi, (unsigned long long)first_comp, (unsigned long long)first_sig,
                                 (long long)cur_ecl, (long long)cur_mesh);
                        Sleep(50);
                        TerminateProcess(GetCurrentProcess(), 0xDEAD0010u);
                    }
                }
            }
        }
    }
    return 0;
}

static void ensure_stall_monitor(void) {
    if (InterlockedCompareExchange(&g_monitor_started, 1, 0) == 0) {
        HANDLE h = CreateThread(NULL, 0, Shim_StallMonitorThread, NULL, 0, NULL);
        if (h) CloseHandle(h);
    }
}

static HRESULT STDMETHODCALLTYPE Hook_CommandList_Close(ID3D12GraphicsCommandList *This) {
    HookedCmdVtbl *rec = find_cmd_vtbl(*(void ***)This);
    if (!rec || !rec->orig_close) return E_FAIL;
    InterlockedIncrement64(&g_cmd_close_calls);
    int idx = inflight_enter("CmdList::Close", (uint64_t)(uintptr_t)This, 0);
    HRESULT hr = rec->orig_close(This);
    inflight_leave(idx);
    if (FAILED(hr)) {
        shim_log("WARN: CmdList::Close(%p) FAILED hr=0x%08lx", (void *)This, (unsigned long)hr);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_CommandList_Reset(
    ID3D12GraphicsCommandList *This,
    ID3D12CommandAllocator *allocator,
    ID3D12PipelineState *initial_state
) {
    HookedCmdVtbl *rec = find_cmd_vtbl(*(void ***)This);
    if (!rec || !rec->orig_reset) return E_FAIL;
    InterlockedIncrement64(&g_cmd_reset_calls);
    int idx = inflight_enter("CmdList::Reset", (uint64_t)(uintptr_t)This, (uint64_t)(uintptr_t)allocator);
    HRESULT hr = rec->orig_reset(This, allocator, initial_state);
    inflight_leave(idx);
    if (SUCCEEDED(hr)) {
        cl_set_pso(This, initial_state);
    } else {
        shim_log("WARN: CmdList::Reset(%p, alloc=%p) FAILED hr=0x%08lx", (void *)This, (void *)allocator, (unsigned long)hr);
    }
    return hr;
}

static void STDMETHODCALLTYPE Hook_CommandList_SetPipelineState(
    ID3D12GraphicsCommandList *This,
    ID3D12PipelineState *pPipelineState
) {
    HookedCmdVtbl *rec = find_cmd_vtbl(*(void ***)This);
    if (!rec || !rec->orig_set_pso) return;
    cl_set_pso(This, pPipelineState);
    rec->orig_set_pso(This, pPipelineState);
}

static void STDMETHODCALLTYPE Hook_CommandList_DrawInstanced(
    ID3D12GraphicsCommandList *This,
    UINT VertexCountPerInstance,
    UINT InstanceCount,
    UINT StartVertexLocation,
    UINT StartInstanceLocation
) {
    HookedCmdVtbl *rec = find_cmd_vtbl(*(void ***)This);
    if (!rec || !rec->orig_draw) return;
    if (bisect_check_and_record(This, 0x08u, VertexCountPerInstance, InstanceCount, 0u)) return;
    rec->orig_draw(This, VertexCountPerInstance, InstanceCount, StartVertexLocation, StartInstanceLocation);
}

static void STDMETHODCALLTYPE Hook_CommandList_DrawIndexedInstanced(
    ID3D12GraphicsCommandList *This,
    UINT IndexCountPerInstance,
    UINT InstanceCount,
    UINT StartIndexLocation,
    INT BaseVertexLocation,
    UINT StartInstanceLocation
) {
    HookedCmdVtbl *rec = find_cmd_vtbl(*(void ***)This);
    if (!rec || !rec->orig_draw_indexed) return;
    if (bisect_check_and_record(This, 0x08u, IndexCountPerInstance, InstanceCount, 1u)) return;
    rec->orig_draw_indexed(This, IndexCountPerInstance, InstanceCount, StartIndexLocation, BaseVertexLocation, StartInstanceLocation);
}

static void STDMETHODCALLTYPE Hook_CommandList_Dispatch(
    ID3D12GraphicsCommandList *This,
    UINT x, UINT y, UINT z
) {
    HookedCmdVtbl *rec = find_cmd_vtbl(*(void ***)This);
    if (!rec || !rec->orig_dispatch) return;
    if (bisect_check_and_record(This, 0x01u, x, y, z)) return;
    rec->orig_dispatch(This, x, y, z);
}

static void STDMETHODCALLTYPE Hook_CommandList_ExecuteIndirect(
    ID3D12GraphicsCommandList *This,
    ID3D12CommandSignature *pCommandSignature,
    UINT MaxCommandCount,
    ID3D12Resource *pArgumentBuffer,
    UINT64 ArgumentBufferOffset,
    ID3D12Resource *pCountBuffer,
    UINT64 CountBufferOffset
) {
    HookedCmdVtbl *rec = find_cmd_vtbl(*(void ***)This);
    if (!rec || !rec->orig_exec_indirect) return;

    InterlockedIncrement64(&g_ei_total_calls);
    if (MaxCommandCount <= 1u) InterlockedIncrement64(&g_ei_max1);
    else if (MaxCommandCount <= 25u) InterlockedIncrement64(&g_ei_max2_25);
    else InterlockedIncrement64(&g_ei_max_gt25);
    if (pCountBuffer) InterlockedIncrement64(&g_ei_counted);

    SigTrackEntry *se = sig_lookup(pCommandSignature);
    uint32_t atype = (se && se->primary_arg_type <= 10u) ? se->primary_arg_type : 11u;
    InterlockedIncrement64(&g_ei_by_type[atype]);
    if (se) {
        InterlockedIncrement64(&se->total_calls);
        if (g_scene2_armed) InterlockedIncrement64(&se->s2_calls);
        if (pCountBuffer) InterlockedIncrement64(&se->counted_calls);
        if (MaxCommandCount > 1u) InterlockedIncrement64(&se->max_gt1_calls);
        if (MaxCommandCount > 25u) InterlockedIncrement64(&se->max_gt25_calls);
        LONG cur_max = se->max_seen_count;
        if ((LONG)MaxCommandCount > cur_max) {
            InterlockedCompareExchange(&se->max_seen_count, (LONG)MaxCommandCount, cur_max);
        }
    }
    void *bound_pso = cl_get_pso(This);
    if (!bound_pso || !pso_lookup(bound_pso)) {
        InterlockedIncrement64(&g_ei_untracked_pso);
    }

    if (bisect_check_and_record(This, 0x02u, MaxCommandCount, pCountBuffer ? 1u : 0u, (uint32_t)ArgumentBufferOffset)) return;
    rec->orig_exec_indirect(This, pCommandSignature, MaxCommandCount, pArgumentBuffer, ArgumentBufferOffset, pCountBuffer, CountBufferOffset);
}

static void STDMETHODCALLTYPE Hook_CommandList_DispatchMesh(
    ID3D12GraphicsCommandList6 *This,
    UINT x, UINT y, UINT z
) {
    HookedCmdVtbl *rec = find_cmd_vtbl(*(void ***)This);
    if (!rec || !rec->orig_dispatch_mesh) return;
    InterlockedIncrement64(&g_dispatch_mesh_calls);
    if (bisect_check_and_record(This, 0x04u, x, y, z)) return;
    rec->orig_dispatch_mesh(This, x, y, z);
}

static void STDMETHODCALLTYPE Hook_Queue_ExecuteCommandLists(
    ID3D12CommandQueue *This,
    UINT command_list_count,
    ID3D12CommandList *const *command_lists
) {
    HookedQueueVtbl *rec = find_queue_vtbl(*(void ***)This);
    if (!rec || !rec->orig_ecl) return;
    LONG64 n = InterlockedIncrement64(&g_ecl_calls);
    ULONGLONG t0 = GetTickCount64();
    int idx = inflight_enter("Queue::ExecuteCommandLists", (uint64_t)(uintptr_t)This, command_list_count);
    if (command_list_count >= 8 && InterlockedIncrement(&g_big_ecl_logged) <= 12) {
        shim_log("Queue::ExecuteCommandLists #%lld ENTER tid=%lu q=%p lists=%u (close=%lld bar=%lld mesh=%lld skip_noop_mesh=%lld skip_noop_ei=%lld)",
                 (long long)n, (unsigned long)GetCurrentThreadId(), (void *)This, command_list_count,
                 (long long)g_cmd_close_calls, (long long)g_barrier_calls, (long long)g_dispatch_mesh_calls,
                 (long long)g_skipped_noop_mesh_draws, (long long)g_skipped_noop_ei_draws);
    }
    LONG64 sm0 = g_skipped_noop_mesh_draws;
    rec->orig_ecl(This, command_list_count, command_lists);
    inflight_leave(idx);
    ULONGLONG dt = GetTickCount64() - t0;
    LONG64 sm_delta = g_skipped_noop_mesh_draws - sm0;
    record_qevent('E', (void *)This, NULL, (uint64_t)command_list_count, (uint64_t)dt, (uint64_t)(sm_delta > 0 ? sm_delta : 0));
    if (dt >= 500ULL || (command_list_count >= 8 && g_big_ecl_logged <= 12)) {
        shim_log("Queue::ExecuteCommandLists #%lld EXIT tid=%lu lists=%u dt=%llu ms",
                 (long long)n, (unsigned long)GetCurrentThreadId(), command_list_count, (unsigned long long)dt);
    }
}

static HRESULT STDMETHODCALLTYPE Hook_Queue_Signal(
    ID3D12CommandQueue *This,
    ID3D12Fence *fence,
    UINT64 value
) {
    HookedQueueVtbl *rec = find_queue_vtbl(*(void ***)This);
    if (!rec || !rec->orig_signal) return E_FAIL;
    InterlockedIncrement64(&g_q_signal_calls);
    int idx = inflight_enter("Queue::Signal", (uint64_t)(uintptr_t)fence, value);
    HRESULT hr = rec->orig_signal(This, fence, value);
    inflight_leave(idx);
    uint64_t comp = safe_fence_completed(fence);
    TrackedFence *tf = track_fence(fence);
    if (tf) {
        tf->last_sig_q = (void *)This;
        tf->last_sig_val = value;
        tf->last_sig_comp = comp;
        tf->last_touch_ms = GetTickCount64();
        InterlockedIncrement64(&tf->sig_count);
    }
    record_qevent('S', (void *)This, (void *)fence, value, comp, 0);
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_Queue_Wait(
    ID3D12CommandQueue *This,
    ID3D12Fence *fence,
    UINT64 value
) {
    HookedQueueVtbl *rec = find_queue_vtbl(*(void ***)This);
    if (!rec || !rec->orig_wait) return E_FAIL;
    InterlockedIncrement64(&g_q_wait_calls);
    int idx = inflight_enter("Queue::Wait", (uint64_t)(uintptr_t)fence, value);
    HRESULT hr = rec->orig_wait(This, fence, value);
    inflight_leave(idx);
    uint64_t comp = safe_fence_completed(fence);
    TrackedFence *tf = track_fence(fence);
    if (tf) {
        tf->last_wait_q = (void *)This;
        tf->last_wait_val = value;
        tf->last_wait_comp = comp;
        tf->last_touch_ms = GetTickCount64();
        InterlockedIncrement64(&tf->wait_count);
    }
    record_qevent('W', (void *)This, (void *)fence, value, comp, 0);
    return hr;
}

static void hook_queue_vtable_ptr(void *q_ptr) {
    if (!q_ptr) return;
    void **vtbl = *(void ***)q_ptr;
    if (!vtbl) return;

    EnterCriticalSection(&g_lock);
    for (int i = 0; i < g_num_queue_vtbls; ++i) {
        if (g_queue_vtbls[i].shadow_vtbl == vtbl) {
            LeaveCriticalSection(&g_lock);
            return;
        }
        if (g_queue_vtbls[i].orig_vtbl == vtbl) {
            *(void ***)q_ptr = g_queue_vtbls[i].shadow_vtbl;
            LeaveCriticalSection(&g_lock);
            return;
        }
    }
    if (g_num_queue_vtbls < MAX_HOOKED_VTBLS) {
        HookedQueueVtbl *rec = &g_queue_vtbls[g_num_queue_vtbls++];
        memset(rec, 0, sizeof(*rec));
        rec->orig_vtbl = vtbl;
        memcpy(rec->shadow_vtbl, vtbl, sizeof(rec->shadow_vtbl));
        rec->orig_ecl = (PFN_ExecuteCommandLists)vtbl[SLOT_Q_EXECUTE_COMMAND_LISTS];
        rec->orig_signal = (PFN_QueueSignal)vtbl[SLOT_Q_SIGNAL];
        rec->orig_wait = (PFN_QueueWait)vtbl[SLOT_Q_WAIT];
        rec->shadow_vtbl[SLOT_Q_EXECUTE_COMMAND_LISTS] = (void *)Hook_Queue_ExecuteCommandLists;
        rec->shadow_vtbl[SLOT_Q_SIGNAL] = (void *)Hook_Queue_Signal;
        rec->shadow_vtbl[SLOT_Q_WAIT] = (void *)Hook_Queue_Wait;
        *(void ***)q_ptr = rec->shadow_vtbl;
        shim_log("Shadow-hooked CommandQueue obj=%p orig_vtbl=%p -> shadow=%p (ECL=%p, Sig=%p, Wait=%p)",
                 q_ptr, (void *)vtbl, (void *)rec->shadow_vtbl,
                 (void *)rec->orig_ecl, (void *)rec->orig_signal, (void *)rec->orig_wait);
    }
    LeaveCriticalSection(&g_lock);
}

/*
 * Guard Apple D3DMetal 3.0's EncodeDispatchMesh & EncodeExecuteIndirect against no-op PSOs
 * (100% in-RAM via writable __DATA,_EncodeCommandMap; ZERO disk writes to CrossOver.app):
 *
 * In D3DMetal 3.0, EncodeDrawInstanced checks `if (!pso || pso->isNoOp) return;` (pso+0x28)
 * BOTH before and after GetRenderEncoder(), because GetRenderPipelineState() marks failed
 * Metal PSOs (e.g., "Total mesh size 34816 exceeds 32768" or XPC_ERROR_CONNECTION_INTERRUPTED)
 * with `pso->isNoOp = 1` without binding a MTLRenderPipelineState.
 *
 * EncodeDispatchMesh (0x1224e6) and graphics EncodeExecuteIndirect (0x126018) omitted that
 * check, calling -[AGXG17GRenderCommandEncoder drawMeshThreadgroups:...] with nil pipeline
 * state -> SIGSEGV at AGX::HWGeometryPipelineContext::drawMeshThreadgroups+0x33 (read 0x1012).
 *
 * These SysV-ABI wrappers use ONLY lock-free atomics (zero Win32/TEB calls) so they are
 * safe on both Wine threads and macOS GCD threads.
 */
/*
 * Offline-audited against D3DMetal 3.0 disassembly:
 *   - GetRenderEncoder (0x14697a) / SetRenderState (0x14e684): only compiles/binds PSO or
 *     re-opens the render encoder when enc->0x48 == NULL, enc->0x588 != 0 (pending resource
 *     flush), (state->0x8 & 0x3FFF) != 0 (dirty bits 0..13), or enc->0x63c != pso->0x32e
 *     (mesh/non-mesh inline-barrier transition). When none of those hold and pso->0x28 == 0,
 *     the valid MTLRenderPipelineState is already bound, so we skip the redundant pre-call
 *     to GetRenderEncoder and go straight to the original encoder (1 call instead of 2).
 *   - EncodeExecuteIndirect (0x126135..0x126143, 0x127082..0x12708a): when cmd->0x14 == 1,
 *     D3DMetal sets state[0x788] = 1; state->0x8 |= 2 BEFORE GetRenderEncoder and restores
 *     state[0x788] = 0; state->0x8 |= 2 on exit. We mirror that before our slow-path check
 *     and restore state[0x788] if we early-skip a no-op PSO so state never leaks!
 */
static void __attribute__((sysv_abi)) Safe_EncodeDispatchMesh(void *enc, void *cmd) {
    if (!enc || !g_orig_EncodeDispatchMesh || !g_orig_GetRenderEncoder) return;
    uint8_t *state = *(uint8_t **)((uint8_t *)enc + 0x20);
    if (!state) return;
    uint8_t *pso = *(uint8_t **)(state + 0x640);
    if (!pso || pso[0x28] != 0) {
        __sync_fetch_and_add(&g_skipped_noop_mesh_draws, 1);
        return;
    }
    void *cur_enc = *(void **)((uint8_t *)enc + 0x48);
    uint32_t dirty = *(uint32_t *)(state + 0x8);
    uint8_t needs_flush = *((uint8_t *)enc + 0x588);
    uint8_t last_mesh = *((uint8_t *)enc + 0x63c);
    if (!cur_enc || needs_flush || (dirty & 0x3FFFu) != 0u || last_mesh != pso[0x32e]) {
        void *render_enc = g_orig_GetRenderEncoder(enc, 0, 0, 0);
        state = *(uint8_t **)((uint8_t *)enc + 0x20);
        pso = state ? *(uint8_t **)(state + 0x640) : NULL;
        if (!render_enc || !pso || pso[0x28] != 0) {
            __sync_fetch_and_add(&g_skipped_noop_mesh_draws, 1);
            return;
        }
    }
    g_orig_EncodeDispatchMesh(enc, cmd);
}

static void __attribute__((sysv_abi)) Safe_EncodeExecuteIndirect(void *enc, void *cmd) {
    if (!enc || !cmd || !g_orig_EncodeExecuteIndirect || !g_orig_GetRenderEncoder) return;
    uint8_t *sig = *(uint8_t **)((uint8_t *)cmd + 0x20);
    uint32_t mask = sig ? (*(uint32_t *)(sig + 0xa0) & 0x607u) : 0u;
    if (mask != 0x4u) {
        /* Graphics / Mesh ExecuteIndirect: guard against no-op PSO just like EncodeDrawInstanced */
        uint8_t *state = *(uint8_t **)((uint8_t *)enc + 0x20);
        if (!state) return;
        uint8_t *pso = *(uint8_t **)(state + 0x640);
        if (!pso || pso[0x28] != 0) {
            __sync_fetch_and_add(&g_skipped_noop_ei_draws, 1);
            return;
        }
        int set_icb = (*(uint32_t *)((uint8_t *)cmd + 0x14) == 1u);
        uint8_t prev_788 = state[0x788];
        if (set_icb) {
            state[0x788] = 1;
            *(uint32_t *)(state + 0x8) |= 2u;
        }
        void *cur_enc = *(void **)((uint8_t *)enc + 0x48);
        uint32_t dirty = *(uint32_t *)(state + 0x8);
        uint8_t needs_flush = *((uint8_t *)enc + 0x588);
        uint8_t last_mesh = *((uint8_t *)enc + 0x63c);
        if (!cur_enc || needs_flush || (dirty & 0x3FFFu) != 0u || last_mesh != pso[0x32e]) {
            void *render_enc = g_orig_GetRenderEncoder(enc, 0, 0, 0);
            state = *(uint8_t **)((uint8_t *)enc + 0x20);
            pso = state ? *(uint8_t **)(state + 0x640) : NULL;
            if (!render_enc || !pso || pso[0x28] != 0) {
                if (set_icb && state) {
                    state[0x788] = prev_788;
                    *(uint32_t *)(state + 0x8) |= 2u;
                }
                __sync_fetch_and_add(&g_skipped_noop_ei_draws, 1);
                return;
            }
        }
    } else {
        /* Compute ExecuteIndirect: also guard against NULL / no-op compute PSO */
        uint8_t *cstate = *(uint8_t **)((uint8_t *)enc + 0x28);
        uint8_t *cpso = cstate ? *(uint8_t **)(cstate + 0x10) : NULL;
        if (!cpso || cpso[0x28] != 0) {
            __sync_fetch_and_add(&g_skipped_noop_compute_ei, 1);
            return;
        }
    }
    g_orig_EncodeExecuteIndirect(enc, cmd);
}

/*
 * D3DMetal 4.0b4 (Metal 3 MTL backend, D3DM_MTL4=0) wrappers:
 * Verified byte-for-byte against Apple GPTK 4.0 beta 4 x86_64 D3DMetal disassembly:
 *   _EncodeCommandMap (0x4de1b0): [56]=0x25de00 (EncodeDispatchMesh), [61]=0x25f52e (EncodeExecuteIndirect)
 *   GetRenderEncoder = 0x29f5dc
 *   enc->renderState = +0x20, enc->cur_enc = +0x48, enc->needs_flush = +0x598
 *   state->dirty = +0x8, state->currentGraphicsPSO = +0x648, state->icb = +0x798
 *   sig->mask = +0x90, pso->isNoOp = +0x28
 */
static void __attribute__((sysv_abi)) Safe_EncodeDispatchMesh_V4(void *enc, void *cmd) {
    if (!enc || !g_orig_EncodeDispatchMesh || !g_orig_GetRenderEncoder) return;
    uint8_t *state = *(uint8_t **)((uint8_t *)enc + 0x20);
    if (!state) return;
    uint8_t *pso = *(uint8_t **)(state + 0x648);
    if (!pso || pso[0x28] != 0) {
        __sync_fetch_and_add(&g_skipped_noop_mesh_draws, 1);
        return;
    }
    void *cur_enc = *(void **)((uint8_t *)enc + 0x48);
    uint32_t dirty = *(uint32_t *)(state + 0x8);
    uint8_t needs_flush = *((uint8_t *)enc + 0x598);
    if (!cur_enc || needs_flush || (dirty & 0x3FFFu) != 0u) {
        void *render_enc = g_orig_GetRenderEncoder(enc, 0, 0, 0);
        state = *(uint8_t **)((uint8_t *)enc + 0x20);
        pso = state ? *(uint8_t **)(state + 0x648) : NULL;
        if (!render_enc || !pso || pso[0x28] != 0) {
            __sync_fetch_and_add(&g_skipped_noop_mesh_draws, 1);
            return;
        }
    }
    g_orig_EncodeDispatchMesh(enc, cmd);
}

static void __attribute__((sysv_abi)) Safe_EncodeExecuteIndirect_V4(void *enc, void *cmd) {
    if (!enc || !cmd || !g_orig_EncodeExecuteIndirect || !g_orig_GetRenderEncoder) return;
    uint8_t *sig = *(uint8_t **)((uint8_t *)cmd + 0x20);
    uint32_t mask = sig ? (*(uint32_t *)(sig + 0x90) & 0x607u) : 0u;
    if (mask != 0x4u) {
        uint8_t *state = *(uint8_t **)((uint8_t *)enc + 0x20);
        if (!state) return;
        uint8_t *pso = *(uint8_t **)(state + 0x648);
        if (!pso || pso[0x28] != 0) {
            __sync_fetch_and_add(&g_skipped_noop_ei_draws, 1);
            return;
        }
        int set_icb = (*(uint32_t *)((uint8_t *)cmd + 0x14) == 1u);
        uint8_t prev_icb = state[0x798];
        if (set_icb) {
            state[0x798] = 1;
            *(uint32_t *)(state + 0x8) |= 2u;
        }
        void *cur_enc = *(void **)((uint8_t *)enc + 0x48);
        uint32_t dirty = *(uint32_t *)(state + 0x8);
        uint8_t needs_flush = *((uint8_t *)enc + 0x598);
        if (!cur_enc || needs_flush || (dirty & 0x3FFFu) != 0u) {
            void *render_enc = g_orig_GetRenderEncoder(enc, 0, 0, 0);
            state = *(uint8_t **)((uint8_t *)enc + 0x20);
            pso = state ? *(uint8_t **)(state + 0x648) : NULL;
            if (!render_enc || !pso || pso[0x28] != 0) {
                if (set_icb && state) {
                    state[0x798] = prev_icb;
                    *(uint32_t *)(state + 0x8) |= 2u;
                }
                __sync_fetch_and_add(&g_skipped_noop_ei_draws, 1);
                return;
            }
        }
    } else {
        uint8_t *cstate = *(uint8_t **)((uint8_t *)enc + 0x28);
        uint8_t *cpso = cstate ? *(uint8_t **)(cstate + 0x10) : NULL;
        if (!cpso || cpso[0x28] != 0) {
            __sync_fetch_and_add(&g_skipped_noop_compute_ei, 1);
            return;
        }
    }
    g_orig_EncodeExecuteIndirect(enc, cmd);
}

static inline int pso_is_noop_com(void *com_pso) {
    if (!com_pso) return 0;
    const uint8_t *p = (const uint8_t *)com_pso;
    if (g_d3dmetal_ver == 3) {
        /* D3DMetal 3.0: embedded D3DMGraphicsPipelineState at +0x78; isNoOp at +0x28 */
        return p[0x78 + 0x28] != 0u;
    }
    if (g_d3dmetal_ver == 4 || g_d3dmetal_ver == 41) {
        /* D3DMetal 4.0b4: COM ptr = class + 0x10; heap D3DMGraphicsPipelineState* at class+0x68 => COM+0x58 */
        const uint8_t *d3dm_pso = *(const uint8_t *const *)(p + 0x58);
        return (d3dm_pso && d3dm_pso[0x28] != 0u) ? 1 : 0;
    }
    return 0;
}

static void patch_d3dmetal_noop_mesh_guard(void *orig_close, void *orig_dispatch_mesh) {
    if (g_d3dmetal_mesh_checked || !orig_close || !orig_dispatch_mesh) return;
    g_d3dmetal_mesh_checked = 1;

    uintptr_t close_addr = (uintptr_t)orig_close;
    uintptr_t mesh_addr = (uintptr_t)orig_dispatch_mesh;
    uintptr_t delta = mesh_addr - close_addr;

    /* 1. D3DMetal 3.0 (CrossOver 26.3 / GPTK 3.0): Close=0x1630e6, DispatchMesh=0x16ccea */
    if (delta == (0x16CCEAU - 0x1630E6U)) {
        BYTE *base = (BYTE *)(close_addr - 0x1630E6ULL);
        void **slot_mesh = (void **)(base + 0x38C858ULL); /* _EncodeCommandMap[53] */
        void **slot_ei   = (void **)(base + 0x38C888ULL); /* _EncodeCommandMap[59] */
        void *expect_mesh = (void *)(base + 0x1224E6ULL); /* EncodeDispatchMesh */
        void *expect_ei   = (void *)(base + 0x126018ULL); /* EncodeExecuteIndirect */

        if (*slot_mesh != expect_mesh || *slot_ei != expect_ei) {
            shim_log("D3DMetal 3.0 no-op mesh guard: _EncodeCommandMap mismatch (mesh=%p!=%p ei=%p!=%p) — skipped",
                     *slot_mesh, expect_mesh, *slot_ei, expect_ei);
            return;
        }

        g_orig_GetRenderEncoder = (PFN_D3DM_GetRenderEncoder)(base + 0x14697AULL);
        g_orig_EncodeDispatchMesh = (PFN_D3DM_EncodeCmd)expect_mesh;
        g_orig_EncodeExecuteIndirect = (PFN_D3DM_EncodeCmd)expect_ei;

        *slot_mesh = (void *)Safe_EncodeDispatchMesh;
        *slot_ei = (void *)Safe_EncodeExecuteIndirect;
        g_d3dmetal_ver = 3;
        g_d3dmetal_mesh_patched = 1;

        shim_log("D3DMetal 3.0 no-op mesh guard: APPLIED at d3dmetal_base=%p (_EncodeCommandMap[53]=%p -> Safe_EncodeDispatchMesh, [59]=%p -> Safe_EncodeExecuteIndirect)",
                 (void *)base, expect_mesh, expect_ei);
        return;
    }

    /* 2. D3DMetal 4.0b4 Metal 3 backend (MTL): main or Thn104 vtable */
    if (delta == (0x1835D0U - 0x174F52U) || delta == (0x183794U - 0x177080U)) {
        uintptr_t close_rva = (delta == (0x1835D0U - 0x174F52U)) ? 0x174F52ULL : 0x177080ULL;
        BYTE *base = (BYTE *)(close_addr - close_rva);
        void **slot_mesh = (void **)(base + 0x4DE370ULL); /* _EncodeCommandMap[56] */
        void **slot_ei   = (void **)(base + 0x4DE398ULL); /* _EncodeCommandMap[61] */
        const uint8_t *expect_mesh = (const uint8_t *)(base + 0x25DE00ULL);
        const uint8_t *expect_ei   = (const uint8_t *)(base + 0x25F52EULL);

        static const uint8_t kMeshPrologue[17] = {
            0xE9, 0x00, 0x00, 0x00, 0x00,
            0x41, 0x56, 0x53, 0x48, 0x81, 0xEC, 0xA8, 0x00, 0x00, 0x00, 0x49, 0x89
        };
        static const uint8_t kEiPrologue[17] = {
            0xE9, 0x00, 0x00, 0x00, 0x00,
            0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x81
        };

        if (*slot_mesh != (void *)expect_mesh || *slot_ei != (void *)expect_ei ||
            memcmp(expect_mesh, kMeshPrologue, sizeof(kMeshPrologue)) != 0 ||
            memcmp(expect_ei, kEiPrologue, sizeof(kEiPrologue)) != 0) {
            shim_log("D3DMetal 4.0b4 MTL no-op mesh guard: slot/prologue mismatch (mesh=%p!=%p ei=%p!=%p) — skipped",
                     *slot_mesh, (const void *)expect_mesh, *slot_ei, (const void *)expect_ei);
            return;
        }

        g_orig_GetRenderEncoder = (PFN_D3DM_GetRenderEncoder)(base + 0x29F5DCULL);
        g_orig_EncodeDispatchMesh = (PFN_D3DM_EncodeCmd)(const void *)expect_mesh;
        g_orig_EncodeExecuteIndirect = (PFN_D3DM_EncodeCmd)(const void *)expect_ei;

        *slot_mesh = (void *)Safe_EncodeDispatchMesh_V4;
        *slot_ei = (void *)Safe_EncodeExecuteIndirect_V4;
        g_d3dmetal_ver = 4;
        g_d3dmetal_mesh_patched = 1;

        shim_log("D3DMetal 4.0b4 MTL no-op mesh guard: APPLIED at d3dmetal_base=%p (_EncodeCommandMap[56]=%p -> Safe_EncodeDispatchMesh_V4, [61]=%p -> Safe_EncodeExecuteIndirect_V4)",
                 (void *)base, (const void *)expect_mesh, (const void *)expect_ei);
        return;
    }

    /* 3. D3DMetal 4.0b4 Metal 4 backend (MPL, D3DM_MTL4=1): Apple natively guards pso->isNoOp at 0x169a59! */
    if (delta == (0x1699DAU - 0x159B96U) || delta == (0x169B20U - 0x15D122U)) {
        g_d3dmetal_ver = 41;
        g_d3dmetal_mesh_patched = 0;
        shim_log("D3DMetal 4.0b4 MPL (Metal 4) detected (delta=0x%llx): native DispatchMesh isNoOp guard active — skipping _EncodeCommandMap patch, enabling V4 COM+0x58 isNoOp check",
                 (unsigned long long)delta);
        return;
    }

    shim_log("D3DMetal no-op mesh guard: unrecognized offset delta (0x%llx) — skipped safely",
             (unsigned long long)delta);
}

static void hook_cmdlist_vtable_ptr(void *cl_ptr) {
    if (!cl_ptr) return;
    void **vtbl = *(void ***)cl_ptr;
    if (!vtbl) return;

    EnterCriticalSection(&g_lock);
    for (int i = 0; i < g_num_cmd_vtbls; ++i) {
        if (g_cmd_vtbls[i].shadow_vtbl == vtbl) {
            LeaveCriticalSection(&g_lock);
            return;
        }
        if (g_cmd_vtbls[i].orig_vtbl == vtbl) {
            *(void ***)cl_ptr = g_cmd_vtbls[i].shadow_vtbl;
            LeaveCriticalSection(&g_lock);
            return;
        }
    }
    if (g_num_cmd_vtbls < MAX_HOOKED_VTBLS) {
        HookedCmdVtbl *rec = &g_cmd_vtbls[g_num_cmd_vtbls++];
        memset(rec, 0, sizeof(*rec));
        rec->orig_vtbl = vtbl;
        memcpy(rec->shadow_vtbl, vtbl, sizeof(rec->shadow_vtbl));
        rec->orig_close = (PFN_CmdClose)vtbl[SLOT_CMD_CLOSE];
        rec->orig_reset = (PFN_CmdReset)vtbl[SLOT_CMD_RESET];
        rec->orig_draw = (PFN_DrawInstanced)vtbl[SLOT_CMD_DRAW_INSTANCED];
        rec->orig_draw_indexed = (PFN_DrawIndexedInstanced)vtbl[SLOT_CMD_DRAW_INDEXED_INSTANCED];
        rec->orig_dispatch = (PFN_Dispatch)vtbl[SLOT_CMD_DISPATCH];
        rec->orig_set_pso = (PFN_SetPipelineState)vtbl[SLOT_CMD_SET_PIPELINE_STATE];
        rec->orig_exec_indirect = (PFN_ExecuteIndirect)vtbl[SLOT_CMD_EXECUTE_INDIRECT];
        rec->orig_dispatch_mesh = (PFN_DispatchMesh)vtbl[SLOT_CMD6_DISPATCH_MESH];
        rec->orig_barrier = (PFN_Barrier)vtbl[SLOT_CMD7_BARRIER];
        patch_d3dmetal_noop_mesh_guard((void *)rec->orig_close, (void *)rec->orig_dispatch_mesh);
        int diag_active = (g_bisect_skip_mask || g_bisect_log_fam || g_skip_h32) ? 1 : 0;
        int fast_path = (g_shim_fast_path && !diag_active) ? 1 : 0;
        int hook_barrier = (!g_native_enhanced_barriers || g_force_emu_eb) ? 1 : 0;
        if (fast_path && !hook_barrier) {
            shim_log("Shadow-hooked CommandList7 obj=%p orig_vtbl=%p -> fast_path=1 (0 cmdlist hooks!, native_eb=1)",
                     cl_ptr, (void *)vtbl);
        } else {
            if (!fast_path) {
                rec->shadow_vtbl[SLOT_CMD_CLOSE] = (void *)Hook_CommandList_Close;
                rec->shadow_vtbl[SLOT_CMD_RESET] = (void *)Hook_CommandList_Reset;
                if (rec->orig_set_pso) rec->shadow_vtbl[SLOT_CMD_SET_PIPELINE_STATE] = (void *)Hook_CommandList_SetPipelineState;
                if (rec->orig_exec_indirect) rec->shadow_vtbl[SLOT_CMD_EXECUTE_INDIRECT] = (void *)Hook_CommandList_ExecuteIndirect;
                if (diag_active) {
                    if (rec->orig_draw) rec->shadow_vtbl[SLOT_CMD_DRAW_INSTANCED] = (void *)Hook_CommandList_DrawInstanced;
                    if (rec->orig_draw_indexed) rec->shadow_vtbl[SLOT_CMD_DRAW_INDEXED_INSTANCED] = (void *)Hook_CommandList_DrawIndexedInstanced;
                    if (rec->orig_dispatch) rec->shadow_vtbl[SLOT_CMD_DISPATCH] = (void *)Hook_CommandList_Dispatch;
                }
                if (rec->orig_dispatch_mesh) {
                    rec->shadow_vtbl[SLOT_CMD6_DISPATCH_MESH] = (void *)Hook_CommandList_DispatchMesh;
                }
            }
            if (hook_barrier) {
                rec->shadow_vtbl[SLOT_CMD7_BARRIER] = (void *)Hook_CommandList_Barrier;
            }
            *(void ***)cl_ptr = rec->shadow_vtbl;
            shim_log("Shadow-hooked CommandList7 obj=%p orig_vtbl=%p -> shadow=%p (Close=%p, Reset=%p, Mesh=%p, Barrier=%p, native_eb=%d, fast_path=%d)",
                     cl_ptr, (void *)vtbl, (void *)rec->shadow_vtbl,
                     (void *)rec->orig_close, (void *)rec->orig_reset,
                     (void *)rec->orig_dispatch_mesh, (void *)rec->orig_barrier,
                     !hook_barrier, fast_path);
        }
    }
    LeaveCriticalSection(&g_lock);
}

static void hook_cmdlist_object(void *cl_obj) {
    if (!cl_obj) return;
    IUnknown *unk = (IUnknown *)cl_obj;
    ID3D12GraphicsCommandList7 *cl7 = NULL;
    HRESULT hr = unk->lpVtbl->QueryInterface(unk, &kIID_ID3D12GraphicsCommandList7, (void **)&cl7);
    if (SUCCEEDED(hr) && cl7) {
        hook_cmdlist_vtable_ptr(cl7);
        if ((void *)cl7 != cl_obj) {
            hook_cmdlist_vtable_ptr(cl_obj);
        }
        cl7->lpVtbl->Release(cl7);
    } else {
        shim_log("WARN: CommandList QueryInterface(ID3D12GraphicsCommandList7) failed hr=0x%08lx", (unsigned long)hr);
    }
}

static HookedDevVtbl *find_dev_vtbl(void **vtbl) {
    for (int i = 0; i < g_num_dev_vtbls; ++i) {
        if (g_dev_vtbls[i].shadow_vtbl == vtbl || g_dev_vtbls[i].orig_vtbl == vtbl) {
            return &g_dev_vtbls[i];
        }
    }
    return NULL;
}

static HRESULT STDMETHODCALLTYPE Hook_CheckFeatureSupport(
    ID3D12Device *This,
    D3D12_FEATURE Feature,
    void *pFeatureSupportData,
    UINT FeatureSupportDataSize
) {
    void **vtbl = *(void ***)This;
    HookedDevVtbl *rec = find_dev_vtbl(vtbl);
    if (!rec || !rec->orig_check) return E_FAIL;
    LONG64 cfs_n = InterlockedIncrement64(&g_check_feature_calls);

    HRESULT hr = rec->orig_check(This, Feature, pFeatureSupportData, FeatureSupportDataSize);

    if (Feature == D3D12_FEATURE_D3D12_OPTIONS12 &&
        pFeatureSupportData && FeatureSupportDataSize >= sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS12)) {
        D3D12_FEATURE_DATA_D3D12_OPTIONS12 *o12 = (D3D12_FEATURE_DATA_D3D12_OPTIONS12 *)pFeatureSupportData;
        if (SUCCEEDED(hr) && o12->EnhancedBarriersSupported && !g_force_emu_eb) {
            g_native_enhanced_barriers = 1;
            shim_log("CheckFeatureSupport(OPTIONS12, sz=%u) hr=0x%08lx real: MSPrims=%d EnhancedBarriers=TRUE RelaxedFmt=%d -> NATIVE-EB=1 (passing Barrier() through natively!)",
                     FeatureSupportDataSize, (unsigned long)hr,
                     (int)o12->MSPrimitivesPipelineStatisticIncludesCulledPrimitives,
                     (int)o12->RelaxedFormatCastingSupported);
            return hr;
        }
        shim_log("CheckFeatureSupport(OPTIONS12, sz=%u) hr=0x%08lx real: MSPrims=%d EnhancedBarriers=%d RelaxedFmt=%d -> NATIVE-EB=0 (overriding EnhancedBarriers=TRUE with 2-pass emulation)",
                 FeatureSupportDataSize, (unsigned long)hr,
                 (int)o12->MSPrimitivesPipelineStatisticIncludesCulledPrimitives,
                 (int)o12->EnhancedBarriersSupported,
                 (int)o12->RelaxedFormatCastingSupported);
        if (FAILED(hr)) {
            memset(o12, 0, FeatureSupportDataSize);
            hr = S_OK;
        }
        o12->EnhancedBarriersSupported = TRUE;
        return hr;
    }

    if (cfs_n <= 40 && SUCCEEDED(hr) && pFeatureSupportData) {
        if (Feature == D3D12_FEATURE_SHADER_MODEL && FeatureSupportDataSize >= sizeof(D3D12_FEATURE_DATA_SHADER_MODEL)) {
            D3D12_FEATURE_DATA_SHADER_MODEL *sm = (D3D12_FEATURE_DATA_SHADER_MODEL *)pFeatureSupportData;
            shim_log("CheckFeatureSupport(SHADER_MODEL) hr=0x%08lx HighestShaderModel=0x%x", (unsigned long)hr, (unsigned)sm->HighestShaderModel);
        } else if (Feature == D3D12_FEATURE_D3D12_OPTIONS && FeatureSupportDataSize >= sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS)) {
            D3D12_FEATURE_DATA_D3D12_OPTIONS *o = (D3D12_FEATURE_DATA_D3D12_OPTIONS *)pFeatureSupportData;
            shim_log("CheckFeatureSupport(OPTIONS) hr=0x%08lx BindingTier=%d TiledTier=%d HeapTier=%d ConservativeRaster=%d ROV=%d",
                     (unsigned long)hr, (int)o->ResourceBindingTier, (int)o->TiledResourcesTier,
                     (int)o->ResourceHeapTier, (int)o->ConservativeRasterizationTier, (int)o->ROVsSupported);
        } else if (Feature == D3D12_FEATURE_D3D12_OPTIONS1 && FeatureSupportDataSize >= sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS1)) {
            D3D12_FEATURE_DATA_D3D12_OPTIONS1 *o1 = (D3D12_FEATURE_DATA_D3D12_OPTIONS1 *)pFeatureSupportData;
            shim_log("CheckFeatureSupport(OPTIONS1) hr=0x%08lx WaveOps=%d WaveMin=%u WaveMax=%u Int64=%d",
                     (unsigned long)hr, (int)o1->WaveOps, o1->WaveLaneCountMin, o1->WaveLaneCountMax, (int)o1->Int64ShaderOps);
        } else if (Feature == D3D12_FEATURE_D3D12_OPTIONS4 && FeatureSupportDataSize >= sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS4)) {
            D3D12_FEATURE_DATA_D3D12_OPTIONS4 *o4 = (D3D12_FEATURE_DATA_D3D12_OPTIONS4 *)pFeatureSupportData;
            shim_log("CheckFeatureSupport(OPTIONS4) hr=0x%08lx Native16Bit=%d",
                     (unsigned long)hr, (int)o4->Native16BitShaderOpsSupported);
        } else if (Feature == D3D12_FEATURE_D3D12_OPTIONS5 && FeatureSupportDataSize >= sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS5)) {
            D3D12_FEATURE_DATA_D3D12_OPTIONS5 *o5 = (D3D12_FEATURE_DATA_D3D12_OPTIONS5 *)pFeatureSupportData;
            shim_log("CheckFeatureSupport(OPTIONS5) hr=0x%08lx RaytracingTier=%d RenderPassesTier=%d",
                     (unsigned long)hr, (int)o5->RaytracingTier, (int)o5->RenderPassesTier);
        } else if (Feature == D3D12_FEATURE_D3D12_OPTIONS7 && FeatureSupportDataSize >= sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS7)) {
            D3D12_FEATURE_DATA_D3D12_OPTIONS7 *o7 = (D3D12_FEATURE_DATA_D3D12_OPTIONS7 *)pFeatureSupportData;
            shim_log("CheckFeatureSupport(OPTIONS7) hr=0x%08lx MeshShaderTier=%d SamplerFeedbackTier=%d",
                     (unsigned long)hr, (int)o7->MeshShaderTier, (int)o7->SamplerFeedbackTier);
        } else if (Feature == D3D12_FEATURE_ARCHITECTURE1 && FeatureSupportDataSize >= sizeof(D3D12_FEATURE_DATA_ARCHITECTURE1)) {
            D3D12_FEATURE_DATA_ARCHITECTURE1 *a1 = (D3D12_FEATURE_DATA_ARCHITECTURE1 *)pFeatureSupportData;
            shim_log("CheckFeatureSupport(ARCHITECTURE1) hr=0x%08lx UMA=%d CacheCoherentUMA=%d TileBased=%d",
                     (unsigned long)hr, (int)a1->UMA, (int)a1->CacheCoherentUMA, (int)a1->TileBasedRenderer);
        } else if (cfs_n <= 40 && Feature != D3D12_FEATURE_FORMAT_SUPPORT &&
                   Feature != D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS &&
                   Feature != D3D12_FEATURE_FORMAT_INFO) {
            shim_log("CheckFeatureSupport(%s=%u, sz=%u) hr=0x%08lx",
                     feature_name((UINT)Feature), (UINT)Feature, FeatureSupportDataSize, (unsigned long)hr);
        }
    } else if (cfs_n <= 40 && Feature != D3D12_FEATURE_FORMAT_SUPPORT &&
               Feature != D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS &&
               Feature != D3D12_FEATURE_FORMAT_INFO) {
        shim_log("CheckFeatureSupport(%s=%u, sz=%u) FAILED hr=0x%08lx",
                 feature_name((UINT)Feature), (UINT)Feature, FeatureSupportDataSize, (unsigned long)hr);
    }

    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_CreateCommandQueue(
    ID3D12Device *This,
    const D3D12_COMMAND_QUEUE_DESC *desc,
    REFIID riid,
    void **command_queue
) {
    void **vtbl = *(void ***)This;
    HookedDevVtbl *rec = find_dev_vtbl(vtbl);
    if (!rec || !rec->orig_create_q) return E_FAIL;

    HRESULT hr = rec->orig_create_q(This, desc, riid, command_queue);
    if (SUCCEEDED(hr) && command_queue && *command_queue) {
        if (!g_primary_device) g_primary_device = This;
        shim_log("CreateCommandQueue(type=%d prio=%d flags=0x%x) -> %p",
                 desc ? (int)desc->Type : -1, desc ? (int)desc->Priority : 0,
                 desc ? (unsigned)desc->Flags : 0, *command_queue);
        hook_queue_vtable_ptr(*command_queue);
        ensure_stall_monitor();
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_CreateCommandList(
    ID3D12Device *This,
    UINT nodeMask,
    D3D12_COMMAND_LIST_TYPE type,
    ID3D12CommandAllocator *pCommandAllocator,
    ID3D12PipelineState *pInitialState,
    REFIID riid,
    void **ppCommandList
) {
    void **vtbl = *(void ***)This;
    HookedDevVtbl *rec = find_dev_vtbl(vtbl);
    if (!rec || !rec->orig_create_cl) return E_FAIL;

    HRESULT hr = rec->orig_create_cl(This, nodeMask, type, pCommandAllocator, pInitialState, riid, ppCommandList);
    if (SUCCEEDED(hr) && ppCommandList && *ppCommandList) {
        hook_cmdlist_object(*ppCommandList);
        if (pInitialState) cl_set_pso(*ppCommandList, pInitialState);
    }
    return hr;
}

static volatile LONG64 g_dxbc_hash_filled = 0;

/*
 * GPTK 4.0b4 D3DMetal (D3D12ToD3DMBytecode -> DXILContainer::Digest()) reads the
 * 16-byte digest from any DXBC "HASH" chunk (chunk_off + 12..+27) without checking
 * if it is all zeros. VODKA v0.7.5 emits all-zero HASH chunks on 22,725/22,725
 * translated shaders + rect_list_gs, collapsing D3DMBytecodeCache to byte-length
 * buckets (473 failed PSOs -> black 3D screen).
 *
 * Fill any all-zero DXBC HASH digest with a deterministic 128-bit hash of the full
 * DXBC bytes (in-place for owned buffers, or into a fresh malloc'd clone for const
 * inputs). Container length and chunk offsets stay 100% unchanged.
 */
static size_t dxbc_find_zero_hash_offset(const uint8_t *b, size_t len) {
    if (!b || len < 36u || memcmp(b, "DXBC", 4) != 0) return 0u;
    uint32_t nparts = dmp_rd32(b + 28u);
    if (nparts == 0u || nparts > 64u || 32u + (size_t)nparts * 4u > len) return 0u;
    for (uint32_t pi = 0u; pi < nparts; ++pi) {
        uint32_t poff = dmp_rd32(b + 32u + (size_t)pi * 4u);
        if ((size_t)poff + 28u <= len && memcmp(b + poff, "HASH", 4) == 0) {
            uint32_t psz = dmp_rd32(b + poff + 4u);
            if (psz >= 20u && (size_t)poff + 8u + (size_t)psz <= len) {
                for (size_t k = 0u; k < 16u; ++k) {
                    if (b[poff + 12u + k] != 0u) return 0u;
                }
                return (size_t)poff + 12u;
            }
            return 0u;
        }
    }
    return 0u;
}

static void dxbc_fill_zero_hash_inplace(uint8_t *buf, size_t len) {
    size_t digest_off = dxbc_find_zero_hash_offset(buf, len);
    if (digest_off == 0u) return;
    uint64_t h1 = 0xcbf29ce484222325ULL ^ ((uint64_t)len * 0x9e3779b97f4a7c15ULL);
    uint64_t h2 = 0x84222325cbf29ce4ULL ^ ((uint64_t)len * 0xbf58476d1ce4e5b9ULL);
    for (size_t i = 0u; i < len; ++i) {
        uint64_t v = (uint64_t)buf[i];
        h1 = (h1 ^ v) * 0x100000001b3ULL;
        h2 ^= (v + 0x9e3779b97f4a7c15ULL + (h2 << 6) + (h2 >> 2));
        h2 *= 0x94d049bb133111ebULL;
    }
    h1 ^= h1 >> 30; h1 *= 0xbf58476d1ce4e5b9ULL; h1 ^= h1 >> 27; h1 *= 0x94d049bb133111ebULL; h1 ^= h1 >> 31;
    h2 ^= h2 >> 30; h2 *= 0xbf58476d1ce4e5b9ULL; h2 ^= h2 >> 27; h2 *= 0x94d049bb133111ebULL; h2 ^= h2 >> 31;
    if (h1 == 0ULL && h2 == 0ULL) h1 = 1ULL;
    memcpy(buf + digest_off, &h1, 8u);
    memcpy(buf + digest_off + 8u, &h2, 8u);
    LONG64 n = InterlockedIncrement64(&g_dxbc_hash_filled);
    if (n <= 8 || (n % 1000) == 0) {
        shim_log("DXBC-HASH-FIX #%lld: populated zero HASH digest (len=%zu h=%016llx%016llx)",
                 (long long)n, len, (unsigned long long)h1, (unsigned long long)h2);
    }
}

static const void *dxbc_fix_zero_hash_stage(const void *src_ptr, SIZE_T src_len, uint8_t **owned_out) {
    *owned_out = NULL;
    if (!g_dxbc_hash_fix) return src_ptr;
    if (!src_ptr || src_len < 36u) return src_ptr;
    if (dxbc_find_zero_hash_offset((const uint8_t *)src_ptr, (size_t)src_len) == 0u) return src_ptr;
    uint8_t *clone = (uint8_t *)malloc((size_t)src_len);
    if (!clone) return src_ptr;
    memcpy(clone, src_ptr, (size_t)src_len);
    dxbc_fill_zero_hash_inplace(clone, (size_t)src_len);
    *owned_out = clone;
    return clone;
}

static int d3d12_subobj_is_shader(uint32_t subobj_type) {
    return (subobj_type >= 0x01u && subobj_type <= 0x06u) ||
           subobj_type == 0x18u || subobj_type == 0x19u;
}

static HRESULT STDMETHODCALLTYPE Hook_CreateGraphicsPSO(
    ID3D12Device *This,
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC *pDesc,
    REFIID riid,
    void **ppPipelineState
) {
    void **vtbl = *(void ***)This;
    HookedDevVtbl *rec = find_dev_vtbl(vtbl);
    if (!rec || !rec->orig_create_gpso) return E_FAIL;
    InterlockedIncrement64(&g_pso_create_calls);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC local_desc;
    uint8_t *owned[5] = { NULL, NULL, NULL, NULL, NULL };
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC *use_desc = pDesc;
    if (pDesc) {
        local_desc = *pDesc;
        local_desc.VS.pShaderBytecode = dxbc_fix_zero_hash_stage(pDesc->VS.pShaderBytecode, pDesc->VS.BytecodeLength, &owned[0]);
        local_desc.PS.pShaderBytecode = dxbc_fix_zero_hash_stage(pDesc->PS.pShaderBytecode, pDesc->PS.BytecodeLength, &owned[1]);
        local_desc.DS.pShaderBytecode = dxbc_fix_zero_hash_stage(pDesc->DS.pShaderBytecode, pDesc->DS.BytecodeLength, &owned[2]);
        local_desc.HS.pShaderBytecode = dxbc_fix_zero_hash_stage(pDesc->HS.pShaderBytecode, pDesc->HS.BytecodeLength, &owned[3]);
        local_desc.GS.pShaderBytecode = dxbc_fix_zero_hash_stage(pDesc->GS.pShaderBytecode, pDesc->GS.BytecodeLength, &owned[4]);
        use_desc = &local_desc;
    }
    HRESULT hr = rec->orig_create_gpso(This, use_desc, riid, ppPipelineState);
    for (int i = 0; i < 5; ++i) {
        if (owned[i]) free(owned[i]);
    }
    if (SUCCEEDED(hr) && pDesc && ppPipelineState && *ppPipelineState) {
        pso_register(*ppPipelineState, 'G',
                     pDesc->VS.pShaderBytecode, (size_t)pDesc->VS.BytecodeLength,
                     pDesc->PS.pShaderBytecode, (size_t)pDesc->PS.BytecodeLength);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_CreateComputePSO(
    ID3D12Device *This,
    const D3D12_COMPUTE_PIPELINE_STATE_DESC *pDesc,
    REFIID riid,
    void **ppPipelineState
) {
    void **vtbl = *(void ***)This;
    HookedDevVtbl *rec = find_dev_vtbl(vtbl);
    if (!rec || !rec->orig_create_cpso) return E_FAIL;
    InterlockedIncrement64(&g_pso_create_calls);
    D3D12_COMPUTE_PIPELINE_STATE_DESC local_desc;
    uint8_t *owned_cs = NULL;
    const D3D12_COMPUTE_PIPELINE_STATE_DESC *use_desc = pDesc;
    if (pDesc) {
        local_desc = *pDesc;
        local_desc.CS.pShaderBytecode = dxbc_fix_zero_hash_stage(pDesc->CS.pShaderBytecode, pDesc->CS.BytecodeLength, &owned_cs);
        use_desc = &local_desc;
    }
    HRESULT hr = rec->orig_create_cpso(This, use_desc, riid, ppPipelineState);
    if (owned_cs) free(owned_cs);
    if (SUCCEEDED(hr) && pDesc && ppPipelineState && *ppPipelineState) {
        pso_register(*ppPipelineState, 'C',
                     pDesc->CS.pShaderBytecode, (size_t)pDesc->CS.BytecodeLength,
                     NULL, 0u);
    }
    return hr;
}

/*
 * Exact D3D12_PIPELINE_STATE_STREAM_DESC subobject strides (8-byte aligned), verified
 * byte-for-byte against D3DMetal 3.0's D3D12StreamToD3DMPipelineStateDesc (0x140900).
 */
static size_t d3d12_pso_subobject_stride(uint32_t subobj_type) {
    switch (subobj_type) {
        case 0x00: return 0x10u; /* ROOT_SIGNATURE */
        case 0x01: /* VS */
        case 0x02: /* PS */
        case 0x03: /* DS */
        case 0x04: /* HS */
        case 0x05: /* GS */
        case 0x06: /* CS */
        case 0x18: /* AS */
        case 0x19: return 0x18u; /* MS */
        case 0x07: return 0x28u; /* STREAM_OUTPUT */
        case 0x08: return 0x150u; /* BLEND */
        case 0x09: return 0x08u; /* SAMPLE_MASK */
        case 0x0a: return 0x30u; /* RASTERIZER */
        case 0x0b: return 0x38u; /* DEPTH_STENCIL */
        case 0x0c: return 0x18u; /* INPUT_LAYOUT */
        case 0x0d: return 0x08u; /* IB_STRIP_CUT_VALUE */
        case 0x0e: return 0x08u; /* PRIMITIVE_TOPOLOGY */
        case 0x0f: return 0x28u; /* RENDER_TARGET_FORMATS */
        case 0x10: return 0x08u; /* DEPTH_STENCIL_FORMAT */
        case 0x11: return 0x10u; /* SAMPLE_DESC */
        case 0x12: return 0x08u; /* NODE_MASK */
        case 0x13: return 0x18u; /* CACHED_PSO */
        case 0x14: return 0x08u; /* FLAGS */
        case 0x15: return 0x40u; /* DEPTH_STENCIL1 */
        case 0x16: return 0x20u; /* VIEW_INSTANCING */
        default:   return 0u;    /* unknown/invalid -> pass stream untouched */
    }
}

static HRESULT STDMETHODCALLTYPE Hook_CreatePipelineState(
    ID3D12Device2 *This,
    const D3D12_PIPELINE_STATE_STREAM_DESC *pDesc,
    REFIID riid,
    void **ppPipelineState
) {
    void **vtbl = *(void ***)This;
    HookedDevVtbl *rec = find_dev_vtbl(vtbl);
    if (!rec || !rec->orig_create_pso) return E_FAIL;
    InterlockedIncrement64(&g_pso_create_calls);

    char pso_stage = 'G';
    D3D12_SHADER_BYTECODE main_bc = { NULL, 0 };
    D3D12_SHADER_BYTECODE ps_bc = { NULL, 0 };
    size_t ms_off = (size_t)-1;
    size_t ps_off = (size_t)-1;
    D3D12_SHADER_BYTECODE ms_bc = { NULL, 0 };

    if (pDesc && pDesc->pPipelineStateSubobjectStream && pDesc->SizeInBytes >= 24u) {
        const uint8_t *stream = (const uint8_t *)pDesc->pPipelineStateSubobjectStream;
        size_t sz = (size_t)pDesc->SizeInBytes;
        /* Mirror D3DMetal 3.0 trailing zero-padding trim before walking subobjects */
        size_t eff_sz = sz;
        while (eff_sz > 0 && stream[eff_sz - 1u] == 0u) eff_sz--;

        size_t off = 0;
        while (off + 4u <= eff_sz) {
            uint32_t subobj_type = 0;
            memcpy(&subobj_type, stream + off, sizeof(subobj_type));
            size_t stride = d3d12_pso_subobject_stride(subobj_type);
            if (stride == 0u || off + stride > sz) break;

            if (subobj_type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS) {
                memcpy(&ms_bc, stream + off + 8u, sizeof(ms_bc));
                ms_off = off;
                pso_stage = 'M';
                main_bc = ms_bc;
            } else if (subobj_type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS) {
                memcpy(&main_bc, stream + off + 8u, sizeof(main_bc));
                pso_stage = 'C';
            } else if (subobj_type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS && pso_stage != 'M') {
                memcpy(&main_bc, stream + off + 8u, sizeof(main_bc));
                pso_stage = 'G';
            } else if (subobj_type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS) {
                memcpy(&ps_bc, stream + off + 8u, sizeof(ps_bc));
                ps_off = off;
            }
            off += stride;
        }

        if (ms_off != (size_t)-1 && ms_bc.pShaderBytecode && ms_bc.BytecodeLength >= 32u) {
            InterlockedIncrement64(&g_ms_pso_seen);
        }
        if ((g_mesh_pack_enabled || g_mesh_sink_enabled || g_mesh_wpack_enabled) &&
            ms_off != (size_t)-1 && ms_bc.pShaderBytecode && ms_bc.BytecodeLength >= 32u) {
            const uint8_t *orig_ms = (const uint8_t *)ms_bc.pShaderBytecode;
            size_t orig_ms_len = (size_t)ms_bc.BytecodeLength;
            const uint8_t *paired_ps = (ps_bc.pShaderBytecode && ps_bc.BytecodeLength >= 32u)
                                           ? (const uint8_t *)ps_bc.pShaderBytecode : NULL;
            size_t paired_ps_len = paired_ps ? (size_t)ps_bc.BytecodeLength : 0u;
            int start_trim = g_mesh_trim_level;
            if (start_trim < 0) start_trim = 0;
            if (start_trim > 2) start_trim = 2;

            const uint8_t *cur_ms = orig_ms;
            size_t cur_ms_len = orig_ms_len;
            uint8_t *owned_ms = NULL;

            int did_pack = 0, did_sink = 0, did_wpack = 0;
            int calls_patched = 0, dead_zeroed = 0, elems_pruned = 0;
            int stores_sunk = 0;

            /* 1. Always-on lossless Pass A (paired PS-ISG1 dead-channel zeroing + OSG1 prune) */
            if (g_mesh_pack_enabled) {
                uint8_t *packed_ms = NULL;
                size_t packed_len = 0;
                int ok = dxil_pack_mesh_outputs_for_ps(
                    orig_ms, orig_ms_len,
                    paired_ps, paired_ps_len,
                    start_trim,
                    &packed_ms, &packed_len,
                    &calls_patched, &dead_zeroed, &elems_pruned
                );
                if (ok == 1 && packed_ms && packed_len > 0) {
                    cur_ms = packed_ms;
                    cur_ms_len = packed_len;
                    owned_ms = packed_ms;
                    did_pack = 1;
                } else if (packed_ms) {
                    free(packed_ms);
                }
            }

            /* 2. Always-on lossless DXIL store sinking (eliminates 100% of libmetalirconverter use-before-def SSA -> RegAllocBase XPC crashes) */
            if (g_mesh_sink_enabled) {
                uint8_t *sunk_ms = NULL;
                size_t sunk_len = 0;
                int sok = dxil_sink_mesh_stores(cur_ms, cur_ms_len, &sunk_ms, &sunk_len, &stores_sunk);
                if (sok == 1 && sunk_ms && sunk_len > 0) {
                    if (owned_ms) free(owned_ms);
                    cur_ms = sunk_ms;
                    cur_ms_len = sunk_len;
                    owned_ms = sunk_ms;
                    did_sink = 1;
                } else if (sunk_ms) {
                    free(sunk_ms);
                }
            }

            /* 2b. Optional opt-in (GTA6_MESH_WPACK_PROACTIVE=1) proactive W-pack on Wine 11.0 PE
             * unixcall d3d12.dll (g_d3dmetal_ver==0) where reactive pso->isNoOp probing is unavailable.
             * Default OFF because osg_cnt>16 over-triggers on ~71 shaders (only 4 exceed 32 KB). */
            const uint8_t *cur_ps = paired_ps;
            size_t cur_ps_len = paired_ps_len;
            uint8_t *owned_ps = NULL;
            static int s_wpack_proactive = -1;
            if (s_wpack_proactive < 0) {
                const char *wp_env = getenv("GTA6_MESH_WPACK_PROACTIVE");
                s_wpack_proactive = (wp_env && wp_env[0] == '1') ? 1 : 0;
            }
            if (s_wpack_proactive && g_mesh_wpack_enabled && g_d3dmetal_ver == 0 && paired_ps && ps_off != (size_t)-1 &&
                cur_ms_len >= 36u && memcmp(cur_ms, "DXBC", 4) == 0) {
                uint32_t nparts = dmp_rd32(cur_ms + 28u);
                uint32_t osg_cnt = 0u;
                for (uint32_t pi = 0u; pi < nparts && (size_t)(32u + (pi + 1u) * 4u) <= cur_ms_len; ++pi) {
                    uint32_t poff = dmp_rd32(cur_ms + 32u + pi * 4u);
                    if ((size_t)poff + 16u <= cur_ms_len && memcmp(cur_ms + poff, "OSG1", 4) == 0) {
                        osg_cnt = dmp_rd32(cur_ms + poff + 8u);
                        break;
                    }
                }
                if (osg_cnt > 16u) {
                    uint8_t *wp_ms = NULL, *wp_ps = NULL;
                    size_t wp_ms_len = 0, wp_ps_len = 0;
                    int wp_donors = 0;
                    int wok = dxil_wpack_ms_ps(
                        orig_ms, orig_ms_len,
                        paired_ps, paired_ps_len,
                        &wp_ms, &wp_ms_len,
                        &wp_ps, &wp_ps_len,
                        &wp_donors
                    );
                    if (wok == 1 && wp_ms && wp_ms_len > 0 && wp_ps && wp_ps_len > 0) {
                        if (owned_ms) free(owned_ms);
                        cur_ms = wp_ms; cur_ms_len = wp_ms_len; owned_ms = wp_ms;
                        cur_ps = wp_ps; cur_ps_len = wp_ps_len; owned_ps = wp_ps;
                        did_wpack = 1;
                        LONG64 n_wp = InterlockedIncrement64(&g_ms_pso_wpacked);
                        InterlockedExchangeAdd64(&g_ms_pso_wpack_donors, (LONG64)wp_donors);
                        shim_log("MS-WPACK-PROACTIVE #%lld: osg=%u ms=%zuB->%zuB ps=%zuB->%zuB donors=%d",
                                 (long long)n_wp, (unsigned)osg_cnt, orig_ms_len, wp_ms_len,
                                 paired_ps_len, wp_ps_len, wp_donors);
                    } else {
                        if (wp_ms) free(wp_ms);
                        if (wp_ps) free(wp_ps);
                    }
                }
            }

            uint64_t stack_buf[512]; /* 4096 bytes, 8-byte aligned */
            uint8_t *heap_buf = NULL;
            uint8_t *tmp = (uint8_t *)stack_buf;
            if (sz > sizeof(stack_buf)) {
                heap_buf = (uint8_t *)malloc(sz);
                tmp = heap_buf;
            }
            if (tmp) {
                memcpy(tmp, stream, sz);
                D3D12_SHADER_BYTECODE new_bc;
                new_bc.pShaderBytecode = cur_ms;
                new_bc.BytecodeLength = (SIZE_T)cur_ms_len;
                memcpy(tmp + ms_off + 8u, &new_bc, sizeof(new_bc));
                if (owned_ps && ps_off != (size_t)-1) {
                    D3D12_SHADER_BYTECODE new_ps_bc = { cur_ps, (SIZE_T)cur_ps_len };
                    memcpy(tmp + ps_off + 8u, &new_ps_bc, sizeof(new_ps_bc));
                }

                /* Populate any all-zero DXBC HASH digests across all shader stages in stream */
                uint8_t *hash_owned[8] = { NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL };
                size_t hash_owned_n = 0u;
                {
                    size_t hoff = 0u;
                    while (hoff + 4u <= eff_sz) {
                        uint32_t stype = 0u;
                        memcpy(&stype, tmp + hoff, sizeof(stype));
                        size_t sstride = d3d12_pso_subobject_stride(stype);
                        if (sstride == 0u || hoff + sstride > sz) break;
                        if (d3d12_subobj_is_shader(stype) && hash_owned_n < 8u) {
                            D3D12_SHADER_BYTECODE sbc = { NULL, 0 };
                            memcpy(&sbc, tmp + hoff + 8u, sizeof(sbc));
                            uint8_t *hcl = NULL;
                            const void *fixed = dxbc_fix_zero_hash_stage(sbc.pShaderBytecode, sbc.BytecodeLength, &hcl);
                            if (hcl) {
                                sbc.pShaderBytecode = fixed;
                                memcpy(tmp + hoff + 8u, &sbc, sizeof(sbc));
                                hash_owned[hash_owned_n++] = hcl;
                            }
                        }
                        hoff += sstride;
                    }
                }

                D3D12_PIPELINE_STATE_STREAM_DESC patched_desc;
                patched_desc.SizeInBytes = pDesc->SizeInBytes;
                patched_desc.pPipelineStateSubobjectStream = tmp;

                HRESULT hr = rec->orig_create_pso(This, &patched_desc, riid, ppPipelineState);
                size_t final_ms_len = cur_ms_len;
                for (size_t hi = 0u; hi < hash_owned_n; ++hi) {
                    if (hash_owned[hi]) free(hash_owned[hi]);
                }
                if (owned_ms) {
                    free(owned_ms);
                    owned_ms = NULL;
                }
                if (owned_ps) {
                    free(owned_ps);
                    owned_ps = NULL;
                }

                int used_trim = start_trim;
                int is_noop_now = (SUCCEEDED(hr) && ppPipelineState && *ppPipelineState)
                                      ? pso_is_noop_com(*ppPipelineState) : 0;

                /* 3. Lossless linked MS+PS spare-.w & SV_ClipDistance retry ONLY on >32 KB / isNoOp */
                if (g_mesh_wpack_enabled && (FAILED(hr) || is_noop_now) && paired_ps && ps_off != (size_t)-1) {
                    uint8_t *wp_ms = NULL, *wp_ps = NULL;
                    size_t wp_ms_len = 0, wp_ps_len = 0;
                    int wp_donors = 0;
                    int wok = dxil_wpack_ms_ps(
                        orig_ms, orig_ms_len,
                        paired_ps, paired_ps_len,
                        &wp_ms, &wp_ms_len,
                        &wp_ps, &wp_ps_len,
                        &wp_donors
                    );
                    if (wok == 1 && wp_ms && wp_ms_len > 0 && wp_ps && wp_ps_len > 0) {
                        if (SUCCEEDED(hr) && ppPipelineState && *ppPipelineState) {
                            IUnknown *old_u = (IUnknown *)(*ppPipelineState);
                            old_u->lpVtbl->Release(old_u);
                            *ppPipelineState = NULL;
                        }
                        dxbc_fill_zero_hash_inplace(wp_ms, wp_ms_len);
                        dxbc_fill_zero_hash_inplace(wp_ps, wp_ps_len);
                        D3D12_SHADER_BYTECODE wp_ms_bc = { wp_ms, (SIZE_T)wp_ms_len };
                        D3D12_SHADER_BYTECODE wp_ps_bc = { wp_ps, (SIZE_T)wp_ps_len };
                        memcpy(tmp + ms_off + 8u, &wp_ms_bc, sizeof(wp_ms_bc));
                        memcpy(tmp + ps_off + 8u, &wp_ps_bc, sizeof(wp_ps_bc));

                        hr = rec->orig_create_pso(This, &patched_desc, riid, ppPipelineState);
                        free(wp_ms);
                        free(wp_ps);
                        final_ms_len = wp_ms_len;
                        did_wpack = 1;

                        is_noop_now = (SUCCEEDED(hr) && ppPipelineState && *ppPipelineState)
                                          ? pso_is_noop_com(*ppPipelineState) : 0;
                        LONG64 n_wp = InterlockedIncrement64(&g_ms_pso_wpacked);
                        InterlockedExchangeAdd64(&g_ms_pso_wpack_donors, (LONG64)wp_donors);
                        shim_log("MS-WPACK #%lld: ms=%zuB->%zuB ps=%zuB->%zuB donors=%d hr=0x%08lx noop=%d",
                                 (long long)n_wp, orig_ms_len, wp_ms_len, paired_ps_len, wp_ps_len,
                                 wp_donors, (unsigned long)hr, is_noop_now);
                    } else {
                        if (wp_ms) free(wp_ms);
                        if (wp_ps) free(wp_ps);
                    }
                }

                /* 4. Optional lossy Pass B retry (OFF by default; GTA6_MESH_PASSB_RETRY=1) */
                if (g_mesh_passb_retry && (FAILED(hr) || is_noop_now) && start_trim == 0) {
                    if (did_wpack && ps_off != (size_t)-1) {
                        memcpy(tmp + ps_off + 8u, &ps_bc, sizeof(ps_bc));
                    }
                    for (int retry_trim = 1; retry_trim <= 2; ++retry_trim) {
                        uint8_t *r_ms = NULL;
                        size_t r_len = 0;
                        int r_calls = 0, r_zero = 0, r_pruned = 0;
                        int rok = dxil_pack_mesh_outputs_for_ps(
                            orig_ms, orig_ms_len,
                            paired_ps, paired_ps_len, retry_trim,
                            &r_ms, &r_len, &r_calls, &r_zero, &r_pruned
                        );
                        if (rok == 1 && r_ms && r_len > 0) {
                            if (g_mesh_sink_enabled) {
                                uint8_t *rs_ms = NULL;
                                size_t rs_len = 0;
                                int rs_cnt = 0;
                                if (dxil_sink_mesh_stores(r_ms, r_len, &rs_ms, &rs_len, &rs_cnt) == 1 && rs_ms && rs_len > 0) {
                                    free(r_ms);
                                    r_ms = rs_ms;
                                    r_len = rs_len;
                                } else if (rs_ms) {
                                    free(rs_ms);
                                }
                            }
                            if (SUCCEEDED(hr) && ppPipelineState && *ppPipelineState) {
                                IUnknown *old_u = (IUnknown *)(*ppPipelineState);
                                old_u->lpVtbl->Release(old_u);
                                *ppPipelineState = NULL;
                            }
                            dxbc_fill_zero_hash_inplace(r_ms, r_len);
                            new_bc.pShaderBytecode = r_ms;
                            new_bc.BytecodeLength = (SIZE_T)r_len;
                            memcpy(tmp + ms_off + 8u, &new_bc, sizeof(new_bc));
                            hr = rec->orig_create_pso(This, &patched_desc, riid, ppPipelineState);
                            free(r_ms);
                            InterlockedIncrement64(&g_ms_pso_passb_retries);
                            used_trim = retry_trim;
                            calls_patched = r_calls;
                            dead_zeroed = r_zero;
                            elems_pruned = r_pruned;
                            final_ms_len = r_len;
                            is_noop_now = (SUCCEEDED(hr) && ppPipelineState && *ppPipelineState)
                                              ? pso_is_noop_com(*ppPipelineState) : 0;
                            if (SUCCEEDED(hr) && !is_noop_now) break;
                        } else if (r_ms) {
                            free(r_ms);
                        }
                    }
                }

                if (heap_buf) free(heap_buf);

                if (SUCCEEDED(hr) && ppPipelineState && *ppPipelineState) {
                    pso_register(*ppPipelineState, pso_stage,
                                 main_bc.pShaderBytecode, (size_t)main_bc.BytecodeLength,
                                 ps_bc.pShaderBytecode, (size_t)ps_bc.BytecodeLength);
                }
                if (FAILED(hr) || is_noop_now) {
                    LONG64 n_noop = InterlockedIncrement64(&g_ms_pso_xpc_noop);
                    if (n_noop <= 32 || (n_noop % 25) == 0) {
                        shim_log("MS-NOOP #%lld: ms=%zuB ps=%zuB pack=%d sink=%d(%d) wpack=%d hr=0x%08lx",
                                 (long long)n_noop, orig_ms_len, paired_ps_len,
                                 did_pack, did_sink, stores_sunk, did_wpack, (unsigned long)hr);
                    }
                }
                if (did_sink) {
                    InterlockedIncrement64(&g_ms_pso_sunk);
                    InterlockedExchangeAdd64(&g_ms_pso_stores_sunk, (LONG64)stores_sunk);
                }
                if (did_pack || did_sink || did_wpack) {
                    LONG64 n_packed = InterlockedIncrement64(&g_ms_pso_packed);
                    InterlockedExchangeAdd64(&g_ms_pso_calls_patched, (LONG64)calls_patched);
                    InterlockedExchangeAdd64(&g_ms_pso_dead_zeroed, (LONG64)dead_zeroed);
                    InterlockedExchangeAdd64(&g_ms_pso_elems_pruned, (LONG64)elems_pruned);
                    if (n_packed <= 16 || (n_packed % 100) == 0 || FAILED(hr) || used_trim > start_trim) {
                        shim_log("MS-PACK #%lld: in=%zuB -> out=%zuB stores=%d zeroed=%d pruned=%d sunk=%d wpack=%d trim=%d ps=%zuB hr=0x%08lx noop=%d (seen=%lld)",
                                 (long long)n_packed, orig_ms_len, final_ms_len,
                                 calls_patched, dead_zeroed, elems_pruned, stores_sunk, did_wpack,
                                 used_trim, paired_ps_len, (unsigned long)hr, is_noop_now,
                                 (long long)g_ms_pso_seen);
                    }
                }
                return hr;
            }
            if (owned_ms) free(owned_ms);
            if (owned_ps) free(owned_ps);
        }
    }

    /* Non-mesh stream PSOs (VS/PS/GS/DS/HS/CS): populate any all-zero DXBC HASH digests */
    if (pDesc && pDesc->pPipelineStateSubobjectStream && pDesc->SizeInBytes >= 24u) {
        const uint8_t *stream = (const uint8_t *)pDesc->pPipelineStateSubobjectStream;
        size_t sz = (size_t)pDesc->SizeInBytes;
        size_t eff_sz = sz;
        while (eff_sz > 0u && stream[eff_sz - 1u] == 0u) eff_sz--;
        uint64_t stack_buf[512];
        uint8_t *heap_buf = NULL;
        uint8_t *tmp = (uint8_t *)stack_buf;
        if (sz > sizeof(stack_buf)) {
            heap_buf = (uint8_t *)malloc(sz);
            tmp = heap_buf;
        }
        if (tmp) {
            uint8_t *hash_owned[8] = { NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL };
            size_t hash_owned_n = 0u;
            size_t hoff = 0u;
            int any_patched = 0;
            while (hoff + 4u <= eff_sz) {
                uint32_t stype = 0u;
                memcpy(&stype, stream + hoff, sizeof(stype));
                size_t sstride = d3d12_pso_subobject_stride(stype);
                if (sstride == 0u || hoff + sstride > sz) break;
                if (d3d12_subobj_is_shader(stype) && hash_owned_n < 8u) {
                    D3D12_SHADER_BYTECODE sbc = { NULL, 0 };
                    memcpy(&sbc, stream + hoff + 8u, sizeof(sbc));
                    uint8_t *hcl = NULL;
                    const void *fixed = dxbc_fix_zero_hash_stage(sbc.pShaderBytecode, sbc.BytecodeLength, &hcl);
                    if (hcl) {
                        if (!any_patched) {
                            memcpy(tmp, stream, sz);
                            any_patched = 1;
                        }
                        sbc.pShaderBytecode = fixed;
                        memcpy(tmp + hoff + 8u, &sbc, sizeof(sbc));
                        hash_owned[hash_owned_n++] = hcl;
                    }
                }
                hoff += sstride;
            }
            if (any_patched) {
                D3D12_PIPELINE_STATE_STREAM_DESC patched_desc = { pDesc->SizeInBytes, tmp };
                HRESULT hr = rec->orig_create_pso(This, &patched_desc, riid, ppPipelineState);
                for (size_t hi = 0u; hi < hash_owned_n; ++hi) {
                    if (hash_owned[hi]) free(hash_owned[hi]);
                }
                if (heap_buf) free(heap_buf);
                if (SUCCEEDED(hr) && ppPipelineState && *ppPipelineState && main_bc.pShaderBytecode) {
                    pso_register(*ppPipelineState, pso_stage,
                                 main_bc.pShaderBytecode, (size_t)main_bc.BytecodeLength,
                                 ps_bc.pShaderBytecode, (size_t)ps_bc.BytecodeLength);
                }
                return hr;
            }
            if (heap_buf) free(heap_buf);
        }
    }

    HRESULT hr = rec->orig_create_pso(This, pDesc, riid, ppPipelineState);
    if (SUCCEEDED(hr) && ppPipelineState && *ppPipelineState && main_bc.pShaderBytecode) {
        pso_register(*ppPipelineState, pso_stage,
                     main_bc.pShaderBytecode, (size_t)main_bc.BytecodeLength,
                     ps_bc.pShaderBytecode, (size_t)ps_bc.BytecodeLength);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_CreateCommandSignature(
    ID3D12Device *This,
    const D3D12_COMMAND_SIGNATURE_DESC *pDesc,
    ID3D12RootSignature *pRootSignature,
    REFIID riid,
    void **ppCommandSignature
) {
    void **vtbl = *(void ***)This;
    HookedDevVtbl *rec = find_dev_vtbl(vtbl);
    if (!rec || !rec->orig_create_cmdsig) return E_FAIL;

    HRESULT hr = rec->orig_create_cmdsig(This, pDesc, pRootSignature, riid, ppCommandSignature);
    uint32_t stride = pDesc ? (uint32_t)pDesc->ByteStride : 0u;
    uint32_t n_args = pDesc ? (uint32_t)pDesc->NumArgumentDescs : 0u;
    uint32_t primary_type = 11u;
    if (pDesc && pDesc->pArgumentDescs && n_args > 0u) {
        /* Last argument desc is always the draw/dispatch command in D3D12 */
        primary_type = (uint32_t)pDesc->pArgumentDescs[n_args - 1u].Type;
    }
    if (SUCCEEDED(hr) && ppCommandSignature && *ppCommandSignature) {
        sig_register(*ppCommandSignature, stride, n_args, primary_type, pRootSignature ? 1u : 0u);
    }
    LONG n = InterlockedIncrement(&g_cmdsig_logged);
    if (n <= 64) {
        shim_log("CreateCommandSignature #%ld: sig=%p stride=%u numArgs=%u type=%u(%s) rootSig=%p hr=0x%08lx",
                 (long)n, (ppCommandSignature ? *ppCommandSignature : NULL),
                 (unsigned)stride, (unsigned)n_args, (unsigned)primary_type,
                 indirect_arg_type_name(primary_type), (void *)pRootSignature, (unsigned long)hr);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_CreateCommandList1(
    ID3D12Device4 *This,
    UINT nodeMask,
    D3D12_COMMAND_LIST_TYPE type,
    D3D12_COMMAND_LIST_FLAGS flags,
    REFIID riid,
    void **ppCommandList
) {
    void **vtbl = *(void ***)This;
    HookedDevVtbl *rec = find_dev_vtbl(vtbl);
    if (!rec || !rec->orig_create_cl1) return E_FAIL;

    HRESULT hr = rec->orig_create_cl1(This, nodeMask, type, flags, riid, ppCommandList);
    if (SUCCEEDED(hr) && ppCommandList && *ppCommandList) {
        hook_cmdlist_object(*ppCommandList);
    }
    return hr;
}

static void hook_device_vtable_ptr(void *dev_ptr, int is_dev4_or_higher) {
    if (!dev_ptr) return;
    void **vtbl = *(void ***)dev_ptr;
    if (!vtbl) return;

    EnterCriticalSection(&g_lock);
    for (int i = 0; i < g_num_dev_vtbls; ++i) {
        if (g_dev_vtbls[i].shadow_vtbl == vtbl) {
            if (is_dev4_or_higher && !g_dev_vtbls[i].has_dev4) {
                g_dev_vtbls[i].orig_create_pso = (PFN_CreatePipelineState)g_dev_vtbls[i].orig_vtbl[SLOT_DEV2_CREATE_PIPELINE_STATE];
                g_dev_vtbls[i].orig_create_cl1 = (PFN_CreateCommandList1)g_dev_vtbls[i].orig_vtbl[SLOT_DEV4_CREATE_COMMAND_LIST1];
                g_dev_vtbls[i].shadow_vtbl[SLOT_DEV2_CREATE_PIPELINE_STATE] = (void *)Hook_CreatePipelineState;
                g_dev_vtbls[i].shadow_vtbl[SLOT_DEV4_CREATE_COMMAND_LIST1] = (void *)Hook_CreateCommandList1;
                g_dev_vtbls[i].has_dev4 = 1;
                shim_log("Added Device2 CreatePipelineState + Device4 CreateCommandList1 hooks to shadow_vtbl=%p", (void *)g_dev_vtbls[i].shadow_vtbl);
            }
            LeaveCriticalSection(&g_lock);
            return;
        }
        if (g_dev_vtbls[i].orig_vtbl == vtbl) {
            if (is_dev4_or_higher && !g_dev_vtbls[i].has_dev4) {
                g_dev_vtbls[i].orig_create_pso = (PFN_CreatePipelineState)vtbl[SLOT_DEV2_CREATE_PIPELINE_STATE];
                g_dev_vtbls[i].orig_create_cl1 = (PFN_CreateCommandList1)vtbl[SLOT_DEV4_CREATE_COMMAND_LIST1];
                g_dev_vtbls[i].shadow_vtbl[SLOT_DEV2_CREATE_PIPELINE_STATE] = (void *)Hook_CreatePipelineState;
                g_dev_vtbls[i].shadow_vtbl[SLOT_DEV4_CREATE_COMMAND_LIST1] = (void *)Hook_CreateCommandList1;
                g_dev_vtbls[i].has_dev4 = 1;
            }
            *(void ***)dev_ptr = g_dev_vtbls[i].shadow_vtbl;
            LeaveCriticalSection(&g_lock);
            return;
        }
    }

    if (g_num_dev_vtbls < MAX_HOOKED_VTBLS) {
        HookedDevVtbl *rec = &g_dev_vtbls[g_num_dev_vtbls++];
        memset(rec, 0, sizeof(*rec));
        rec->orig_vtbl = vtbl;
        memcpy(rec->shadow_vtbl, vtbl, sizeof(rec->shadow_vtbl));
        rec->orig_create_q = (PFN_CreateCommandQueue)vtbl[SLOT_DEV_CREATE_COMMAND_QUEUE];
        rec->orig_create_gpso = (PFN_CreateGraphicsPSO)vtbl[SLOT_DEV_CREATE_GRAPHICS_PSO];
        rec->orig_create_cpso = (PFN_CreateComputePSO)vtbl[SLOT_DEV_CREATE_COMPUTE_PSO];
        rec->orig_create_cl = (PFN_CreateCommandList)vtbl[SLOT_DEV_CREATE_COMMAND_LIST];
        rec->orig_check = (PFN_CheckFeatureSupport)vtbl[SLOT_DEV_CHECK_FEATURE_SUPPORT];
        rec->orig_create_cmdsig = (PFN_CreateCommandSignature)vtbl[SLOT_DEV_CREATE_COMMAND_SIGNATURE];
        rec->shadow_vtbl[SLOT_DEV_CREATE_COMMAND_QUEUE] = (void *)Hook_CreateCommandQueue;
        rec->shadow_vtbl[SLOT_DEV_CREATE_GRAPHICS_PSO] = (void *)Hook_CreateGraphicsPSO;
        rec->shadow_vtbl[SLOT_DEV_CREATE_COMPUTE_PSO] = (void *)Hook_CreateComputePSO;
        rec->shadow_vtbl[SLOT_DEV_CREATE_COMMAND_LIST] = (void *)Hook_CreateCommandList;
        rec->shadow_vtbl[SLOT_DEV_CHECK_FEATURE_SUPPORT] = (void *)Hook_CheckFeatureSupport;
        if (rec->orig_create_cmdsig) {
            rec->shadow_vtbl[SLOT_DEV_CREATE_COMMAND_SIGNATURE] = (void *)Hook_CreateCommandSignature;
        }
        if (is_dev4_or_higher) {
            rec->orig_create_pso = (PFN_CreatePipelineState)vtbl[SLOT_DEV2_CREATE_PIPELINE_STATE];
            rec->orig_create_cl1 = (PFN_CreateCommandList1)vtbl[SLOT_DEV4_CREATE_COMMAND_LIST1];
            rec->shadow_vtbl[SLOT_DEV2_CREATE_PIPELINE_STATE] = (void *)Hook_CreatePipelineState;
            rec->shadow_vtbl[SLOT_DEV4_CREATE_COMMAND_LIST1] = (void *)Hook_CreateCommandList1;
            rec->has_dev4 = 1;
        }
        *(void ***)dev_ptr = rec->shadow_vtbl;
        shim_log("Shadow-hooked Device obj=%p orig_vtbl=%p -> shadow=%p (CQ=%p, Check=%p, CL=%p, PSO=%p, CL1=%p)",
                 dev_ptr, (void *)vtbl, (void *)rec->shadow_vtbl,
                 (void *)rec->orig_create_q, (void *)rec->orig_check,
                 (void *)rec->orig_create_cl, (void *)rec->orig_create_pso,
                 (void *)rec->orig_create_cl1);
    }
    LeaveCriticalSection(&g_lock);
}

/*
 * Universal Rosetta 2 AVX2 vpmaskmovd / vpmaskmovq workaround (in-RAM only; zero disk writes):
 *
 * Rosetta 2 aborts with "unexpectedly need to EmulateForward on a synchronous exception"
 * when vpmaskmovd/vpmaskmovq (VEX3 66.0F38 8C/8E) faults inside a translated block.
 * We scan the mapped game_scarlett_master.exe .text (verified against its PE .pdata
 * RUNTIME_FUNCTION table) and replace every non-RIP-relative vpmaskmovd/vpmaskmovq
 * with a 5-byte `call rel32` (+ NOPs) into a per-site trampoline in a nearby RWX slab
 * that preserves all registers/YMMs/RFLAGS and runs exact scalar masked loads/stores.
 */

/* GCC-assembled scalar masked-memory helpers:
 *   rax = target address, rcx = lane count (2/4/8), rdx = stack buf [vals(32B), masks(32B)]
 *   Clobbers only r8, r9 (both saved/restored by caller trampoline). Preserves all YMMs!
 */
__asm__(
".text\n"
".globl eb_helper_store32\n"
"eb_helper_store32:\n"
"  xor %r8d, %r8d\n"
"1:\n"
"  mov 0x20(%rdx,%r8,4), %r9d\n"
"  test %r9d, %r9d\n"
"  jns 2f\n"
"  mov (%rdx,%r8,4), %r9d\n"
"  mov %r9d, (%rax,%r8,4)\n"
"2:\n"
"  inc %r8\n"
"  cmp %rcx, %r8\n"
"  jb 1b\n"
"  ret\n"

".globl eb_helper_store64\n"
"eb_helper_store64:\n"
"  xor %r8d, %r8d\n"
"1:\n"
"  mov 0x20(%rdx,%r8,8), %r9\n"
"  test %r9, %r9\n"
"  jns 2f\n"
"  mov (%rdx,%r8,8), %r9\n"
"  mov %r9, (%rax,%r8,8)\n"
"2:\n"
"  inc %r8\n"
"  cmp %rcx, %r8\n"
"  jb 1b\n"
"  ret\n"

".globl eb_helper_load32\n"
"eb_helper_load32:\n"
"  xor %r8d, %r8d\n"
"1:\n"
"  movl $0, (%rdx,%r8,4)\n"
"  mov 0x20(%rdx,%r8,4), %r9d\n"
"  test %r9d, %r9d\n"
"  jns 2f\n"
"  mov (%rax,%r8,4), %r9d\n"
"  mov %r9d, (%rdx,%r8,4)\n"
"2:\n"
"  inc %r8\n"
"  cmp %rcx, %r8\n"
"  jb 1b\n"
"  ret\n"

".globl eb_helper_load64\n"
"eb_helper_load64:\n"
"  xor %r8d, %r8d\n"
"1:\n"
"  movq $0, (%rdx,%r8,8)\n"
"  mov 0x20(%rdx,%r8,8), %r9\n"
"  test %r9, %r9\n"
"  jns 2f\n"
"  mov (%rax,%r8,8), %r9\n"
"  mov %r9, (%rdx,%r8,8)\n"
"2:\n"
"  inc %r8\n"
"  cmp %rcx, %r8\n"
"  jb 1b\n"
"  ret\n"
);

extern void eb_helper_store32(void);
extern void eb_helper_store64(void);
extern void eb_helper_load32(void);
extern void eb_helper_load64(void);

static int g_vpmaskmov_patched = 0;

static int rva_in_pdata(const RUNTIME_FUNCTION *funcs, SIZE_T count, DWORD rva) {
    SIZE_T lo = 0, hi = count;
    while (lo < hi) {
        SIZE_T mid = lo + ((hi - lo) >> 1);
        if (funcs[mid].BeginAddress <= rva) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo == 0) return 0;
    const RUNTIME_FUNCTION *f = &funcs[lo - 1];
    return (rva >= f->BeginAddress && rva < f->EndAddress);
}

static size_t emit_vmovdqu_rsp(BYTE *dst, int is_load, int reg, int L, int off) {
    size_t p = 0;
    dst[p++] = 0xC4;
    dst[p++] = (BYTE)(((reg < 8) ? 0x80 : 0x00) | 0x40 | 0x20 | 0x01); /* R, X=1, B=1, map=0F */
    dst[p++] = (BYTE)(0x78 | (L ? 0x04 : 0x00) | 0x02);               /* W=0, vvvv=1111, L, pp=F3 */
    dst[p++] = is_load ? 0x6F : 0x7F;
    if (off == 0) {
        dst[p++] = (BYTE)(((reg & 7) << 3) | 4); /* mod=00, rm=4(SIB) */
        dst[p++] = 0x24;                         /* [rsp] */
    } else {
        dst[p++] = (BYTE)(0x40 | ((reg & 7) << 3) | 4); /* mod=01, rm=4(SIB) */
        dst[p++] = 0x24;                                /* [rsp + disp8] */
        dst[p++] = (BYTE)off;
    }
    return p;
}

/*
 * SSE4a INSERTQ xmm, xmm, len, idx (F2 [REX] 0F 78 /r ib ib). Rosetta has no SSE4a, so each
 * execution raised an illegal-instruction exception that VODKA emulated through its VEH.
 * Replaced with PEXTRB/W + PINSRB/W, which move the same bytes without touching RFLAGS.
 * Only byte-aligned fields of one or two moves are rewritten; anything else keeps trapping.
 */
static int patch_insertq_sites(BYTE *text, SIZE_T text_sz, DWORD text_rva, const RUNTIME_FUNCTION *pdata,
                               SIZE_T pdata_count, BYTE *slab, SIZE_T *slab_off, SIZE_T slab_size) {
    /* Leaf functions have no .pdata entry; these two were checked by disassembly. */
    static const DWORD kLeaf[] = { 0x546D4A2u, 0x55B1811u };
    int done = 0;
    for (SIZE_T i = 0; i + 8 <= text_sz; ++i) {
        if (text[i] != 0xF2) continue;
        SIZE_T o = i + 1;
        BYTE rex = 0;
        if ((text[o] & 0xF0) == 0x40) rex = text[o++];
        if (text[o] != 0x0F || text[o + 1] != 0x78 || (text[o + 2] & 0xC0) != 0xC0) continue;
        BYTE modrm = text[o + 2], len = text[o + 3], idx = text[o + 4];
        SIZE_T inst_len = o + 5 - i;
        if (len == 0 || (len & 7) || (idx & 7) || len + idx > 64) continue;
        DWORD rva = text_rva + (DWORD)i;
        int known = pdata && rva_in_pdata(pdata, pdata_count, rva);
        for (size_t k = 0; !known && k < sizeof(kLeaf) / sizeof(kLeaf[0]); ++k) known = (kLeaf[k] == rva);
        if (!known) continue;
        int dst = ((modrm >> 3) & 7) | ((rex & 4) << 1);
        int src = (modrm & 7) | ((rex & 1) << 3);
        int nb = len / 8, to = idx / 8, from = 0, moves = 0;
        for (int b = 0; b < nb; ) { int two = !((b | (to + b)) & 1) && nb - b >= 2; b += two ? 2 : 1; moves++; }
        if (moves > 2 || (moves > 1 && dst == src)) continue;
        if (*slab_off + 64 > slab_size) break;
        BYTE *t = slab + *slab_off; SIZE_T p = 0;
        t[p++] = 0x50; /* push rax */
        while (from < nb) {
            int two = !((from | (to + from)) & 1) && nb - from >= 2;
            if (two) {
                t[p++] = 0x66; if (src & 8) t[p++] = 0x41;           /* pextrw eax, src, n */
                t[p++] = 0x0F; t[p++] = 0xC5; t[p++] = (BYTE)(0xC0 | (src & 7)); t[p++] = (BYTE)(from / 2);
                t[p++] = 0x66; if (dst & 8) t[p++] = 0x44;           /* pinsrw dst, eax, n */
                t[p++] = 0x0F; t[p++] = 0xC4; t[p++] = (BYTE)(0xC0 | ((dst & 7) << 3)); t[p++] = (BYTE)((to + from) / 2);
                from += 2;
            } else {
                t[p++] = 0x66; if (src & 8) t[p++] = 0x44;           /* pextrb eax, src, n */
                t[p++] = 0x0F; t[p++] = 0x3A; t[p++] = 0x14; t[p++] = (BYTE)(0xC0 | ((src & 7) << 3)); t[p++] = (BYTE)from;
                t[p++] = 0x66; if (dst & 8) t[p++] = 0x44;           /* pinsrb dst, eax, n */
                t[p++] = 0x0F; t[p++] = 0x3A; t[p++] = 0x20; t[p++] = (BYTE)(0xC0 | ((dst & 7) << 3)); t[p++] = (BYTE)(to + from);
                from += 1;
            }
        }
        t[p++] = 0x58; t[p++] = 0xC3; /* pop rax; ret */
        BYTE *site = text + i;
        intptr_t disp = (intptr_t)t - (intptr_t)(site + 5);
        if (disp < INT32_MIN || disp > INT32_MAX) continue;
        int32_t rel = (int32_t)disp;
        site[0] = 0xE8; memcpy(site + 1, &rel, 4);
        for (SIZE_T k = 5; k < inst_len; ++k) site[k] = 0x90;
        *slab_off = (*slab_off + p + 15u) & ~(SIZE_T)15u;
        done++;
        i += inst_len - 1;
    }
    return done;
}

static void patch_rosetta_vpmaskmov_in_ram(void) {
    if (g_vpmaskmov_patched) return;
    g_vpmaskmov_patched = 1;

    static const BYTE kSig16[16] = {
        0xC4, 0xE2, 0x45, 0x8E, 0x30,
        0x48, 0x83, 0xC0, 0x20,
        0x48, 0x39, 0xD1,
        0x0F, 0x85, 0x1E, 0xFF
    };
    const SIZE_T kAnchorRva = 0x1D6F0A2u;

    /* Locate mapped game_scarlett_master.exe image via VirtualQuery */
    BYTE *title_base = NULL;
    MEMORY_BASIC_INFORMATION mbi;
    uintptr_t addr = 0x10000000ULL;
    while (addr < 0x00007FFFFF000000ULL && VirtualQuery((LPCVOID)addr, &mbi, sizeof(mbi)) == sizeof(mbi)) {
        if (mbi.State == MEM_COMMIT &&
            (mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) &&
            mbi.RegionSize >= 0x2000000u) {
            BYTE *cand_base = (BYTE *)mbi.AllocationBase;
            BYTE *probe = cand_base + kAnchorRva;
            if (probe >= (BYTE *)mbi.BaseAddress &&
                probe + 16 <= (BYTE *)mbi.BaseAddress + mbi.RegionSize &&
                memcmp(probe, kSig16, 16) == 0) {
                title_base = cand_base;
                break;
            }
        }
        uintptr_t next = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
        if (next <= addr) break;
        addr = next;
    }

    if (!title_base) {
        shim_log("vpmaskmov patch: title image not found in RAM (skipped)");
        return;
    }

    /* Read PE headers + .text + .pdata from mapped title_base */
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)title_base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        shim_log("vpmaskmov patch: invalid DOS header at %p", (void *)title_base);
        return;
    }
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(title_base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) {
        shim_log("vpmaskmov patch: invalid NT header at %p", (void *)title_base);
        return;
    }

    DWORD text_rva = 0x1000u, text_sz = 0x5F3F966u;
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    for (WORD s = 0; s < nt->FileHeader.NumberOfSections; ++s) {
        if (memcmp(sec[s].Name, ".text", 5) == 0) {
            text_rva = sec[s].VirtualAddress;
            text_sz = sec[s].Misc.VirtualSize;
            break;
        }
    }

    IMAGE_DATA_DIRECTORY *exc_dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    const RUNTIME_FUNCTION *pdata = NULL;
    SIZE_T pdata_count = 0;
    if (exc_dir->VirtualAddress && exc_dir->Size >= sizeof(RUNTIME_FUNCTION)) {
        pdata = (const RUNTIME_FUNCTION *)(title_base + exc_dir->VirtualAddress);
        pdata_count = exc_dir->Size / sizeof(RUNTIME_FUNCTION);
    }

    /* Allocate 1 MB RWX trampoline slab within +/-2GB rel32 reach of title_base */
    const SIZE_T kSlabSize = 1024u * 1024u;
    BYTE *slab = NULL;
    for (int step = 16; step <= 8192 && !slab; ++step) {
        uintptr_t try_addr = (uintptr_t)title_base - ((uintptr_t)step << 16);
        slab = (BYTE *)VirtualAlloc((LPVOID)try_addr, kSlabSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    }
    for (int step = 1; step <= 8192 && !slab; ++step) {
        uintptr_t try_addr = (uintptr_t)title_base + nt->OptionalHeader.SizeOfImage + ((uintptr_t)step << 16);
        slab = (BYTE *)VirtualAlloc((LPVOID)try_addr, kSlabSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    }
    if (!slab) {
        shim_log("Rosetta AVX2/F16C patch: failed to allocate 1MB near slab for title_base=%p", (void *)title_base);
        return;
    }

    /* Temporarily make .text RWX once so we don't call VirtualProtect 1800+ times */
    BYTE *text = title_base + text_rva;
    DWORD orig_text_prot = PAGE_EXECUTE_READ;
    if (!VirtualProtect(text, text_sz, PAGE_EXECUTE_READWRITE, &orig_text_prot)) {
        shim_log("Rosetta AVX2/F16C patch: VirtualProtect(.text) failed err=%lu", GetLastError());
        return;
    }

    SIZE_T slab_off = 0;
    int patched_store = 0, patched_load = 0, patched_fp_store = 0, patched_fp_load = 0;
    int patched_f16_store = 0, patched_f16_load = 0, patched_leaf = 0, skipped_rip = 0;
    int patched_5384ff5 = 0;

    for (SIZE_T i = 0; i + 12 <= text_sz; ++i) {
        if (text[i] != 0xC4) continue;
        BYTE b1 = text[i + 1];
        BYTE map = b1 & 0x1F;
        BYTE b2 = text[i + 2];
        if ((b2 & 0x03) != 0x01) continue; /* pp = 66 */
        BYTE op = text[i + 3];

        /*
         * Patch all Rosetta EmulateForward-unsafe AVX/AVX2/F16C memory ops across
         * BOTH .pdata functions AND Windows x64 leaf functions (no .pdata entry!):
         *   kind 1: vpmaskmovd/q load  (0F38 8C) / vmaskmovps/pd load  (0F38 2C/2D, W=0)
         *   kind 2: vpmaskmovd/q store (0F38 8E) / vmaskmovps/pd store (0F38 2E/2F, W=0)
         *   kind 3: vcvtps2ph store    (0F3A 1D, b2=79/7D, imm8<=0x0F)
         *   kind 4: vcvtph2ps load     (0F38 13, b2=79/7D)
         */
        int kind = 0;
        int is_fp_mask = 0;
        if (map == 0x02 && op == 0x8C) kind = 1;
        else if (map == 0x02 && op == 0x8E) kind = 2;
        else if (map == 0x02 && (op == 0x2C || op == 0x2D) && (b2 & 0x80) == 0) { kind = 1; is_fp_mask = 1; }
        else if (map == 0x02 && (op == 0x2E || op == 0x2F) && (b2 & 0x80) == 0) { kind = 2; is_fp_mask = 1; }
        else if (map == 0x03 && op == 0x1D && (b2 == 0x79 || b2 == 0x7D)) kind = 3;
        else if (map == 0x02 && op == 0x13 && (b2 == 0x79 || b2 == 0x7D)) kind = 4;
        else continue;

        BYTE modrm = text[i + 4];
        int mod = (modrm >> 6) & 3;
        int rm  = modrm & 7;
        if (mod == 3) continue; /* must be memory operand */

        DWORD rva = text_rva + (DWORD)i;
        int in_pdata = (!pdata || rva_in_pdata(pdata, pdata_count, rva));

        if (mod == 0 && rm == 5) {
            skipped_rip++;
            continue;
        }

        int R = (b1 >> 7) & 1;
        int X = (b1 >> 6) & 1;
        int B = (b1 >> 5) & 1;
        int W = (b2 >> 7) & 1;
        int is_64 = is_fp_mask ? (op == 0x2D || op == 0x2F) : W;
        int vvvv = (~(b2 >> 3)) & 0xF;
        int L = (b2 >> 2) & 1;
        int reg = ((modrm >> 3) & 7) | ((1 - R) << 3);

        int has_sib = (rm == 4);
        BYTE sib = has_sib ? text[i + 5] : 0;
        int sib_base = sib & 7;
        int disp_len = 0;
        if (mod == 1) disp_len = 1;
        else if (mod == 2) disp_len = 4;
        else if (mod == 0 && has_sib && sib_base == 5) disp_len = 4;

        size_t mem_len = 1u + (has_sib ? 1u : 0u) + (size_t)disp_len;
        size_t imm_len = (kind == 3) ? 1u : 0u; /* vcvtps2ph has trailing imm8 */
        size_t inst_len = 4u + mem_len + imm_len;
        if (inst_len < 5 || i + inst_len > text_sz) continue;
        if (kind == 3 && text[i + 4 + mem_len] > 0x0Fu) continue; /* reject non-rounding imm8 */
        if (slab_off + 128 > kSlabSize) break;

        BYTE *tramp = slab + slab_off;
        size_t p = 0;

        if (kind == 1 || kind == 2) {
            int is_load = (kind == 1);
            /* pushfq; push rax; push rcx; push rdx; push r8; push r9 (48B + 8B ret = 56B) */
            tramp[p++] = 0x9C;
            tramp[p++] = 0x50;
            tramp[p++] = 0x51;
            tramp[p++] = 0x52;
            tramp[p++] = 0x41; tramp[p++] = 0x50;
            tramp[p++] = 0x41; tramp[p++] = 0x51;

            /* LEA RAX, [orig_mem] */
            tramp[p++] = (BYTE)(0x48 | ((1 - X) << 1) | (1 - B));
            tramp[p++] = 0x8D;
            tramp[p++] = (BYTE)(modrm & 0xC7);
            if (has_sib) tramp[p++] = sib;
            if (disp_len > 0) {
                memcpy(tramp + p, &text[i + 5 + (has_sib ? 1 : 0)], (size_t)disp_len);
                p += (size_t)disp_len;
            }
            if (has_sib && sib_base == 4 && B == 1) {
                tramp[p++] = 0x48; tramp[p++] = 0x83; tramp[p++] = 0xC0; tramp[p++] = 56;
            }

            /* sub rsp, 0x48 */
            tramp[p++] = 0x48; tramp[p++] = 0x83; tramp[p++] = 0xEC; tramp[p++] = 0x48;

            p += emit_vmovdqu_rsp(tramp + p, 0, vvvv, L, 0x20);
            if (!is_load) {
                p += emit_vmovdqu_rsp(tramp + p, 0, reg, L, 0x00);
            }

            uint32_t lanes = L ? (is_64 ? 4u : 8u) : (is_64 ? 2u : 4u);
            tramp[p++] = 0xB9;
            memcpy(tramp + p, &lanes, 4); p += 4;
            tramp[p++] = 0x48; tramp[p++] = 0x89; tramp[p++] = 0xE2;

            uint64_t helper_addr = (uint64_t)(uintptr_t)(
                is_load ? (is_64 ? eb_helper_load64 : eb_helper_load32)
                        : (is_64 ? eb_helper_store64 : eb_helper_store32)
            );
            tramp[p++] = 0x49; tramp[p++] = 0xB8;
            memcpy(tramp + p, &helper_addr, 8); p += 8;
            tramp[p++] = 0x41; tramp[p++] = 0xFF; tramp[p++] = 0xD0;

            if (is_load) {
                p += emit_vmovdqu_rsp(tramp + p, 1, reg, L, 0x00);
            }

            /* add rsp, 0x48; pop r9; pop r8; pop rdx; pop rcx; pop rax; popfq; ret */
            tramp[p++] = 0x48; tramp[p++] = 0x83; tramp[p++] = 0xC4; tramp[p++] = 0x48;
            tramp[p++] = 0x41; tramp[p++] = 0x59;
            tramp[p++] = 0x41; tramp[p++] = 0x58;
            tramp[p++] = 0x5A;
            tramp[p++] = 0x59;
            tramp[p++] = 0x58;
            tramp[p++] = 0x9D;
            tramp[p++] = 0xC3;
        } else if (kind == 3) {
            /* vcvtps2ph imm8, ymm/xmm[reg], [mem]: convert to stack [rsp], then scalar mov -> [rax] */
            BYTE imm8 = text[i + 4 + mem_len];
            /* pushfq; push rax; push rcx; push rdx (32B + 8B ret = 40B) */
            tramp[p++] = 0x9C;
            tramp[p++] = 0x50;
            tramp[p++] = 0x51;
            tramp[p++] = 0x52;

            /* LEA RAX, [orig_mem] */
            tramp[p++] = (BYTE)(0x48 | ((1 - X) << 1) | (1 - B));
            tramp[p++] = 0x8D;
            tramp[p++] = (BYTE)(modrm & 0xC7);
            if (has_sib) tramp[p++] = sib;
            if (disp_len > 0) {
                memcpy(tramp + p, &text[i + 5 + (has_sib ? 1 : 0)], (size_t)disp_len);
                p += (size_t)disp_len;
            }
            if (has_sib && sib_base == 4 && B == 1) {
                tramp[p++] = 0x48; tramp[p++] = 0x83; tramp[p++] = 0xC0; tramp[p++] = 40;
            }

            /* sub rsp, 0x28 */
            tramp[p++] = 0x48; tramp[p++] = 0x83; tramp[p++] = 0xEC; tramp[p++] = 0x28;

            /* vcvtps2ph imm8, ymm/xmm[reg], [rsp] (stack is always RW, never faults) */
            tramp[p++] = 0xC4;
            tramp[p++] = (BYTE)(((reg < 8) ? 0x80 : 0x00) | 0x40 | 0x20 | 0x03);
            tramp[p++] = b2;
            tramp[p++] = 0x1D;
            tramp[p++] = (BYTE)(((reg & 7) << 3) | 4);
            tramp[p++] = 0x24;
            tramp[p++] = imm8;

            /* mov rcx, [rsp]; mov [rax], rcx */
            tramp[p++] = 0x48; tramp[p++] = 0x8B; tramp[p++] = 0x0C; tramp[p++] = 0x24;
            tramp[p++] = 0x48; tramp[p++] = 0x89; tramp[p++] = 0x08;
            if (L) {
                /* mov rdx, [rsp+8]; mov [rax+8], rdx */
                tramp[p++] = 0x48; tramp[p++] = 0x8B; tramp[p++] = 0x54; tramp[p++] = 0x24; tramp[p++] = 0x08;
                tramp[p++] = 0x48; tramp[p++] = 0x89; tramp[p++] = 0x50; tramp[p++] = 0x08;
            }

            /* add rsp, 0x28; pop rdx; pop rcx; pop rax; popfq; ret */
            tramp[p++] = 0x48; tramp[p++] = 0x83; tramp[p++] = 0xC4; tramp[p++] = 0x28;
            tramp[p++] = 0x5A;
            tramp[p++] = 0x59;
            tramp[p++] = 0x58;
            tramp[p++] = 0x9D;
            tramp[p++] = 0xC3;
        } else {
            /* vcvtph2ps ymm/xmm[reg], [mem]: scalar mov [rax] -> [rsp], then convert [rsp] -> ymm/xmm[reg] */
            /* pushfq; push rax; push rcx; push rdx (32B + 8B ret = 40B) */
            tramp[p++] = 0x9C;
            tramp[p++] = 0x50;
            tramp[p++] = 0x51;
            tramp[p++] = 0x52;

            /* LEA RAX, [orig_mem] */
            tramp[p++] = (BYTE)(0x48 | ((1 - X) << 1) | (1 - B));
            tramp[p++] = 0x8D;
            tramp[p++] = (BYTE)(modrm & 0xC7);
            if (has_sib) tramp[p++] = sib;
            if (disp_len > 0) {
                memcpy(tramp + p, &text[i + 5 + (has_sib ? 1 : 0)], (size_t)disp_len);
                p += (size_t)disp_len;
            }
            if (has_sib && sib_base == 4 && B == 1) {
                tramp[p++] = 0x48; tramp[p++] = 0x83; tramp[p++] = 0xC0; tramp[p++] = 40;
            }

            /* sub rsp, 0x28 */
            tramp[p++] = 0x48; tramp[p++] = 0x83; tramp[p++] = 0xEC; tramp[p++] = 0x28;

            /* mov rcx, [rax]; mov [rsp], rcx */
            tramp[p++] = 0x48; tramp[p++] = 0x8B; tramp[p++] = 0x08;
            tramp[p++] = 0x48; tramp[p++] = 0x89; tramp[p++] = 0x0C; tramp[p++] = 0x24;
            if (L) {
                /* mov rdx, [rax+8]; mov [rsp+8], rdx */
                tramp[p++] = 0x48; tramp[p++] = 0x8B; tramp[p++] = 0x50; tramp[p++] = 0x08;
                tramp[p++] = 0x48; tramp[p++] = 0x89; tramp[p++] = 0x54; tramp[p++] = 0x24; tramp[p++] = 0x08;
            }

            /* vcvtph2ps ymm/xmm[reg], [rsp] */
            tramp[p++] = 0xC4;
            tramp[p++] = (BYTE)(((reg < 8) ? 0x80 : 0x00) | 0x40 | 0x20 | 0x02);
            tramp[p++] = b2;
            tramp[p++] = 0x13;
            tramp[p++] = (BYTE)(((reg & 7) << 3) | 4);
            tramp[p++] = 0x24;

            /* add rsp, 0x28; pop rdx; pop rcx; pop rax; popfq; ret */
            tramp[p++] = 0x48; tramp[p++] = 0x83; tramp[p++] = 0xC4; tramp[p++] = 0x28;
            tramp[p++] = 0x5A;
            tramp[p++] = 0x59;
            tramp[p++] = 0x58;
            tramp[p++] = 0x9D;
            tramp[p++] = 0xC3;
        }

        /* Align next trampoline to 16 bytes */
        slab_off = (slab_off + p + 15u) & ~(SIZE_T)15u;

        /* Patch original instruction: E8 <rel32> + NOPs */
        BYTE *site = text + i;
        intptr_t disp = (intptr_t)tramp - (intptr_t)(site + 5);
        if (disp >= INT32_MIN && disp <= INT32_MAX) {
            site[0] = 0xE8;
            int32_t rel = (int32_t)disp;
            memcpy(site + 1, &rel, 4);
            for (size_t k = 5; k < inst_len; ++k) site[k] = 0x90;
            if (kind == 1) { if (is_fp_mask) patched_fp_load++; else patched_load++; }
            else if (kind == 2) { if (is_fp_mask) patched_fp_store++; else patched_store++; }
            else if (kind == 3) patched_f16_store++;
            else patched_f16_load++;
            if (!in_pdata) patched_leaf++;
            if (rva == 0x5384FF5u) patched_5384ff5 = 1;
            i += inst_len - 1;
        }
    }

    g_title_base = title_base;
    int patched_insertq = 0;
    char iq[8] = {0};
    if (!(GetEnvironmentVariableA("GTA6_NATIVE_INSERTQ", iq, sizeof(iq)) && iq[0] == '0'))
        patched_insertq = patch_insertq_sites(text, text_sz, text_rva, pdata, pdata_count, slab, &slab_off, kSlabSize);

    aud_pace(text, text_rva, text_sz);

    VirtualProtect(text, text_sz, orig_text_prot, &orig_text_prot);
    FlushInstructionCache(GetCurrentProcess(), text, text_sz);
    FlushInstructionCache(GetCurrentProcess(), slab, slab_off);

    shim_log("Universal Rosetta AVX2/F16C patch: title_base=%p slab=%p (%zu KB used) vpmaskmov(stores=%d loads=%d) vmaskmov(stores=%d loads=%d) f16c(stores=%d loads=%d) leaf=%d anchor_5384ff5=%d skipped_rip=%d insertq=%d",
             (void *)title_base, (void *)slab, slab_off / 1024u,
             patched_store, patched_load, patched_fp_store, patched_fp_load,
             patched_f16_store, patched_f16_load, patched_leaf, patched_5384ff5, skipped_rip, patched_insertq);
}

static HRESULT WINAPI Hook_D3D12CreateDevice(
    IUnknown *pAdapter,
    D3D_FEATURE_LEVEL MinimumFeatureLevel,
    REFIID riid,
    void **ppDevice
) {
    patch_rosetta_vpmaskmov_in_ram();
    aud_install();
    if (!g_orig_D3D12CreateDevice) {
        HMODULE m = GetModuleHandleA("d3d12.dll");
        if (!m) m = LoadLibraryA("d3d12.dll");
        if (m) {
            g_d3d12_mod = m;
            g_orig_D3D12CreateDevice = (PFN_D3D12CreateDevice)(void *)(
                g_orig_GetProcAddress ? g_orig_GetProcAddress(m, "D3D12CreateDevice")
                                      : GetProcAddress(m, "D3D12CreateDevice")
            );
        }
    }
    if (!g_orig_D3D12CreateDevice) {
        shim_log("ERROR: could not resolve real D3D12CreateDevice");
        return E_FAIL;
    }

    {
        char mtmp[8];
        int is_mullion = (GetModuleHandleA("d3d12core.dll") != NULL) ||
                         (GetEnvironmentVariableA("MULLION_D3D12_METAL4", mtmp, sizeof(mtmp)) > 0) ||
                         (GetEnvironmentVariableA("MULLION_LOG_PATH", mtmp, sizeof(mtmp)) > 0);
        if (is_mullion && !g_dxbc_hash_fix_explicit) {
            g_dxbc_hash_fix = 0;
        }
        if (is_mullion || !g_dxbc_hash_fix) {
            HMODULE m = g_d3d12_mod ? g_d3d12_mod : GetModuleHandleA("d3d12.dll");
            if (m) {
                PFN_D3D12EnableExperimentalFeatures pfn_exp = (PFN_D3D12EnableExperimentalFeatures)(void *)(
                    g_orig_GetProcAddress ? g_orig_GetProcAddress(m, "D3D12EnableExperimentalFeatures")
                                          : GetProcAddress(m, "D3D12EnableExperimentalFeatures")
                );
                if (pfn_exp) {
                    HRESULT hr_exp = pfn_exp(1, &kD3D12ExperimentalShaderModels, NULL, NULL);
                    shim_log("D3D12EnableExperimentalFeatures(ShaderModels) -> hr=0x%08lx (is_mullion=%d dxbc_hash_fix=%d)",
                             (unsigned long)hr_exp, is_mullion, g_dxbc_hash_fix);
                }
            }
        }
    }

    HRESULT hr = g_orig_D3D12CreateDevice(pAdapter, MinimumFeatureLevel, riid, ppDevice);
    shim_log("D3D12CreateDevice(adapter=%p, fl=0x%x, ppDevice=%p) -> hr=0x%08lx dev=%p",
             (void *)pAdapter, (unsigned)MinimumFeatureLevel, (void *)ppDevice,
             (unsigned long)hr, (ppDevice ? *ppDevice : NULL));

    if (SUCCEEDED(hr) && ppDevice && *ppDevice) {
        if (GetModuleHandleA("d3d12core.dll") != NULL && !g_dxbc_hash_fix_explicit && g_dxbc_hash_fix != 0) {
            g_dxbc_hash_fix = 0;
            shim_log("Mullion d3d12core.dll detected post-create -> disabled DXBC-HASH-FIX");
        }
        IUnknown *unk = (IUnknown *)(*ppDevice);
        ID3D12Device10 *dev10 = NULL;
        HRESULT hr10 = unk->lpVtbl->QueryInterface(unk, &kIID_ID3D12Device10, (void **)&dev10);
        if (SUCCEEDED(hr10) && dev10) {
            hook_device_vtable_ptr(dev10, 1);
            if ((void *)dev10 != *ppDevice) {
                hook_device_vtable_ptr(*ppDevice, 0);
            }
            dev10->lpVtbl->Release(dev10);
        } else {
            shim_log("WARN: QueryInterface(ID3D12Device10) hr=0x%08lx; hooking base device vtbl", (unsigned long)hr10);
            hook_device_vtable_ptr(*ppDevice, 0);
        }
    }
    return hr;
}

/*
 * Under Wine/macOS, K32GetProcessMemoryInfo populates PrivateUsage / PagefileUsage with
 * macOS VSZ (~116 GB sparse virtual reservations), making VODKA's HUD show "116 GB RAM".
 * Clamping PrivateUsage / PagefileUsage to WorkingSetSize reports real physical RSS (~4-6 GB).
 */
static BOOL WINAPI Hook_GetProcessMemoryInfo(
    HANDLE Process,
    PPROCESS_MEMORY_COUNTERS ppsmemCounters,
    DWORD cb
) {
    if (!g_orig_GetProcessMemoryInfo) return FALSE;
    BOOL ok = g_orig_GetProcessMemoryInfo(Process, ppsmemCounters, cb);
    if (ok && ppsmemCounters && cb >= sizeof(PROCESS_MEMORY_COUNTERS)) {
        if (ppsmemCounters->PagefileUsage > ppsmemCounters->WorkingSetSize) {
            ppsmemCounters->PagefileUsage = ppsmemCounters->WorkingSetSize;
        }
        if (ppsmemCounters->PeakPagefileUsage > ppsmemCounters->PeakWorkingSetSize) {
            ppsmemCounters->PeakPagefileUsage = ppsmemCounters->PeakWorkingSetSize;
        }
        if (cb >= sizeof(PROCESS_MEMORY_COUNTERS_EX)) {
            PPROCESS_MEMORY_COUNTERS_EX ex = (PPROCESS_MEMORY_COUNTERS_EX)ppsmemCounters;
            if (ex->PrivateUsage > ex->WorkingSetSize) {
                ex->PrivateUsage = ex->WorkingSetSize;
            }
        }
    }
    return ok;
}

static BOOL WINAPI Hook_UnmapViewOfFile2(HANDLE Process, PVOID BaseAddress, ULONG UnmapFlags) {
    LONG64 n = InterlockedIncrement64(&g_unmap_view2_calls);
    if (UnmapFlags & 0x2u /* MEM_PRESERVE_PLACEHOLDER */) {
        InterlockedIncrement64(&g_unmap_view2_preserve);
    }
    if (n <= 8 || (n % 5000) == 0) {
        uintptr_t ret_addr = (uintptr_t)__builtin_return_address(0);
        uintptr_t rva = (g_vodka_base && ret_addr >= (uintptr_t)g_vodka_base)
                        ? (ret_addr - (uintptr_t)g_vodka_base) : 0;
        shim_log("UnmapViewOfFile2 #%lld base=%p flags=0x%lx caller=+0x%llx (preserve=%lld)",
                 (long long)n, BaseAddress, (unsigned long)UnmapFlags,
                 (unsigned long long)rva, (long long)g_unmap_view2_preserve);
    }
    return g_orig_UnmapViewOfFile2 ? g_orig_UnmapViewOfFile2(Process, BaseAddress, UnmapFlags) : FALSE;
}

/*
 * Disable VODKA's XMemMapPhysicalPages live-neighbour view coalescing in RAM (zero disk writes):
 *
 * Under Windows, VODKA coalesces newly mapped 64 KB pages with adjacent live views (up to 4 MB)
 * by unmapping the live neighbour with UnmapViewOfFile2(..., MEM_PRESERVE_PLACEHOLDER) and
 * relying on its VEH (0x1406f7750) to catch and spin any concurrent thread that faults on the
 * lifted neighbour until MapViewOfFile3 finishes.
 *
 * Under CrossOver 26.3 / Wine 11.0 on macOS Darwin XNU, that unmap->remap window briefly exposes
 * readable zero-filled pages to concurrent title worker threads instead of faulting — causing
 * workers to read NULL vtables (e.g. R14=0x13559f9c0 -> RAX=0 -> AV at game+0x5247a9b) while
 * the neighbour is immediately valid again 2 us later!
 *
 * Patching vodka.exe +0x7f8747 (`je +0x7f8800` -> `jmp +0x7f8800; nop`) routes straight to
 * VODKA's own built-in no-lift mapping path (+0x7f8800 -> +0x7f8adc -> map_view_helper),
 * keeping single-call multi-page runs intact while NEVER unmapping live neighbouring views.
 */
static void patch_vodka_disable_neighbour_coalesce(HMODULE exe) {
    if (!exe) return;
    BYTE *base = (BYTE *)exe;
    static const BYTE kSiteSig[16] = {
        0x48, 0x8B, 0x05, 0x64, 0xFA, 0x48, 0x01, /* mov rax, [rip+0x148fa64] */
        0x48, 0x85, 0xC0,                         /* test rax, rax */
        0x0F, 0x84, 0xB3, 0x00, 0x00, 0x00        /* je +0x7f8800 */
    };
    static const BYTE kTargetSig[8] = {
        0x4C, 0x89, 0xE9,                         /* mov rcx, r13 */
        0xE9, 0xD4, 0x02, 0x00, 0x00              /* jmp +0x7f8adc */
    };
    static const BYTE kPatch[6] = {
        0xE9, 0xB4, 0x00, 0x00, 0x00,             /* jmp +0x7f8800 */
        0x90                                      /* nop */
    };

    /* 1. VODKA v0.7.5 (+0x7f873d -> +0x7f8800) */
    BYTE *site = base + 0x7F873Du;
    BYTE *target = base + 0x7F8800u;
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(site, &mbi, sizeof(mbi)) == sizeof(mbi) && mbi.State == MEM_COMMIT &&
        memcmp(site, kSiteSig, sizeof(kSiteSig)) == 0 &&
        memcmp(target, kTargetSig, sizeof(kTargetSig)) == 0) {
        BYTE *jcc = base + 0x7F8747u;
        DWORD oldProt = 0;
        if (!VirtualProtect(jcc, sizeof(kPatch), PAGE_EXECUTE_READWRITE, &oldProt)) {
            shim_log("XMem neighbour-coalesce patch: VirtualProtect failed err=%lu", GetLastError());
            return;
        }
        memcpy(jcc, kPatch, sizeof(kPatch));
        VirtualProtect(jcc, sizeof(kPatch), oldProt, &oldProt);
        FlushInstructionCache(GetCurrentProcess(), jcc, sizeof(kPatch));
        shim_log("XMem neighbour-coalesce patch: APPLIED at vodka+0x7f8747 (%p) -> jmp +0x7f8800 (live neighbours never lifted!)",
                 (void *)jcc);
        return;
    }

    /* 2. VODKA v0.8.1 (+0xa9d09d -> +0xa9d260) */
    static const BYTE kSiteSigV081[30] = {
        0x48, 0x8B, 0x05, 0x8C, 0xED, 0x8C, 0x01, /* mov rax, [rip+0x18ced8c] ; 0x236be30 */
        0x48, 0x85, 0xC0,                         /* test rax, rax */
        0x4C, 0x8B, 0xAD, 0x30, 0x01, 0x00, 0x00, /* mov r13, [rbp+0x130] */
        0x4C, 0x89, 0xB5, 0x90, 0x00, 0x00, 0x00, /* mov [rbp+0x90], r14 */
        0x0F, 0x84, 0xA5, 0x01, 0x00, 0x00        /* je +0xa9d260 */
    };
    static const BYTE kTargetSigV081[8] = {
        0x49, 0x89, 0xFC,                         /* mov r12, rdi */
        0xE9, 0x14, 0x02, 0x00, 0x00              /* jmp +0xa9d47c */
    };
    static const BYTE kPatchV081[6] = {
        0xE9, 0xA6, 0x01, 0x00, 0x00,             /* jmp +0xa9d260 */
        0x90                                      /* nop */
    };

    BYTE *site81 = base + 0xA9D09Du;
    BYTE *target81 = base + 0xA9D260u;
    if (VirtualQuery(site81, &mbi, sizeof(mbi)) == sizeof(mbi) && mbi.State == MEM_COMMIT &&
        VirtualQuery(target81, &mbi, sizeof(mbi)) == sizeof(mbi) && mbi.State == MEM_COMMIT &&
        memcmp(site81, kSiteSigV081, sizeof(kSiteSigV081)) == 0 &&
        memcmp(target81, kTargetSigV081, sizeof(kTargetSigV081)) == 0) {
        BYTE *jcc = base + 0xA9D0B5u;
        DWORD oldProt = 0;
        if (!VirtualProtect(jcc, sizeof(kPatchV081), PAGE_EXECUTE_READWRITE, &oldProt)) {
            shim_log("XMem neighbour-coalesce patch (v0.8.1): VirtualProtect failed err=%lu", GetLastError());
            return;
        }
        memcpy(jcc, kPatchV081, sizeof(kPatchV081));
        VirtualProtect(jcc, sizeof(kPatchV081), oldProt, &oldProt);
        FlushInstructionCache(GetCurrentProcess(), jcc, sizeof(kPatchV081));
        shim_log("XMem neighbour-coalesce patch (v0.8.1): APPLIED at vodka+0xa9d0b5 (%p) -> jmp +0xa9d260 (live neighbours never lifted!)",
                 (void *)jcc);
        return;
    }

    /* 3. VODKA v0.9.0-rc.4 (+0x812e1f -> +0x813bf6) */
    static const BYTE kSiteSigV090[23] = {
        0x48, 0x8B, 0x05, 0xE2, 0x10, 0xE0, 0x01, /* mov rax, [rip+0x1e010e2] ; 0x2613f08 */
        0x48, 0x85, 0xC0,                         /* test rax, rax */
        0x0F, 0x84, 0xC7, 0x0D, 0x00, 0x00,       /* je +0x813bf6 */
        0x48, 0x8B, 0x15, 0xDA, 0x10, 0xE0, 0x01  /* mov rdx, [rip+0x1e010da] ; 0x2613f10 */
    };
    static const BYTE kTargetSigV090[8] = {
        0x49, 0x89, 0xF7,                         /* mov r15, rsi */
        0xE9, 0xBB, 0xF4, 0xFF, 0xFF              /* jmp +0x8130b9 */
    };
    static const BYTE kPatchV090[6] = {
        0xE9, 0xC8, 0x0D, 0x00, 0x00,             /* jmp +0x813bf6 */
        0x90                                      /* nop */
    };

    BYTE *site90 = base + 0x812E1Fu;
    BYTE *target90 = base + 0x813BF6u;
    if (VirtualQuery(site90, &mbi, sizeof(mbi)) == sizeof(mbi) && mbi.State == MEM_COMMIT &&
        VirtualQuery(target90, &mbi, sizeof(mbi)) == sizeof(mbi) && mbi.State == MEM_COMMIT &&
        memcmp(site90, kSiteSigV090, sizeof(kSiteSigV090)) == 0 &&
        memcmp(target90, kTargetSigV090, sizeof(kTargetSigV090)) == 0) {
        BYTE *jcc = base + 0x812E29u;
        DWORD oldProt = 0;
        if (!VirtualProtect(jcc, sizeof(kPatchV090), PAGE_EXECUTE_READWRITE, &oldProt)) {
            shim_log("XMem neighbour-coalesce patch (v0.9.0-rc.4): VirtualProtect failed err=%lu", GetLastError());
            return;
        }
        memcpy(jcc, kPatchV090, sizeof(kPatchV090));
        VirtualProtect(jcc, sizeof(kPatchV090), oldProt, &oldProt);
        FlushInstructionCache(GetCurrentProcess(), jcc, sizeof(kPatchV090));
        shim_log("XMem neighbour-coalesce patch (v0.9.0-rc.4): APPLIED at vodka+0x812e29 (%p) -> jmp +0x813bf6 (live neighbours never lifted!)",
                 (void *)jcc);
        return;
    }

    shim_log("XMem neighbour-coalesce patch: signature mismatch at v0.7.5 (+0x7f873d), v0.8.1 (+0xa9d09d), and v0.9.0-rc.4 (+0x812e1f) (skipped)");
}

/*
 * Opt-in autonomous startup helper (GTA6_AUTO_START=1):
 * Once title screen renders (g_barrier_calls >= 300), pulses Shift/Enter/Gamepad-A
 * briefly every 2 s until Vice City 3D rendering begins (g_dispatch_mesh_calls > 0)
 * or 30 s elapse, then permanently disables itself so manual play is never affected.
 */
static int auto_start_pulse_active(void) {
    if (!g_auto_start_enabled) return 0;
    if (g_dispatch_mesh_calls > 0) {
        g_auto_start_enabled = 0;
        return 0;
    }
    if (g_barrier_calls < 300 && g_ecl_calls < 300) return 0;
    ULONGLONG now = GetTickCount64();
    if (g_auto_start_t0 == 0) {
        g_auto_start_t0 = now;
        shim_log("GTA6_AUTO_START: title screen active (bar=%lld ecl=%lld) — pulsing Shift/Enter/A to enter Vice City",
                 (long long)g_barrier_calls, (long long)g_ecl_calls);
    }
    ULONGLONG elapsed = now - g_auto_start_t0;
    if (elapsed > 30000ULL) {
        g_auto_start_enabled = 0;
        shim_log("GTA6_AUTO_START: 30 s window finished — disabled");
        return 0;
    }
    /* Pulse ON for 160 ms every 2000 ms (starting at t=1000 ms) */
    if (elapsed >= 1000ULL && ((elapsed - 1000ULL) % 2000ULL) < 160ULL) {
        LONG tap = (LONG)((elapsed - 1000ULL) / 2000ULL) + 1;
        if (tap > g_auto_start_taps) {
            g_auto_start_taps = tap;
            shim_log("GTA6_AUTO_START: pulse #%ld (bar=%lld ecl=%lld)",
                     (long)tap, (long long)g_barrier_calls, (long long)g_ecl_calls);
        }
        return 1;
    }
    return 0;
}

static SHORT WINAPI Hook_GetAsyncKeyState(int vKey) {
    SHORT r = g_orig_GetAsyncKeyState ? g_orig_GetAsyncKeyState(vKey) : 0;
    if ((vKey == VK_RETURN || vKey == VK_SHIFT || vKey == VK_LSHIFT) && auto_start_pulse_active()) {
        return (SHORT)(r | (SHORT)0x8001);
    }
    return r;
}

static DWORD WINAPI Hook_XInputGetState(DWORD dwUserIndex, SHIM_XINPUT_STATE *pState) {
    DWORD rc = g_orig_XInputGetState ? g_orig_XInputGetState(dwUserIndex, pState) : 1167u /* ERROR_DEVICE_NOT_CONNECTED */;
    if (dwUserIndex == 0 && pState && auto_start_pulse_active()) {
        if (rc != 0) {
            memset(pState, 0, sizeof(*pState));
            rc = 0;
        }
        pState->dwPacketNumber = (DWORD)(g_auto_start_taps + 1);
        pState->Gamepad.wButtons |= 0x1000u; /* XINPUT_GAMEPAD_A */
    }
    return rc;
}

static FARPROC WINAPI Hook_GetProcAddress(HMODULE hModule, LPCSTR lpProcName) {
    FARPROC p = g_orig_GetProcAddress(hModule, lpProcName);
    if (p && ((uintptr_t)lpProcName > 0xFFFFu) && strcmp(lpProcName, "D3D12CreateDevice") == 0) {
        if (!g_d3d12_mod) g_d3d12_mod = GetModuleHandleA("d3d12.dll");
        if (hModule == g_d3d12_mod) {
            g_orig_D3D12CreateDevice = (PFN_D3D12CreateDevice)(void *)p;
            shim_log("Intercepted GetProcAddress(d3d12.dll, D3D12CreateDevice) -> returning hook");
            return (FARPROC)(void *)Hook_D3D12CreateDevice;
        }
    }
    return p;
}

static int patch_iat(HMODULE mod, const char *target_dll, const char *func_name, void *new_fn, void **out_orig) {
    if (!mod) return 0;
    BYTE *base = (BYTE *)mod;
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;

    IMAGE_DATA_DIRECTORY *imp_dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!imp_dir->VirtualAddress || !imp_dir->Size) return 0;

    int patched = 0;
    IMAGE_IMPORT_DESCRIPTOR *desc = (IMAGE_IMPORT_DESCRIPTOR *)(base + imp_dir->VirtualAddress);
    for (; desc->Name; ++desc) {
        const char *dll_name = (const char *)(base + desc->Name);
        if (_stricmp(dll_name, target_dll) != 0) continue;

        IMAGE_THUNK_DATA *orig_thunk = (IMAGE_THUNK_DATA *)(base + (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
        IMAGE_THUNK_DATA *iat_thunk = (IMAGE_THUNK_DATA *)(base + desc->FirstThunk);
        for (; orig_thunk->u1.AddressOfData; ++orig_thunk, ++iat_thunk) {
            if (IMAGE_SNAP_BY_ORDINAL(orig_thunk->u1.Ordinal)) continue;
            IMAGE_IMPORT_BY_NAME *ibn = (IMAGE_IMPORT_BY_NAME *)(base + orig_thunk->u1.AddressOfData);
            if (strcmp((const char *)ibn->Name, func_name) != 0) continue;

            DWORD oldProt = 0;
            if (VirtualProtect(&iat_thunk->u1.Function, sizeof(void *), PAGE_READWRITE, &oldProt)) {
                if (out_orig && !*out_orig) {
                    *out_orig = (void *)(uintptr_t)iat_thunk->u1.Function;
                }
                iat_thunk->u1.Function = (ULONGLONG)(uintptr_t)new_fn;
                VirtualProtect(&iat_thunk->u1.Function, sizeof(void *), oldProt, &oldProt);
                patched++;
            }
        }
    }
    return patched;
}

static volatile LONG g_null_av_logged = 0;
static volatile LONG g_ill_insn_logged = 0;

static LONG CALLBACK Shim_VEH(PEXCEPTION_POINTERS ep) {
    if (!ep || !ep->ExceptionRecord) return EXCEPTION_CONTINUE_SEARCH;
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (ep->ContextRecord) exc_count(code, (LONG64)ep->ContextRecord->Rip);
    if (code == EXCEPTION_STACK_OVERFLOW ||
        (code == EXCEPTION_ILLEGAL_INSTRUCTION && InterlockedIncrement(&g_ill_insn_logged) <= 16)) {
        CONTEXT *c = ep->ContextRecord;
        void *rip = c ? (void *)(uintptr_t)c->Rip : NULL;
        void *rsp = c ? (void *)(uintptr_t)c->Rsp : NULL;
        HMODULE mod = NULL;
        char mname[MAX_PATH] = "<unknown>";
        if (rip && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)rip, &mod)) {
            GetModuleFileNameA(mod, mname, sizeof(mname));
        }
        shim_log("EXCEPTION code=0x%08lx tid=%lu RIP=%p (mod=%s base=%p +0x%llx) RSP=%p",
                 (unsigned long)code, (unsigned long)GetCurrentThreadId(),
                 rip, mname, (void *)mod,
                 (unsigned long long)((uintptr_t)rip - (uintptr_t)mod), rsp);
    } else if (code == EXCEPTION_ACCESS_VIOLATION &&
               ep->ExceptionRecord->NumberParameters >= 2 &&
               ep->ExceptionRecord->ExceptionInformation[1] < 0x10000ULL &&
               InterlockedIncrement(&g_null_av_logged) <= 4) {
        CONTEXT *c = ep->ContextRecord;
        void *rip = c ? (void *)(uintptr_t)c->Rip : NULL;
        ULONG_PTR rw = ep->ExceptionRecord->ExceptionInformation[0];
        ULONG_PTR fault_addr = ep->ExceptionRecord->ExceptionInformation[1];
        HMODULE mod = NULL;
        char mname[MAX_PATH] = "<unknown>";
        if (rip && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)rip, &mod)) {
            GetModuleFileNameA(mod, mname, sizeof(mname));
        }
        shim_log("NULL-PAGE AV tid=%lu rw=%llu addr=0x%llx RIP=%p (%s +0x%llx) RAX=0x%llx RBX=0x%llx RCX=0x%llx RDX=0x%llx RSI=0x%llx RDI=0x%llx R14=0x%llx R15=0x%llx",
                 (unsigned long)GetCurrentThreadId(), (unsigned long long)rw, (unsigned long long)fault_addr,
                 rip, mname, (unsigned long long)((uintptr_t)rip - (uintptr_t)mod),
                 c ? (unsigned long long)c->Rax : 0ULL, c ? (unsigned long long)c->Rbx : 0ULL,
                 c ? (unsigned long long)c->Rcx : 0ULL, c ? (unsigned long long)c->Rdx : 0ULL,
                 c ? (unsigned long long)c->Rsi : 0ULL, c ? (unsigned long long)c->Rdi : 0ULL,
                 c ? (unsigned long long)c->R14 : 0ULL, c ? (unsigned long long)c->R15 : 0ULL);
        if (c && c->R14 >= 0x10000ULL) {
            MEMORY_BASIC_INFORMATION mbi;
            if (VirtualQuery((LPCVOID)(uintptr_t)c->R14, &mbi, sizeof(mbi)) == sizeof(mbi)) {
                shim_log("  R14 VQ: base=%p alloc=%p size=0x%llx state=0x%lx prot=0x%lx type=0x%lx",
                         mbi.BaseAddress, mbi.AllocationBase, (unsigned long long)mbi.RegionSize,
                         (unsigned long)mbi.State, (unsigned long)mbi.Protect, (unsigned long)mbi.Type);
                if (mbi.State == MEM_COMMIT && (mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE))) {
                    const uint64_t *q = (const uint64_t *)(uintptr_t)c->R14;
                    shim_log("  R14[0x00..0x3F]: %016llx %016llx %016llx %016llx | %016llx %016llx %016llx %016llx",
                             (unsigned long long)q[0], (unsigned long long)q[1], (unsigned long long)q[2], (unsigned long long)q[3],
                             (unsigned long long)q[4], (unsigned long long)q[5], (unsigned long long)q[6], (unsigned long long)q[7]);
                    shim_log("  R14[0x40..0x7F]: %016llx %016llx %016llx %016llx | %016llx %016llx %016llx %016llx",
                             (unsigned long long)q[8], (unsigned long long)q[9], (unsigned long long)q[10], (unsigned long long)q[11],
                             (unsigned long long)q[12], (unsigned long long)q[13], (unsigned long long)q[14], (unsigned long long)q[15]);
                }
            }
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static DWORD WINAPI ExtraDllLoaderThread(LPVOID lp) {
    (void)lp;
    wchar_t path[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"GTA6_EXTRA_DLL", path, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        HMODULE hm = LoadLibraryW(path);
        shim_log("GTA6_EXTRA_DLL load '%ls' -> %p (err=%lu)", path, (void *)hm, hm ? 0UL : GetLastError());
    }
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    (void)hinstDLL;
    (void)lpvReserved;
    if (fdwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinstDLL);
        InitializeCriticalSection(&g_lock);
        AddVectoredExceptionHandler(1, Shim_VEH);

        HMODULE exe = GetModuleHandleW(NULL);
        g_vodka_base = (BYTE *)exe;
        g_d3d12_mod = GetModuleHandleA("d3d12.dll");
        g_orig_GetProcAddress = GetProcAddress;

        char auto_buf[16];
        if (GetEnvironmentVariableA("GTA6_AUTO_START", auto_buf, sizeof(auto_buf)) > 0 && auto_buf[0] == '1') {
            g_auto_start_enabled = 1;
        }
        char pack_buf[16];
        if (GetEnvironmentVariableA("GTA6_MESH_PACK", pack_buf, sizeof(pack_buf)) > 0 && pack_buf[0] == '0') {
            g_mesh_pack_enabled = 0;
        }
        if (GetEnvironmentVariableA("GTA6_MESH_SINK", pack_buf, sizeof(pack_buf)) > 0 && pack_buf[0] == '0') {
            g_mesh_sink_enabled = 0;
        }
        if (GetEnvironmentVariableA("GTA6_MESH_WPACK", pack_buf, sizeof(pack_buf)) > 0 && pack_buf[0] == '0') {
            g_mesh_wpack_enabled = 0;
        }
        if (GetEnvironmentVariableA("GTA6_GLOBAL_ALIAS_ALL", pack_buf, sizeof(pack_buf)) > 0 && pack_buf[0] == '1') {
            g_global_alias_all = 1;
        }
        if (GetEnvironmentVariableA("GTA6_NARROW_COPY_ALIAS", pack_buf, sizeof(pack_buf)) > 0 && pack_buf[0] == '1') {
            g_narrow_copy_alias = 1;
        }
        if (GetEnvironmentVariableA("GTA6_FORCE_EMU_EB", pack_buf, sizeof(pack_buf)) > 0 && pack_buf[0] == '1') {
            g_force_emu_eb = 1;
        }
        if (GetEnvironmentVariableA("GTA6_SHIM_FAST_PATH", pack_buf, sizeof(pack_buf)) > 0 && pack_buf[0] == '0') {
            g_shim_fast_path = 0;
        }
        if (GetEnvironmentVariableA("GTA6_DXBC_HASH_FIX", pack_buf, sizeof(pack_buf)) > 0) {
            g_dxbc_hash_fix = (pack_buf[0] == '0') ? 0 : 1;
            g_dxbc_hash_fix_explicit = 1;
        }
        if (GetEnvironmentVariableA("GTA6_MESH_TRIM", pack_buf, sizeof(pack_buf)) > 0) {
            g_mesh_trim_level = atoi(pack_buf);
        }
        if (GetEnvironmentVariableA("GTA6_MESH_PASSB_RETRY", pack_buf, sizeof(pack_buf)) > 0 && pack_buf[0] == '1') {
            g_mesh_passb_retry = 1;
        }
        char ev_buf[64];
        if (GetEnvironmentVariableA("GTA6_BISECT_SKIP_MASK", ev_buf, sizeof(ev_buf)) > 0) {
            g_bisect_skip_mask = (uint32_t)strtoul(ev_buf, NULL, 0);
        }
        if (GetEnvironmentVariableA("GTA6_BISECT_LOG_FAM", ev_buf, sizeof(ev_buf)) > 0) {
            g_bisect_log_fam = (uint32_t)strtoul(ev_buf, NULL, 0);
        }
        if (GetEnvironmentVariableA("GTA6_BISECT_HMIN", ev_buf, sizeof(ev_buf)) > 0) {
            g_bisect_hmin = (uint32_t)strtoul(ev_buf, NULL, 0);
        }
        if (GetEnvironmentVariableA("GTA6_BISECT_HMAX", ev_buf, sizeof(ev_buf)) > 0) {
            g_bisect_hmax = (uint32_t)strtoul(ev_buf, NULL, 0);
        }
        if (GetEnvironmentVariableA("GTA6_BISECT_IMMEDIATE", ev_buf, sizeof(ev_buf)) > 0 && ev_buf[0] == '1') {
            g_bisect_immediate = 1;
        }
        if (GetEnvironmentVariableA("GTA6_SKIP_H32", ev_buf, sizeof(ev_buf)) > 0) {
            g_skip_h32 = (uint32_t)strtoul(ev_buf, NULL, 0);
        }
        if (GetEnvironmentVariableA("GTA6_DUMP_H32", ev_buf, sizeof(ev_buf)) > 0) {
            g_dump_h32 = (uint32_t)strtoul(ev_buf, NULL, 0);
        }
        char abort_buf[32];
        if (GetEnvironmentVariableA("GTA6_GPU_STALL_ABORT_S", abort_buf, sizeof(abort_buf)) > 0) {
            int v = atoi(abort_buf);
            if (v <= 0) g_gpu_stall_abort_s = 0;
            else if (v < 5) g_gpu_stall_abort_s = 5;
            else if (v > 25) g_gpu_stall_abort_s = 25; /* strictly << 40s macOS WindowServer watchdog */
            else g_gpu_stall_abort_s = v;
        }

        if (g_bisect_skip_mask || g_bisect_log_fam || g_skip_h32) {
            g_shim_fast_path = 0;
        }
        /* Debugging switches always take precedence over the play profile. */
        if (g_shim_fast_path && !g_dump_h32 &&
            GetEnvironmentVariableA("GTA6_SHIM_STATS", ev_buf, sizeof(ev_buf)) == 1 && ev_buf[0] == '0') {
            g_shim_stats = 0;
            shim_log("Detailed barrier counts and PSO IDs disabled (GTA6_SHIM_STATS=0). Heartbeat and stall detection active.");
        }
        int p1 = patch_iat(exe, "d3d12.dll", "D3D12CreateDevice", (void *)Hook_D3D12CreateDevice, (void **)&g_orig_D3D12CreateDevice);
        int p2 = patch_iat(exe, "kernel32.dll", "GetProcAddress", (void *)Hook_GetProcAddress, (void **)&g_orig_GetProcAddress);
        int p3 = patch_iat(exe, "kernel32.dll", "K32GetProcessMemoryInfo", (void *)Hook_GetProcessMemoryInfo, (void **)&g_orig_GetProcessMemoryInfo);
        int p4 = patch_iat(exe, "psapi.dll", "GetProcessMemoryInfo", (void *)Hook_GetProcessMemoryInfo, (void **)&g_orig_GetProcessMemoryInfo);
        int p5 = patch_iat(exe, "api-ms-win-core-memory-l1-1-5.dll", "UnmapViewOfFile2", (void *)Hook_UnmapViewOfFile2, (void **)&g_orig_UnmapViewOfFile2);
        int p6 = 0, p7 = 0;
        if (g_auto_start_enabled) {
            p6 = patch_iat(exe, "user32.dll", "GetAsyncKeyState", (void *)Hook_GetAsyncKeyState, (void **)&g_orig_GetAsyncKeyState);
            p7 = patch_iat(exe, "xinput1_4.dll", "XInputGetState", (void *)Hook_XInputGetState, (void **)&g_orig_XInputGetState);
        }
        shim_log("Attached to exe=%p (d3d12.dll=%p): IAT patched D3D12CreateDevice=%d (orig=%p), GetProcAddress=%d, GetProcessMemoryInfo=%d+%d, UnmapViewOfFile2=%d, AutoStart=%d(key=%d xinput=%d), FastPath=%d, DxbcHashFix=%d, MeshPack=%d, GlobalAliasAll=%d, GpuStallAbort=%ds, Bisect(mask=0x%x log=0x%x h=[0x%08x..0x%08x] skip_h32=0x%08x dump=0x%08x)",
                 (void *)exe, (void *)g_d3d12_mod, p1, (void *)g_orig_D3D12CreateDevice, p2, p3, p4, p5, g_auto_start_enabled, p6, p7, g_shim_fast_path, g_dxbc_hash_fix, g_mesh_pack_enabled, g_global_alias_all, g_gpu_stall_abort_s,
                 (unsigned)g_bisect_skip_mask, (unsigned)g_bisect_log_fam, (unsigned)g_bisect_hmin, (unsigned)g_bisect_hmax, (unsigned)g_skip_h32, (unsigned)g_dump_h32);
        patch_vodka_disable_neighbour_coalesce(exe);
        wchar_t extra_chk[8];
        if (GetEnvironmentVariableW(L"GTA6_EXTRA_DLL", extra_chk, 8) > 0) {
            HANDLE th = CreateThread(NULL, 0, ExtraDllLoaderThread, NULL, 0, NULL);
            if (th) CloseHandle(th);
        }
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        InterlockedExchange(&g_monitor_stop, 1);
        shim_log("Detaching. Totals: barrier_calls=%lld transitions=%lld ind_trans=%lld alias=%lld uavs=%lld skipped=%lld ecl=%lld sig=%lld wait=%lld close=%lld reset=%lld mesh=%lld ei=%lld skip_noop_mesh=%lld skip_noop_ei=%lld ms_pack=%lld/%lld(stores=%lld zeroed=%lld pruned=%lld sink=%lld/%lld wpack=%lld/%lld noop=%lld passb=%lld) unmap2=%lld(preserve=%lld)",
                 (long long)g_barrier_calls,
                 (long long)g_emitted_transitions,
                 (long long)g_emitted_ind_trans,
                 (long long)g_emitted_aliasing,
                 (long long)g_emitted_uavs,
                 (long long)g_skipped_barriers,
                 (long long)g_ecl_calls,
                 (long long)g_q_signal_calls,
                 (long long)g_q_wait_calls,
                 (long long)g_cmd_close_calls,
                 (long long)g_cmd_reset_calls,
                 (long long)g_dispatch_mesh_calls,
                 (long long)g_ei_total_calls,
                 (long long)g_skipped_noop_mesh_draws,
                 (long long)g_skipped_noop_ei_draws,
                 (long long)g_ms_pso_packed,
                 (long long)g_ms_pso_seen,
                 (long long)g_ms_pso_calls_patched,
                 (long long)g_ms_pso_dead_zeroed,
                 (long long)g_ms_pso_elems_pruned,
                 (long long)g_ms_pso_sunk,
                 (long long)g_ms_pso_stores_sunk,
                 (long long)g_ms_pso_wpacked,
                 (long long)g_ms_pso_wpack_donors,
                 (long long)g_ms_pso_xpc_noop,
                 (long long)g_ms_pso_passb_retries,
                 (long long)g_unmap_view2_calls,
                 (long long)g_unmap_view2_preserve);
        dump_ei_and_barrier_summary("DETACH");
        EnterCriticalSection(&g_lock);
        if (g_log) {
            fclose(g_log);
            g_log = NULL;
        }
        LeaveCriticalSection(&g_lock);
        DeleteCriticalSection(&g_lock);
    }
    return TRUE;
}
