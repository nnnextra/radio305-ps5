#include "ol_loader/phone_bridge.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <vector>
#include <cstddef>
#include <cstring>
#include <cstdio>
#include <random>

#include <nlohmann/json.hpp>

#include "ol_loader/log.hpp"

namespace ol::loader {

namespace {

using json = nlohmann::json;

uint32_t random32() {
    static std::mutex mu;
    static std::mt19937 generator{std::random_device{}()};
    std::lock_guard<std::mutex> lock(mu);
    return generator();
}

int tcpConnect(uint32_t address, uint16_t port, int timeoutMs) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    sockaddr_in target{};
    target.sin_family = AF_INET;
    target.sin_port = htons(port);
    target.sin_addr.s_addr = address;
    timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    const int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    if (connect(fd, reinterpret_cast<sockaddr *>(&target), sizeof target)) {
        int error = errno;
        if (error == EINPROGRESS) {
            pollfd pf{fd, POLLOUT, 0};
            const int ready = poll(&pf, 1, timeoutMs);
            socklen_t len = sizeof error;
            if (ready <= 0) {
                error = ETIMEDOUT;
            } else if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len)) {
                error = errno;
            }
        }
        if (error) {
            close(fd);
            errno = error;
            return -1;
        }
    }
    fcntl(fd, F_SETFL, flags);
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    return fd;
}

bool sendAll(int fd, const void *data, size_t size) {
    const auto *bytes = static_cast<const uint8_t *>(data);
    while (size) {
        const ssize_t sent = send(fd, bytes, size, MSG_NOSIGNAL);
        if (sent <= 0) {
            return false;
        }
        bytes += sent;
        size -= static_cast<size_t>(sent);
    }
    return true;
}

bool wsSend(int fd, uint8_t op, const std::string &payload) {
    std::vector<uint8_t> frame;
    frame.push_back(static_cast<uint8_t>(0x80 | op));
    const size_t size = payload.size();
    if (size < 126) {
        frame.push_back(static_cast<uint8_t>(0x80 | size));
    } else if (size < 65536) {
        frame.push_back(0x80 | 126);
        frame.push_back(static_cast<uint8_t>(size >> 8));
        frame.push_back(static_cast<uint8_t>(size));
    } else {
        frame.push_back(0x80 | 127);
        for (int i = 7; i >= 0; --i) {
            frame.push_back(static_cast<uint8_t>(uint64_t(size) >> (8 * i)));
        }
    }
    const uint32_t maskValue = random32();
    const uint8_t mask[4] = {static_cast<uint8_t>(maskValue), static_cast<uint8_t>(maskValue >> 8),
                             static_cast<uint8_t>(maskValue >> 16), static_cast<uint8_t>(maskValue >> 24)};
    frame.insert(frame.end(), mask, mask + 4);
    for (size_t i = 0; i < size; ++i) {
        frame.push_back(static_cast<uint8_t>(payload[i]) ^ mask[i % 4]);
    }
    return sendAll(fd, frame.data(), frame.size());
}

bool readFull(int fd, uint8_t *out, size_t size, const std::atomic<bool> &running) {
    while (size) {
        if (!running.load()) {
            return false;
        }
        pollfd pf{fd, POLLIN, 0};
        const int ready = poll(&pf, 1, 200);
        if (!running.load()) {
            return false;
        }
        if (ready == 0) {
            continue;
        }
        if (ready < 0) {
            return false;
        }
        const ssize_t got = recv(fd, out, size, 0);
        if (got <= 0) {
            return false;
        }
        out += got;
        size -= static_cast<size_t>(got);
    }
    return true;
}

void copyField(char *out, size_t capacity, const std::string &text) {
    if (capacity == 0) {
        return;
    }
    const size_t size = text.size() < capacity - 1 ? text.size() : capacity - 1;
    if (size) {
        std::memcpy(out, text.data(), size);
    }
    out[size] = '\0';
}

uint64_t steadyMs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

