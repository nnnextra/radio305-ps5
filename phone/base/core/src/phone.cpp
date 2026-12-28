#include "core/phone.hpp"

#include "core/host.hpp"
#include "ol/game.hpp"
#include "ol/memory.hpp"
#include "ol/text.hpp"

namespace ol {

namespace {

uint32_t lastPhoneFrame;
uint32_t hiddenButtons;
bool homeValidFlag;
bool newsSelectedFlag;
bool appOpenFlag;

constexpr int32_t firstIcon = 23;
constexpr int32_t hijackAppIndex = 9;
constexpr int32_t maxHomeIcons = 17;
constexpr float phoneScaleX = 512.0F / 864.0F;
constexpr float phoneScaleY = 1024.0F / 1536.0F;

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

void requestPhoneCommand(PhoneControl::Command command) {
    const Host *const active = host();
    if (!active || !active->shared) {
        return;
    }
    PhoneControl &control = active->shared->phone.control;
    const uint32_t seq = __atomic_load_n(&control.seq, __ATOMIC_RELAXED);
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
    __atomic_store_n(&appOpenFlag, open, __ATOMIC_RELEASE);
}

void publishPhoneHomeState(bool homeValid, bool newsSelected) {
    __atomic_store_n(&homeValidFlag, homeValid, __ATOMIC_RELEASE);
    __atomic_store_n(&newsSelectedFlag, homeValid && newsSelected, __ATOMIC_RELEASE);
}

bool readPhoneHomeState(uint64_t rootObject, bool &homeValid, bool &newsSelected, float box[4]) {
    homeValid = false;
    newsSelected = false;
    if (!rootObject) {
        return false;
    }
    const uintptr_t display = memory::readPointer(rootObject + 0x88);
    if (!display) {
        return false;
    }
    const uint64_t childArray = memory::read<uint64_t>(display + 0xd8);
    const uint64_t childCount = memory::read<uint64_t>(display + 0xe0);
    if (childArray < 0x10000 || childCount == 0 || childCount > 128) {
        return false;
    }
    uint64_t homeArray = 0;
    uint64_t homeCount = 0;
    const uint64_t limit = childCount < 64 ? childCount : 64;
    for (uint64_t i = 0; i < limit; i++) {
        const uintptr_t child = memory::readPointer(childArray + i * 16);
        if (!child) {
            continue;
        }
        const uint64_t array = memory::read<uint64_t>(child + 0xd8);
        const uint64_t count = memory::read<uint64_t>(child + 0xe0);
        if (array >= 0x10000 && count >= 24 && count <= 64) {
            homeArray = array;
            homeCount = count;
            break;
        }
    }
    if (!homeArray || homeCount <= static_cast<uint64_t>(firstIcon + hijackAppIndex)) {
        return false;
    }
    const int32_t icons = static_cast<int32_t>(homeCount) - firstIcon;
    if (icons <= hijackAppIndex || icons > maxHomeIcons) {
        return false;
    }
    bool measured[maxHomeIcons] = {};
    float bounds[maxHomeIcons][4] = {};
    for (int32_t i = 0; i < icons; i++) {
        const uintptr_t app = memory::readPointer(homeArray + static_cast<uint64_t>(firstIcon + i) * 16);
        if (!app) {
            continue;
        }
        const uintptr_t renderNode = memory::readPointer(app + 0x48);
        const uintptr_t node = renderNode ? memory::readPointer(renderNode + 0x28) : 0;
        if (!node) {
            continue;
        }
        memory::readBytes(node + 0x50, bounds[i], sizeof bounds[i]);
        measured[i] = true;
    }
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
        if (w > 144.3F && w < 170.0F && h > 144.3F && h < 170.0F) {
            if (w > largest) {
                runnerUp = largest;
                largest = w;
                best = i;
            } else if (w > runnerUp) {
                runnerUp = w;
            }
        }
    }
    if (!news || !last) {
        return false;
    }
    const int32_t selected = largest > runnerUp + 0.25F ? best : -1;
    newsSelected = selected == hijackAppIndex;
    homeValid = true;
    const float *const b = bounds[hijackAppIndex];
    box[0] = b[0] * (phoneScaleX / 20.0F);
    box[1] = b[1] * (phoneScaleY / 20.0F);
    box[2] = (b[2] - b[0]) * (phoneScaleX / 20.0F);
    box[3] = (b[3] - b[1]) * (phoneScaleY / 20.0F);
    return true;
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
        if ((pressed & buttons::triangle) != 0) {
            requestPhoneCommand(PhoneControl::Command::TogglePlay);
        } else if ((pressed & buttons::square) != 0) {
            requestPhoneCommand(PhoneControl::Command::ToggleConnect);
        } else if ((pressed & buttons::padLeft) != 0) {
            requestPhoneCommand(PhoneControl::Command::Previous);
        } else if ((pressed & buttons::padRight) != 0) {
            requestPhoneCommand(PhoneControl::Command::Next);
        } else if ((pressed & buttons::circle) != 0) {
            setPhoneAppOpen(false);
        }
        return buttons::padUp | buttons::padDown | buttons::padLeft | buttons::padRight | buttons::cross |
               buttons::triangle | buttons::square | buttons::circle | buttons::l1 | buttons::r1;
    }
    if (phoneNewsSelected()) {
        if ((pressed & buttons::cross) != 0) {
            setPhoneAppOpen(true);
        }
        return buttons::cross;
    }
    return 0;
}

} // namespace ol
