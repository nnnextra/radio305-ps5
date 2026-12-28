#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

#include "core/shared.hpp"
#include "ol_loader/phone_catalog.hpp"
#include "ol_loader/process.hpp"

namespace ol::loader {

/* Talks to Soloist's local WebSocket API and publishes the state on the phone screen's shared block. */
class PhoneBridge {
  public:
    PhoneBridge(Process process, uint64_t phoneAddress);
    ~PhoneBridge();

    /* Handles commands requested by the in-game core. Called from the loader's main loop. */
    void pollCommands();

  private:
    void run();
    void handle(const std::string &text);
    void sendCommand(const char *name);
    void sendRaw(const std::string &payload);
    void publish();
    void resetState();
    void pollCover();
    void pollSpeakerMode();
    void writeSpeakerModeFile(bool on);

    Process process_;
    uint64_t phone_;
    PhoneCatalog catalog_;
    std::atomic<bool> running_{true};
    std::thread thread_;
    std::mutex stateMx_;
    std::mutex sendMx_;
    int fd_ = -1;
    PhoneState state_{};
    uint64_t lastCoverCheckMs_ = 0;
    uint64_t coverStamp_ = ~uint64_t{0};
    uint32_t coverSeq_ = 0;
    bool coverActive_ = false;
    uint64_t lastSpeakerFileMs_ = 0;
    uint32_t writtenSpeakerMode_ = 0xFFFFFFFFu;
    double anchorPositionMs_ = 0.0;
    double anchorSteadyMs_ = 0.0;
    double positionSpeed_ = 0.0;
    uint64_t lastPositionPublishMs_ = 0;
    bool pendingPlay_ = false;
};

} // namespace ol::loader
