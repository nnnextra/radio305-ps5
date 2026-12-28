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
    void requestDetail(const char *uri);

  private:
    struct Track {
        std::string uri, title, artist, album, albumUri, artId;
        uint32_t number = 0, disc = 0;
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
    struct HistoryEntry {
        std::string trackUri, contextUri;
    };
    struct Detail {
        std::string uri, title, subtitle, artId;
        std::vector<Item> tracks;
    };

    void loadCatalog();
    void loadHistory();
    void buildRecent();
    void buildResults();
    void buildDetail();
    void syncArtAndPublish();
    void publish(const std::vector<Item> &recent, const std::vector<Item> &results);
    void publishDetail();
    std::string playlistTitle(const std::string &id) const;
    std::string detailCover(const std::string &type, const std::string &id) const;
    void updateRequests(const std::vector<std::string> &artIds);
    void pollOnlineSearch();

    Process process_;
    uint64_t phone_;
    bool loaded_ = false;
    uint64_t lastPollMs_ = 0;
    uint64_t lastHistoryMs_ = 0;
    uint64_t lastCatalogCheckMs_ = 0;
    std::string userDir_;
    std::unordered_map<std::string, Track> tracks_;
    std::unordered_map<std::string, Album> albums_;
    std::vector<Context> contexts_;
    std::vector<std::string> historyTrackUris_;
    std::vector<HistoryEntry> historyEntries_;
    std::vector<Item> recent_;
    std::vector<Item> results_;
    std::unordered_map<std::string, Item> extraItems_;
    std::string query_;
    std::string onlineQuery_;
    std::string lastOnlineRaw_;
    std::string lastRequests_;
    std::string detailUri_;
    Detail detail_;
    uint64_t searchRequestMs_ = 0;

    std::array<std::string, ol::phoneArtSlots> slotArt_{};
    std::array<uint32_t, ol::phoneArtSlots> slotSeq_{};
    std::array<bool, ol::phoneArtSlots> slotLoaded_{};
    uint32_t librarySeq_ = 0;
    uint32_t detailSeq_ = 0;
    uint32_t publishedGen_ = 0;
};

}  // namespace ol::loader
