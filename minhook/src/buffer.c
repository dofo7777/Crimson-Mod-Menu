/*
 *  MinHook - The Minimalistic API Hooking Library for x64/x86
 *  Copyright (C) 2009-2017 Tsuda Kageyu.
 *  All rights reserved.
 *
 *  Redistribution and use in source and binary forms, with or without
 *  modification, are permitted provided that the following conditions
 *  are met:
 *
 *   1. Redistributions of source code must retain the above copyright
 *      notice, this list of conditions and the following disclaimer.
 *   2. Redistributions in binary form must reproduce the above copyright
 *      notice, this list of conditions and the following disclaimer in the
 *      documentation and/or other materials provided with the distribution.
 *
 *  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 *  "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
 *  TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
 *  PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER
 *  OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 *  EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 *  PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 *  PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
 *  LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
 *  NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 *  SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include <windows.h>
#include "buffer.h"

// Size of each memory block. (= page size of VirtualAlloc)
#define MEMORY_BLOCK_SIZE 0x1000

// 目标入口用 rel32 跳到跳板；接近 ±2 GiB 搜索，并留出 64 KiB 边界余量。
#define MAX_MEMORY_RANGE 0x7FFF0000

// Memory protection flags to check the executable address.
#define PAGE_EXECUTE_FLAGS \
    (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)

// Memory slot.
typedef struct _MEMORY_SLOT
{
    union
    {
        struct _MEMORY_SLOT *pNext;
        UINT8 buffer[MEMORY_SLOT_SIZE];
    };
} MEMORY_SLOT, *PMEMORY_SLOT;

// Memory block info. Placed at the head of each block.
typedef struct _MEMORY_BLOCK
{
    struct _MEMORY_BLOCK *pNext;
    PMEMORY_SLOT pFree;         // First element of the free slot list.
    UINT usedCount;
} MEMORY_BLOCK, *PMEMORY_BLOCK;

//-------------------------------------------------------------------------
// Global Variables:
//-------------------------------------------------------------------------

// First element of the memory block list.
PMEMORY_BLOCK g_pMemoryBlocks;

// 最近一次跳板内存块分配失败的 Win32 诊断信息。
static DWORD g_lastBufferAllocationError;
static UINT g_lastBufferAllocationAttempts;
static UINT g_lastBufferVirtualQueryCalls;
static UINT g_lastBufferVirtualQueryFailures;
static DWORD g_lastBufferVirtualQueryError;

//-------------------------------------------------------------------------
VOID InitializeBuffer(VOID)
{
    // Nothing to do for now.
}

//-------------------------------------------------------------------------
VOID UninitializeBuffer(VOID)
{
    PMEMORY_BLOCK pBlock = g_pMemoryBlocks;
    g_pMemoryBlocks = NULL;

    while (pBlock)
    {
        PMEMORY_BLOCK pNext = pBlock->pNext;
        VirtualFree(pBlock, 0, MEM_RELEASE);
        pBlock = pNext;
    }
}

//-------------------------------------------------------------------------
#if defined(_M_X64) || defined(__x86_64__)
static SIZE_T QueryMemoryRegion(ULONG_PTR address,
                               MEMORY_BASIC_INFORMATION* information)
{
    ++g_lastBufferVirtualQueryCalls;
    SetLastError(ERROR_SUCCESS);
    SIZE_T result = VirtualQuery((LPCVOID)address, information,
                                 sizeof(*information));
    if (result == 0)
    {
        ++g_lastBufferVirtualQueryFailures;
        g_lastBufferVirtualQueryError = GetLastError();
    }
    return result;
}

static LPVOID FindPrevFreeRegion(LPVOID pAddress, LPVOID pMinAddr, DWORD dwAllocationGranularity)
{
    ULONG_PTR tryAddr = (ULONG_PTR)pAddress;

    if (dwAllocationGranularity == 0)
        return NULL;

    // Round down to the allocation granularity.
    tryAddr -= tryAddr % dwAllocationGranularity;

    // Start from the previous allocation granularity multiply.
    if (tryAddr < dwAllocationGranularity)
        return NULL;
    tryAddr -= dwAllocationGranularity;

    while (tryAddr >= (ULONG_PTR)pMinAddr)
    {
        MEMORY_BASIC_INFORMATION mbi;
        if (QueryMemoryRegion(tryAddr, &mbi) == 0)
        {
            // 查询失败时只跳过一个粒度，并受最小地址边界限制。
            if (tryAddr < dwAllocationGranularity ||
                tryAddr - dwAllocationGranularity < (ULONG_PTR)pMinAddr)
                break;
            tryAddr -= dwAllocationGranularity;
            continue;
        }

        if (mbi.State == MEM_FREE)
            return (LPVOID)tryAddr;

        ULONG_PTR regionBase = (ULONG_PTR)mbi.BaseAddress;
        if (regionBase <= (ULONG_PTR)pMinAddr)
            break;

        // 从当前内存区之前的粒度边界继续，避免依赖 AllocationBase 跳过相邻区域。
        ULONG_PTR previous = regionBase - 1;
        previous -= previous % dwAllocationGranularity;
        if (previous >= tryAddr)
        {
            if (tryAddr < dwAllocationGranularity)
                break;
            previous = tryAddr - dwAllocationGranularity;
        }
        if (previous < (ULONG_PTR)pMinAddr)
            break;
        tryAddr = previous;
    }

    return NULL;
}
#endif

//-------------------------------------------------------------------------
#if defined(_M_X64) || defined(__x86_64__)
static LPVOID FindNextFreeRegion(LPVOID pAddress, LPVOID pMaxAddr, DWORD dwAllocationGranularity)
{
    ULONG_PTR tryAddr = (ULONG_PTR)pAddress;

    if (dwAllocationGranularity == 0)
        return NULL;

    // Round down to the allocation granularity.
    tryAddr -= tryAddr % dwAllocationGranularity;

    // Start from the next allocation granularity multiply.
    if (tryAddr > ~(ULONG_PTR)0 - dwAllocationGranularity)
        return NULL;
    tryAddr += dwAllocationGranularity;

    while (tryAddr <= (ULONG_PTR)pMaxAddr)
    {
        MEMORY_BASIC_INFORMATION mbi;
        if (QueryMemoryRegion(tryAddr, &mbi) == 0)
        {
            // 查询失败时只跳过一个粒度，并受最大地址边界限制。
            if (tryAddr > ~(ULONG_PTR)0 - dwAllocationGranularity ||
                tryAddr + dwAllocationGranularity > (ULONG_PTR)pMaxAddr)
                break;
            tryAddr += dwAllocationGranularity;
            continue;
        }

        if (mbi.State == MEM_FREE)
            return (LPVOID)tryAddr;

        ULONG_PTR regionBase = (ULONG_PTR)mbi.BaseAddress;
        if (mbi.RegionSize > ~(ULONG_PTR)0 - regionBase)
            break;
        ULONG_PTR regionEnd = regionBase + mbi.RegionSize;
        if (regionEnd > ~(ULONG_PTR)0 - (dwAllocationGranularity - 1))
            break;

        // 从内存区末尾向上对齐，且确保地址严格前进。
        ULONG_PTR next = regionEnd + dwAllocationGranularity - 1;
        next -= next % dwAllocationGranularity;
        if (next <= tryAddr)
        {
            if (tryAddr > ~(ULONG_PTR)0 - dwAllocationGranularity)
                break;
            next = tryAddr + dwAllocationGranularity;
        }
        tryAddr = next;
    }

    return NULL;
}
#endif

//-------------------------------------------------------------------------
static PMEMORY_BLOCK GetMemoryBlockInRange(LPVOID pOrigin, ULONG_PTR range)
{
    PMEMORY_BLOCK pBlock;
    g_lastBufferAllocationError = ERROR_SUCCESS;
    g_lastBufferAllocationAttempts = 0;
    g_lastBufferVirtualQueryCalls = 0;
    g_lastBufferVirtualQueryFailures = 0;
    g_lastBufferVirtualQueryError = ERROR_SUCCESS;
#if defined(_M_X64) || defined(__x86_64__)
    ULONG_PTR minAddr;
    ULONG_PTR maxAddr;

    SYSTEM_INFO si;
    GetSystemInfo(&si);
    minAddr = (ULONG_PTR)si.lpMinimumApplicationAddress;
    maxAddr = (ULONG_PTR)si.lpMaximumApplicationAddress;

    // pOrigin ± range
    if ((ULONG_PTR)pOrigin > range && minAddr < (ULONG_PTR)pOrigin - range)
        minAddr = (ULONG_PTR)pOrigin - range;

    if ((ULONG_PTR)pOrigin + range > (ULONG_PTR)pOrigin && maxAddr > (ULONG_PTR)pOrigin + range)
        maxAddr = (ULONG_PTR)pOrigin + range;

    // Make room for MEMORY_BLOCK_SIZE bytes.
    maxAddr -= MEMORY_BLOCK_SIZE - 1;
#endif

    // Look the registered blocks for a reachable one.
    for (pBlock = g_pMemoryBlocks; pBlock != NULL; pBlock = pBlock->pNext)
    {
#if defined(_M_X64) || defined(__x86_64__)
        // Ignore the blocks too far.
        if ((ULONG_PTR)pBlock < minAddr || (ULONG_PTR)pBlock >= maxAddr)
            continue;
#endif
        // The block has at least one unused slot.
        if (pBlock->pFree != NULL)
            return pBlock;
    }

#if defined(_M_X64) || defined(__x86_64__)
    // Alloc a new block above if not found.
    {
        LPVOID pAlloc = pOrigin;
        while ((ULONG_PTR)pAlloc >= minAddr)
        {
            pAlloc = FindPrevFreeRegion(pAlloc, (LPVOID)minAddr, si.dwAllocationGranularity);
            if (pAlloc == NULL)
                break;

            pBlock = (PMEMORY_BLOCK)VirtualAlloc(
                pAlloc, MEMORY_BLOCK_SIZE, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
            if (pBlock != NULL)
                break;
            ++g_lastBufferAllocationAttempts;
            g_lastBufferAllocationError = GetLastError();
        }
    }

    // Alloc a new block below if not found.
    if (pBlock == NULL)
    {
        LPVOID pAlloc = pOrigin;
        while ((ULONG_PTR)pAlloc <= maxAddr)
        {
            pAlloc = FindNextFreeRegion(pAlloc, (LPVOID)maxAddr, si.dwAllocationGranularity);
            if (pAlloc == NULL)
                break;

            pBlock = (PMEMORY_BLOCK)VirtualAlloc(
                pAlloc, MEMORY_BLOCK_SIZE, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
            if (pBlock != NULL)
                break;
            ++g_lastBufferAllocationAttempts;
            g_lastBufferAllocationError = GetLastError();
        }
    }
#else
    // In x86 mode, a memory block can be placed anywhere.
    pBlock = (PMEMORY_BLOCK)VirtualAlloc(
        NULL, MEMORY_BLOCK_SIZE, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (pBlock == NULL)
    {
        ++g_lastBufferAllocationAttempts;
        g_lastBufferAllocationError = GetLastError();
    }
#endif

    if (pBlock != NULL)
    {
        // Build a linked list of all the slots.
        PMEMORY_SLOT pSlot = (PMEMORY_SLOT)pBlock + 1;
        pBlock->pFree = NULL;
        pBlock->usedCount = 0;
        do
        {
            pSlot->pNext = pBlock->pFree;
            pBlock->pFree = pSlot;
            pSlot++;
        } while ((ULONG_PTR)pSlot - (ULONG_PTR)pBlock <= MEMORY_BLOCK_SIZE - MEMORY_SLOT_SIZE);

        pBlock->pNext = g_pMemoryBlocks;
        g_pMemoryBlocks = pBlock;
    }

    return pBlock;
}

//-------------------------------------------------------------------------
static PMEMORY_BLOCK GetMemoryBlock(LPVOID pOrigin)
{
#if defined(_M_X64) || defined(__x86_64__)
    return GetMemoryBlockInRange(pOrigin, MAX_MEMORY_RANGE);
#else
    return GetMemoryBlockInRange(pOrigin, 0);
#endif
}

//-------------------------------------------------------------------------
// ReserveBufferNear：游戏运行后主映像附近的地址很快被占满；启动早期在
// pOrigin ± range 内登记一个跳板块，并永久占用其中一个槽，使块不会因
// FreeBuffer 计数归零被释放，后续 Hook 复用其余空槽。
BOOL ReserveBufferNear(LPVOID pOrigin, ULONG_PTR range)
{
    PMEMORY_SLOT  pSlot;
    PMEMORY_BLOCK pBlock = GetMemoryBlockInRange(pOrigin, range);
    if (pBlock == NULL || pBlock->pFree == NULL)
        return FALSE;

    pSlot = pBlock->pFree;
    pBlock->pFree = pSlot->pNext;
    pBlock->usedCount++;
    return TRUE;
}

//-------------------------------------------------------------------------
LPVOID AllocateBuffer(LPVOID pOrigin)
{
    PMEMORY_SLOT  pSlot;
    PMEMORY_BLOCK pBlock = GetMemoryBlock(pOrigin);
    if (pBlock == NULL)
        return NULL;

    // Remove an unused slot from the list.
    pSlot = pBlock->pFree;
    pBlock->pFree = pSlot->pNext;
    pBlock->usedCount++;
#ifdef _DEBUG
    // Fill the slot with INT3 for debugging.
    memset(pSlot, 0xCC, sizeof(MEMORY_SLOT));
#endif
    return pSlot;
}

// GetLastBufferAllocationDiagnostic：读取最近一次分配失败的诊断信息。
VOID GetLastBufferAllocationDiagnostic(DWORD* lastError,
                                       UINT* allocationAttempts,
                                       UINT* virtualQueryCalls,
                                       UINT* virtualQueryFailures,
                                       DWORD* virtualQueryLastError)
{
    if (lastError) *lastError = g_lastBufferAllocationError;
    if (allocationAttempts)
        *allocationAttempts = g_lastBufferAllocationAttempts;
    if (virtualQueryCalls)
        *virtualQueryCalls = g_lastBufferVirtualQueryCalls;
    if (virtualQueryFailures)
        *virtualQueryFailures = g_lastBufferVirtualQueryFailures;
    if (virtualQueryLastError)
        *virtualQueryLastError = g_lastBufferVirtualQueryError;
}

//-------------------------------------------------------------------------
VOID FreeBuffer(LPVOID pBuffer)
{
    PMEMORY_BLOCK pBlock = g_pMemoryBlocks;
    PMEMORY_BLOCK pPrev = NULL;
    ULONG_PTR pTargetBlock = ((ULONG_PTR)pBuffer / MEMORY_BLOCK_SIZE) * MEMORY_BLOCK_SIZE;

    while (pBlock != NULL)
    {
        if ((ULONG_PTR)pBlock == pTargetBlock)
        {
            PMEMORY_SLOT pSlot = (PMEMORY_SLOT)pBuffer;
#ifdef _DEBUG
            // Clear the released slot for debugging.
            memset(pSlot, 0x00, sizeof(MEMORY_SLOT));
#endif
            // Restore the released slot to the list.
            pSlot->pNext = pBlock->pFree;
            pBlock->pFree = pSlot;
            pBlock->usedCount--;

            // Free if unused.
            if (pBlock->usedCount == 0)
            {
                if (pPrev)
                    pPrev->pNext = pBlock->pNext;
                else
                    g_pMemoryBlocks = pBlock->pNext;

                VirtualFree(pBlock, 0, MEM_RELEASE);
            }

            break;
        }

        pPrev = pBlock;
        pBlock = pBlock->pNext;
    }
}

//-------------------------------------------------------------------------
BOOL IsExecutableAddress(LPVOID pAddress)
{
    MEMORY_BASIC_INFORMATION mi;
    VirtualQuery(pAddress, &mi, sizeof(mi));

    return (mi.State == MEM_COMMIT && (mi.Protect & PAGE_EXECUTE_FLAGS));
}


