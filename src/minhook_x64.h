#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <string.h>

// Allocate executable memory within +-1.5GB of `near_addr` so a 5-byte E9 relative jump works.
static uint8_t* alloc_near_exec(void* near_addr, size_t size) {
    uintptr_t base = (uintptr_t)near_addr & ~(uintptr_t)0xFFFF;
    const uintptr_t step = 0x10000;
    for (int dir = 0; dir < 2; dir++) {
        for (uintptr_t off = step; off < 0x60000000ULL; off += step) {
            uintptr_t cand = dir == 0 ? (base + off) : (base > off ? base - off : 0);
            if (!cand) break;
            void* p = VirtualAlloc((void*)cand, size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
            if (p) return (uint8_t*)p;
        }
    }
    return NULL;
}

// Install a 5-byte near-jump hook at `target` (stealing `stolen_len` bytes, which MUST be >= 5
// and contain NO RIP-relative or relative-branch instructions).
// Returns trampoline pointer to call original function.
static void* install_hook_near(void* target, void* detour, size_t stolen_len) {
    if (stolen_len < 5 || stolen_len > 32) return NULL;
    // Layout of allocated 64-byte page block:
    //   [0..13]  : relay stub -> FF 25 00 00 00 00 <8-byte detour addr>
    //   [16..63] : trampoline -> <stolen_len bytes> + FF 25 00 00 00 00 <8-byte target+stolen_len>
    static uint8_t* g_pool = NULL;
    static size_t g_pool_off = 0;
    static const size_t POOL_SZ = 65536;
    if (!g_pool || g_pool_off + 64 > POOL_SZ) {
        g_pool = alloc_near_exec(target, POOL_SZ);
        if (!g_pool) return NULL;
        g_pool_off = 0;
    }
    uint8_t* block = g_pool + g_pool_off;
    g_pool_off += 64;

    uint8_t* relay = block;
    uint8_t* tramp = block + 16;

    // Relay: jmp qword ptr [rip+0]; dq detour
    relay[0] = 0xFF; relay[1] = 0x25;
    *(uint32_t*)(relay + 2) = 0;
    *(uint64_t*)(relay + 6) = (uint64_t)(uintptr_t)detour;

    // Trampoline: copy stolen bytes + jmp qword ptr [rip+0]; dq (target + stolen_len)
    memcpy(tramp, target, stolen_len);
    tramp[stolen_len + 0] = 0xFF;
    tramp[stolen_len + 1] = 0x25;
    *(uint32_t*)(tramp + stolen_len + 2) = 0;
    *(uint64_t*)(tramp + stolen_len + 6) = (uint64_t)((uintptr_t)target + stolen_len);

    // Patch target with 5-byte relative jmp to relay + NOPs
    int64_t rel = (int64_t)((uintptr_t)relay - ((uintptr_t)target + 5));
    if (rel < INT32_MIN || rel > INT32_MAX) return NULL;

    DWORD oldProt = 0;
    if (!VirtualProtect(target, stolen_len, PAGE_EXECUTE_READWRITE, &oldProt)) return NULL;
    uint8_t* t = (uint8_t*)target;
    t[0] = 0xE9;
    *(int32_t*)(t + 1) = (int32_t)rel;
    for (size_t i = 5; i < stolen_len; i++) t[i] = 0x90;
    DWORD dummy = 0;
    VirtualProtect(target, stolen_len, oldProt, &dummy);
    FlushInstructionCache(GetCurrentProcess(), target, stolen_len);
    return tramp;
}

// Redirect a 5-byte `E8 rel32` call instruction at `call_site` to `detour`.
// Returns the original call target address.
static void* patch_call_near(void* call_site, void* detour) {
    uint8_t* p = (uint8_t*)call_site;
    if (p[0] != 0xE8) return NULL;
    int32_t old_rel = *(int32_t*)(p + 1);
    void* orig_target = (void*)((uintptr_t)call_site + 5 + (int64_t)old_rel);

    static uint8_t* g_call_pool = NULL;
    static size_t g_call_off = 0;
    if (!g_call_pool || g_call_off + 32 > 65536) {
        g_call_pool = alloc_near_exec(call_site, 65536);
        if (!g_call_pool) return NULL;
        g_call_off = 0;
    }
    uint8_t* relay = g_call_pool + g_call_off;
    g_call_off += 32;

    relay[0] = 0xFF; relay[1] = 0x25;
    *(uint32_t*)(relay + 2) = 0;
    *(uint64_t*)(relay + 6) = (uint64_t)(uintptr_t)detour;

    int64_t rel = (int64_t)((uintptr_t)relay - ((uintptr_t)call_site + 5));
    if (rel < INT32_MIN || rel > INT32_MAX) return NULL;

    DWORD oldProt = 0;
    if (!VirtualProtect(call_site, 5, PAGE_EXECUTE_READWRITE, &oldProt)) return NULL;
    *(int32_t*)(p + 1) = (int32_t)rel;
    DWORD dummy = 0;
    VirtualProtect(call_site, 5, oldProt, &dummy);
    FlushInstructionCache(GetCurrentProcess(), call_site, 5);
    return orig_target;
}
