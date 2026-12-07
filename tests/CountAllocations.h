#pragma once

// Counting the allocations a thread makes: every global operator new of the binary replaced by one that counts while
// its thread asks it to (all twelve allocation functions and all twelve deallocation functions of [new.delete] - plain,
// array, aligned and std::nothrow, each paired with the delete that frees what it allocated, so no block made by the
// library's own operator new is ever freed by ours, or the reverse, which AddressSanitizer reports as an
// alloc-dealloc-mismatch), so a count of zero over an audio callback is a callback that allocated nothing - the
// engine's, the core's and the queue's alike - on whichever thread runs it: the test's own (the offline device's Run)
// or an API's audio thread (a counting object made at the top of the callback). The replacements are definitions, not
// declarations, so this header is included by exactly one translation unit of a binary: the audio layer's two suites
// each include it from the file whose callbacks they count.
#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <new>

#if defined(_MSC_VER)
#include <malloc.h> // _aligned_malloc, _aligned_free
#endif

namespace reckless::test
{
namespace allocations
{
inline thread_local bool        t_counting = false; ///< true while this thread's allocations are counted.
inline thread_local std::size_t t_count    = 0;     ///< the allocations this thread made while counting.

/** The replacement operator new's body: counts the call while this thread counts, then mallocs.
    @param size  the bytes asked for; zero is given one byte
    @return      the block, or nullptr when there is no memory */
inline void *AllocateOrNull(std::size_t size) noexcept
{
    if (t_counting)
    {
        ++t_count;
    }
    return std::malloc(size > 0 ? size : 1);
}

/** The throwing operator new's body.
    @param size  the bytes asked for; zero is given one byte
    @return      the block, never null (std::bad_alloc is thrown instead) */
inline void *Allocate(std::size_t size)
{
    if (void *p = AllocateOrNull(size))
    {
        return p;
    }
    throw std::bad_alloc();
}

/** The aligned operator new's body: counts the call while this thread counts, then allocates aligned.
    @param size       the bytes asked for; zero is given one byte
    @param alignment  the alignment, in bytes
    @return           the block, or nullptr when there is no memory */
inline void *AllocateAlignedOrNull(std::size_t size, std::align_val_t alignment) noexcept
{
    if (t_counting)
    {
        ++t_count;
    }
    const auto align = std::max(static_cast<std::size_t>(alignment), sizeof(void *));
#if defined(_MSC_VER)
    return _aligned_malloc(size > 0 ? size : 1, align);
#else
    void *p = nullptr;
    return posix_memalign(&p, align, size > 0 ? size : 1) == 0 ? p : nullptr;
#endif
}

/** The throwing aligned operator new's body.
    @param size       the bytes asked for; zero is given one byte
    @param alignment  the alignment, in bytes
    @return           the block, never null (std::bad_alloc is thrown instead) */
inline void *AllocateAligned(std::size_t size, std::align_val_t alignment)
{
    if (void *p = AllocateAlignedOrNull(size, alignment))
    {
        return p;
    }
    throw std::bad_alloc();
}

/** The pointer a delete form was given, passed through an empty assembly statement on GCC and Clang so the
    optimizer cannot follow it back to the allocation. GCC 13 otherwise inlines these operators into the containers
    that call them and warns on the correct free that ends them (free-nonheap-object, mismatched-new-delete) (#175).
    @param p  the block to be freed
    @return   the same pointer */
inline void *Untraced(void *p) noexcept
{
#if defined(__GNUC__)
    __asm__("" : "+r"(p));
#endif
    return p;
}

/** Every unaligned delete form's body.
    @param p  the block to free, or nullptr */
inline void Free(void *p) noexcept
{
    std::free(Untraced(p));
}

/** Frees a block AllocateAligned made.
    @param p  the block, or nullptr */
inline void FreeAligned(void *p) noexcept
{
#if defined(_MSC_VER)
    _aligned_free(Untraced(p));
#else
    std::free(Untraced(p));
#endif
}
} // namespace allocations

/** Counts the allocations its thread makes while it lives. */
class CountAllocations
{
  public:
    /** Zero this thread's count and start counting its allocations. */
    CountAllocations() noexcept
    {
        allocations::t_count    = 0;
        allocations::t_counting = true;
    }

    /** Stop counting this thread's allocations. */
    ~CountAllocations()
    {
        allocations::t_counting = false;
    }

    CountAllocations(const CountAllocations &)            = delete;
    CountAllocations &operator=(const CountAllocations &) = delete;

    /** The allocations counted since this object was made.
        @return  the count, zero for a thread that allocated nothing */
    std::size_t count() const noexcept
    {
        return allocations::t_count;
    }
};
} // namespace reckless::test

// Allocation: throwing, then std::nothrow; each plain, array, aligned and aligned array.
void *operator new(std::size_t size)
{
    return reckless::test::allocations::Allocate(size);
}

void *operator new[](std::size_t size)
{
    return reckless::test::allocations::Allocate(size);
}

void *operator new(std::size_t size, std::align_val_t alignment)
{
    return reckless::test::allocations::AllocateAligned(size, alignment);
}

void *operator new[](std::size_t size, std::align_val_t alignment)
{
    return reckless::test::allocations::AllocateAligned(size, alignment);
}

void *operator new(std::size_t size, const std::nothrow_t &) noexcept
{
    return reckless::test::allocations::AllocateOrNull(size);
}

void *operator new[](std::size_t size, const std::nothrow_t &) noexcept
{
    return reckless::test::allocations::AllocateOrNull(size);
}

void *operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t &) noexcept
{
    return reckless::test::allocations::AllocateAlignedOrNull(size, alignment);
}

void *operator new[](std::size_t size, std::align_val_t alignment, const std::nothrow_t &) noexcept
{
    return reckless::test::allocations::AllocateAlignedOrNull(size, alignment);
}

// Deallocation: each form the library calls, and the nothrow forms a failed constructor calls.
void operator delete(void *p) noexcept
{
    reckless::test::allocations::Free(p);
}

void operator delete[](void *p) noexcept
{
    reckless::test::allocations::Free(p);
}

void operator delete(void *p, std::size_t) noexcept
{
    reckless::test::allocations::Free(p);
}

void operator delete[](void *p, std::size_t) noexcept
{
    reckless::test::allocations::Free(p);
}

void operator delete(void *p, const std::nothrow_t &) noexcept
{
    reckless::test::allocations::Free(p);
}

void operator delete[](void *p, const std::nothrow_t &) noexcept
{
    reckless::test::allocations::Free(p);
}

void operator delete(void *p, std::align_val_t) noexcept
{
    reckless::test::allocations::FreeAligned(p);
}

void operator delete[](void *p, std::align_val_t) noexcept
{
    reckless::test::allocations::FreeAligned(p);
}

void operator delete(void *p, std::size_t, std::align_val_t) noexcept
{
    reckless::test::allocations::FreeAligned(p);
}

void operator delete[](void *p, std::size_t, std::align_val_t) noexcept
{
    reckless::test::allocations::FreeAligned(p);
}

void operator delete(void *p, std::align_val_t, const std::nothrow_t &) noexcept
{
    reckless::test::allocations::FreeAligned(p);
}

void operator delete[](void *p, std::align_val_t, const std::nothrow_t &) noexcept
{
    reckless::test::allocations::FreeAligned(p);
}
