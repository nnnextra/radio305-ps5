#include "ol_loader/inject.hpp"

#include <algorithm>
#include <cstring>
#include <memory>
#include <utility>

#include "core/host.hpp"
#include "core_image.hpp"
#include "ol_loader/code_hooks.hpp"
#include "ol_loader/files.hpp"
#include "ol_loader/log.hpp"
#include "ol_loader/relocations.hpp"
#include "ol_loader/verify.hpp"
#include "ol_version.hpp"
#include "ui_images.hpp"

namespace ol::loader {

namespace {

/* Gives out parts of the region one after the other. */
class RegionPlan {
  public:
    constexpr size_t reserve(size_t size) {
        constexpr size_t alignment = 16;
        const size_t start = (size_ + alignment - 1) / alignment * alignment;
        size_ = start + size;
        return start;
    }

    constexpr void startPage() { size_ = remote::wholePages(size_); }

    [[nodiscard]] constexpr size_t size() const { return size_; }

  private:
    size_t size_ = 0;
};

/*
 * Where each part goes in the region. All code comes first, on pages of its own:
 *
 *     trampolines, code of the core            in a game that hides its code, these can be run but not written
 *     constants and variables of the core      and the rest can be written but not run
 *     host table, settings, images, shared block
 */
struct Layout {
    size_t trampolines;
    size_t codeHooks;
    size_t core;
    size_t host;
    size_t version;
    size_t title;
    size_t settings;
    size_t shared;
    size_t header;
    size_t footer;
    size_t size;

