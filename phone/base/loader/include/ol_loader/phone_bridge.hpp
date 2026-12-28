#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

#include "core/shared.hpp"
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

    Process process_;
    uint64_t phone_;
    std::atomic<bool> running_{true};
    std::thread thread_;
    std::mutex stateMx_;
    std::mutex sendMx_;
    int fd_ = -1;
    uint32_t lastDone_ = 0;
    PhoneState state_{};
};

} // namespace ol::loader