bool readWholeFile(const char *path, std::vector<uint8_t> &out) {
    const int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return false;
    }
    out.clear();
    uint8_t buffer[16384];
    for (;;) {
        const ssize_t got = read(fd, buffer, sizeof buffer);
        if (got == 0) {
            break;
        }
        if (got < 0) {
            if (errno == EINTR) {
                continue;
            }
            close(fd);
            return false;
        }
        out.insert(out.end(), buffer, buffer + got);
        if (out.size() > (1u << 20)) {
            close(fd);
            return false;
        }
    }
    close(fd);
    return true;
}

std::string nameOf(const json &entity) {
    if (!entity.is_object()) {
        return {};
    }
    auto decorations = entity.find("decorations");
    if (decorations != entity.end() && decorations->is_object()) {
        auto identity = decorations->find("identity");
        if (identity != decorations->end() && identity->is_object() && identity->contains("name") &&
            (*identity)["name"].is_string()) {
            return (*identity)["name"].get<std::string>();
        }
    }
    if (entity.contains("name") && entity["name"].is_string()) {
        return entity["name"].get<std::string>();
    }
    return {};
}

} // namespace

PhoneBridge::PhoneBridge(Process process, uint64_t phoneAddress)
    : process_(process), phone_(phoneAddress), catalog_(process, phoneAddress) {
    thread_ = std::thread(&PhoneBridge::run, this);
}

PhoneBridge::~PhoneBridge() {
    writeSpeakerModeFile(false);
    running_.store(false);
    {
        std::lock_guard<std::mutex> lock(sendMx_);
        if (fd_ >= 0) {
            shutdown(fd_, SHUT_RDWR);
        }
    }
    if (thread_.joinable()) {
        thread_.join();
    }
}

void PhoneBridge::resetState() {
    state_ = {};
    state_.status = 0;
    state_.active = 0;
    state_.loggedIn = 0;
    state_.connected = 0;
    copyField(state_.message, sizeof state_.message, "Connecting to Soloist...");
    publish();
}

void PhoneBridge::publish() {
    if (!phone_) {
        return;
    }
    auto writeField = [&](size_t offset, const void *data, size_t size) {
        const Bytes bytes{static_cast<const uint8_t *>(data), size};
        static_cast<void>(process_.write(phone_ + offsetof(PhoneBox, state) + offset, bytes));
    };
    uint32_t odd = state_.seq + 1;
    if ((odd & 1U) == 0) {
        odd++;
    }
    state_.seq = odd;
    writeField(offsetof(PhoneState, seq), &state_.seq, sizeof state_.seq);
    writeField(offsetof(PhoneState, status), &state_.status, sizeof state_.status);
    writeField(offsetof(PhoneState, active), &state_.active, sizeof state_.active);
    writeField(offsetof(PhoneState, loggedIn), &state_.loggedIn, sizeof state_.loggedIn);
    writeField(offsetof(PhoneState, connected), &state_.connected, sizeof state_.connected);
    writeField(offsetof(PhoneState, durationMs), &state_.durationMs, sizeof state_.durationMs);
    writeField(offsetof(PhoneState, positionMs), &state_.positionMs, sizeof state_.positionMs);
    writeField(offsetof(PhoneState, shuffle), &state_.shuffle, sizeof state_.shuffle);
    writeField(offsetof(PhoneState, repeat), &state_.repeat, sizeof state_.repeat);
    writeField(offsetof(PhoneState, title), state_.title, sizeof state_.title);
    writeField(offsetof(PhoneState, artist), state_.artist, sizeof state_.artist);
    writeField(offsetof(PhoneState, album), state_.album, sizeof state_.album);
    writeField(offsetof(PhoneState, device), state_.device, sizeof state_.device);
    writeField(offsetof(PhoneState, message), state_.message, sizeof state_.message);
    state_.seq = odd + 1;
    writeField(offsetof(PhoneState, seq), &state_.seq, sizeof state_.seq);
}

void PhoneBridge::sendRaw(const std::string &payload) {
    std::lock_guard<std::mutex> lock(sendMx_);
    if (fd_ >= 0) {
        wsSend(fd_, 1, payload);
    }
}

void PhoneBridge::sendCommand(const char *name) {
    sendRaw(std::string("{\"type\":\"command\",\"command\":\"") + name + "\"}");
}

