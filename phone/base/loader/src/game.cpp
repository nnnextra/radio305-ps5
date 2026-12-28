#include "ol_loader/game.hpp"

#include <algorithm>
#include <iterator>
#include <vector>

#include "ol_loader/log.hpp"
#include "ol_loader/verify.hpp"

namespace ol::loader {

namespace {

/* A native's handler has its uid as a constant where it complains about wrong arguments, which can be several KB in
 * (at most about 0x2990 seen). This reads in parts and stops at the first match, or at the first part that will not
 * read. Uids are unique, so running into the next handler cannot match by mistake. */
bool hasUid(const Process &process, uint64_t handler, uint64_t uid) {
    constexpr size_t longest = 0x3000;
    constexpr size_t part = 0x400;
    std::vector<uint8_t> code;
    while (code.size() < longest) {
        const size_t have = code.size();
        code.resize(have + part);
        if (!process.readBytes(handler + have, std::span(code).subspan(have))) {
            return false;
        }
        if (containsUid(code, uid)) {
            return true;
        }
    }
    return false;
}

bool isKnownNative(const Build &build, uint32_t index) {
    return offsetEntries[index].kind == OffsetKind::Native && build.value[index] != unknownOffset;
}

bool isInPlace(const Game &game, const Build &build, uint32_t index) {
    return hasUid(game.process, build.entry(index, game.base), offsetEntries[index].uid);
}

/* The routines that the game's data leads to, for when its code is hidden. */
struct KnownSlot {
    const char *name;
    AddressId place;
    AddressId routine;
};

constexpr KnownSlot knownSlots[] = {
    {.name = "script", .place = addresses::scriptSlot, .routine = addresses::scriptRoutine},
    {.name = "render", .place = addresses::acquireSlot, .routine = addresses::acquireRoutine},
    {.name = "image", .place = addresses::imageSlot, .routine = addresses::imageRoutine},
    {.name = "sound", .place = addresses::soundSlot, .routine = addresses::soundRoutine},
};

uint64_t valueOf(const Game &game, const KnownSlot &slot) {
    return game.process.readPointer(game.address(slot.place));
}

/* Each version has another amount of code. */
bool hasCodeSizeOf(const Game &game, const Build &build) {
    const uint64_t size = build.entry(addresses::codeEnd.index, game.base) - game.base;
    const std::vector<MemoryRange> memory = game.process.memory();
    const auto code = std::ranges::find(memory, game.base, &MemoryRange::start);
    return code != memory.end() && code->end == game.base + remote::wholePages(size);
}

/* Without a version to go by, the build whose code fits. */
const Build *guessBuild(const Game &game) {
    for (const Build &build : builds) {
        const bool fits =
            game.process.hidesCode() ? hasCodeSizeOf(game, build) : isInPlace(game, build, natives::playerHandle.index);
        if (build.hasTitle(game.title) && fits) {
            return &build;
        }
    }
    return nullptr;
}

template <typename... Parts> std::string join(const Parts &...parts) {
    char text[256];
    TextWriter(text).append(detail::asText(parts)..., "");
    return text;
}

/* Whether the game's code and the controller's slot are as expected. */
void checkCode(GameCheck &check) {
    Game &game = check.game;
    int32_t total = 0;
    int32_t matched = 0;
    for (uint32_t i = 0; i < offsetCount; i++) {
        if (isKnownNative(*game.build, i)) {
            total++;
            matched += isInPlace(game, *game.build, i) ? 1 : 0;
        }
    }

    const uint64_t stubAddress = game.address(addresses::padStub);
    const uint64_t slotAddress = game.address(addresses::padSlot);
    const auto stub = game.process.read<ImportStub>(stubAddress);
    const auto slot = game.process.read<uint64_t>(slotAddress);
    const bool isStubGood = stub && isImportStub(*stub, stubAddress, slotAddress);
    const bool isSlotGood = slot && isImportLoaded(*slot, game.base, stubAddress);
    const bool isPadLoaded = game.process.libraryFunction("libScePad.sprx", "scePadReadState", "YndgXqQVV7c") != 0;

    check.state = matched == total && isStubGood && isSlotGood ? GameState::Ready : GameState::NotReady;
    check.detail = join(game.title, " ", game.build->version, ", pid ", game.process.id(), ", base ", Hex{game.base},
                        ": natives ", matched, "/", total, ", controller stub ", isStubGood ? "ok" : "MISMATCH",
                        ", slot ", isSlotGood ? "ok" : "not ready", isPadLoaded ? "" : " (scePadReadState not found)");
}

/* The same without reading any code. */
void checkData(GameCheck &check) {
    const Game &game = check.game;
    const bool isSizeGood = hasCodeSizeOf(game, *game.build);
    int32_t matched = 0;
    for (const KnownSlot &slot : knownSlots) {
        /* Radio 305 owns the sound slot with its mixer. The phone app does not use the music hook, so it is optional. */
        if (isExpectedIn(game, valueOf(game, slot), slot.routine) || std::string_view(slot.name) == "sound") {
            matched++;
        }
    }
    const auto total = static_cast<int32_t>(std::size(knownSlots));
    const auto pad = game.process.read<uint64_t>(game.address(addresses::padSlot));
    const bool isPadGood = pad && isImportLoaded(*pad, game.base, game.address(addresses::padStub));

    check.state = isSizeGood && matched == total && isPadGood ? GameState::Ready : GameState::NotReady;
    check.detail = join(game.title, " ", game.build->version, ", pid ", game.process.id(), ", base ", Hex{game.base},
                        ": the code is hidden, its size ", isSizeGood ? "ok" : "MISMATCH", ", routines ", matched, "/",
                        total, ", controller ", isPadGood ? "ok" : "not ready");
}

} // namespace

bool isExpectedIn(const Game &game, uint64_t slotValue, AddressId routine) {
    /* Other tools map their code right behind the image. */
    constexpr uint64_t behindImage = 0xe880000;
    return slotValue == game.address(routine) ||
           (slotValue != 0 && (!isInImage(game.base, slotValue) || slotValue >= game.base + behindImage));
}

GameCheck checkGame() {
    GameCheck check;
    if (!gainDebuggerRights()) {
        check.detail = "could not gain debugger rights";
        return check;
    }
    const std::optional<RunningTitle> running = findRunningTitle(titleIds);
    if (!running) {
        check.detail = "the game is not running";
        return check;
    }

    Game &game = check.game;
    game.process = running->process;
    game.title = running->title;
    if (const std::optional<std::string> version = installedVersion(game.title)) {
        check.version = *version;
        game.build = findBuild(game.title, *version);
        if (!game.build) {
            check.state = GameState::Unsupported;
            check.detail = join(game.title, " ", *version, " is not supported");
            return check;
        }
    }

    check.state = GameState::NotReady;
    game.base = game.process.base();
    if (game.base == 0) {
        check.detail = join("pid ", game.process.id(), " has no known map base");
        return check;
    }
    game.process.lookAtCode();
    if (!game.build) {
        game.build = guessBuild(game);
    }
    if (!game.build) {
        check.detail = join(game.title, ": could not read the game version, and its code matches no supported one");
        return check;
    }
    if (game.process.hidesCode()) {
        checkData(check);
    } else {
        checkCode(check);
    }
    return check;
}

void logMismatches(const Game &game) {
    if (!game.build || game.base == 0) {
        return;
    }
    if (game.process.hidesCode()) {
        for (const KnownSlot &slot : knownSlots) {
            log("probe: the ", slot.name, " slot holds ", Hex{valueOf(game, slot)}, ", the routine is at ",
                Hex{game.address(slot.routine)});
        }
        return;
    }
    for (uint32_t i = 0; i < offsetCount; i++) {
        if (isKnownNative(*game.build, i) && !isInPlace(game, *game.build, i)) {
            log("probe: ", offsetEntries[i].name, " is not at ", Hex{game.build->value[i]});
        }
    }
}

} // namespace ol::loader
