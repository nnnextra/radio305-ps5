#include "core/phone.hpp"

#include "core/host.hpp"
#include "core/keyboard.hpp"
#include "ol/game.hpp"
#include "ol/gfx.hpp"
#include "ol/log.hpp"
#include "ol/memory.hpp"
#include "ol/native.hpp"
#include "ol/player.hpp"
#include "ol/text.hpp"
#include "ol/vehicle.hpp"

namespace ol {

namespace {

uint32_t lastPhoneFrame;
uint32_t hiddenButtons;
bool homeValidFlag;
bool newsSelectedFlag;
bool appOpenFlag;
int32_t focusRow;
int32_t focusIndex = 2;
int32_t appPage;
int32_t detailReturnPage = 2;
int32_t detailReturnRow;
int32_t detailReturnIndex;

} // namespace

bool readPhoneView(PhoneView &out) {
    const Host *const active = host();
    if (!active || !active->shared) {
        return false;
    }
    const PhoneState &state = active->shared->phone.state;
    for (uint32_t attempt = 0; attempt < 8; attempt++) {
        const uint32_t before = __atomic_load_n(&state.seq, __ATOMIC_ACQUIRE);
        if ((before & 1U) != 0) {
            continue;
        }
        out.status = state.status;
        out.active = state.active;
        out.loggedIn = state.loggedIn;
        out.connected = state.connected;
        out.durationMs = state.durationMs;
        out.positionMs = state.positionMs;
        out.shuffle = state.shuffle;
        out.repeat = state.repeat;
        copyText(out.title, state.title);
        copyText(out.artist, state.artist);
        copyText(out.album, state.album);
        copyText(out.device, state.device);
        copyText(out.message, state.message);
        const uint32_t after = __atomic_load_n(&state.seq, __ATOMIC_ACQUIRE);
        if (before == after) {
            return true;
        }
    }
    return false;
}

void requestPhoneCommand(PhoneControl::Command command, uint32_t value) {
    const Host *const active = host();
    if (!active || !active->shared) {
        return;
    }
    PhoneControl &control = active->shared->phone.control;
    const uint32_t seq = __atomic_load_n(&control.seq, __ATOMIC_RELAXED);
    control.value = value;
    control.command = static_cast<uint32_t>(command);
    __atomic_store_n(&control.seq, seq + 1, __ATOMIC_RELEASE);
}

void notePhoneRendered() {
    __atomic_store_n(&lastPhoneFrame, frameNumber() + 1, __ATOMIC_RELEASE);
}

bool isPhoneActive() {
    const uint32_t last = __atomic_load_n(&lastPhoneFrame, __ATOMIC_ACQUIRE);
    return last != 0 && (frameNumber() + 1) - last <= 8;
}

uint32_t phoneHiddenButtons() {
    return __atomic_load_n(&hiddenButtons, __ATOMIC_ACQUIRE);
}

bool phoneNewsSelected() {
    return __atomic_load_n(&newsSelectedFlag, __ATOMIC_ACQUIRE);
}

bool phoneAppOpen() {
    return __atomic_load_n(&appOpenFlag, __ATOMIC_ACQUIRE);
}

void setPhoneAppOpen(bool open) {
    if (open) {
        __atomic_store_n(&detailReturnPage, 2, __ATOMIC_RELEASE);
        __atomic_store_n(&appPage, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&focusRow, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&focusIndex, 2, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&appOpenFlag, open, __ATOMIC_RELEASE);
}

int32_t phoneFocusRow() {
    return __atomic_load_n(&focusRow, __ATOMIC_ACQUIRE);
}

int32_t phoneFocusIndex() {
    return __atomic_load_n(&focusIndex, __ATOMIC_ACQUIRE);
}

int32_t phoneAppPage() {
    return __atomic_load_n(&appPage, __ATOMIC_ACQUIRE);
}

int32_t phoneNavPage() {
    const int32_t page = __atomic_load_n(&appPage, __ATOMIC_ACQUIRE);
    if (page == 3) {
        const int32_t back = __atomic_load_n(&detailReturnPage, __ATOMIC_ACQUIRE);
        return back >= 1 && back <= 2 ? back : 2;
    }
    return page >= 0 && page <= 2 ? page : 0;
}

bool readPhoneLibrary(PhoneLibrary &out) {
    const Host *const active = host();
    if (!active || !active->shared) {
        return false;
    }
    const PhoneLibrary &library = active->shared->phone.library;
    for (uint32_t attempt = 0; attempt < 8; attempt++) {
        const uint32_t before = __atomic_load_n(&library.seq, __ATOMIC_ACQUIRE);
        if (before == 0 || (before & 1U) != 0) {
            continue;
        }
        __builtin_memcpy(static_cast<void *>(&out), static_cast<const void *>(&library), sizeof out);
        const uint32_t after = __atomic_load_n(&library.seq, __ATOMIC_ACQUIRE);
        if (before == after && (after & 1U) == 0) {
            return true;
        }
    }
    return false;
}

bool readPhoneDetail(PhoneDetail &out) {
    const Host *const active = host();
    if (!active || !active->shared) {
        return false;
    }
    const PhoneDetail &detail = active->shared->phone.detail;
    for (uint32_t attempt = 0; attempt < 8; attempt++) {
        const uint32_t before = __atomic_load_n(&detail.seq, __ATOMIC_ACQUIRE);
        if (before == 0 || (before & 1U) != 0) {
            continue;
        }
        __builtin_memcpy(static_cast<void *>(&out), static_cast<const void *>(&detail), sizeof out);
        const uint32_t after = __atomic_load_n(&detail.seq, __ATOMIC_ACQUIRE);
        if (before == after && (after & 1U) == 0) {
            return true;
        }
    }
    return false;
}

uint32_t phoneArtSeq(uint32_t slot) {
    const Host *const active = host();
    if (!active || !active->shared || slot >= static_cast<uint32_t>(phoneArtSlots)) {
        return 0;
    }
    const PhoneArtSlot &artSlot = active->shared->phone.art.slots[slot];
    const uint32_t seq = __atomic_load_n(&artSlot.seq, __ATOMIC_ACQUIRE);
    return seq != 0 && (seq & 1U) == 0 ? seq : 0;
}

uint32_t phoneCoverKey() {
    const Host *const active = host();
    if (!active || !active->shared) {
        return 0;
    }
    const PhoneCover &cover = active->shared->phone.cover;
    const uint32_t seq = __atomic_load_n(&cover.seq, __ATOMIC_ACQUIRE);
    if (seq == 0 || (seq & 1U) != 0) {
        return 0;
    }
    const uint32_t w = __atomic_load_n(&cover.width, __ATOMIC_ACQUIRE);
    const uint32_t h = __atomic_load_n(&cover.height, __ATOMIC_ACQUIRE);
    if (w == 0 || h == 0 || w > static_cast<uint32_t>(PhoneCover::maxWidth) ||
        h > static_cast<uint32_t>(PhoneCover::maxHeight)) {
        return 0;
    }
    return seq;
}

void publishPhoneHomeState(bool homeValid, bool newsSelected) {
    __atomic_store_n(&homeValidFlag, homeValid, __ATOMIC_RELEASE);
    __atomic_store_n(&newsSelectedFlag, homeValid && newsSelected, __ATOMIC_RELEASE);
}

namespace {

constexpr int32_t firstIcon = 23;
constexpr int32_t hijackAppIndex = 9;
constexpr int32_t maxHomeIcons = 41; /* 64 children minus 23 fixed ones */
constexpr float phoneScaleX = 512.0F / 864.0F;
constexpr float phoneScaleY = 1024.0F / 1536.0F;
constexpr uint64_t homeGraceUs = 150000;

struct HomeCache {
    bool valid;
    uint64_t rootObject;
    PhoneHomeInfo info;
    uint64_t validUntil;
};

HomeCache cache;
uintptr_t hiddenLabelAddress;
uint32_t hiddenLabelFlags;
uint32_t pendingSound;
int32_t padHandle = -1;
uint32_t pendingHaptic;
uint64_t hapticStopUs;
bool hapticOn;

bool validateHomeContainer(uint64_t array, uint64_t count, int32_t homeIndex, uint64_t rootChildren, int32_t containers,
                           PhoneHomeInfo &out) {
    out = {};
    out.valid = false;
    out.homeIndex = homeIndex;
    out.childCount = static_cast<int32_t>(count);
    out.rootChildren = static_cast<int32_t>(rootChildren);
    out.containers = containers;
    if (!array || count <= static_cast<uint64_t>(firstIcon + hijackAppIndex)) {
        return false;
    }
    int32_t icons = static_cast<int32_t>(count) - firstIcon;
    if (icons <= hijackAppIndex || icons > maxHomeIcons) {
        out.firstIcons = icons;
        return false;
    }
    bool measured[maxHomeIcons] = {};
    float bounds[maxHomeIcons][4] = {};
    int32_t measuredCount = 0;
    for (int32_t i = 0; i < icons; i++) {
        const uintptr_t app = memory::readPointer(array + static_cast<uint64_t>(firstIcon + i) * 16);
        if (!app) {
            continue;
        }
        const uintptr_t renderNode = memory::readPointer(app + 0x48);
        const uintptr_t node = renderNode ? memory::readPointer(renderNode + 0x28) : 0;
        if (!node) {
            continue;
        }
        if (memory::readBytes(node + 0x50, bounds[i], sizeof bounds[i])) {
            measured[i] = true;
            measuredCount++;
        }
    }
    while (icons > hijackAppIndex + 1 && measured[icons - 1] && bounds[icons - 1][0] == 0.0F &&
           bounds[icons - 1][1] == 0.0F && bounds[icons - 1][2] == 0.0F && bounds[icons - 1][3] == 0.0F) {
        measured[icons - 1] = false;
        icons--;
    }
    out.firstIcons = icons;
    out.firstMeasured = measuredCount;
    bool news = false;
    bool last = false;
    int32_t best = -1;
    float largest = 0.0F;
    float runnerUp = 0.0F;
    for (int32_t i = 0; i < icons; i++) {
        if (!measured[i]) {
            continue;
        }
        const float w = (bounds[i][2] - bounds[i][0]) * 0.05F;
        const float h = (bounds[i][3] - bounds[i][1]) * 0.05F;
        if (i == icons - 1 && (w >= 200.0F || h >= 200.0F)) {
            return false;
        }
        if (!(w > 100.0F && w < 200.0F && h > 100.0F && h < 200.0F)) {
            continue;
        }
        if (i == hijackAppIndex) {
            news = true;
        }
        if (i == icons - 1) {
            last = true;
        }
        /* The focused icon grows; equal unfocused icons tie and select nothing. */
        if (w > 130.0F && w < 200.0F && h > 130.0F && h < 200.0F) {
            if (w > largest) {
                runnerUp = largest;
                largest = w;
                best = i;
            } else if (w > runnerUp) {
                runnerUp = w;
            }
        }
    }
    out.firstNews = news;
    out.firstLast = last;
    out.largest = largest;
    out.runnerUp = runnerUp;
    if (!news || !last) {
        return false;
    }
    out.selectedIndex = largest > runnerUp + 0.25F ? best : -1;
    out.newsSelected = out.selectedIndex == hijackAppIndex;
    out.icons = icons;
    out.homeArray = array;
    const float *const b = bounds[hijackAppIndex];
    out.box[0] = b[0] * (phoneScaleX / 20.0F);
    out.box[1] = b[1] * (phoneScaleY / 20.0F);
    out.box[2] = (b[2] - b[0]) * (phoneScaleX / 20.0F);
    out.box[3] = (b[3] - b[1]) * (phoneScaleY / 20.0F);
    out.valid = out.box[2] > 20.0F && out.box[3] > 20.0F;
    return out.valid;
}

PhoneHomeInfo scanHome(uint64_t rootObject) {
    PhoneHomeInfo result = {};
    if (!rootObject) {
        return result;
    }
    const uintptr_t display = memory::readPointer(rootObject + 0x88);
    if (!display) {
        return result;
    }
    const uint64_t childArray = memory::read<uint64_t>(display + 0xd8);
    const uint64_t childCount = memory::read<uint64_t>(display + 0xe0);
    if (childArray < 0x10000 || childCount == 0 || childCount > 128) {
        return result;
    }
    result.rootChildren = static_cast<int32_t>(childCount);
    PhoneHomeInfo best = {};
    PhoneHomeInfo firstFailed = {};
    bool haveFirst = false;
    int32_t containers = 0;
    const uint64_t limit = childCount < 64 ? childCount : 64;
    const auto consider = [&](uint64_t array, uint64_t count, int32_t homeIndex) -> bool {
        if (count < 24 || count > 64) {
            return false;
        }
        PhoneHomeInfo candidate = {};
        const bool ok = validateHomeContainer(array, count, homeIndex, childCount, containers + 1, candidate);
        containers++;
        if (!ok) {
            if (!haveFirst) {
                firstFailed = candidate;
                haveFirst = true;
            }
            return false;
        }
        if (!best.valid || (candidate.selectedIndex >= 0 && best.selectedIndex < 0)) {
            best = candidate;
        }
        return true;
    };
    for (uint64_t i = 0; i < limit; i++) {
        const uintptr_t child = memory::readPointer(childArray + i * 16);
        if (!child) {
            continue;
        }
        const uint64_t array = memory::read<uint64_t>(child + 0xd8);
        const uint64_t count = memory::read<uint64_t>(child + 0xe0);
        consider(array, count, static_cast<int32_t>(i));
        /* One level of wrappers, for layouts that nest the grid screen. */
        if (array >= 0x10000 && count > 0 && count <= 16) {
            for (uint64_t j = 0; j < count; j++) {
                const uintptr_t sub = memory::readPointer(array + j * 16);
                if (!sub) {
                    continue;
                }
                const uint64_t subArray = memory::read<uint64_t>(sub + 0xd8);
                const uint64_t subCount = memory::read<uint64_t>(sub + 0xe0);
                consider(subArray, subCount, static_cast<int32_t>(i));
            }
        }
    }
    if (best.valid) {
        best.containers = containers;
        return best;
    }
    result.containers = containers;
    if (haveFirst) {
        result.firstIcons = firstFailed.firstIcons;
        result.firstMeasured = firstFailed.firstMeasured;
        result.firstNews = firstFailed.firstNews;
        result.firstLast = firstFailed.firstLast;
        result.selectedIndex = firstFailed.selectedIndex;
        result.largest = firstFailed.largest;
        result.runnerUp = firstFailed.runnerUp;
        result.homeIndex = firstFailed.homeIndex;
        result.childCount = firstFailed.childCount;
    }
    return result;
}

} // namespace

bool readPhoneHomeState(uint64_t rootObject, PhoneHomeInfo &out) {
    out = {};
    if (!rootObject) {
        cache = {};
        return false;
    }
    const Host *const active = host();
    const uint64_t now = active && active->clock ? active->clock() : 0;
    const PhoneHomeInfo found = scanHome(rootObject);
    if (found.valid) {
        cache.valid = true;
        cache.rootObject = rootObject;
        cache.info = found;
        cache.validUntil = now ? now + homeGraceUs : 0;
        out = found;
        return true;
    }
    if (active && active->clock && cache.valid && cache.rootObject == rootObject && now < cache.validUntil) {
        out = cache.info;
        out.stale = true;
        return true;
    }
    cache = {};
    out = found;
    return false;
}

void updatePhoneStockLabel(uint64_t homeArray, bool hide) {
    if (hide && homeArray) {
        if (!hiddenLabelAddress) {
            const uintptr_t label = memory::readPointer(homeArray + 14ULL * 16ULL);
            const uintptr_t renderNode = label ? memory::readPointer(label + 0x48) : 0;
            const uintptr_t text = renderNode ? memory::readPointer(renderNode + 0x28) : 0;
            if (!text) {
                return;
            }
            const uint32_t flags = memory::read<uint32_t>(text + 0x40);
            if ((flags & 0x00010000U) == 0) {
                return;
            }
            hiddenLabelFlags = flags;
            hiddenLabelAddress = text;
        }
        const uint32_t flags = memory::read<uint32_t>(hiddenLabelAddress + 0x40);
        if ((flags & 0x00010000U) != 0) {
            static_cast<void>(memory::write<uint32_t>(hiddenLabelAddress + 0x40, flags & ~0x00010000U));
        }
        return;
    }
    if (hiddenLabelAddress) {
        const uint32_t flags = memory::read<uint32_t>(hiddenLabelAddress + 0x40);
        const uint32_t restored = (flags & ~0x00010000U) | (hiddenLabelFlags & 0x00010000U);
        if (restored != flags) {
            static_cast<void>(memory::write<uint32_t>(hiddenLabelAddress + 0x40, restored));
        }
        hiddenLabelAddress = 0;
    }
}

void updatePhoneStockIcon(uint64_t homeArray, bool hide) {
    static uint64_t lastHomeArray;
    static uint64_t hiddenNode;
    if (!hide || !homeArray) {
        return;
    }
    if (homeArray != lastHomeArray) {
        lastHomeArray = homeArray;
        hiddenNode = 0;
    }
    if (hiddenNode) {
        return;
    }
    const uintptr_t app = memory::readPointer(homeArray + static_cast<uint64_t>(firstIcon + hijackAppIndex) * 16);
    const uintptr_t renderNode = app ? memory::readPointer(app + 0x48) : 0;
    const uintptr_t node = renderNode ? memory::readPointer(renderNode + 0x28) : 0;
    if (!node) {
        return;
    }
    const uint32_t flags = memory::read<uint32_t>(node + 0x40);
    if ((flags & 0x00010000U) != 0) {
        if (memory::write<uint32_t>(node + 0x40, flags & ~0x00010000U)) {
            hiddenNode = node;
            log("[ol] phone home: stock icon hidden");
        }
    } else {
        hiddenNode = node;
        log("[ol] phone home: stock icon already hidden");
    }
}

void phoneRequestSound(uint32_t hash) {
    __atomic_store_n(&pendingSound, hash, __ATOMIC_RELEASE);
}

void phonePlayPendingSound() {
    const uint32_t hash = __atomic_exchange_n(&pendingSound, 0, __ATOMIC_ACQ_REL);
    if (hash == 0) {
        return;
    }
    const Host *const active = host();
    if (!active || !active->imageBase) {
        return;
    }
    /* Malice eboot vaddrs for PPSA01547 01.003.001; imageBase is the vaddr-0 mapping base. */
    const uintptr_t manager = static_cast<uintptr_t>(active->imageBase) + 0xcc464e0ULL;
    const uintptr_t play = static_cast<uintptr_t>(active->imageBase) + 0x155ab90ULL;
    using PlaySound = void (*)(uintptr_t, uint32_t, uint32_t, int, int, float);
    reinterpret_cast<PlaySound>(play)(manager, hash, 0xC39B8368u, 0, 0, -100.0F);
}

void phoneNotePadHandle(int32_t handle, uint32_t held) {
    if (handle < 0) {
        return;
    }
    const int32_t current = __atomic_load_n(&padHandle, __ATOMIC_RELAXED);
    if (current < 0 || held != 0) {
        __atomic_store_n(&padHandle, handle, __ATOMIC_RELEASE);
    }
}

void phoneRequestHaptic(uint32_t strength) {
    if (strength != 0) {
        __atomic_store_n(&pendingHaptic, strength, __ATOMIC_RELEASE);
    }
}

void phoneServiceHaptic() {
    const Host *const active = host();
    if (!active || !active->padVibrate) {
        return;
    }
    const uint64_t now = active->clock ? active->clock() : 0;
    const uint32_t strength = __atomic_exchange_n(&pendingHaptic, 0, __ATOMIC_ACQ_REL);
    const int32_t handle = __atomic_load_n(&padHandle, __ATOMIC_ACQUIRE);
    if (strength != 0 && handle >= 0) {
        const PadVibration pulse = {.large = 0, .small = static_cast<uint8_t>(strength)};
        static_cast<void>(active->padVibrate(handle, &pulse));
        hapticStopUs = now + 80000;
        hapticOn = true;
    }
    if (hapticOn && (now == 0 || now >= hapticStopUs)) {
        const PadVibration stop = {.large = 0, .small = 0};
        if (handle >= 0) {
            static_cast<void>(active->padVibrate(handle, &stop));
        }
        hapticOn = false;
    }
}

namespace {

struct RadioRequest {
    enum class Power : uint32_t { AsItIs = 0, On = 1, Off = 2 };

    uint64_t scriptHeader;
    uint32_t priority;
    uint32_t station;
    uint32_t tracks;
    uint32_t source;
    uint32_t track;
    uint32_t power;
    uint32_t sound;
    int32_t unknown1;
    int32_t unknown2;
    bool flags[6];
    uint8_t unknown3[2];
};
static_assert(__builtin_offsetof(RadioRequest, flags) == 0x2c, "radio request layout");

constexpr uint32_t stationHash = 0xc93a6878u;
constexpr uint64_t radioRequestRva = 0x69fe6a0ULL;
constexpr uint64_t headphonesOnRva = 0x69fbe50ULL;

constexpr uint64_t ringBlockOffset = 0x3F000;
/* The phone ring sits between the game ring (0x4000..0x14000) and the icon staging buffer at
 * 0x18000, which Radio 305 overwrites with compressed album art on every track change. */
constexpr uint64_t phoneRingOffset = 0x14000;
constexpr uint32_t ringFrames = 4096;
constexpr uint32_t ringPrefillFrames = 2048;
constexpr uint64_t phoneRingWposOffset = 0x1F00;
constexpr uint64_t phoneRingEpochOffset = 0x1F04;

enum SystemSoundIndex {
    soundAudioInit = 0,
    soundAudioOpen = 1,
    soundAudioOutput = 2,
    soundAudioClose = 3,
    soundPthreadCreate = 4,
    soundPthreadAttrInit = 5,
    soundPthreadAttrDetach = 6,
    soundUsleep = 7,
};

volatile uint32_t phoneAudioWanted;
volatile uint32_t phoneAudioState; /* 0 idle, 1 opening, 2 running, 3 failed */
volatile uint64_t phoneAudioBlock;
uint32_t phoneAudioThreadStarted;

template <typename Result, typename... Args>
Result callGameNative(const Host *active, uint64_t rva, const Args &...args) {
    auto *handler = reinterpret_cast<NativeHandler *>(static_cast<uintptr_t>(active->imageBase) + rva);
    NativeCall call(args...);
    call.run(handler);
    if constexpr (!__is_same(Result, void)) {
        return call.result<Result>();
    }
}

bool headphonesOn(const Host *active) {
    return callGameNative<bool>(active, headphonesOnRva);
}

bool requestRadio(const Host *active) {
    RadioRequest request = {};
    request.priority = 4;
    request.station = stationHash;
    request.power = static_cast<uint32_t>(RadioRequest::Power::On);
    request.sound = static_cast<uint32_t>(RadioRequest::Power::On);
    request.unknown1 = -1;
    request.unknown2 = -1;
    request.flags[0] = true;
    request.flags[3] = true;
    request.flags[4] = true;
    return callGameNative<bool>(active, radioRequestRva, &request);
}

int32_t sysSound(uint32_t index, uint64_t a = 0, uint64_t b = 0, uint64_t c = 0, uint64_t d = 0, uint64_t e = 0,
                 uint64_t f = 0) {
    const Host *const active = host();
    if (!active || index >= 8 || active->systemSound[index] == 0) {
        return -1;
    }
    using Fn = int32_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
    return reinterpret_cast<Fn>(active->systemSound[index])(a, b, c, d, e, f);
}

bool audioThreadAvailable(const Host *active) {
    if (!active) {
        return false;
    }
    for (uint32_t i = 0; i < 7; i++) {
        if (active->systemSound[i] == 0) {
            return false;
        }
    }
    return true;
}

void fillZeroBlock(int16_t *samples) {
    for (uint32_t i = 0; i < 512; i++) {
        samples[i] = 0;
    }
}

void fadeOutBlock(int16_t *samples, int16_t &lastL, int16_t &lastR) {
    for (uint32_t i = 0; i < 256; i++) {
        const int32_t gain = 255 - static_cast<int32_t>(i);
        samples[i * 2] = static_cast<int16_t>((static_cast<int32_t>(lastL) * gain) / 256);
        samples[i * 2 + 1] = static_cast<int16_t>((static_cast<int32_t>(lastR) * gain) / 256);
    }
    lastL = 0;
    lastR = 0;
}

void *phoneAudioThread(void *) {
    static int16_t samples[256 * 2] __attribute__((aligned(64)));
    int32_t port = -1;
    uint32_t cursor = 0;
    uint32_t seenEpoch = 0xFFFFFFFFu;
    bool primed = false;
    uint32_t ramp = 64; /* fade-in over 64 frames (~1.3 ms) */
    int16_t lastL = 0, lastR = 0;
    for (;;) {
        const bool wanted = __atomic_load_n(&phoneAudioWanted, __ATOMIC_ACQUIRE) != 0;
        if (!wanted) {
            if (port >= 0) {
                if (lastL != 0 || lastR != 0) {
                    fadeOutBlock(samples, lastL, lastR);
                    (void)sysSound(soundAudioOutput, static_cast<uint64_t>(port),
                                   reinterpret_cast<uintptr_t>(samples));
                }
                (void)sysSound(soundAudioOutput, static_cast<uint64_t>(port), 0); /* wait out the last block */
                (void)sysSound(soundAudioClose, static_cast<uint64_t>(port));
                port = -1;
                __atomic_store_n(&phoneAudioState, 0, __ATOMIC_RELEASE);
            }
            cursor = 0;
            seenEpoch = 0xFFFFFFFFu;
            primed = false;
            ramp = 64;
            lastL = lastR = 0;
            (void)sysSound(soundUsleep, 10000);
            continue;
        }
        if (port < 0) {
            __atomic_store_n(&phoneAudioState, 1, __ATOMIC_RELEASE);
            int32_t opened = sysSound(soundAudioOpen, 0xff, 0, 0, 256, 48000, 1);
            if (opened < 0) {
                (void)sysSound(soundAudioInit);
                opened = sysSound(soundAudioOpen, 0xff, 0, 0, 256, 48000, 1);
            }
            if (opened < 0) {
                __atomic_store_n(&phoneAudioState, 3, __ATOMIC_RELEASE);
                (void)sysSound(soundUsleep, 20000);
                continue;
            }
            port = opened;
            cursor = 0;
            seenEpoch = 0xFFFFFFFFu;
            primed = false;
            ramp = 64;
            lastL = lastR = 0;
            __atomic_store_n(&phoneAudioState, 2, __ATOMIC_RELEASE);
        }

        const uint64_t block = __atomic_load_n(&phoneAudioBlock, __ATOMIC_RELAXED);
        bool haveBlock = false;
        uint32_t wpos = 0;
        uint32_t epoch = 0;
        if (block && memory::isReadable(static_cast<uintptr_t>(block), ringBlockOffset + 16)) {
            uint64_t tag[2] = {};
            if (memory::readBytes(static_cast<uintptr_t>(block + ringBlockOffset), tag, sizeof tag)) {
                const char expected[8] = {'S', 'R', 'B', 'L', 'O', 'C', 'K', '1'};
                haveBlock = __builtin_memcmp(tag, expected, 8) == 0 && tag[1] == block;
            }
            if (haveBlock) {
                epoch = *reinterpret_cast<volatile uint32_t *>(static_cast<uintptr_t>(block + phoneRingEpochOffset));
                wpos = *reinterpret_cast<volatile uint32_t *>(static_cast<uintptr_t>(block + phoneRingWposOffset));
            }
        }

        if (haveBlock && epoch != seenEpoch) {
            /* New track / phone mode start: drop the old stream with a short fade, then wait for
             * the new prefill so the two songs never meet as a waveform jump. */
            seenEpoch = epoch;
            cursor = 0;
            primed = false;
            ramp = 64;
            if (lastL != 0 || lastR != 0) {
                fadeOutBlock(samples, lastL, lastR);
                const int32_t sent = sysSound(soundAudioOutput, static_cast<uint64_t>(port),
                                              reinterpret_cast<uintptr_t>(samples));
                if (sent < 0) {
                    (void)sysSound(soundAudioClose, static_cast<uint64_t>(port));
                    port = -1;
                    __atomic_store_n(&phoneAudioState, 3, __ATOMIC_RELEASE);
                    (void)sysSound(soundUsleep, 20000);
                }
                continue;
            }
        }

        bool filled = false;
        if (haveBlock) {
            int32_t available = static_cast<int32_t>(wpos - cursor);
            if (!primed) {
                if (available < 0) {
                    cursor = wpos;
                    available = 0;
                }
                if (available >= static_cast<int32_t>(ringPrefillFrames)) {
                    primed = true;
                    ramp = 0;
                }
            }
            if (primed) {
                if (available > static_cast<int32_t>(ringFrames - 512)) {
                    /* The reader fell far behind (game pause, stalled port): keep bounded latency. */
                    cursor = wpos - ringPrefillFrames;
                    available = static_cast<int32_t>(ringPrefillFrames);
                    ramp = 0;
                }
                if (available >= 256) {
                    const auto *ring = reinterpret_cast<const volatile int16_t *>(
                        static_cast<uintptr_t>(block + phoneRingOffset));
                    const uint32_t pos = cursor & (ringFrames - 1);
                    for (uint32_t i = 0; i < 512; i++) {
                        const uint32_t index = (pos * 2 + i) & ((ringFrames * 2) - 1);
                        samples[i] = ring[index];
                    }
                    cursor += 256;
                    if (ramp < 64) {
                        for (uint32_t i = 0; i < 256; i++) {
                            if (ramp < 64) {
                                ramp++;
                            }
                            samples[i * 2] = static_cast<int16_t>(
                                (static_cast<int32_t>(samples[i * 2]) * static_cast<int32_t>(ramp)) / 64);
                            samples[i * 2 + 1] = static_cast<int16_t>(
                                (static_cast<int32_t>(samples[i * 2 + 1]) * static_cast<int32_t>(ramp)) / 64);
                        }
                    }
                    lastL = samples[510];
                    lastR = samples[511];
                    filled = true;
                } else {
                    primed = false;
                    ramp = 64;
                    if (lastL != 0 || lastR != 0) {
                        fadeOutBlock(samples, lastL, lastR);
                    } else {
                        fillZeroBlock(samples);
                    }
                    filled = true;
                }
            }
        }
        if (!filled) {
            if (lastL != 0 || lastR != 0) {
                fadeOutBlock(samples, lastL, lastR);
            } else {
                fillZeroBlock(samples);
            }
        }

        const int32_t sent = sysSound(soundAudioOutput, static_cast<uint64_t>(port),
                                      reinterpret_cast<uintptr_t>(samples));
        if (sent < 0) {
            (void)sysSound(soundAudioClose, static_cast<uint64_t>(port));
            port = -1;
            __atomic_store_n(&phoneAudioState, 3, __ATOMIC_RELEASE);
            (void)sysSound(soundUsleep, 20000);
        }
    }
    return nullptr;
}

void ensurePhoneAudioThread(const Host *active) {
    if (__atomic_load_n(&phoneAudioThreadStarted, __ATOMIC_ACQUIRE) != 0) {
        return;
    }
    if (!audioThreadAvailable(active)) {
        return;
    }
    alignas(16) uint8_t attr[256] = {};
    uint64_t thread = 0;
    if (sysSound(soundPthreadAttrInit, reinterpret_cast<uintptr_t>(attr)) != 0) {
        log("[ol] phone audio: pthread attr init failed");
        return;
    }
    (void)sysSound(soundPthreadAttrDetach, reinterpret_cast<uintptr_t>(attr), 1);
    const int32_t made = sysSound(soundPthreadCreate, reinterpret_cast<uintptr_t>(&thread),
                                  reinterpret_cast<uintptr_t>(attr),
                                  reinterpret_cast<uintptr_t>(&phoneAudioThread), 0,
                                  reinterpret_cast<uintptr_t>("olPhoneAudio"));
    if (made == 0) {
        __atomic_store_n(&phoneAudioThreadStarted, 1, __ATOMIC_RELEASE);
    } else {
        log("[ol] phone audio: pthread create failed");
    }
}

uint64_t radioMixerBlock() {
    const uintptr_t slot = addresses::soundSlot.get();
    if (!slot) {
        return 0;
    }
    const uintptr_t block = memory::readPointer(slot);
    if (!block || !memory::isReadable(block, ringBlockOffset + 16)) {
        return 0;
    }
    uint64_t tag[2] = {};
    if (!memory::readBytes(block + ringBlockOffset, tag, sizeof tag)) {
        return 0;
    }
    const char expected[8] = {'S', 'R', 'B', 'L', 'O', 'C', 'K', '1'};
    return __builtin_memcmp(tag, expected, 8) == 0 && tag[1] == block ? block : 0;
}

} // namespace

void phoneUpdateAudio(bool canRun) {
    if (!canRun) {
        return;
    }
    const Host *const active = host();
    if (!active || !active->shared) {
        return;
    }
    if (!sameText(active->gameVersion, "01.003.001")) {
        return;
    }
    static bool inVehicleLatch;
    static bool carTuned;
    static uint32_t lastRetryFrame;
    static uint32_t lastState = 99;
    static bool loggedCar;

    const bool app = phoneAppOpen();
    const bool inVehicle = static_cast<bool>(Player::current().vehicle());
    bool phoneSpeaker = false;
    bool carRadio = false;
    if (!app) {
        inVehicleLatch = false;
        carTuned = false;
    } else if (inVehicle) {
        if (!inVehicleLatch || (!carTuned && frameNumber() - lastRetryFrame >= 30)) {
            inVehicleLatch = true;
            lastRetryFrame = frameNumber();
            const bool ok = requestRadio(active);
            carTuned = ok;
            carRadio = ok;
            if (ok && !loggedCar) {
                loggedCar = true;
                log("[ol] phone audio: car radio tuned to Spotify");
            }
        } else {
            carRadio = carTuned;
        }
    } else {
        inVehicleLatch = false;
        carTuned = false;
        if (!audioThreadAvailable(active)) {
            phoneSpeaker = false;
        } else if (headphonesOn(active)) {
            phoneSpeaker = false; /* the player already has headphones radio: keep full quality */
        } else {
            const uint64_t block = radioMixerBlock();
            if (block) {
                ensurePhoneAudioThread(active);
                __atomic_store_n(&phoneAudioBlock, block, __ATOMIC_RELEASE);
                phoneSpeaker = __atomic_load_n(&phoneAudioThreadStarted, __ATOMIC_ACQUIRE) != 0;
            }
        }
    }
    __atomic_store_n(&phoneAudioWanted, phoneSpeaker ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&active->shared->phone.speakerMode, phoneSpeaker ? 1u : 0u, __ATOMIC_RELEASE);

    uint32_t state = 0;
    if (!app) {
        state = 0;
    } else if (inVehicle) {
        state = carRadio ? 4 : 5;
    } else if (phoneSpeaker) {
        const uint32_t audioState = __atomic_load_n(&phoneAudioState, __ATOMIC_ACQUIRE);
        state = audioState == 3 ? 6 : 1;
    } else if (headphonesOn(active)) {
        state = 2;
    } else {
        state = 3;
    }
    if (state != lastState) {
        char line[128];
        TextWriter out(line);
        switch (state) {
        case 0:
            out.append("[ol] phone audio: off (app closed)");
            break;
        case 1:
            out.append("[ol] phone audio: phone speaker audio out on");
            break;
        case 2:
            out.append("[ol] phone audio: headphones mode (full quality)");
            break;
        case 3:
            out.append("[ol] phone audio: waiting for radio mixer");
            break;
        case 4:
            out.append("[ol] phone audio: car radio route");
            break;
        case 5:
            out.append("[ol] phone audio: car radio request pending");
            break;
        default:
            out.append("[ol] phone audio: audio out port failed");
            break;
        }
        log(out.text());
        lastState = state;
    }
}

void requestPhoneTextCommand(PhoneControl::Command command, const char *text) {
    const Host *const active = host();
    if (!active || !active->shared) {
        return;
    }
    PhoneControl &control = active->shared->phone.control;
    const uint32_t seq = __atomic_load_n(&control.seq, __ATOMIC_RELAXED);
    const char *start = text ? text : "";
    size_t i = 0;
    for (; i + 1 < sizeof control.text && start[i]; i++) {
        control.text[i] = start[i];
    }
    for (; i < sizeof control.text; i++) {
        control.text[i] = '\0';
    }
    control.value = 0;
    control.command = static_cast<uint32_t>(command);
    __atomic_store_n(&control.seq, seq + 1, __ATOMIC_RELEASE);
}

void requestPhoneSearch() {
    const Host *const active = host();
    if (!active || !active->shared) {
        return;
    }
    char start[sizeof PhoneControl::text] = {};
    const PhoneLibrary &library = active->shared->phone.library;
    const uint32_t seq = __atomic_load_n(&library.seq, __ATOMIC_ACQUIRE);
    if ((seq & 1U) == 0) {
        size_t i = 0;
        for (; i + 1 < sizeof start && library.query[i]; i++) {
            start[i] = library.query[i];
        }
    }
    if (!typeText("Search Spotify", start, [](const char *text) {
            requestPhoneTextCommand(PhoneControl::Command::Search, text);
        })) {
        log("[ol] phone search: keyboard unavailable");
    }
}

void openPhoneDetail(const char *uri, int32_t returnPage, int32_t returnRow, int32_t returnIndex) {
    if (!uri || !uri[0]) {
        return;
    }
    requestPhoneTextCommand(PhoneControl::Command::OpenDetail, uri);
    __atomic_store_n(&detailReturnPage, returnPage, __ATOMIC_RELEASE);
    __atomic_store_n(&detailReturnRow, returnRow, __ATOMIC_RELEASE);
    __atomic_store_n(&detailReturnIndex, returnIndex, __ATOMIC_RELEASE);
    __atomic_store_n(&appPage, 3, __ATOMIC_RELEASE);
    __atomic_store_n(&focusRow, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&focusIndex, 0, __ATOMIC_RELEASE);
}

uint32_t phonePadInput(uint32_t held) {
    static uint32_t previousHeld;
    const uint32_t pressed = held & ~previousHeld;
    previousHeld = held;
    if (!isPhoneActive()) {
        __atomic_store_n(&homeValidFlag, false, __ATOMIC_RELEASE);
        __atomic_store_n(&newsSelectedFlag, false, __ATOMIC_RELEASE);
        __atomic_store_n(&appOpenFlag, false, __ATOMIC_RELEASE);
        return 0;
    }
    if (isTyping()) {
        return 0; /* the game's keyboard takes the buttons while it is open */
    }
    if (phoneAppOpen()) {
        int32_t row = __atomic_load_n(&focusRow, __ATOMIC_RELAXED);
        int32_t index = __atomic_load_n(&focusIndex, __ATOMIC_RELAXED);
        int32_t page = __atomic_load_n(&appPage, __ATOMIC_RELAXED);
        if (page < 0 || page > 3) {
            page = 0;
        }
        const int32_t navPage = page == 3 ? __atomic_load_n(&detailReturnPage, __ATOMIC_RELAXED) : page;
        uint32_t sound = 0;
        uint32_t haptic = 0;
        static PhoneLibrary lib;
        static PhoneDetail detail;
        if (!readPhoneLibrary(lib)) {
            lib = PhoneLibrary{};
        }
        if (!readPhoneDetail(detail)) {
            detail = PhoneDetail{};
        }
        const int32_t searchCount = lib.query[0] ? static_cast<int32_t>(lib.resultCount)
                                                 : static_cast<int32_t>(lib.recentCount);
        const int32_t recentCount = static_cast<int32_t>(lib.recentCount);
        const int32_t detailCount = static_cast<int32_t>(detail.trackCount);
        const auto enterContent = [&](int32_t targetPage) {
            if (targetPage == 0) {
                row = 0;
                index = 2;
            } else {
                row = 0;
                index = 0;
            }
        };

        if ((pressed & buttons::circle) != 0) {
            if (page == 3) {
                page = navPage;
                row = __atomic_load_n(&detailReturnRow, __ATOMIC_RELAXED);
                index = __atomic_load_n(&detailReturnIndex, __ATOMIC_RELAXED);
            } else if (page != 0) {
                page = 0;
                row = 0;
                index = 2;
            } else {
                setPhoneAppOpen(false);
            }
            sound = 0x37418674u;
            haptic = 90;
        } else if (row == 2) {
            /* Bottom navigation: Left/Right changes the page, Cross/Up enters its content. */
            if ((pressed & buttons::padLeft) != 0) {
                page = ((navPage >= 0 && navPage <= 2 ? navPage : 0) + 2) % 3;
                index = page;
                sound = 0x5e1d47a4u;
                haptic = 90;
            } else if ((pressed & buttons::padRight) != 0) {
                page = ((navPage >= 0 && navPage <= 2 ? navPage : 0) + 1) % 3;
                index = page;
                sound = 0x5e1d47a4u;
                haptic = 90;
            } else if ((pressed & buttons::cross) != 0 || (pressed & buttons::padUp) != 0) {
                page = navPage >= 0 && navPage <= 2 ? navPage : 0;
                enterContent(page);
                sound = 0x45021b6fu;
                haptic = 100;
            }
        } else if (page == 0) {
            /* Home (Now Playing): row 0 transport, row 1 seek (above it), row 2 navigation (below). */
            if (row == 0) {
                if ((pressed & buttons::padLeft) != 0) {
                    index = (index + 4) % 5;
                    sound = 0x5e1d47a4u;
                    haptic = 90;
                } else if ((pressed & buttons::padRight) != 0) {
                    index = (index + 1) % 5;
                    sound = 0x5e1d47a4u;
                    haptic = 90;
                } else if ((pressed & buttons::padUp) != 0) {
                    row = 1;
                    sound = 0x5e1d47a4u;
                    haptic = 80;
                } else if ((pressed & buttons::padDown) != 0) {
                    row = 2;
                    index = page;
                    sound = 0x5e1d47a4u;
                    haptic = 80;
                } else if ((pressed & buttons::cross) != 0) {
                    switch (index) {
                    case 0:
                        requestPhoneCommand(PhoneControl::Command::ToggleShuffle);
                        break;
                    case 1:
                        requestPhoneCommand(PhoneControl::Command::Previous);
                        break;
                    case 2:
                        requestPhoneCommand(PhoneControl::Command::TogglePlay);
                        break;
                    case 3:
                        requestPhoneCommand(PhoneControl::Command::Next);
                        break;
                    default:
                        requestPhoneCommand(PhoneControl::Command::CycleRepeat);
                        break;
                    }
                    sound = 0x45021b6fu;
                    haptic = 140;
                }
            } else if (row == 1) {
                if ((pressed & buttons::padLeft) != 0) {
                    requestPhoneCommand(PhoneControl::Command::SeekRelative, static_cast<uint32_t>(-10000));
                    sound = 0x5e1d47a4u;
                    haptic = 90;
                } else if ((pressed & buttons::padRight) != 0) {
                    requestPhoneCommand(PhoneControl::Command::SeekRelative, 10000u);
                    sound = 0x5e1d47a4u;
                    haptic = 90;
                } else if ((pressed & buttons::padDown) != 0) {
                    row = 0;
                    sound = 0x5e1d47a4u;
                    haptic = 80;
                }
            }
        } else if (page == 1) {
            /* Search: row 0 search field, row 1 result list, row 2 navigation. */
            if (row == 0) {
                if ((pressed & buttons::cross) != 0) {
                    requestPhoneSearch();
                    sound = 0x45021b6fu;
                    haptic = 100;
                } else if ((pressed & buttons::padDown) != 0) {
                    if (searchCount > 0) {
                        row = 1;
                        if (index < 0 || index >= searchCount) {
                            index = 0;
                        }
                    } else {
                        row = 2;
                        index = page;
                    }
                    sound = 0x5e1d47a4u;
                    haptic = 80;
                }
            } else if (row == 1) {
                if ((pressed & buttons::padUp) != 0) {
                    if (index <= 0) {
                        row = 0;
                        index = 0;
                    } else {
                        index--;
                    }
                    sound = 0x5e1d47a4u;
                    haptic = 80;
                } else if ((pressed & buttons::padDown) != 0) {
                    if (index >= searchCount - 1) {
                        row = 2;
                        index = page;
                    } else {
                        index++;
                    }
                    sound = 0x5e1d47a4u;
                    haptic = 80;
                } else if ((pressed & buttons::cross) != 0) {
                    if (index >= 0 && index < searchCount) {
                        const PhoneItem &item = lib.query[0] ? lib.results[index] : lib.recent[index];
                        if (item.uri[0]) {
                            if (item.kind == 0) {
                                requestPhoneTextCommand(PhoneControl::Command::PlayUri, item.uri);
                            } else {
                                openPhoneDetail(item.uri, 1, 1, index);
                                page = 3;
                                row = 0;
                                index = 0;
                            }
                        }
                    }
                    sound = 0x45021b6fu;
                    haptic = 140;
                }
            }
        } else if (page == 2) {
            /* Library: row 0 recent grid (two columns), row 2 navigation. */
            if (row == 0) {
                if ((pressed & buttons::padLeft) != 0) {
                    if (index > 0) {
                        index--;
                    }
                    sound = 0x5e1d47a4u;
                    haptic = 80;
                } else if ((pressed & buttons::padRight) != 0) {
                    if (index + 1 < recentCount) {
                        index++;
                    }
                    sound = 0x5e1d47a4u;
                    haptic = 80;
                } else if ((pressed & buttons::padUp) != 0) {
                    if (index >= 2) {
                        index -= 2;
                    }
                    sound = 0x5e1d47a4u;
                    haptic = 80;
                } else if ((pressed & buttons::padDown) != 0) {
                    if (index + 2 < recentCount) {
                        index += 2;
                    } else {
                        row = 2;
                        index = page;
                    }
                    sound = 0x5e1d47a4u;
                    haptic = 80;
                } else if ((pressed & buttons::cross) != 0) {
                    if (index >= 0 && index < recentCount && lib.recent[index].uri[0]) {
                        const PhoneItem &item = lib.recent[index];
                        if (item.kind == 0) {
                            requestPhoneTextCommand(PhoneControl::Command::PlayUri, item.uri);
                        } else {
                            openPhoneDetail(item.uri, 2, 0, index);
                            page = 3;
                            row = 0;
                            index = 0;
                        }
                    }
                    sound = 0x45021b6fu;
                    haptic = 140;
                }
            }
        } else {
            /* Detail page: row 0 track list, row 2 navigation. */
            if (row == 0) {
                if ((pressed & buttons::padUp) != 0) {
                    if (index > 0) {
                        index--;
                    }
                    sound = 0x5e1d47a4u;
                    haptic = 80;
                } else if ((pressed & buttons::padDown) != 0) {
                    if (index + 1 < detailCount) {
                        index++;
                    } else {
                        row = 2;
                        index = navPage;
                    }
                    sound = 0x5e1d47a4u;
                    haptic = 80;
                } else if ((pressed & buttons::cross) != 0) {
                    if (index >= 0 && index < detailCount && detail.tracks[index].uri[0]) {
                        requestPhoneTextCommand(PhoneControl::Command::PlayUri, detail.tracks[index].uri);
                    }
                    sound = 0x45021b6fu;
                    haptic = 140;
                }
            }
        }
        if ((pressed & buttons::triangle) != 0) {
            requestPhoneCommand(PhoneControl::Command::TogglePlay);
            sound = 0x5e1d47a4u;
            haptic = 100;
        } else if ((pressed & buttons::square) != 0) {
            requestPhoneCommand(PhoneControl::Command::ToggleConnect);
            sound = 0x5e1d47a4u;
            haptic = 100;
        } else if ((pressed & buttons::l1) != 0) {
            const int32_t base = page == 3 ? navPage : page;
            page = ((base >= 0 && base <= 2 ? base : 0) + 2) % 3;
            row = 0;
            index = page == 0 ? 2 : 0;
            sound = 0x5e1d47a4u;
            haptic = 90;
        } else if ((pressed & buttons::r1) != 0) {
            const int32_t base = page == 3 ? navPage : page;
            page = ((base >= 0 && base <= 2 ? base : 0) + 1) % 3;
            row = 0;
            index = page == 0 ? 2 : 0;
            sound = 0x5e1d47a4u;
            haptic = 90;
        }
        if (row != __atomic_load_n(&focusRow, __ATOMIC_RELAXED)) {
            __atomic_store_n(&focusRow, row, __ATOMIC_RELEASE);
        }
        if (index != __atomic_load_n(&focusIndex, __ATOMIC_RELAXED)) {
            __atomic_store_n(&focusIndex, index, __ATOMIC_RELEASE);
        }
        if (page != __atomic_load_n(&appPage, __ATOMIC_RELAXED)) {
            __atomic_store_n(&appPage, page, __ATOMIC_RELEASE);
        }
        if (sound != 0) {
            phoneRequestSound(sound);
        }
        if (haptic != 0) {
            phoneRequestHaptic(haptic);
        }
        return buttons::padUp | buttons::padDown | buttons::padLeft | buttons::padRight | buttons::cross |
               buttons::triangle | buttons::square | buttons::circle | buttons::l1 | buttons::r1;
    }
    if (phoneNewsSelected()) {
        if ((pressed & buttons::cross) != 0) {
            setPhoneAppOpen(true);
            phoneRequestSound(0x45021b6fu);
            phoneRequestHaptic(140);
        }
        return buttons::cross;
    }
    return 0;
}
} // namespace ol