void PhoneBridge::writeSpeakerModeFile(bool on) {
    constexpr const char *temp = "/data/radio305/phone_mode.tmp";
    constexpr const char *finalPath = "/data/radio305/phone_mode";
    const int fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return;
    }
    const char text[2] = {on ? '1' : '0', '\n'};
    static_cast<void>(write(fd, text, sizeof text));
    close(fd);
    static_cast<void>(rename(temp, finalPath));
}

void PhoneBridge::pollSpeakerMode() {
    const auto mode = process_.read<uint32_t>(phone_ + offsetof(PhoneBox, speakerMode));
    const bool want = mode && *mode != 0;
    const uint64_t now = steadyMs();
    if ((want ? 1u : 0u) != writtenSpeakerMode_ || (want && now - lastSpeakerFileMs_ >= 1000)) {
        writeSpeakerModeFile(want);
        writtenSpeakerMode_ = want ? 1u : 0u;
        lastSpeakerFileMs_ = now;
    }
}

void PhoneBridge::pollCover() {
    const uint64_t now = steadyMs();
    if (now - lastCoverCheckMs_ < 250) {
        return;
    }
    lastCoverCheckMs_ = now;
    constexpr const char *path = "/data/radio305/phone_cover.rgba";
    constexpr size_t expected = size_t{PhoneCover::maxWidth} * PhoneCover::maxHeight * 4;
    struct stat info {};
    const uint64_t stamp =
        stat(path, &info) == 0 ? static_cast<uint64_t>(info.st_mtime) * 1000003ULL + static_cast<uint64_t>(info.st_size)
                               : ~uint64_t{0};
    if (stamp == coverStamp_) {
        return;
    }
    coverStamp_ = stamp;
    const uint64_t coverAddress = phone_ + offsetof(PhoneBox, cover);
    auto writeU32 = [&](size_t offset, uint32_t value) {
        const uint8_t bytes[4] = {static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8),
                                  static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 24)};
        static_cast<void>(process_.write(coverAddress + offset, Bytes{bytes, sizeof bytes}));
    };
    std::vector<uint8_t> bytes;
    const bool ok = stat(path, &info) == 0 && static_cast<size_t>(info.st_size) == expected &&
                    readWholeFile(path, bytes) && bytes.size() == expected;
    if (!ok) {
        if (coverActive_) {
            uint32_t seq = coverSeq_ + 1;
            if ((seq & 1U) == 0) {
                seq++;
            }
            writeU32(offsetof(PhoneCover, seq), seq);
            writeU32(offsetof(PhoneCover, width), 0);
            writeU32(offsetof(PhoneCover, height), 0);
            writeU32(offsetof(PhoneCover, seq), seq + 1);
            coverSeq_ = seq + 1;
            coverActive_ = false;
        }
        return;
    }
    uint32_t seq = coverSeq_ + 1;
    if ((seq & 1U) == 0) {
        seq++;
    }
    writeU32(offsetof(PhoneCover, seq), seq);
    writeU32(offsetof(PhoneCover, width), static_cast<uint32_t>(PhoneCover::maxWidth));
    writeU32(offsetof(PhoneCover, height), static_cast<uint32_t>(PhoneCover::maxHeight));
    static_cast<void>(process_.write(coverAddress + offsetof(PhoneCover, pixels), Bytes{bytes.data(), bytes.size()}));
    writeU32(offsetof(PhoneCover, seq), seq + 1);
    coverSeq_ = seq + 1;
    coverActive_ = true;
}

