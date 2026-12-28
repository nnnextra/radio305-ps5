#include "ol_loader/phone_catalog.hpp"

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstddef>
#include <cstring>
#include <map>
#include <set>
#include <string_view>

#include <nlohmann/json.hpp>

#include "ol_loader/files.hpp"
#include "ol_loader/log.hpp"

namespace ol::loader {

namespace {

using json = nlohmann::json;

constexpr const char *kUsersRoot = "/data/soloist/data/cache/Users";
constexpr const char *kCoversDir = "/data/radio305/phone_covers";
constexpr const char *kRequestFile = "/data/radio305/phone_fetch.req";

uint64_t nowMs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

uint32_t loadLE32(const char *p) {
    return static_cast<uint32_t>(static_cast<uint8_t>(p[0])) |
           (static_cast<uint32_t>(static_cast<uint8_t>(p[1])) << 8) |
           (static_cast<uint32_t>(static_cast<uint8_t>(p[2])) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(p[3])) << 24);
}

uint16_t loadLE16(const char *p) {
    return static_cast<uint16_t>(static_cast<uint8_t>(p[0])) |
           (static_cast<uint16_t>(static_cast<uint8_t>(p[1])) << 8);
}

uint64_t loadLE64(const char *p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) {
        v = (v << 8) | static_cast<uint8_t>(p[i]);
    }
    return v;
}

bool readVarint(std::string_view b, size_t &pos, uint64_t &out) {
    out = 0;
    int shift = 0;
    while (pos < b.size() && shift < 64) {
        const uint8_t c = static_cast<uint8_t>(b[pos++]);
        out |= static_cast<uint64_t>(c & 0x7f) << shift;
        if ((c & 0x80) == 0) {
            return true;
        }
        shift += 7;
    }
    return false;
}

bool snappyDecompress(std::string_view in, std::string &out) {
    size_t p = 0;
    uint64_t ulen = 0;
    if (!readVarint(in, p, ulen) || ulen > (16u << 20)) {
        return false;
    }
    out.clear();
    out.reserve(static_cast<size_t>(ulen));
    while (p < in.size()) {
        const uint8_t tag = static_cast<uint8_t>(in[p++]);
        const int type = tag & 3;
        if (type == 0) {
            uint64_t len = tag >> 2;
            if (len < 60) {
                len += 1;
            } else {
                const int extra = static_cast<int>(len) - 59;
                if (p + static_cast<size_t>(extra) > in.size() || extra > 4) {
                    return false;
                }
                len = 0;
                for (int i = 0; i < extra; ++i) {
                    len |= static_cast<uint64_t>(static_cast<uint8_t>(in[p++])) << (8 * i);
                }
                len += 1;
            }
            if (len > in.size() - p || out.size() + len > ulen) {
                return false;
            }
            out.append(in.data() + p, static_cast<size_t>(len));
            p += static_cast<size_t>(len);
        } else {
            uint64_t len = 0;
            uint64_t offset = 0;
            if (type == 1) {
                len = ((tag >> 2) & 7) + 4;
                if (p >= in.size()) {
                    return false;
                }
                offset = (static_cast<uint64_t>(tag & 0xe0) << 3) | static_cast<uint8_t>(in[p++]);
            } else if (type == 2) {
                len = (tag >> 2) + 1;
                if (p + 2 > in.size()) {
                    return false;
                }
                offset = static_cast<uint8_t>(in[p]) | (static_cast<uint64_t>(static_cast<uint8_t>(in[p + 1])) << 8);
                p += 2;
            } else {
                len = (tag >> 2) + 1;
                if (p + 4 > in.size()) {
                    return false;
                }
                offset = static_cast<uint32_t>(loadLE32(in.data() + p));
                p += 4;
            }
            if (offset == 0 || offset > out.size() || out.size() + len > ulen) {
                return false;
            }
            for (uint64_t i = 0; i < len; ++i) {
                out.push_back(out[out.size() - static_cast<size_t>(offset)]);
            }
        }
    }
    return out.size() == ulen;
}

template <typename Fn>
bool parseBlock(const std::string &raw, uint64_t off, uint64_t size, Fn &&fn) {
    if (off > raw.size() || size > raw.size() - off || off + size >= raw.size()) {
        return false;
    }
    std::string block;
    const uint8_t compression = static_cast<uint8_t>(raw[static_cast<size_t>(off + size)]);
    const std::string_view slice(raw.data() + off, static_cast<size_t>(size));
    if (compression == 0) {
        block.assign(slice);
    } else if (compression == 1) {
        if (!snappyDecompress(slice, block)) {
            return false;
        }
    } else {
        return false;
    }
    if (block.size() < 4) {
        return false;
    }
    const uint32_t restarts = loadLE32(block.data() + block.size() - 4);
    if (restarts == 0 || block.size() < 4 + static_cast<size_t>(restarts) * 4) {
        return false;
    }
    const size_t end = block.size() - 4 - static_cast<size_t>(restarts) * 4;
    size_t p = 0;
    std::string key;
    while (p < end) {
        uint64_t shared = 0, nonShared = 0, valueLen = 0;
        if (!readVarint(block, p, shared) || !readVarint(block, p, nonShared) || !readVarint(block, p, valueLen) ||
            shared > key.size() || nonShared > end - p || valueLen > end - p - nonShared) {
            return false;
        }
        key.resize(static_cast<size_t>(shared));
        key.append(block.data() + p, static_cast<size_t>(nonShared));
        p += static_cast<size_t>(nonShared);
        fn(key, std::string_view(block.data() + p, static_cast<size_t>(valueLen)));
        p += static_cast<size_t>(valueLen);
    }
    return true;
}

