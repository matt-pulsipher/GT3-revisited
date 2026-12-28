// The search for the program's built-in record names (game::find_builtin_names): what it finds, and that it allocates
// only for tables, not for every word of the program.

#include "test_framework.h"

#include "disc/core_image.h"
#include "game/gt_mode.h"

#include <algorithm>
#include <cstdlib>
#include <new>
#include <string>
#include <vector>

using namespace gt3r;

namespace {
thread_local size_t t_allocations = 0;
}

// Counts the thread's allocations (the array and nothrow forms call these).
void* operator new(std::size_t n) {
    ++t_allocations;
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

TEST(gtmode_builtin_names_search) {
    constexpr u32 kBase = 0x100000, kCount = 30, kWords = 0x10000;
    CoreImage img;
    img.load_address = kBase;
    img.program.assign(4 * kWords, 0);
    auto put = [&](u32 at, u32 v) {
        for (u32 i = 0; i < 4; ++i) img.program[at + i] = u8(v >> (8 * i));
    };
    // Thirty names of the table's form, 16 bytes each, and a text that is none.
    std::vector<std::string> names;
    for (u32 i = 0; i < kCount; ++i) {
        names.push_back(std::string(1, char('A' + i % 26)) + ".Driver" + char('a' + i % 26));
        std::copy(names[i].begin(), names[i].end(), img.program.begin() + 0x100 + 16 * i);
    }
    const std::string text = "no name";
    std::copy(text.begin(), text.end(), img.program.begin() + 0x80);
    // `n` pointers to the names from `at` on.
    auto table = [&](u32 at, u32 n) {
        for (u32 i = 0; i < n; ++i) put(at + 4 * i, kBase + 0x100 + 16 * i);
    };
    table(0x1000, kCount - 1); // one short
    table(0x2000, kCount);
    put(0x2000 + 4 * 12, kBase + 0x80); // a pointer to the text among them
    CHECK(game::find_builtin_names(img).empty());

    table(0x30000, kCount);
    t_allocations = 0;
    const std::vector<std::string> found = game::find_builtin_names(img);
    const size_t allocations = t_allocations;
    CHECK(found == names);
    CHECK(allocations < 1000); // (the search passed 49,152 words)
}
