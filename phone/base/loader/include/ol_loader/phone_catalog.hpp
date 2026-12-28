#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/shared.hpp"
#include "ol_loader/process.hpp"

namespace ol::loader {

/* Reads Soloist's local metadata/history cache and builds the phone's Library and Search
 * data, including 128x128 cover thumbnails delivered by Radio 305. */
class PhoneCatalog {
  public:
    PhoneCatalog(Process process, uint64_t phoneAddress);

    /* Called regularly from the loader loop; throttles its own work. */
    void poll();
    void requestSearch(const char *query);

  private:
    struct Track {
        std::string uri, title, artist, album, albumUri, artId;
    };
    struct Album {
        std::string uri, title, artist, artId;
    };
    struct Context {
        std::string uri, type, id, artId;
    };
    struct Item {
        uint32_t kind = 0;
        std::string title, subtitle, uri, artId;
    };

    void loadCatalog();
    void loadHistory();
    void buildRecent();
    void buildResults();
    void syncArtAndPublish();
    void publish(const std::vector<Item> &recent, const std::vector<Item> &results);
    std::string playlistTitle(const std::string &id) const;
    void updateRequests(const std::vector<std::string> &artIds, const std::vector<Context> &contexts);

    Process process_;
    uint64_t phone_;
    bool loaded_ = false;
    uint64_t lastPollMs_ = 0;
    uint64_t lastHistoryMs_ = 0;
    uint64_t lastCatalogCheckMs_ = 0;
    uint64_t catalogStamp_ = 0;
    std::string userDir_;
    std::unordered_map<std::string, Track> tracks_;
    std::unordered_map<std::string, Album> albums_;
    std::vector<Context> contexts_;
    std::vector<std::string> historyTrackUris_;
    std::vector<Item> recent_;
    std::vector<Item> results_;
    std::string query_;
    std::string lastRequests_;

    std::array<std::string, ol::phoneArtSlots> slotArt_{};
    std::array<uint32_t, ol::phoneArtSlots> slotSeq_{};
    std::array<bool, ol::phoneArtSlots> slotLoaded_{};
    uint32_t librarySeq_ = 0;
    uint32_t publishedGen_ = 0;
    uint32_t lastQuerySeq_ = 0;
};

}  // namespace ol::loader
