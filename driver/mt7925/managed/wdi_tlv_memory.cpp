/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifdef MT_WDI_CODEC_TEST
#include <windows.h>
#include <cstdlib>
#else
#include <ntddk.h>
#endif

/* The WDK TLV generator calls these placement allocation hooks. This driver
 * passes a zero allocation context and accepts only bounded Connect input. */
void* __cdecl operator new(size_t bytes, ULONG_PTR context) noexcept
{
    if (context || !bytes || bytes>512*1024) return nullptr;
#ifdef MT_WDI_CODEC_TEST
    return std::calloc(1,bytes);
#else
    return ExAllocatePool2(POOL_FLAG_NON_PAGED,bytes,'t7tM');
#endif
}

void __cdecl operator delete(void* buffer) noexcept
{
    if (!buffer) return;
#ifdef MT_WDI_CODEC_TEST
    std::free(buffer);
#else
    ExFreePoolWithTag(buffer,'t7tM');
#endif
}
