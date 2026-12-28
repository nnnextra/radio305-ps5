#pragma once

#include "core/code_hook_box.hpp"
#include "core/music_box.hpp"
#include "ol/text.hpp"
#include "ol/types.hpp"

namespace ol {

/* Spotify state the loader gets from Soloist and publishes for the phone screen. */
struct PhoneState {
    static constexpr int32_t textSize = 128;

    /* Odd while the loader writes it; even when stable. */
    uint32_t seq;
    uint32_t status;    /* 0 unknown, 1 playing, 2 paused, 3 idle */
    uint32_t active;    /* active Spotify Connect device */
    uint32_t loggedIn;
    uint32_t connected; /* WebSocket to Soloist is up */
    uint32_t durationMs;
    uint32_t positionMs;
    uint32_t shuffle;
    uint32_t repeat; /* 0 off, 1 context, 2 track */
    char title[textSize];
    char artist[textSize];
    char album[textSize];
    char device[textSize];
    char message[textSize];
};

/* Commands the core asks the loader to send to Soloist. */
struct PhoneControl {
    enum class Command : uint32_t {
        None = 0,
        TogglePlay = 1,
        Next = 2,
        Previous = 3,
        ToggleConnect = 4,
        ToggleShuffle = 5,
        CycleRepeat = 6,
        SeekRelative = 7,
    };

    uint32_t command;
    uint32_t seq;  /* core increments after writing the command */
    uint32_t done; /* loader writes the seq it handled */
    uint32_t value; /* signed milliseconds for SeekRelative */
};

/* Album art the Radio 305 process wrote to /data/radio305/phone_cover.rgba. */
struct PhoneCover {
    static constexpr int32_t maxWidth = 256;
    static constexpr int32_t maxHeight = 256;

    uint32_t seq; /* even when stable; odd while the loader writes */
    uint32_t width;
    uint32_t height;
    uint8_t pixels[maxWidth * maxHeight * 4];
};

struct PhoneBox {
    PhoneState state;
    PhoneControl control;
    uint32_t speakerMode; /* 1 while the player hears Spotify through the phone speaker */
    PhoneCover cover;
};

/*
 * The block the loader maps next to the core. The core writes log lines and saved settings into it;
 * the resident loader polls it through the debugger and does the file I/O. It tells what the
 * sensors of the console say in return.
 */
struct SharedBlock {
    static constexpr uint32_t expectedMagic = 0x4F4C5348; /* "OLSH" */
    static constexpr int32_t logLineCount = 8;
    static constexpr int32_t logLineSize = 256;
    static constexpr int32_t settingsCapacity = 0x28000;

    uint32_t magic;
    volatile uint32_t logTail; /* count of lines written; the slot is index % logLineCount */
    char logLines[logLineCount][logLineSize];
    /* Odd while the in-game core is writing, even when the buffer is stable. */
    volatile uint32_t settingsSequence;
    volatile uint32_t settingsLength;
    char settings[settingsCapacity];
    /* Written by the loader, as the game itself may not ask for them. In degrees Celsius, 0 while not known. */
    volatile int32_t cpuTemperature;
    volatile int32_t chipTemperature;
    volatile int32_t fanSpeed; /* in percent, 0 while not known */
    MusicBox music;
    CodeHookBox codeHooks;
    PhoneBox phone;

    void log(const char *message);
    /* `write` returns the length of what it wrote. */
    void saveSettings(size_t (*write)(TextWriter &out));
};

} // namespace ol