bool parseHandle(std::string_view b, size_t &pos, uint64_t &off, uint64_t &size) {
    return readVarint(b, pos, off) && readVarint(b, pos, size);
}

struct SavedEntry {
    uint64_t seq = 0;
    std::string value;
};

using EntryMap = std::unordered_map<std::string, SavedEntry>;

void saveEntry(EntryMap &entries, const std::string &key, uint64_t seq, std::string_view value, bool deleted) {
    if (key.find("xmeta") == std::string::npos || key.find("spotify:track:") == std::string::npos) {
        return;
    }
    if (!deleted && value.find("type.googleapis.com/spotify.metadata.Track") == std::string_view::npos) {
        return;
    }
    auto it = entries.find(key);
    if (it == entries.end()) {
        entries.emplace(key, SavedEntry{seq, deleted ? std::string() : std::string(value)});
    } else if (seq > it->second.seq) {
        it->second.seq = seq;
        it->second.value.assign(deleted ? std::string() : std::string(value));
    }
}

void parseSst(const std::string &data, EntryMap &entries) {
    if (data.size() < 48) {
        return;
    }
    const std::string_view footer(data.data() + data.size() - 48, 48);
    size_t fp = 0;
    uint64_t metaOff = 0, metaSize = 0, indexOff = 0, indexSize = 0;
    if (!parseHandle(footer, fp, metaOff, metaSize) || !parseHandle(footer, fp, indexOff, indexSize)) {
        return;
    }
    (void)metaOff;
    (void)metaSize;
    parseBlock(data, indexOff, indexSize, [&](const std::string &, std::string_view handle) {
        size_t hp = 0;
        uint64_t blockOff = 0, blockSize = 0;
        if (!parseHandle(handle, hp, blockOff, blockSize)) {
            return;
        }
        parseBlock(data, blockOff, blockSize, [&](const std::string &key, std::string_view value) {
            if (key.size() < 8) {
                return;
            }
            const uint64_t tag = loadLE64(key.data() + key.size() - 8);
            const bool deleted = (tag & 0xff) == 0;
            const uint64_t seq = tag >> 8;
            saveEntry(entries, key.substr(0, key.size() - 8), seq, value, deleted);
        });
    });
}

void processBatch(std::string_view batch, EntryMap &entries) {
    if (batch.size() < 12) {
        return;
    }
    const uint64_t seq = loadLE64(batch.data());
    const uint32_t count = loadLE32(batch.data() + 8);
    size_t p = 12;
    for (uint32_t i = 0; i < count && p < batch.size(); ++i) {
        const uint8_t tag = static_cast<uint8_t>(batch[p++]);
        uint64_t keyLen = 0;
        if (!readVarint(batch, p, keyLen) || keyLen > batch.size() - p) {
            return;
        }
        const std::string key(batch.substr(p, static_cast<size_t>(keyLen)));
        p += static_cast<size_t>(keyLen);
        if (tag == 1) {
            uint64_t valueLen = 0;
            if (!readVarint(batch, p, valueLen) || valueLen > batch.size() - p) {
                return;
            }
            saveEntry(entries, key, seq + i, batch.substr(p, static_cast<size_t>(valueLen)), false);
            p += static_cast<size_t>(valueLen);
        } else if (tag == 0) {
            saveEntry(entries, key, seq + i, {}, true);
        } else {
            return;
        }
    }
}

void parseLog(const std::string &data, EntryMap &entries) {
    size_t p = 0;
    std::string pending;
    while (p + 7 <= data.size()) {
        const size_t inBlock = p % 32768;
        if (inBlock > 32768 - 7) {
            p += 32768 - inBlock;
            continue;
        }
        const uint32_t crc = loadLE32(data.data() + p);
        const uint16_t len = loadLE16(data.data() + p + 4);
        const uint8_t type = static_cast<uint8_t>(data[p + 6]);
        if (crc == 0 && len == 0 && type == 0) {
            p = ((p / 32768) + 1) * 32768;
            continue;
        }
        if (p + 7 + len > data.size()) {
            break;
        }
        const std::string_view rec(data.data() + p + 7, len);
        p += 7 + len;
        if (type == 1) {
            processBatch(rec, entries);
        } else if (type == 2) {
            pending.assign(rec);
        } else if (type == 3) {
            pending.append(rec);
        } else if (type == 4) {
            pending.append(rec);
            processBatch(pending, entries);
            pending.clear();
        }
    }
}

struct Field {
    int num;
    int wire;
    uint64_t v;
    std::string_view bytes;
};

template <typename Fn>
bool pbFields(std::string_view b, Fn &&fn) {
    size_t p = 0;
    while (p < b.size()) {
        uint64_t key = 0;
        if (!readVarint(b, p, key)) {
            return false;
        }
        Field field{static_cast<int>(key >> 3), static_cast<int>(key & 7), 0, {}};
        if (field.wire == 0) {
            if (!readVarint(b, p, field.v)) {
                return false;
            }
        } else if (field.wire == 2) {
            uint64_t len = 0;
            if (!readVarint(b, p, len) || len > b.size() - p) {
                return false;
            }
            field.bytes = b.substr(p, static_cast<size_t>(len));
            p += static_cast<size_t>(len);
        } else if (field.wire == 5) {
            if (p + 4 > b.size()) {
                return false;
            }
            field.v = static_cast<uint32_t>(loadLE32(b.data() + p));
            p += 4;
        } else if (field.wire == 1) {
            if (p + 8 > b.size()) {
                return false;
            }
            p += 8;
        } else {
            return false;
        }
        if (!fn(field)) {
            return false;
        }
    }
    return true;
}