void PhoneBridge::pollCommands() {
    if (!phone_) {
        return;
    }
    catalog_.poll();
    pollCover();
    pollSpeakerMode();

    {
        std::lock_guard<std::mutex> lock(stateMx_);
        const uint64_t now = steadyMs();
        if (anchorSteadyMs_ != 0.0 && state_.status == 1 && positionSpeed_ > 0.0 && state_.durationMs > 0) {
            double pos = anchorPositionMs_ + (static_cast<double>(now) - anchorSteadyMs_) * positionSpeed_;
            if (pos < 0.0) {
                pos = 0.0;
            }
            if (pos > static_cast<double>(state_.durationMs)) {
                pos = static_cast<double>(state_.durationMs);
            }
            const uint32_t posMs = static_cast<uint32_t>(pos);
            if (posMs != state_.positionMs && now - lastPositionPublishMs_ >= 100) {
                state_.positionMs = posMs;
                lastPositionPublishMs_ = now;
                publish();
            }
        }
    }

    const auto control = process_.read<PhoneControl>(phone_ + offsetof(PhoneBox, control));
    if (!control || control->seq == control->done || control->seq == 0) {
        return;
    }
    const auto command = static_cast<PhoneControl::Command>(control->command);
    log("phone: command ", static_cast<uint32_t>(command), " seq ", control->seq);
    std::lock_guard<std::mutex> lock(stateMx_);
    switch (command) {
    case PhoneControl::Command::TogglePlay:
        if (!state_.active && state_.loggedIn) {
            pendingPlay_ = state_.status != 1;
            log("phone: sending activate (before play)");
            sendCommand("activate");
        } else {
            log("phone: sending ", state_.status == 1 ? "pause" : "play");
            sendCommand(state_.status == 1 ? "pause" : "play");
        }
        break;
    case PhoneControl::Command::Next:
        log("phone: sending skip_next");
        sendCommand("skip_next");
        break;
    case PhoneControl::Command::Previous:
        log("phone: sending skip_prev");
        sendCommand("skip_prev");
        break;
    case PhoneControl::Command::ToggleConnect:
        log("phone: sending ", state_.active ? "deactivate" : "activate");
        sendCommand(state_.active ? "deactivate" : "activate");
        break;
    case PhoneControl::Command::ToggleShuffle: {
        const bool enabled = state_.shuffle == 0;
        log("phone: sending set_shuffle ", enabled ? "on" : "off");
        sendRaw(std::string("{\"type\":\"command\",\"command\":\"set_shuffle\",\"enabled\":") +
                (enabled ? "true" : "false") + "}");
        state_.shuffle = enabled ? 1 : 0;
        publish();
        break;
    }
    case PhoneControl::Command::CycleRepeat: {
        const uint32_t next = (state_.repeat + 1) % 3;
        log("phone: sending repeat mode ", next);
        if (next == 1) {
            sendRaw("{\"type\":\"command\",\"command\":\"set_repeat_track\",\"enabled\":false}");
            sendRaw("{\"type\":\"command\",\"command\":\"set_repeat_context\",\"enabled\":true}");
        } else if (next == 2) {
            sendRaw("{\"type\":\"command\",\"command\":\"set_repeat_context\",\"enabled\":false}");
            sendRaw("{\"type\":\"command\",\"command\":\"set_repeat_track\",\"enabled\":true}");
        } else {
            sendRaw("{\"type\":\"command\",\"command\":\"set_repeat_track\",\"enabled\":false}");
            sendRaw("{\"type\":\"command\",\"command\":\"set_repeat_context\",\"enabled\":false}");
        }
        state_.repeat = next;
        publish();
        break;
    }
    case PhoneControl::Command::SeekRelative: {
        const int32_t delta = static_cast<int32_t>(control->value);
        const uint64_t now = steadyMs();
        double current = state_.positionMs;
        if (anchorSteadyMs_ != 0.0 && positionSpeed_ > 0.0) {
            current = anchorPositionMs_ + (static_cast<double>(now) - anchorSteadyMs_) * positionSpeed_;
        }
        double target = current + static_cast<double>(delta);
        if (target < 0.0) {
            target = 0.0;
        }
        if (state_.durationMs > 0 && target > static_cast<double>(state_.durationMs)) {
            target = static_cast<double>(state_.durationMs);
        }
        const uint32_t targetMs = static_cast<uint32_t>(target);
        log("phone: sending seek ", targetMs);
        sendRaw("{\"type\":\"command\",\"command\":\"seek\",\"position_ms\":" + std::to_string(targetMs) + "}");
        anchorPositionMs_ = target;
        anchorSteadyMs_ = now;
        state_.positionMs = targetMs;
        lastPositionPublishMs_ = now;
        publish();
        break;
    }
    case PhoneControl::Command::PlayUri: {
        char uri[sizeof control->text + 1] = {};
        std::memcpy(uri, control->text, sizeof control->text);
        log("phone: play uri ", uri);
        sendRaw(std::string("{\"type\":\"command\",\"command\":\"play\",\"uri\":\"") + uri + "\"}");
        break;
    }
    case PhoneControl::Command::Search: {
        char query[sizeof control->text + 1] = {};
        std::memcpy(query, control->text, sizeof control->text);
        log("phone: search \"", query, "\"");
        catalog_.requestSearch(query);
        break;
    }
    case PhoneControl::Command::OpenDetail: {
        char uri[sizeof control->text + 1] = {};
        std::memcpy(uri, control->text, sizeof control->text);
        log("phone: open detail ", uri);
        catalog_.requestDetail(uri);
        break;
    }
    case PhoneControl::Command::None:
        log("phone: command none");
        break;
    }
    uint32_t done = control->seq;
    const Bytes doneBytes{reinterpret_cast<const uint8_t *>(&done), sizeof done};
    static_cast<void>(process_.write(phone_ + offsetof(PhoneBox, control) + offsetof(PhoneControl, done), doneBytes));
}

