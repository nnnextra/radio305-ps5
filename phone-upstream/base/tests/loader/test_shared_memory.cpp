#include "check.hpp"
#include "ol_loader/shared_memory.hpp"

#include <algorithm>

using namespace ol::loader;

namespace {

constexpr size_t size = 0x8000;

} // namespace

TEST(sharedMemoryIsEmptyAtFirst) {
    const auto memory = SharedMemory::create(size);
    CHECK(memory.has_value());
    if (!memory) {
        return;
    }
    CHECK_EQUAL(memory->bytes().size(), size);
    CHECK(std::ranges::all_of(memory->bytes(), [](uint8_t byte) { return byte == 0; }));
    CHECK_EQUAL(memory->firstNumber(), uint64_t{0});
}

TEST(sharedMemoryTellsTheNumberAtItsStart) {
    const auto memory = SharedMemory::create(size);
    CHECK(memory.has_value());
    if (!memory) {
        return;
    }
    memory->bytes()[1] = 0x20;
    CHECK_EQUAL(memory->firstNumber(), uint64_t{0x2000});
}

TEST(sharedMemoryStartsAnewEachTime) {
    {
        const auto first = SharedMemory::create(size);
        CHECK(first.has_value());
        if (!first) {
            return;
        }
        first->bytes()[0] = 1;
    }
    const auto second = SharedMemory::create(size);
    CHECK(second.has_value());
    if (!second) {
        return;
    }
    CHECK_EQUAL(second->firstNumber(), uint64_t{0});
}