std::string base62(const std::string &bytes) {
    static constexpr char alphabet[] = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
    std::vector<uint8_t> num(bytes.begin(), bytes.end());
    std::string out;
    for (;;) {
        unsigned rem = 0;
        bool nonzero = false;
        for (uint8_t &byte : num) {
            const unsigned cur = (rem << 8) | byte;
            byte = static_cast<uint8_t>(cur / 62);
            rem = cur % 62;
            if (byte) {
                nonzero = true;
            }
        }
        out.push_back(alphabet[rem]);
        if (!nonzero) {
            break;
        }
    }
    std::reverse(out.begin(), out.end());
    while (out.size() < 22) {
        out.insert(out.begin(), '0');
    }
    return out;
}

std::string toLower(std::string s) {
    for (char &c : s) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return s;
}

std::string trimTo(const std::string &s, size_t maxBytes) {
    if (s.size() <= maxBytes) {
        return s;
    }
    size_t n = maxBytes;
    while (n > 0 && (static_cast<uint8_t>(s[n]) & 0xc0) == 0x80) {
        --n;
    }
    return s.substr(0, n);
}

void copyText(char *out, size_t capacity, const std::string &text) {
    if (capacity == 0) {
        return;
    }
    const size_t n = std::min(text.size(), capacity - 1);
    std::memcpy(out, text.data(), n);
    out[n] = '\0';
}

}  // namespace

