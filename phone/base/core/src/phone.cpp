#include "core/phone.hpp"

#include "core/host.hpp"
#include "ol/game.hpp"
#include "ol/text.hpp"

namespace ol {

namespace {

uint32_t lastPhoneFrame;
uint32_t hiddenButtons;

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

void phoneFrame(const Input &input) {
    if (!isPhoneActive()) {
        __atomic_store_n(&hiddenButtons, 0, __ATOMIC_RELEASE);
        return;
    }
    constexpr uint32_t used = buttons::padUp | buttons::padDown | buttons::padLeft | buttons::padRight | buttons::cross |
                              buttons::triangle | buttons::square | buttons::l1 | buttons::r1;
    __atomic_store_n(&hiddenButtons, used, __ATOMIC_RELEASE);
    if (input.isPressed(buttons::triangle)) {
        requestPhoneCommand(PhoneControl::Command::TogglePlay);
    } else if (input.isPressed(buttons::square)) {
        requestPhoneCommand(PhoneControl::Command::ToggleConnect);
    } else if (input.isPressed(buttons::padLeft)) {
        requestPhoneCommand(PhoneControl::Command::Previous);
    } else if (input.isPressed(buttons::padRight)) {
        requestPhoneCommand(PhoneControl::Command::Next);
    }
}

} // namespace ol
