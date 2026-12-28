#include "core/phone.hpp"

#include "core/host.hpp"
#include "ol/game.hpp"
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
constexpr uint64_t headphonesRequestRva = 0x6a02690ULL;
constexpr uint64_t headphonesOnRva = 0x69fbe50ULL;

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

bool requestHeadphones(const Host *active, bool on) {
    RadioRequest request = {};
    request.priority = 4;
    request.station = on ? stationHash : 0;
    request.power = static_cast<uint32_t>(on ? RadioRequest::Power::On : RadioRequest::Power::Off);
    request.sound = static_cast<uint32_t>(on ? RadioRequest::Power::On : RadioRequest::Power::Off);
    request.unknown1 = -1;
    request.unknown2 = -1;
    request.flags[0] = true;
    request.flags[3] = true;
    request.flags[4] = true;
    return callGameNative<bool>(active, headphonesRequestRva, &request);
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
    static bool routeStarted;
    static bool ownHeadphones;
    static uint32_t lastLogged;
    static uint32_t lastRetryFrame;

    const bool app = phoneAppOpen() && isPhoneActive();
    const bool inVehicle = static_cast<bool>(Player::current().vehicle());
    const bool wantOwn = app && !inVehicle;
    if (wantOwn) {
        if (!routeStarted) {
            if (headphonesOn(active)) {
                routeStarted = true;
                ownHeadphones = false;
            } else if (lastRetryFrame == 0 || frameNumber() - lastRetryFrame >= 30) {
                lastRetryFrame = frameNumber();
                if (requestHeadphones(active, true)) {
                    routeStarted = true;
                    ownHeadphones = true;
                }
            }
        } else if (ownHeadphones && frameNumber() % 30 == 0 && !headphonesOn(active)) {
            (void)requestHeadphones(active, true);
        }
    } else if (routeStarted) {
        if (ownHeadphones) {
            (void)requestHeadphones(active, false);
        }
        routeStarted = false;
        ownHeadphones = false;
    }

    const uint32_t mode = routeStarted && ownHeadphones ? 1u : 0u;
    __atomic_store_n(&active->shared->phone.speakerMode, mode, __ATOMIC_RELEASE);
    if (mode != lastLogged || (app && !routeStarted && lastLogged != 2)) {
        char line[128];
        TextWriter out(line);
        if (!app) {
            out.append("[ol] phone audio: off (app closed)");
        } else if (inVehicle) {
            out.append("[ol] phone audio: off (in vehicle)");
        } else if (!routeStarted) {
            out.append("[ol] phone audio: request pending");
        } else if (ownHeadphones) {
            out.append("[ol] phone audio: phone speaker mode on");
        } else {
            out.append("[ol] phone audio: headphones mode (full quality)");
        }
        log(out.text());
        lastLogged = mode != 0 ? 1u : (app && !routeStarted ? 2u : 0u);
    }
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
    if (phoneAppOpen()) {
        int32_t row = __atomic_load_n(&focusRow, __ATOMIC_RELAXED);
        int32_t index = __atomic_load_n(&focusIndex, __ATOMIC_RELAXED);
        uint32_t sound = 0;
        uint32_t haptic = 0;
        if ((pressed & buttons::padLeft) != 0) {
            if (row == 0) {
                index = (index + 4) % 5;
            } else {
                requestPhoneCommand(PhoneControl::Command::SeekRelative, static_cast<uint32_t>(-10000));
            }
            sound = 0x5e1d47a4u;
            haptic = 90;
        } else if ((pressed & buttons::padRight) != 0) {
            if (row == 0) {
                index = (index + 1) % 5;
            } else {
                requestPhoneCommand(PhoneControl::Command::SeekRelative, 10000u);
            }
            sound = 0x5e1d47a4u;
            haptic = 90;
        } else if ((pressed & buttons::padUp) != 0) {
            row = 0;
            sound = 0x5e1d47a4u;
            haptic = 80;
        } else if ((pressed & buttons::padDown) != 0) {
            row = 1;
            sound = 0x5e1d47a4u;
            haptic = 80;
        } else if ((pressed & buttons::cross) != 0) {
            if (row == 0) {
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
                haptic = 140;
            } else {
                haptic = 80;
            }
            sound = 0x45021b6fu;
        } else if ((pressed & buttons::triangle) != 0) {
            requestPhoneCommand(PhoneControl::Command::TogglePlay);
            sound = 0x5e1d47a4u;
            haptic = 100;
        } else if ((pressed & buttons::square) != 0) {
            requestPhoneCommand(PhoneControl::Command::ToggleConnect);
            sound = 0x5e1d47a4u;
            haptic = 100;
        } else if ((pressed & buttons::l1) != 0) {
            requestPhoneCommand(PhoneControl::Command::Previous);
            sound = 0x5e1d47a4u;
            haptic = 100;
        } else if ((pressed & buttons::r1) != 0) {
            requestPhoneCommand(PhoneControl::Command::Next);
            sound = 0x5e1d47a4u;
            haptic = 100;
        } else if ((pressed & buttons::circle) != 0) {
            setPhoneAppOpen(false);
            sound = 0x37418674u;
            haptic = 90;
        }
        if (row != __atomic_load_n(&focusRow, __ATOMIC_RELAXED)) {
            __atomic_store_n(&focusRow, row, __ATOMIC_RELEASE);
        }
        if (index != __atomic_load_n(&focusIndex, __ATOMIC_RELAXED)) {
            __atomic_store_n(&focusIndex, index, __ATOMIC_RELEASE);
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