PhoneCatalog::PhoneCatalog(Process process, uint64_t phoneAddress) : process_(process), phone_(phoneAddress) {
    DIR *dir = opendir(kUsersRoot);
    if (dir) {
        while (const dirent *entry = readdir(dir)) {
            const std::string name = entry->d_name;
            if (name == "." || name == ".." || name.find("-user") == std::string::npos) {
                continue;
            }
            struct stat st {};
            const std::string candidate = std::string(kUsersRoot) + "/" + name + "/primary.ldb";
            if (stat(candidate.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
                userDir_ = std::string(kUsersRoot) + "/" + name;
                break;
            }
        }
        closedir(dir);
    }
}

void PhoneCatalog::loadCatalog() {
    if (userDir_.empty()) {
        return;
    }
    const std::string dbDir = userDir_ + "/primary.ldb";
    DIR *dir = opendir(dbDir.c_str());
    if (!dir) {
        return;
    }
    std::vector<std::string> files;
    while (const dirent *entry = readdir(dir)) {
        const std::string name = entry->d_name;
        if (name.size() > 4 && (name.compare(name.size() - 4, 4, ".ldb") == 0 ||
                                name.compare(name.size() - 4, 4, ".log") == 0)) {
            files.push_back(name);
        }
    }
    closedir(dir);
    std::sort(files.begin(), files.end());

    EntryMap entries;
    for (const std::string &name : files) {
        const auto data = readFile((dbDir + "/" + name).c_str());
        if (!data || data->size() < 48) {
            continue;
        }
        if (name.compare(name.size() - 4, 4, ".ldb") == 0) {
            parseSst(*data, entries);
        } else {
            parseLog(*data, entries);
        }
    }

    tracks_.clear();
    albums_.clear();
    for (const auto &[key, saved] : entries) {
        if (saved.value.empty()) {
            continue;
        }
        std::string_view inner;
        std::string_view value = saved.value;
        std::string_view payload;
        pbFields(value, [&](const Field &f) {
            if (f.num == 2 && f.wire == 2) {
                inner = f.bytes;
            }
            return true;
        });
        if (inner.empty()) {
            continue;
        }
        pbFields(inner, [&](const Field &f) {
            if (f.num == 2 && f.wire == 2) {
                payload = f.bytes;
            }
            return true;
        });
        if (payload.empty()) {
            continue;
        }
        Track track;
        std::string albumGid;
        std::vector<std::string> artists;
        pbFields(payload, [&](const Field &f) {
            if (f.num == 2 && f.wire == 2) {
                track.title.assign(f.bytes);
            } else if (f.num == 3 && f.wire == 2) {
                pbFields(f.bytes, [&](const Field &af) {
                    if (af.num == 1 && af.wire == 2 && af.bytes.size() == 16) {
                        albumGid = base62(std::string(af.bytes));
                    } else if (af.num == 2 && af.wire == 2) {
                        track.album.assign(af.bytes);
                    } else if (af.num == 17 && af.wire == 2) {
                        pbFields(af.bytes, [&](const Field &ig) {
                            if (ig.num == 1 && ig.wire == 2) {
                                pbFields(ig.bytes, [&](const Field &im) {
                                    if (im.num == 1 && im.wire == 2 && im.bytes.size() == 20) {
                                        static constexpr char hex[] = "0123456789abcdef";
                                        std::string id;
                                        id.reserve(40);
                                        for (char c : im.bytes) {
                                            id.push_back(hex[(static_cast<uint8_t>(c) >> 4) & 15]);
                                            id.push_back(hex[static_cast<uint8_t>(c) & 15]);
                                        }
                                        if (track.artId.empty()) {
                                            track.artId = id;
                                        }
                                    }
                                    return true;
                                });
                            }
                            return true;
                        });
                    }
                    return true;
                });
            } else if (f.num == 4 && f.wire == 2) {
                pbFields(f.bytes, [&](const Field &af) {
                    if (af.num == 2 && af.wire == 2) {
                        const std::string name(af.bytes);
                        if (!name.empty()) {
                            if (track.artist.empty()) {
                                track.artist = name;
                            } else {
                                track.artist += ", " + name;
                            }
                            artists.push_back(name);
                        }
                    }
                    return true;
                });
            } else if (f.num == 5 && f.wire == 0) {
                track.number = static_cast<uint32_t>(f.v);
            } else if (f.num == 6 && f.wire == 0) {
                track.disc = static_cast<uint32_t>(f.v);
            } else if (f.num == 36 && f.wire == 2) {
                track.uri.assign(f.bytes);
            }
            return true;
        });
        if (track.title.empty()) {
            continue;
        }
        if (track.uri.empty()) {
            const size_t idPos = key.find("spotify:track:");
            if (idPos != std::string::npos) {
                const std::string id = key.substr(idPos + 14, 22);
                track.uri = "spotify:track:" + id;
            }
        }
        if (track.uri.empty()) {
            continue;
        }
        if (!albumGid.empty()) {
            track.albumUri = "spotify:album:" + albumGid;
        }
        if (!track.album.empty() && !track.albumUri.empty()) {
            auto it = albums_.find(track.albumUri);
            if (it == albums_.end()) {
                albums_.emplace(track.albumUri, Album{track.albumUri, track.album, track.artist, track.artId});
            } else if (it->second.artId.empty()) {
                it->second.artId = track.artId;
            }
        }
        tracks_[track.uri] = std::move(track);
    }
    loaded_ = true;
    log("phone catalog: ", static_cast<uint32_t>(tracks_.size()), " tracks, ",
        static_cast<uint32_t>(albums_.size()), " albums, ", userDir_);
}

void PhoneCatalog::loadHistory() {
    if (userDir_.empty()) {
        return;
    }
    const auto data = readFile((userDir_ + "/list_player_play_history").c_str());
    struct Entry {
        std::string trackUri, contextUri;
        uint64_t seconds = 0;
        size_t order = 0;
    };
    std::vector<Entry> entries;
    if (data) {
        size_t order = 0;
        pbFields(*data, [&](const Field &f) {
            if (f.num != 1 || f.wire != 2) {
                return true;
            }
            Entry e;
            e.order = order++;
            pbFields(f.bytes, [&](const Field &ef) {
                if (ef.num == 1 && ef.wire == 2) {
                    e.trackUri.assign(ef.bytes);
                } else if (ef.num == 2 && ef.wire == 2) {
                    e.contextUri.assign(ef.bytes);
                } else if (ef.num == 4 && ef.wire == 2) {
                    pbFields(ef.bytes, [&](const Field &tf) {
                        if (tf.num == 1 && tf.wire == 0) {
                            e.seconds = tf.v;
                        }
                        return true;
                    });
                }
                return true;
            });
            if (!e.trackUri.empty()) {
                entries.push_back(std::move(e));
            }
            return true;
        });
    }
    std::stable_sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
        if (a.seconds != b.seconds) {
            return a.seconds > b.seconds;
        }
        return a.order < b.order;
    });
    historyTrackUris_.clear();
    historyEntries_.clear();
    contexts_.clear();
    std::set<std::string> seenCtx;
    for (const Entry &e : entries) {
        historyTrackUris_.push_back(e.trackUri);
        historyEntries_.push_back({e.trackUri, e.contextUri});
        if (e.contextUri.empty() || !seenCtx.insert(e.contextUri).second) {
            continue;
        }
        Context c;
        c.uri = e.contextUri;
        size_t colon = c.uri.rfind(':');
        c.type = c.uri.substr(0, colon == std::string::npos ? 0 : colon);
        c.id = colon == std::string::npos ? std::string() : c.uri.substr(colon + 1);
        auto tr = tracks_.find(e.trackUri);
        if (tr != tracks_.end()) {
            c.artId = tr->second.artId;
        }
        if (c.artId.empty()) {
            for (const Entry &e2 : entries) {
                if (e2.contextUri != c.uri) {
                    continue;
                }
                auto t2 = tracks_.find(e2.trackUri);
                if (t2 != tracks_.end() && !t2->second.artId.empty()) {
                    c.artId = t2->second.artId;
                    break;
                }
            }
        }
        contexts_.push_back(std::move(c));
    }
}

std::string PhoneCatalog::playlistTitle(const std::string &id) const {
    if (id.empty()) {
        return {};
    }
    const auto text = readFile(("/data/radio305/phone_details/playlist_" + id + ".txt").c_str());
    if (text) {
        const size_t end = text->find('\n');
        std::string title = end == std::string::npos ? *text : text->substr(0, end);
        if (!title.empty() && title.back() == '\r') {
            title.pop_back();
        }
        if (!title.empty()) {
            return title;
        }
    }
    const auto legacy = readFile(("/data/radio305/phone_titles/" + id + ".txt").c_str());
    return legacy ? *legacy : std::string();
}

std::string PhoneCatalog::detailCover(const std::string &type, const std::string &id) const {
    if (id.empty()) {
        return {};
    }
    const auto text = readFile(("/data/radio305/phone_details/" + type + "_" + id + "_cover.txt").c_str());
    if (!text) {
        return {};
    }
    std::string key = *text;
    while (!key.empty() && (key.back() == '\n' || key.back() == '\r' || key.back() == ' ')) {
        key.pop_back();
    }
    return key;
}