void PhoneBridge::handle(const std::string &text) {
    json message = json::parse(text, nullptr, false);
    if (message.is_discarded() || !message.is_object()) {
        return;
    }
    const std::string type = message.value("type", "");
    if (type == "track_changed") {
        sendCommand("get_state");
    }
    if (type == "auth_state") {
        const bool loggedIn = message.value("logged_in", false);
        state_.loggedIn = loggedIn ? 1 : 0;
        state_.active = loggedIn && message.value("is_active", false) ? 1 : 0;
        if (message.contains("device_name") && message["device_name"].is_string()) {
            copyField(state_.device, sizeof state_.device, message["device_name"].get<std::string>());
        }
        if (loggedIn) {
            sendCommand("get_state");
        }
    }
    if (type == "device_changed") {
        if (message.contains("is_active") && message["is_active"].is_boolean()) {
            state_.active = message["is_active"].get<bool>() ? 1 : 0;
        }
        if (message.contains("device_name") && message["device_name"].is_string()) {
            copyField(state_.device, sizeof state_.device, message["device_name"].get<std::string>());
        }
    }
    if (type == "error" && message.contains("message") && message["message"].is_string()) {
        copyField(state_.message, sizeof state_.message, message["message"].get<std::string>());
        log("phone: soloist error: ", message["message"].get<std::string>());
    }

    const json &state = message.contains("state") && message["state"].is_object() ? message["state"] : message;
    const uint64_t now = steadyMs();
    if (state.contains("is_active") && state["is_active"].is_boolean()) {
        state_.active = state["is_active"].get<bool>() ? 1 : 0;
    }
    if (state.contains("item") && state["item"].is_object()) {
        const json &item = state["item"];
        const json decorations = item.contains("decorations") && item["decorations"].is_object()
                                     ? item["decorations"]
                                     : json::object();
        std::string artists;
        const json &creators = decorations.contains("creators")
                                   ? decorations["creators"]
                                   : (item.contains("creators") ? item["creators"] : json());
        if (creators.is_array()) {
            for (const auto &creator : creators) {
                const json &entry = creator.contains("entity") ? creator["entity"] : creator;
                const std::string name = nameOf(entry);
                if (!name.empty()) {
                    artists += (artists.empty() ? "" : ", ") + name;
                }
            }
        }
        const json &parent = decorations.contains("parent")
                                 ? decorations["parent"]
                                 : (item.contains("parent") ? item["parent"] : json());
        const std::string album =
            parent.is_object() ? nameOf(parent.contains("entity") ? parent["entity"] : parent) : "";
        const std::string title = nameOf(item);
        const bool changed = !title.empty() && title != state_.title;
        if (changed) {
            log("phone: now playing: ", artists, " - ", title);
            state_.durationMs = 0;
            state_.positionMs = 0;
            anchorPositionMs_ = 0.0;
            anchorSteadyMs_ = 0.0;
            positionSpeed_ = 0.0;
        }
        if (!title.empty()) {
            copyField(state_.title, sizeof state_.title, title);
            copyField(state_.artist, sizeof state_.artist, artists);
            copyField(state_.album, sizeof state_.album, album);
        }
        auto readDuration = [](const json &obj) -> uint32_t {
            if (obj.is_object() && obj.contains("duration_ms") && obj["duration_ms"].is_number()) {
                const double value = obj["duration_ms"].get<double>();
                if (value > 0.0) {
                    return static_cast<uint32_t>(value);
                }
            }
            return 0;
        };
        uint32_t duration = 0;
        if (decorations.contains("playback")) {
            duration = readDuration(decorations["playback"]);
        }
        if (duration == 0 && item.contains("playback")) {
            duration = readDuration(item["playback"]);
        }
        if (duration == 0) {
            duration = readDuration(item);
        }
        if (duration == 0 && state.contains("playback")) {
            duration = readDuration(state["playback"]);
        }
        if (duration != 0) {
            state_.durationMs = duration;
        }
    }
    if (state.contains("status") && state["status"].is_string()) {
        const std::string status = state["status"].get<std::string>();
        const uint32_t previous = state_.status;
        if (status == "playing") {
            state_.status = 1;
        } else if (status == "paused") {
            state_.status = 2;
        } else if (status == "idle") {
            state_.status = 3;
        } else if (status == "buffering") {
            state_.status = 0;
        }
        if (state_.status == 1 && previous != 1) {
            if (anchorSteadyMs_ == 0.0) {
                anchorPositionMs_ = state_.positionMs;
                anchorSteadyMs_ = static_cast<double>(now);
                positionSpeed_ = 1.0;
            }
        } else if (state_.status != 1 && anchorSteadyMs_ != 0.0) {
            double pos = anchorPositionMs_ + (static_cast<double>(now) - anchorSteadyMs_) * positionSpeed_;
            if (pos < 0.0) {
                pos = 0.0;
            }
            if (state_.durationMs > 0 && pos > static_cast<double>(state_.durationMs)) {
                pos = static_cast<double>(state_.durationMs);
            }
            anchorPositionMs_ = pos;
            anchorSteadyMs_ = 0.0;
            positionSpeed_ = 0.0;
            state_.positionMs = static_cast<uint32_t>(pos);
        }
    }

    const json *options = nullptr;
    if (state.contains("options") && state["options"].is_object()) {
        options = &state["options"];
    } else if (message.contains("options") && message["options"].is_object()) {
        options = &message["options"];
    }
    if (options) {
        if (options->contains("shuffle") && (*options)["shuffle"].is_boolean()) {
            state_.shuffle = (*options)["shuffle"].get<bool>() ? 1 : 0;
        }
        if (options->contains("repeat") && (*options)["repeat"].is_string()) {
            const std::string repeat = (*options)["repeat"].get<std::string>();
            state_.repeat = repeat == "context" ? 1 : (repeat == "track" ? 2 : 0);
        }
    }

    const json &position = state.contains("position") && state["position"].is_object()
                               ? state["position"]
                               : (message.contains("position") && message["position"].is_object() ? message["position"]
                                                                                                  : json());
    if (position.is_object() && position.contains("position_ms") && position["position_ms"].is_number()) {
        double pos = position["position_ms"].get<double>();
        if (pos < 0.0) {
            pos = 0.0;
        }
        if (state_.durationMs > 0 && pos > static_cast<double>(state_.durationMs)) {
            pos = static_cast<double>(state_.durationMs);
        }
        const double speed =
            position.contains("speed") && position["speed"].is_number() ? position["speed"].get<double>() : 0.0;
        anchorPositionMs_ = pos;
        anchorSteadyMs_ = static_cast<double>(now);
        positionSpeed_ = speed > 0.0 ? speed : 0.0;
        state_.positionMs = static_cast<uint32_t>(pos);
        lastPositionPublishMs_ = now;
    }

    state_.connected = 1;
    copyField(state_.message, sizeof state_.message, "");
    if (state_.active && pendingPlay_) {
        pendingPlay_ = false;
        log("phone: device active, sending pending play");
        sendCommand("play");
    }
    publish();
}