    static Layout of(const Game &game, size_t settingsSize) {
        RegionPlan plan;
        Layout at = {};
        at.trampolines = plan.reserve(LoadedCore::trampolinesSize);
        at.codeHooks = plan.reserve(CodeHooks::roomSize);
        plan.startPage();
        at.core = plan.reserve(image::memorySize);
        at.host = plan.reserve(sizeof(Host));
        at.version = plan.reserve(std::strlen(game.build->version) + 1);
        at.title = plan.reserve(game.title.size() + 1);
        at.settings = plan.reserve(settingsSize);
        at.shared = plan.reserve(sizeof(SharedBlock));
        at.header = plan.reserve(sizeof artwork::headerData);
        at.footer = plan.reserve(sizeof artwork::footerData);
        plan.startPage();
        at.size = plan.size();
        return at;
    }
};

/* Puts bytes at a place in the region. */
void put(const SharedMemory &memory, size_t place, Bytes bytes) {
    std::ranges::copy(bytes, memory.bytes().subspan(place).begin());
}

/* The core is linked at 0, and gets the addresses for its place in the game here. */
void putCore(const SharedMemory &memory, uint64_t region, const Layout &at) {
    const std::span<uint8_t> core = memory.bytes().subspan(at.core, std::size(image::bytes));
    std::ranges::copy(image::bytes, core.begin());
    std::vector<uint64_t> places((image::relocationsEnd - image::relocationsStart) / sizeof(uint64_t));
    std::memcpy(places.data(), image::bytes + image::relocationsStart, places.size() * sizeof(uint64_t));
    moveAddresses(core, places, region + at.core);
}

/* With the zero at its end. */
Bytes bytesOfText(const char *text) {
    return {reinterpret_cast<const uint8_t *>(text), std::strlen(text) + 1};
}

/* Puts the host table there, and what it points to. */
void putHost(const Game &game, const std::string &settings, const SharedMemory &memory, uint64_t region,
             const Layout &at) {
    const Process &process = game.process;
    const uint64_t clock = process.systemFunction("sceKernelGetProcessTime");
    if (clock == 0) {
        log("map: sceKernelGetProcessTime not found, the menu has no clock");
    }

    const auto host = std::make_unique<Host>();
    for (uint32_t i = 0; i < offsetCount; i++) {
        host->offsets[i] = game.build->entry(i, game.base);
    }
    /* These are addresses in the game, not here. */
    host->imageBase = game.base;
    host->clock = reinterpret_cast<uint64_t (*)()>(clock);
    const uint64_t vibrate = process.libraryFunction("libScePad.sprx", "scePadSetVibration", nullptr);
    host->padVibrate = reinterpret_cast<int32_t (*)(int32_t, const PadVibration *)>(vibrate);
    if (vibrate == 0) {
        log("map: scePadSetVibration not found, the phone has no haptics");
    }
    const char *const audioLibs[] = {"libSceAudioOut.sprx"};
    const char *const kernelLibs[] = {"libkernel.sprx", "libkernel_sys.sprx"};
    const auto findIn = [&](const char *const *libs, size_t count, const char *name,
                            const char *nid) -> uint64_t {
        for (size_t i = 0; i < count; i++) {
            const uint64_t address = process.libraryFunction(libs[i], name, nid);
            if (address != 0) {
                return address;
            }
        }
        return 0;
    };
    host->systemSound[0] = findIn(audioLibs, 1, "sceAudioOutInit", "JfEPXVxhFqA");
    host->systemSound[1] = findIn(audioLibs, 1, "sceAudioOutOpen", "ekNvsT22rsY");
    host->systemSound[2] = findIn(audioLibs, 1, "sceAudioOutOutput", "QOQtbeDqsT4");
    host->systemSound[3] = findIn(audioLibs, 1, "sceAudioOutClose", "s1--uE9mBFw");
    host->systemSound[4] = findIn(kernelLibs, 2, "scePthreadCreate", "6UgtwV+0zb4");
    host->systemSound[5] = findIn(kernelLibs, 2, "scePthreadAttrInit", "nsYoNRywwNg");
    host->systemSound[6] = findIn(kernelLibs, 2, "scePthreadAttrSetdetachstate", "-Wreprtu0Qs");
    host->systemSound[7] = findIn(kernelLibs, 2, "sceKernelUsleep", "1jfXLRVzisc");
    const bool soundThread = host->systemSound[1] && host->systemSound[2] && host->systemSound[3] &&
                             host->systemSound[4] && host->systemSound[5] && host->systemSound[6] &&
                             host->systemSound[7];
    if (!soundThread) {
        log("map: phone audio-out functions are incomplete");
    }
    host->header = artwork::header;
    host->header.data = reinterpret_cast<const uint8_t *>(region + at.header);
    host->footer = artwork::footer;
    host->footer.data = reinterpret_cast<const uint8_t *>(region + at.footer);
    host->gameVersion = reinterpret_cast<const char *>(region + at.version);
    host->gameTitle = reinterpret_cast<const char *>(region + at.title);
    host->shared = reinterpret_cast<SharedBlock *>(region + at.shared);
    if (!settings.empty()) {
        host->settings = reinterpret_cast<const char *>(region + at.settings);
        host->settingsLength = settings.size();
    }
    const auto shared = std::make_unique<SharedBlock>();
    shared->magic = SharedBlock::expectedMagic;

    log("map: core at ", Hex{region + at.core}, ", settings ", settings.size(), " bytes");
    put(memory, at.version, bytesOfText(game.build->version));
    put(memory, at.title, bytesOfText(game.title.c_str()));
    put(memory, at.shared, bytesOf(*shared));
    put(memory, at.settings, {reinterpret_cast<const uint8_t *>(settings.data()), settings.size()});
    put(memory, at.header, artwork::headerData);
    put(memory, at.footer, artwork::footerData);
    put(memory, at.host, bytesOf(*host));
}

} // namespace

std::optional<LoadedCore> loadCore(Game &game) {
    Process &process = game.process;
    std::string settings = readFile(files::settings).value_or("");
    settings.resize(std::min(settings.size(), size_t{SharedBlock::settingsCapacity}));
    const Layout at = Layout::of(game, settings.size());

    std::optional<SharedMemory> memory = SharedMemory::create(at.size);
    if (!memory) {
        return std::nullopt;
    }
    const std::optional<uint64_t> place =
        process.hidesCode() ? remote::map(process.id(), *memory) : mapNearCode(game, *memory);
    SharedMemory::removeName();
    if (!place) {
        log("map: could not share ", Hex{at.size}, " bytes with pid ", process.id());
        return std::nullopt;
    }
    const uint64_t region = *place;
    if (!process.hidesCode() && !process.makeExecutable(region, at.size)) {
        log("map: could not make ", Hex{region}, " executable");
        return std::nullopt;
    }
    putCore(*memory, region, at);
    putHost(game, settings, *memory, region, at);
    /* The core starts by itself on the first hooked call once it sees the host table. */
    put(*memory, at.core + image::bootHost, bytesOf(uint64_t{region + at.host}));
    process.share(std::move(*memory), region);
    log("map: ", Hex{at.size}, " bytes at ", Hex{region});

    const uint64_t core = region + at.core;
    return LoadedCore{
        .trampolines = region + at.trampolines,
        .codeHooks = region + at.codeHooks,
        .shared = region + at.shared,
        .tick = core + image::tick,
        .pad = core + image::pad,
        .render = core + image::render,
        .image = core + image::image,
        .sound = core + image::sound,
        .codeSize = remote::wholePages(at.core + image::codeEnd),
    };
}

} // namespace ol::loader