void PhoneCatalog::buildRecent() {
    std::vector<Item> items;
    std::set<std::string> seen;
    const auto add = [&](Item item) {
        if (item.title.empty() || item.uri.empty() || !seen.insert(item.uri).second) {
            return;
        }
        items.push_back(std::move(item));
    };
    for (const Context &c : contexts_) {
        if (c.type == "spotify:playlist") {
            Item item;
            item.kind = 2;
            item.uri = c.uri;
            item.title = playlistTitle(c.id);
            if (item.title.empty()) {
                item.title = "Playlist";
            }
            item.subtitle = "Playlist";
            item.artId = c.artId;
            const std::string cover = detailCover("playlist", c.id);
            if (!cover.empty()) {
                item.artId = cover;
            }
            add(std::move(item));
        } else if (c.type == "spotify:album") {
            auto al = albums_.find(c.uri);
            if (al != albums_.end()) {
                Item item;
                item.kind = 1;
                item.uri = al->second.uri;
                item.title = al->second.title;
                item.subtitle = al->second.artist.empty() ? "Album" : al->second.artist + " · Album";
                item.artId = al->second.artId;
                const std::string cover = detailCover("album", c.uri.substr(14));
                if (!cover.empty()) {
                    item.artId = cover;
                }
                add(std::move(item));
            }
        }
    }
    for (const std::string &uri : historyTrackUris_) {
        auto tr = tracks_.find(uri);
        if (tr == tracks_.end() || tr->second.albumUri.empty()) {
            continue;
        }
        auto al = albums_.find(tr->second.albumUri);
        if (al == albums_.end()) {
            continue;
        }
        Item item;
        item.kind = 1;
        item.uri = al->second.uri;
        item.title = al->second.title;
        item.subtitle = al->second.artist.empty() ? "Album" : al->second.artist + " · Album";
        item.artId = al->second.artId;
        const std::string cover = detailCover("album", al->second.uri.substr(14));
        if (!cover.empty()) {
            item.artId = cover;
        }
        add(std::move(item));
        if (items.size() >= ol::phoneRecentMax) {
            break;
        }
    }
    if (items.size() > ol::phoneRecentMax) {
        items.resize(ol::phoneRecentMax);
    }
    recent_ = std::move(items);
}

void PhoneCatalog::buildResults() {
    results_.clear();
    const std::string q = toLower(query_);
    if (q.empty()) {
        return;
    }
    struct Scored {
        Item item;
        int score;
        int order;
    };
    std::vector<Scored> scored;
    int order = 0;
    const auto matchScore = [&](const std::string &title, const std::string &subtitle) -> int {
        const std::string t = toLower(title);
        const std::string s = toLower(subtitle);
        int score = 0;
        if (t == q) {
            score = 100;
        } else if (t.rfind(q, 0) == 0) {
            score = 70;
        } else if (t.find(q) != std::string::npos) {
            const bool word = t.find(q) > 0 && t[t.find(q) - 1] == ' ';
            score = word ? 55 : 45;
        }
        if (s.find(q) != std::string::npos) {
            score = std::max(score, 30);
        }
        return score;
    };
    for (const auto &[uri, tr] : tracks_) {
        const std::string subtitle = tr.artist.empty() ? "Song" : tr.artist + " · Song";
        const int score = matchScore(tr.title, tr.artist + " " + tr.album);
        if (score > 0) {
            scored.push_back(Scored{Item{0, tr.title, subtitle, tr.uri, tr.artId}, score + 2, order++});
        }
    }
    for (const auto &[uri, al] : albums_) {
        const std::string subtitle = al.artist.empty() ? "Album" : al.artist + " · Album";
        const int score = matchScore(al.title, al.artist);
        if (score > 0) {
            scored.push_back(Scored{Item{1, al.title, subtitle, al.uri, al.artId}, score + 1, order++});
        }
    }
    for (const Context &c : contexts_) {
        if (c.type != "spotify:playlist") {
            continue;
        }
        std::string title = playlistTitle(c.id);
        if (title.empty()) {
            title = "Playlist";
        }
        const int score = matchScore(title, "Playlist");
        if (score > 0) {
            scored.push_back(Scored{Item{2, title, "Playlist", c.uri, c.artId}, score, order++});
        }
    }
    std::sort(scored.begin(), scored.end(), [](const Scored &a, const Scored &b) {
        if (a.score != b.score) {
            return a.score > b.score;
        }
        return a.order < b.order;
    });
    for (const Scored &s : scored) {
        if (results_.size() >= static_cast<size_t>(ol::phoneResultMax)) {
            break;
        }
        results_.push_back(s.item);
    }
}

