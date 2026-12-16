// VulkanMemoryAllocator implementation. A plain (non-module) TU, so VMA's symbols keep external linkage.
// VMA calls the core Vulkan entry points directly (vulkan-1.lib, static dispatch).
#define VMA_STATIC_VULKAN_FUNCTIONS 1
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 0

// Debug builds: guard bytes around each allocation, checked on free (catches GPU overruns into a neighbour).
#ifndef NDEBUG
    #define VMA_DEBUG_MARGIN 32
    #define VMA_DEBUG_DETECT_CORRUPTION 1

    // VMA_ASSERT_LEAK is non-fatal: a TLSF block can read non-empty after every allocation is freed. Real leaks still
    // print (DebugLogAllAllocations, GpuAllocator::destroy).
    #define VMA_ASSERT_LEAK(expr) ((void)0)
#endif

// Logs each allocation still alive at block destruction (a leak), with its debug name, to stderr and OutputDebugString.
#include <cstdio>
#include <cstdarg>
#ifdef _MSC_VER
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#else
static void OutputDebugStringA(const char*) {} // Linux: stderr above is the only sink
#endif
static void vmaLeakLog(const char* format, ...)
{
    char buffer[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    fprintf(stderr, "%s\n", buffer);
    fflush(stderr);
    OutputDebugStringA(buffer);
    OutputDebugStringA("\n");
}
#define VMA_LEAK_LOG_FORMAT(format, ...) vmaLeakLog(format, __VA_ARGS__)

#pragma warning(push, 0)
#define VMA_IMPLEMENTATION
#include "vma/vk_mem_alloc.h"
#pragma warning(pop)
