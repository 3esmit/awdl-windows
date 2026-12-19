/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifdef MT_WDI_CODEC_TEST
#include <windows.h>
#include <cstdlib>
#else
#include <ntddk.h>
#endif

static_assert(MEMORY_ALLOCATION_ALIGNMENT>=sizeof(size_t),"The allocation prefix must hold its length.");

/* The WDK uses these hooks for temporary parse and serialization storage.
 * Allocation size is retained so the private TLV data can be erased. */
void* __cdecl operator new(size_t bytes, ULONG_PTR context) noexcept
{
    if (context || !bytes || bytes>512*1024) return nullptr;
    void *allocation;
#ifdef MT_WDI_CODEC_TEST
    allocation=std::calloc(1,MEMORY_ALLOCATION_ALIGNMENT+bytes);
#else
    allocation=ExAllocatePool2(POOL_FLAG_NON_PAGED,MEMORY_ALLOCATION_ALIGNMENT+bytes,'t7tM');
#endif
    if (!allocation) return nullptr;
    *static_cast<size_t *>(allocation)=bytes;
    return static_cast<unsigned char *>(allocation)+MEMORY_ALLOCATION_ALIGNMENT;
}

void __cdecl operator delete(void* buffer) noexcept
{
    if (!buffer) return;
    auto allocation=static_cast<unsigned char *>(buffer)-MEMORY_ALLOCATION_ALIGNMENT;
    const size_t bytes=*reinterpret_cast<size_t *>(allocation);
    RtlSecureZeroMemory(allocation,MEMORY_ALLOCATION_ALIGNMENT+bytes);
#ifdef MT_WDI_CODEC_TEST
    std::free(allocation);
#else
    ExFreePoolWithTag(allocation,'t7tM');
#endif
}