void PhoneCatalog::updateRequests(const std::vector<std::string> &artIds) {
    std::string text;
    std::set<std::string> seen;
    for (const std::string &id : artIds) {
        if (!id.empty() && seen.insert("C" + id).second) {
            text += "C " + id + "\n";
        }
    }
    const auto addDetail = [&](const std::string &uri) {
        if (uri.rfind("spotify:playlist:", 0) == 0) {
            const std::string id = uri.substr(17);
            if (id.empty() || !seen.insert("P" + id).second) {
                return;
            }
            if (!readFile(("/data/radio305/phone_details/playlist_" + id + ".txt").c_str()) ||
                !readFile(("/data/radio305/phone_details/playlist_" + id + "_cover.txt").c_str())) {
                text += "P " + id + "\n";
            }
        } else if (uri.rfind("spotify:album:", 0) == 0) {
            const std::string id = uri.substr(14);
            if (id.empty() || !seen.insert("A" + id).second) {
                return;
            }
            if (!readFile(("/data/radio305/phone_details/album_" + id + ".txt").c_str()) ||
                !readFile(("/data/radio305/phone_details/album_" + id + "_cover.txt").c_str())) {
                text += "A " + id + "\n";
            }
        }
    };
    for (const Context &c : contexts_) {
        addDetail(c.uri);
    }
    for (const Item &it : recent_) {
        if (it.kind != 0) {
            addDetail(it.uri);
        }
    }
    if (!detailUri_.empty()) {
        addDetail(detailUri_);
    }
    if (text != lastRequests_) {
        lastRequests_ = text;
        static_cast<void>(replaceFile(kRequestFile, text));
    }
}

void PhoneCatalog::buildDetail() {
    detail_ = {};
    if (detailUri_.empty()) {
        return;
    }
    bool albumType = false;
    std::string id;
    if (detailUri_.rfind("spotify:album:", 0) == 0) {
        albumType = true;
        id = detailUri_.substr(14);
    } else if (detailUri_.rfind("spotify:playlist:", 0) == 0) {
        id = detailUri_.substr(17);
    } else {
        return;
    }
    if (id.empty()) {
        return;
    }
    std::string fileTitle;
    std::vector<Item> fileTracks;
    const auto raw = readFile(((albumType ? "/data/radio305/phone_details/album_" : "/data/radio305/phone_details/playlist_") + id + ".txt").c_str());
    if (raw) {
        bool first = true;
        size_t p = 0;
        while (p < raw->size() && fileTracks.size() < static_cast<size_t>(ol::PhoneDetail::trackMax)) {
            size_t e = raw->find('\n', p);
            if (e == std::string::npos) {
                e = raw->size();
            }
            std::string line = raw->substr(p, e - p);
            p = e + 1;
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.empty()) {
                continue;
            }
            if (first) {
                fileTitle = line;
                first = false;
                continue;
            }
            const size_t t1 = line.find('\t');
            const size_t t2 = t1 == std::string::npos ? std::string::npos : line.find('\t', t1 + 1);
            if (t1 == std::string::npos) {
                continue;
            }
            Item track;
            track.kind = 0;
            track.uri = line.substr(0, t1);
            track.title = line.substr(t1 + 1, t2 == std::string::npos ? std::string::npos : t2 - t1 - 1);
            track.subtitle = t2 == std::string::npos ? std::string() : line.substr(t2 + 1);
            if (!track.uri.empty() && !track.title.empty()) {
                fileTracks.push_back(std::move(track));
            }
        }
    }
    detail_.uri = detailUri_;
    if (albumType) {
        auto al = albums_.find(detailUri_);
        if (al != albums_.end()) {
            detail_.title = al->second.title;
            detail_.subtitle = al->second.artist.empty() ? "Album" : al->second.artist + " · Album";
            detail_.artId = al->second.artId;
        } else {
            auto ex = extraItems_.find(detailUri_);
            if (ex != extraItems_.end()) {
                detail_.title = ex->second.title;
                detail_.subtitle = ex->second.subtitle;
                detail_.artId = ex->second.artId;
            }
        }
        if (detail_.title.empty()) {
            detail_.title = fileTitle.empty() ? "Album" : fileTitle;
        }
        if (detail_.subtitle.empty()) {
            detail_.subtitle = "Album";
        }
        {
            const std::string cover = detailCover("album", id);
            if (!cover.empty()) {
                detail_.artId = cover;
            }
        }
        detail_.tracks = std::move(fileTracks);
        if (detail_.tracks.empty()) {
            std::vector<const Track *> list;
            for (const auto &[uri, tr] : tracks_) {
                if (tr.albumUri == detailUri_) {
                    list.push_back(&tr);
                }
            }
            std::sort(list.begin(), list.end(), [](const Track *a, const Track *b) {
                if (a->disc != b->disc) {
                    return a->disc < b->disc;
                }
                if (a->number != b->number) {
                    return a->number < b->number;
                }
                return a->title < b->title;
            });
            for (const Track *tr : list) {
                if (detail_.tracks.size() >= static_cast<size_t>(ol::PhoneDetail::trackMax)) {
                    break;
                }
                Item track;
                track.kind = 0;
                track.uri = tr->uri;
                track.title = tr->title;
                track.subtitle = tr->artist;
                detail_.tracks.push_back(std::move(track));
            }
        }
    } else {
        auto ex = extraItems_.find(detailUri_);
        if (ex != extraItems_.end()) {
            detail_.title = ex->second.title;
            detail_.artId = ex->second.artId;
        }
        if (!fileTitle.empty()) {
            detail_.title = fileTitle;
        }
        if (detail_.title.empty()) {
            detail_.title = playlistTitle(id);
        }
        if (detail_.title.empty()) {
            detail_.title = "Playlist";
        }
        detail_.subtitle = "Playlist";
        {
            const std::string cover = detailCover("playlist", id);
            if (!cover.empty()) {
                detail_.artId = cover;
            }
        }
        for (const Context &c : contexts_) {
            if (c.uri == detailUri_ && !c.artId.empty()) {
                detail_.artId = c.artId;
                break;
            }
        }
        if (detail_.artId.empty()) {
            for (const HistoryEntry &h : historyEntries_) {
                if (h.contextUri != detailUri_) {
                    continue;
                }
                auto tr = tracks_.find(h.trackUri);
                if (tr != tracks_.end() && !tr->second.artId.empty()) {
                    detail_.artId = tr->second.artId;
                    break;
                }
            }
        }
        detail_.tracks = std::move(fileTracks);
        if (detail_.tracks.empty()) {
            std::set<std::string> added;
            for (const HistoryEntry &h : historyEntries_) {
                if (h.contextUri != detailUri_ || !added.insert(h.trackUri).second) {
                    continue;
                }
                auto tr = tracks_.find(h.trackUri);
                if (tr == tracks_.end()) {
                    continue;
                }
                Item track;
                track.kind = 0;
                track.uri = tr->second.uri;
                track.title = tr->second.title;
                track.subtitle = tr->second.artist;
                detail_.tracks.push_back(std::move(track));
                if (detail_.tracks.size() >= static_cast<size_t>(ol::PhoneDetail::trackMax)) {
                    break;
                }
            }
        }
    }
}

