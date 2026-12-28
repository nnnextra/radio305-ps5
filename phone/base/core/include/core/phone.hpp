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
    uint32_t durationMs;
    uint32_t positionMs;
    uint32_t shuffle;
    uint32_t repeat;
    char title[PhoneState::textSize];
    char artist[PhoneState::textSize];
    char album[PhoneState::textSize];
    char device[PhoneState::textSize];
    char message[PhoneState::textSize];
};

bool readPhoneView(PhoneView &out);
void requestPhoneCommand(PhoneControl::Command command, uint32_t value = 0);

/* Render thread: the phone movie is on screen this frame. */
void notePhoneRendered();

/* Script thread: whether it has been on screen in the last few frames, and the buttons it takes. */
bool isPhoneActive();
uint32_t phoneHiddenButtons();
uint32_t phonePadInput(uint32_t held);

/* Phone home-screen tile state, read on the render thread from the root object. */
struct PhoneHomeInfo {
    bool valid;
    bool newsSelected;
    bool stale;
    float box[4];
    int32_t icons;
    int32_t homeIndex;
    int32_t childCount;
    int32_t rootChildren;
    int32_t containers;
    int32_t selectedIndex;
    float largest;
    float runnerUp;
    int32_t firstIcons;
    int32_t firstMeasured;
    bool firstNews;
    bool firstLast;
    uint64_t homeArray;
};

bool readPhoneHomeState(uint64_t rootObject, PhoneHomeInfo &out);
void publishPhoneHomeState(bool homeValid, bool newsSelected);
void updatePhoneStockLabel(uint64_t homeArray, bool hide);
void updatePhoneStockIcon(uint64_t homeArray, bool hide);
bool phoneNewsSelected();

/* Whether our full Spotify app is open over the home screen. */
bool phoneAppOpen();
void setPhoneAppOpen(bool open);

/* UI feedback requested from the pad hook, played on the script thread. */
void phoneRequestSound(uint32_t hash);
void phonePlayPendingSound();
void phoneNotePadHandle(int32_t handle, uint32_t held);
void phoneRequestHaptic(uint32_t strength);
void phoneServiceHaptic();

/* Focus inside the full Spotify app (nav + render). */
int32_t phoneFocusRow();
int32_t phoneFocusIndex();
int32_t phoneAppPage(); /* 0 Home (Now Playing), 1 Search, 2 Library, 3 album/playlist detail */
int32_t phoneNavPage(); /* the bottom-nav tab (0..2) active for the current page */
bool readPhoneLibrary(PhoneLibrary &out);
bool readPhoneDetail(PhoneDetail &out);
uint32_t phoneArtSeq(uint32_t slot);

/* Album art sequence; 0 when there is none. */
uint32_t phoneCoverKey();

/* Script thread: keeps the game's portable radio route in step with the phone app. */
void phoneUpdateAudio(bool canRun);

} // namespace ol
