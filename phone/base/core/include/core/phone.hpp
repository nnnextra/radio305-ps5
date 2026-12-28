#pragma once

#include "core/shared.hpp"
#include "ol/input.hpp"

namespace ol {

/* A consistent copy of what the loader got from Soloist. */
struct PhoneView {
    uint32_t status;
    uint32_t active;
    uint32_t loggedIn;
    uint32_t connected;
    char title[PhoneState::textSize];
    char artist[PhoneState::textSize];
    char album[PhoneState::textSize];
    char device[PhoneState::textSize];
    char message[PhoneState::textSize];
};

bool readPhoneView(PhoneView &out);
void requestPhoneCommand(PhoneControl::Command command);

/* Render thread: the phone movie is on screen this frame. */
void notePhoneRendered();

/* Script thread: whether it has been on screen in the last few frames, and the buttons it takes. */
bool isPhoneActive();
uint32_t phoneHiddenButtons();
void phoneFrame(const Input &input);

} // namespace ol