void PhoneCatalog::pollOnlineSearch() {
    if (query_.empty()) {
        return;
    }
    const auto raw = readFile("/data/radio305/phone_search.json");
    if (!raw || *raw == lastOnlineRaw_) {
        return;
    }
    lastOnlineRaw_ = *raw;
    const json doc = json::parse(*raw, nullptr, false);
    if (doc.is_discarded() || !doc.is_object() || doc.value("query", std::string()) != query_ ||
        !doc.contains("results") || !doc["results"].is_array()) {
        return;
    }
    std::vector<Item> online;
    for (const auto &r : doc["results"]) {
        if (!r.is_object() || online.size() >= static_cast<size_t>(ol::phoneResultMax)) {
            continue;
        }
        Item item;
        item.kind = r.value("kind", 0u);
        item.title = r.value("title", std::string());
        item.subtitle = r.value("subtitle", std::string());
        item.uri = r.value("uri", std::string());
        item.artId = r.value("art", std::string());
        if (item.title.empty() || item.uri.empty()) {
            continue;
        }
        if (item.kind != 0) {
            extraItems_[item.uri] = item;
        }
        online.push_back(std::move(item));
    }
    results_ = std::move(online);
    onlineQuery_ = query_;
    log("phone catalog: online search \"", query_, "\": ", static_cast<uint32_t>(results_.size()), " results");
}

void PhoneCatalog::syncArtAndPublish() {
    std::vector<std::string> artIds;
    std::set<std::string> seen;
    for (const Item &it : recent_) {
        if (!it.artId.empty() && seen.insert(it.artId).second) {
            artIds.push_back(it.artId);
        }
    }
    for (const Item &it : results_) {
        if (!it.artId.empty() && seen.insert(it.artId).second) {
            artIds.push_back(it.artId);
        }
    }
    if (!detail_.artId.empty() && seen.insert(detail_.artId).second) {
        artIds.push_back(detail_.artId);
    }
    if (artIds.size() > static_cast<size_t>(ol::phoneArtSlots)) {
        artIds.resize(static_cast<size_t>(ol::phoneArtSlots));
    }
    updateRequests(artIds);

    const size_t artBase = offsetof(ol::PhoneBox, art);
    bool changed = false;
    for (size_t i = 0; i < static_cast<size_t>(ol::phoneArtSlots); ++i) {
        const std::string id = i < artIds.size() ? artIds[i] : std::string();
        if (slotArt_[i] != id) {
            slotArt_[i] = id;
            slotLoaded_[i] = false;
            const uint32_t zero = 0;
            static_cast<void>(process_.write(phone_ + artBase + i * sizeof(ol::PhoneArtSlot) +
                                                 offsetof(ol::PhoneArtSlot, seq),
                                             Bytes{reinterpret_cast<const uint8_t *>(&zero), sizeof zero}));
        }
        if (i < artIds.size() && !slotLoaded_[i]) {
            const auto file = readFile((std::string(kCoversDir) + "/" + id + ".rgba").c_str());
            constexpr size_t expected = size_t{ol::phoneArtSize} * ol::phoneArtSize * 4;
            if (file && file->size() == expected) {
                const uint32_t odd = slotSeq_[i] + 1;
                const uint32_t even = slotSeq_[i] + 2;
                const uint64_t slotBase = phone_ + artBase + i * sizeof(ol::PhoneArtSlot);
                static_cast<void>(process_.write(slotBase + offsetof(ol::PhoneArtSlot, seq),
                                                 Bytes{reinterpret_cast<const uint8_t *>(&odd), sizeof odd}));
                static_cast<void>(process_.write(slotBase + offsetof(ol::PhoneArtSlot, pixels),
                                                 Bytes{reinterpret_cast<const uint8_t *>(file->data()), expected}));
                static_cast<void>(process_.write(slotBase + offsetof(ol::PhoneArtSlot, seq),
                                                 Bytes{reinterpret_cast<const uint8_t *>(&even), sizeof even}));
                slotSeq_[i] = even;
                slotLoaded_[i] = true;
                changed = true;
            }
        }
    }
    if (changed) {
        ++publishedGen_;
    }
    publish(recent_, results_);
    publishDetail();
}

