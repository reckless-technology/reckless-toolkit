// The counting allocator (CountAllocations.h) on every form of operator new: each is counted while its thread counts,
// and each block is freed by the operator delete that matches it - under AddressSanitizer a pair that did not match
// is an alloc-dealloc-mismatch report, so this suite fails there if a form is left to the library's own.

#include <gtest/gtest.h>

#include <new>

#include "CountAllocations.h"

namespace
{
struct alignas(64) Wide
{
    char bytes[64];
};

/// Where each block's address is written, so that it is seen: a volatile store cannot be left out.
void *volatile g_seen = nullptr;

/** A block the compiler must really allocate. C++ lets a new-expression whose block is never used be left out with its
    delete (clang does, at -O2), and then no operator new runs at all to be counted; writing its address to a volatile
    keeps it.
    @param block  the block just allocated
    @return       the same block */
template <typename T> T *Kept(T *block)
{
    g_seen = block;
    return block;
}
} // namespace

TEST(CountAllocations, CountsEveryFormOfNewAndFreesEachByItsMatch)
{
    const reckless::test::CountAllocations count;

    int *plain = Kept(new int(1));
    delete plain;
    EXPECT_EQ(count.count(), 1U);

    int *array = Kept(new int[4]);
    delete[] array;
    EXPECT_EQ(count.count(), 2U);

    Wide *aligned = Kept(new Wide);
    delete aligned;
    EXPECT_EQ(count.count(), 3U);

    Wide *alignedArray = Kept(new Wide[2]);
    delete[] alignedArray;
    EXPECT_EQ(count.count(), 4U);

    int *plainNothrow = Kept(new (std::nothrow) int(1));
    ASSERT_NE(plainNothrow, nullptr);
    delete plainNothrow;
    EXPECT_EQ(count.count(), 5U);

    int *arrayNothrow = Kept(new (std::nothrow) int[4]);
    ASSERT_NE(arrayNothrow, nullptr);
    delete[] arrayNothrow;
    EXPECT_EQ(count.count(), 6U);

    Wide *alignedNothrow = Kept(new (std::nothrow) Wide);
    ASSERT_NE(alignedNothrow, nullptr);
    delete alignedNothrow;
    EXPECT_EQ(count.count(), 7U);

    Wide *alignedArrayNothrow = Kept(new (std::nothrow) Wide[2]);
    ASSERT_NE(alignedArrayNothrow, nullptr);
    delete[] alignedArrayNothrow;
    EXPECT_EQ(count.count(), 8U);
}
