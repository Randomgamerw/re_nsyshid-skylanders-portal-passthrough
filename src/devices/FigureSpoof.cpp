#include "FigureSpoof.h"
#include "Skylander.h"
#include "re_nsyshid.h"
#include "utils/logger.h"

#include <atomic>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <wups.h>

namespace FigureSpoof {

namespace {

std::atomic<bool> g_enabled{false};

std::mutex g_mutex;
std::map<std::pair<uint16_t, uint16_t>, std::string> g_map;

bool g_hasLast      = false;
uint16_t g_lastId   = 0;
uint16_t g_lastVar  = 0;

// Persisted as one line per mapping: "id|var|path". '|' and newline don't occur
// in figure file paths, so they're safe field/record separators.
void SaveLocked() {
    std::string out;
    for (const auto &[key, path] : g_map) {
        out += std::to_string(key.first);
        out += '|';
        out += std::to_string(key.second);
        out += '|';
        out += path;
        out += '\n';
    }
    WUPSStorageError err = WUPSStorageAPI_StoreString(nullptr, FIGURE_SPOOF_MAP_CONFIG_ID, out.c_str());
    if (err != WUPS_STORAGE_ERROR_SUCCESS) {
        DEBUG_FUNCTION_LINE_ERR("FigureSpoof: failed to store map: %d", err);
    } else {
        WUPSStorageAPI_SaveStorage(false);
    }
}

} // namespace

void SetEnabled(bool enabled) {
    g_enabled = enabled;
}

bool IsEnabled() {
    return g_enabled.load();
}

void Init() {
    std::lock_guard lk(g_mutex);
    g_map.clear();

    std::vector<char> buf(8192, 0);
    uint32_t outLen      = 0;
    WUPSStorageError err = WUPSStorageAPI_GetString(nullptr, FIGURE_SPOOF_MAP_CONFIG_ID,
                                                    buf.data(), buf.size(), &outLen);
    if (err != WUPS_STORAGE_ERROR_SUCCESS) {
        return; // no mappings stored yet
    }

    std::string all(buf.data());
    size_t pos = 0;
    while (pos < all.size()) {
        size_t nl = all.find('\n', pos);
        if (nl == std::string::npos) {
            nl = all.size();
        }
        std::string line = all.substr(pos, nl - pos);
        pos              = nl + 1;
        if (line.empty()) {
            continue;
        }
        size_t b1 = line.find('|');
        size_t b2 = (b1 == std::string::npos) ? std::string::npos : line.find('|', b1 + 1);
        if (b1 == std::string::npos || b2 == std::string::npos) {
            continue;
        }
        uint16_t id  = (uint16_t) strtoul(line.substr(0, b1).c_str(), nullptr, 10);
        uint16_t var = (uint16_t) strtoul(line.substr(b1 + 1, b2 - b1 - 1).c_str(), nullptr, 10);
        std::string path = line.substr(b2 + 1);
        if (!path.empty()) {
            g_map[{id, var}] = path;
        }
    }
    DEBUG_FUNCTION_LINE_INFO("FigureSpoof: loaded %d mapping(s)", (int) g_map.size());
}

std::string Lookup(uint16_t skyId, uint16_t skyVar) {
    if (!g_enabled.load()) {
        return "";
    }
    std::lock_guard lk(g_mutex);
    auto it = g_map.find({skyId, skyVar});
    return (it == g_map.end()) ? std::string("") : it->second;
}

void RecordScanned(uint16_t skyId, uint16_t skyVar) {
    std::lock_guard lk(g_mutex);
    g_hasLast  = true;
    g_lastId   = skyId;
    g_lastVar  = skyVar;
}

bool GetLastScanned(uint16_t &skyId, uint16_t &skyVar) {
    std::lock_guard lk(g_mutex);
    if (!g_hasLast) {
        return false;
    }
    skyId  = g_lastId;
    skyVar = g_lastVar;
    return true;
}

std::string LastScannedName() {
    uint16_t id, var;
    {
        std::lock_guard lk(g_mutex);
        if (!g_hasLast) {
            return "";
        }
        id  = g_lastId;
        var = g_lastVar;
    }
    return g_skyportal.FindSkylander(id, var);
}

void AddMappingForLastScanned(const std::string &replacementFile) {
    std::lock_guard lk(g_mutex);
    if (!g_hasLast || replacementFile.empty()) {
        return;
    }
    g_map[{g_lastId, g_lastVar}] = replacementFile;
    SaveLocked();
}

void ClearLastScannedMapping() {
    std::lock_guard lk(g_mutex);
    if (!g_hasLast) {
        return;
    }
    g_map.erase({g_lastId, g_lastVar});
    SaveLocked();
}

void ClearAll() {
    std::lock_guard lk(g_mutex);
    g_map.clear();
    SaveLocked();
}

uint32_t Count() {
    std::lock_guard lk(g_mutex);
    return (uint32_t) g_map.size();
}

std::string Summary() {
    std::lock_guard lk(g_mutex);
    std::string name;
    if (g_hasLast) {
        name = g_skyportal.FindSkylander(g_lastId, g_lastVar);
    }
    if (name.empty()) {
        name = "(none scanned yet)";
    }
    return std::string("Last: ") + name + " | maps: " + std::to_string(g_map.size());
}

} // namespace FigureSpoof