void PhoneCatalog::publishDetail() {
    ol::PhoneDetail out{};
    std::unordered_map<std::string, uint32_t> slotFor;
    for (size_t i = 0; i < static_cast<size_t>(ol::phoneArtSlots); ++i) {
        if (slotLoaded_[i] && !slotArt_[i].empty()) {
            slotFor.emplace(slotArt_[i], static_cast<uint32_t>(i));
        }
    }
    const auto it = slotFor.find(detail_.artId);
    out.artSlot = it == slotFor.end() ? 0xffffffffu : it->second;
    out.trackCount = static_cast<uint32_t>(std::min<size_t>(detail_.tracks.size(), ol::PhoneDetail::trackMax));
    copyText(out.title, sizeof out.title, trimTo(detail_.title, 54));
    copyText(out.subtitle, sizeof out.subtitle, trimTo(detail_.subtitle, 54));
    copyText(out.uri, sizeof out.uri, trimTo(detail_.uri, 60));
    for (uint32_t i = 0; i < out.trackCount; ++i) {
        const Item &in = detail_.tracks[i];
        out.tracks[i].kind = 0;
        out.tracks[i].artSlot = 0xffffffffu;
        copyText(out.tracks[i].title, sizeof out.tracks[i].title, trimTo(in.title, 54));
        copyText(out.tracks[i].subtitle, sizeof out.tracks[i].subtitle, trimTo(in.subtitle, 54));
        copyText(out.tracks[i].uri, sizeof out.tracks[i].uri, trimTo(in.uri, 60));
    }
    const uint32_t odd = detailSeq_ + 1;
    const uint32_t even = detailSeq_ + 2;
    out.seq = odd;
    const uint64_t base = phone_ + offsetof(ol::PhoneBox, detail);
    static_cast<void>(process_.write(base, Bytes{reinterpret_cast<const uint8_t *>(&out), sizeof out}));
    static_cast<void>(process_.write(base + offsetof(ol::PhoneDetail, seq),
                                     Bytes{reinterpret_cast<const uint8_t *>(&even), sizeof even}));
    detailSeq_ = even;
}

void PhoneCatalog::publish(const std::vector<Item> &recent, const std::vector<Item> &results) {
    ol::PhoneLibrary lib{};
    std::unordered_map<std::string, uint32_t> slotFor;
    for (size_t i = 0; i < static_cast<size_t>(ol::phoneArtSlots); ++i) {
        if (slotLoaded_[i] && !slotArt_[i].empty()) {
            slotFor.emplace(slotArt_[i], static_cast<uint32_t>(i));
        }
    }
    const auto fillItem = [&](ol::PhoneItem &out, const Item &in) {
        out.kind = in.kind;
        const auto it = slotFor.find(in.artId);
        out.artSlot = it == slotFor.end() ? 0xffffffffu : it->second;
        copyText(out.title, sizeof out.title, trimTo(in.title, 54));
        copyText(out.subtitle, sizeof out.subtitle, trimTo(in.subtitle, 54));
        copyText(out.uri, sizeof out.uri, trimTo(in.uri, 60));
    };
    lib.recentCount = static_cast<uint32_t>(std::min<size_t>(recent.size(), ol::phoneRecentMax));
    for (uint32_t i = 0; i < lib.recentCount; ++i) {
        fillItem(lib.recent[i], recent[i]);
    }
    lib.resultCount = static_cast<uint32_t>(std::min<size_t>(results.size(), ol::phoneResultMax));
    for (uint32_t i = 0; i < lib.resultCount; ++i) {
        fillItem(lib.results[i], results[i]);
    }
    copyText(lib.query, sizeof lib.query, trimTo(query_, 58));
    lib.searching = (!query_.empty() && onlineQuery_ != query_ && searchRequestMs_ != 0 &&
                     nowMs() - searchRequestMs_ < 6000)
                        ? 1
                        : 0;
    const uint32_t odd = librarySeq_ + 1;
    const uint32_t even = librarySeq_ + 2;
    lib.seq = odd;
    const uint64_t base = phone_ + offsetof(ol::PhoneBox, library);
    static_cast<void>(process_.write(base, Bytes{reinterpret_cast<const uint8_t *>(&lib), sizeof lib}));
    static_cast<void>(process_.write(base + offsetof(ol::PhoneLibrary, seq),
                                     Bytes{reinterpret_cast<const uint8_t *>(&even), sizeof even}));
    librarySeq_ = even;
}

void PhoneCatalog::requestSearch(const char *query) {
    query_ = query ? query : "";
    if (!loaded_) {
        loadCatalog();
        loadHistory();
    }
    buildRecent();
    buildResults();
    onlineQuery_.clear();
    lastOnlineRaw_.clear();
    searchRequestMs_ = nowMs();
    static_cast<void>(replaceFile("/data/radio305/phone_search_query.txt", query_));
    syncArtAndPublish();
}

void PhoneCatalog::requestDetail(const char *uri) {
    detailUri_ = uri ? uri : "";
    if (!loaded_) {
        loadCatalog();
        loadHistory();
    }
    buildDetail();
    syncArtAndPublish();
}

void PhoneCatalog::poll() {
    const uint64_t now = nowMs();
    if (now - lastPollMs_ < 250) {
        return;
    }
    lastPollMs_ = now;
    if (!loaded_ && now >= lastCatalogCheckMs_) {
        lastCatalogCheckMs_ = now + 2000;
        loadCatalog();
    }
    if (!loaded_) {
        return;
    }
    if (now - lastHistoryMs_ >= 750) {
        lastHistoryMs_ = now;
        loadHistory();
        buildRecent();
        if (onlineQuery_ != query_) {
            buildResults();
        }
    }
    pollOnlineSearch();
    if (!detailUri_.empty()) {
        buildDetail();
    }
    syncArtAndPublish();
}

}  // namespace ol::loader
