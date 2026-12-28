#include "check.hpp"

#include "ol_loader/page_tables.hpp"

#include <algorithm>
#include <vector>

using namespace ol::loader;

namespace {

constexpr uint64_t directMap = 0xffff900000000000;
constexpr uint64_t place = 0x7fe3045000; /* in the process */
constexpr uint64_t present = 1U << 0U;
constexpr uint64_t writable = 1U << 1U;
constexpr uint64_t forPrograms = 1U << 2U;
constexpr uint64_t largePage = 1U << 7U;
constexpr uint64_t onlyRunnable = uint64_t{1} << 58U;
constexpr uint64_t notRunnable = uint64_t{1} << 63U;
constexpr uint64_t table = present | writable | forPrograms;
constexpr uint64_t data = table | notRunnable;

/* A small physical memory with page tables in it. Notes which pages of data were touched. */
class FakeMemory final : public KernelMemory {
  public:
    enum : uint64_t { KernelTables = 1, ProcessTables = 5, Data = 10, PageCount = 24 };

    FakeMemory() : bytes_(PageCount * smallPage, 0) {
        chain(KernelTables, directMap);
        for (uint64_t page = 0; page < PageCount; page++) {
            entry(KernelTables + 3, page) = (page * smallPage) | table;
        }
        chain(ProcessTables, place);
        processEntry() = (Data * smallPage) | data;
        std::fill_n(bytes_.begin() + (Data * smallPage), smallPage, uint8_t{0xaa});
    }

    bool read(uint64_t address, std::span<uint8_t> out) override {
        const auto from = bytes_.begin() + static_cast<ptrdiff_t>(note(address));
        std::copy_n(from, out.size(), out.begin());
        return true;
    }

    bool write(uint64_t address, std::span<const uint8_t> bytes) override {
        std::ranges::copy(bytes, bytes_.begin() + static_cast<ptrdiff_t>(note(address)));
        writes++;
        return true;
    }

    PageWrite put(uint64_t address, size_t size = 8, uint8_t expected = 0xaa) {
        constexpr AddressSpaces spaces = {
            .directMap = directMap, .kernelTable = KernelTables * smallPage, .processTable = ProcessTables * smallPage};
        return writeDataPage(*this, spaces, address, std::vector<uint8_t>(size, expected),
                             std::vector<uint8_t>(size, 0xbb));
    }

    uint64_t &entry(uint64_t page, uint64_t index) {
        return reinterpret_cast<uint64_t *>(&bytes_[page * smallPage])[index % 512];
    }
    /* That of `place` on one of the levels, from 0 to 3. */
    uint64_t &processEntry(uint64_t level = 3) { return entry(ProcessTables + level, place >> (39 - (9 * level))); }
    uint64_t &kernelEntryOfData() { return entry(KernelTables + 3, Data); }

    [[nodiscard]] uint8_t at(uint64_t offset) const { return bytes_[(Data * smallPage) + offset]; }

    bool hasTouchedData = false;
    int writes = 0;

  private:
    uint64_t note(uint64_t address) {
        const uint64_t physical = address - directMap;
        CHECK(physical < bytes_.size());
        hasTouchedData = hasTouchedData || physical >= Data * smallPage;
        return physical;
    }

    /* Four tables in a row, each leading to the next one. */
    void chain(uint64_t first, uint64_t address) {
        for (uint64_t level = 0; level < 3; level++) {
            entry(first + level, address >> (39 - (9 * level))) = ((first + level + 1) * smallPage) | table;
        }
    }

    std::vector<uint8_t> bytes_;
};

} // namespace

TEST(writesOnlyTheWantedBytesOfAPage) {
    FakeMemory memory;
    CHECK_EQUAL(memory.put(place + 0x20), PageWrite::Done);
    CHECK_EQUAL(memory.at(0x1f), 0xaa);
    CHECK_EQUAL(memory.at(0x20), 0xbb);
    CHECK_EQUAL(memory.at(0x27), 0xbb);
    CHECK_EQUAL(memory.at(0x28), 0xaa);
    CHECK_EQUAL(memory.put(place + smallPage - 8), PageWrite::Done);
}

/* On the console, only reading such a page would already be too much. */
TEST(neverTouchesAPageOfCode) {
    for (uint64_t level = 0; level < 4; level++) {
        FakeMemory memory;
        memory.processEntry(level) |= onlyRunnable;
        CHECK_EQUAL(memory.put(place), PageWrite::NotData);
        CHECK(!memory.hasTouchedData);
    }
    FakeMemory memory;
    memory.processEntry() &= ~notRunnable;
    CHECK_EQUAL(memory.put(place), PageWrite::NotData);
    CHECK(!memory.hasTouchedData);
}

TEST(neverTouchesAPageThatTheKernelCannotRead) {
    for (const bool isThere : {true, false}) {
        FakeMemory memory;
        memory.kernelEntryOfData() = isThere ? memory.kernelEntryOfData() | onlyRunnable : 0;
        CHECK_EQUAL(memory.put(place), PageWrite::NotForKernel);
        CHECK(!memory.hasTouchedData);
    }
    FakeMemory memory;
    memory.kernelEntryOfData() &= ~writable;
    CHECK_EQUAL(memory.put(place), PageWrite::NotForKernel);
}

TEST(leavesPagesAloneThatAreReadOnlyOrMissing) {
    for (uint64_t level = 0; level < 4; level++) {
        FakeMemory readOnly;
        readOnly.processEntry(level) &= ~writable;
        CHECK_EQUAL(readOnly.put(place), PageWrite::NotData);
        FakeMemory missing;
        missing.processEntry(level) = 0;
        CHECK_EQUAL(missing.put(place), PageWrite::NotThere);
        CHECK(!readOnly.hasTouchedData && !missing.hasTouchedData);
    }
}

TEST(writesOnlyOverWhatWasSeen) {
    FakeMemory memory;
    CHECK_EQUAL(memory.put(place, 8, 0xab), PageWrite::NotExpected);
    CHECK_EQUAL(memory.put(place + smallPage - 4), PageWrite::NotInOnePage);
    CHECK_EQUAL(memory.put(place, 0), PageWrite::NotInOnePage);
    CHECK_EQUAL(memory.writes, 0);
}

TEST(writesIntoLargePages) {
    FakeMemory memory;
    memory.processEntry(2) = data | largePage; /* 2 MB from physical address 0 on */
    constexpr uint64_t start = place / 0x200000 * 0x200000;
    CHECK_EQUAL(memory.put(start + (FakeMemory::Data * smallPage) + 0x10), PageWrite::Done);
    CHECK_EQUAL(memory.at(0x10), 0xbb);
}
