/*
* Code repurposed from re_nfpii
*/

#include <wups.h>

#include <optional>
#include <string>
#include <vector>

#include "../devices/Skylander.h"

typedef void (*SkylanderSelectedCallback)(struct ConfigItemSelectSkylander*, const char* fileName, uint8_t slot);

struct CreateFolder {
    SubFolder subfolder;
    
    struct CreateFolder* next;
    struct CreateFolder* prev;
};

struct ConfigItemSelectSkylander {
    char* configID;
    WUPSConfigItemHandle handle;

    SkylanderSelectedCallback callback;

    uint8_t slot;
    std::string rootPath;
    std::string currentPath;
    std::string selectedSkylander;

    struct CreateFolder* createFolder;
    std::pair<uint16_t, uint16_t> skylanderId; // skylander id and variant

    // When true, selecting a file records a Figure Spoof replacement mapping for
    // the last-scanned figure instead of loading the file into an emulated slot.
    bool spoofMode = false;
};

std::vector<std::string>& ConfigItemSelectSkylander_GetFavorites(void);

void ConfigItemSelectSkylander_Init(std::string rootPath, bool favoritesPerTitle);

bool ConfigItemSelectSkylander_AddToCategory(WUPSConfigCategoryHandle cat, const char* configID, const char* displayName, uint8_t slot, const char* skylanderFolder, const char* currentSkylander, SkylanderSelectedCallback callback);

// Figure Spoof variant: the file browser picks a replacement .sky for the
// last-scanned figure (records a mapping) instead of loading into a slot.
bool ConfigItemSelectSkylander_AddSpoofToCategory(WUPSConfigCategoryHandle cat, const char* configID, const char* displayName, const char* skylanderFolder, SkylanderSelectedCallback callback);