void PhoneBridge::run() {
    resetState();
    while (running_.load()) {
        in_addr address{};
        inet_pton(AF_INET, "127.0.0.1", &address);
        const int fd = tcpConnect(address.s_addr, 9090, 2000);
        if (fd < 0) {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            continue;
        }
        uint8_t key[16];
        for (auto &byte : key) {
            byte = static_cast<uint8_t>(random32());
        }
        static const char *base64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string nonce;
        for (int i = 0; i < 16; i += 3) {
            const uint32_t value = (uint32_t(key[i]) << 16) | (i + 1 < 16 ? uint32_t(key[i + 1]) << 8 : 0) |
                                   (i + 2 < 16 ? uint32_t(key[i + 2]) : 0);
            nonce += base64[(value >> 18) & 63];
            nonce += base64[(value >> 12) & 63];
            nonce += i + 1 < 16 ? base64[(value >> 6) & 63] : '=';
            nonce += i + 2 < 16 ? base64[value & 63] : '=';
        }
        const std::string handshake = "GET / HTTP/1.1\r\nHost: 127.0.0.1:9090\r\nUpgrade: websocket\r\n"
                                      "Connection: Upgrade\r\nSec-WebSocket-Key: " +
                                      nonce + "\r\nSec-WebSocket-Version: 13\r\n\r\n";
        bool good = sendAll(fd, handshake.data(), handshake.size());
        std::string response;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (good && response.find("\r\n\r\n") == std::string::npos) {
            if (std::chrono::steady_clock::now() > deadline) {
                good = false;
                break;
            }
            pollfd pf{fd, POLLIN, 0};
            if (poll(&pf, 1, 100) <= 0) {
                continue;
            }
            char c = 0;
            if (recv(fd, &c, 1, 0) != 1) {
                good = false;
                break;
            }
            response += c;
            if (response.size() > 8192) {
                good = false;
            }
        }
        if (!good || response.find(" 101 ") == std::string::npos) {
            close(fd);
            std::this_thread::sleep_for(std::chrono::seconds(2));
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(sendMx_);
            fd_ = fd;
        }
        {
            std::lock_guard<std::mutex> lock(stateMx_);
            state_.connected = 1;
            copyField(state_.message, sizeof state_.message, "");
            publish();
        }
        log("phone: connected to Soloist");
        sendRaw("{\"type\":\"command\",\"command\":\"get_auth_state\"}");
        sendRaw("{\"type\":\"command\",\"command\":\"get_state\"}");

        std::string messageBuffer;
        while (running_.load()) {
            uint8_t header[2];
            if (!readFull(fd, header, 2, running_)) {
                break;
            }
            uint64_t size = header[1] & 0x7f;
            if (size == 126) {
                uint8_t ext[2];
                if (!readFull(fd, ext, 2, running_)) {
                    break;
                }
                size = (uint64_t(ext[0]) << 8) | ext[1];
            } else if (size == 127) {
                uint8_t ext[8];
                if (!readFull(fd, ext, 8, running_)) {
                    break;
                }
                size = 0;
                for (int i = 0; i < 8; ++i) {
                    size = (size << 8) | ext[i];
                }
            }
            uint8_t mask[4] = {};
            if ((header[1] & 0x80) && !readFull(fd, mask, 4, running_)) {
                break;
            }
            if (size > (1u << 22)) {
                break;
            }
            std::string data(static_cast<size_t>(size), '\0');
            if (size && !readFull(fd, reinterpret_cast<uint8_t *>(data.data()), static_cast<size_t>(size), running_)) {
                break;
            }
            if (header[1] & 0x80) {
                for (size_t i = 0; i < data.size(); ++i) {
                    data[i] = static_cast<char>(static_cast<uint8_t>(data[i]) ^ mask[i % 4]);
                }
            }
            const uint8_t op = header[0] & 0x0f;
            if (op == 8) {
                break;
            }
            if (op == 9) {
                std::lock_guard<std::mutex> lock(sendMx_);
                wsSend(fd, 10, data);
                continue;
            }
            if (op == 1 || op == 0) {
                messageBuffer += data;
                if (messageBuffer.size() > (1u << 22)) {
                    break;
                }
                if (header[0] & 0x80) {
                    std::lock_guard<std::mutex> lock(stateMx_);
                    handle(messageBuffer);
                    messageBuffer.clear();
                }
            }
        }
        {
            std::lock_guard<std::mutex> lock(sendMx_);
            fd_ = -1;
        }
        {
            std::lock_guard<std::mutex> lock(stateMx_);
            state_.connected = 0;
            publish();
        }
        close(fd);
        log("phone: disconnected from Soloist");
        if (running_.load()) {
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
    }
}

} // namespace ol::loader
