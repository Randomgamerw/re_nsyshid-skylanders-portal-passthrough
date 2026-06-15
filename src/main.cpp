#include "utils/logger.h"
#include "utils/FSUtils.hpp"
#include <coreinit/filesystem.h>
#include <wups.h>
#include <wups/button_combo/api.h>
#include <wups/config/WUPSConfigCategory.h>
#include <wups/config/WUPSConfigItemBoolean.h>
#include <wups/config/WUPSConfigItemButtonCombo.h>
#include <wups/config/WUPSConfigItemIntegerRange.h>
#include <wups/config/WUPSConfigItemMultipleValues.h>
#include <wups/config/WUPSConfigItemStub.h>
#include <wups/config_api.h>

#include "config/ConfigItemDimensionsPad.hpp"
#include "config/ConfigItemSelectInfinity.hpp"
#include "config/ConfigItemSelectSkylander.hpp"
#include "devices/AudioPlayer.h"
#include "devices/FigureSpoof.h"
#include "devices/PhysicalPortal.h"
#include "re_nsyshid.h"

#include <forward_list>

#include <malloc.h>

#define STR_VALUE(arg)          #arg
#define VERSION_STRING(x, y, z) "v" STR_VALUE(x) "." STR_VALUE(y) "." STR_VALUE(z)

/**
    Mandatory plugin information.
    If not set correctly, the loader will refuse to use the plugin.
**/
#if defined(AUDIO_CAPTURE_MODE)
WUPS_PLUGIN_NAME("re_nsyshid (Audio Capture)");
WUPS_PLUGIN_DESCRIPTION("Passthrough + capture of portal audio data the game sends (research build)");
#elif defined(SPOOF_BUILD)
WUPS_PLUGIN_NAME("re_nsyshid (Figure Spoof)");
WUPS_PLUGIN_DESCRIPTION("Emulate HID Devices + passthrough + figure replacer (scan one figure, load another)");
#else
WUPS_PLUGIN_NAME("re_nsyshid (Portal Passthrough)");
WUPS_PLUGIN_DESCRIPTION("Emulate HID Devices + live passthrough from a physical Skylanders portal");
#endif
WUPS_PLUGIN_VERSION(VERSION_STRING(VERSION_MAJOR, VERSION_MINOR, VERSION_PATCH));
WUPS_PLUGIN_AUTHOR("deReeperJosh (passthrough fork)");
WUPS_PLUGIN_LICENSE("GPLv2");

#define LOG_FS_OPEN_CONFIG_ID             "logFSOpen"
#define BUTTON_COMBO_PRESS_DOWN_CONFIG_ID "pressDownItem"
#define BUTTON_COMBO_HOLD_CONFIG_ID       "holdItem"
#define OTHER_EXAMPLE_BOOL_CONFIG_ID      "otherBoolItem"
#define OTHER_EXAMPLE2_BOOL_CONFIG_ID     "other2BoolItem"
#define INTEGER_RANGE_EXAMPLE_CONFIG_ID   "intRangeExample"

#define TAG_EMULATION_PATH                std::string("/vol/external01/wiiu/re_nsyshid/")

/**
    All of this defines can be used in ANY file.
    It's possible to split it up into multiple files.

**/

WUPS_USE_WUT_DEVOPTAB();        // Use the wut devoptabs
WUPS_USE_STORAGE("re_nsyshid"); // Unique id for the storage api

#define EMULATION_STATUS_DEFAULT_VALUE DISABLED
#define EMULATED_DEVICE_DEFAULT_VALUE  NONE

EmulationStatus sEmulationStatus = EMULATION_STATUS_DEFAULT_VALUE;
DeviceToEmulate sEmulatedDevice  = EMULATED_DEVICE_DEFAULT_VALUE;
bool sPortalPassthrough          = true;
bool sPortalWriteback            = false;
bool sPortalNotifications         = false;
bool sPortalAudio                = false;
bool sFigureReplacer             = false;


void multipleValueItemChanged(ConfigItemMultipleValues *item, uint32_t newValue) {
    DEBUG_FUNCTION_LINE_INFO("New value in emulationStatus: %d", newValue);
    // If the value has changed, we store it in the storage.
    if (std::string_view(EMULATION_STATUS_CONFIG_ID) == item->identifier) {
        sEmulationStatus = (EmulationStatus) newValue;
        // If the value has changed, we store it in the storage.
        WUPSStorageAPI::Store(item->identifier, sEmulationStatus);
    } else if (std::string_view(EMULATED_DEVICE_CONFIG_ID) == item->identifier) {
        sEmulatedDevice = (DeviceToEmulate) newValue;
        // If the value has changed, we store it in the storage.
        WUPSStorageAPI::Store(item->identifier, sEmulatedDevice);
    }
}

static void boolItemChanged(ConfigItemBoolean *item, bool newValue) {
    if (std::string_view(PORTAL_PASSTHROUGH_CONFIG_ID) == item->identifier) {
        DEBUG_FUNCTION_LINE_INFO("New value in portalPassthrough: %d", newValue);
        sPortalPassthrough = newValue;
        WUPSStorageAPI::Store(item->identifier, sPortalPassthrough);
    } else if (std::string_view(PORTAL_WRITEBACK_CONFIG_ID) == item->identifier) {
        DEBUG_FUNCTION_LINE_INFO("New value in portalWriteback: %d", newValue);
        sPortalWriteback = newValue;
        WUPSStorageAPI::Store(item->identifier, sPortalWriteback);
        PhysicalPortal::SetWritebackEnabled(newValue);
    } else if (std::string_view(PORTAL_NOTIFICATIONS_CONFIG_ID) == item->identifier) {
        DEBUG_FUNCTION_LINE_INFO("New value in portalNotifications: %d", newValue);
        sPortalNotifications = newValue;
        WUPSStorageAPI::Store(item->identifier, sPortalNotifications);
        PhysicalPortal::SetNotificationsEnabled(newValue);
#ifndef SPOOF_BUILD
    } else if (std::string_view(PORTAL_AUDIO_CONFIG_ID) == item->identifier) {
        DEBUG_FUNCTION_LINE_INFO("New value in portalAudio: %d", newValue);
        sPortalAudio = newValue;
        WUPSStorageAPI::Store(item->identifier, sPortalAudio);
        AudioPlayer::SetEnabled(newValue);
#endif
#ifdef SPOOF_BUILD
    } else if (std::string_view(FIGURE_REPLACER_ENABLED_CONFIG_ID) == item->identifier) {
        DEBUG_FUNCTION_LINE_INFO("New value in figureReplacerEnabled: %d", newValue);
        sFigureReplacer = newValue;
        WUPSStorageAPI::Store(item->identifier, sFigureReplacer);
        FigureSpoof::SetEnabled(newValue);
    } else if (std::string_view(FIGURE_SPOOF_CLEAR_CONFIG_ID) == item->identifier) {
        if (newValue) {
            FigureSpoof::ClearAll();
        }
#endif
    }
}

static void skylanderSelectedCallback(ConfigItemSelectSkylander *skylanders, const char *filePath, uint8_t slot) {
    DEBUG_FUNCTION_LINE_INFO("New skylander selected: %d for %s", slot, filePath);
    WUPSStorageAPI_StoreString(nullptr, ("currentSkylanderPath" + std::to_string(slot)).c_str(), filePath);
}

#ifdef SPOOF_BUILD
static void spoofReplacementSelectedCallback(ConfigItemSelectSkylander *skylanders, const char *filePath, uint8_t slot) {
    DEBUG_FUNCTION_LINE_INFO("Spoof replacement selected: %s", filePath);
    // The mapping (last-scanned figure -> filePath) is recorded by the config
    // item itself in spoof mode; nothing else to do here.
}
#endif

static void infinityToySelectedCallback(ConfigItemSelectInfinity *infinity, const char *filePath, uint8_t slot) {
    DEBUG_FUNCTION_LINE_INFO("New infinity toy selected: %d for %s", slot, filePath);
    WUPSStorageAPI_StoreString(nullptr, ("currentInfinityPath" + std::to_string(slot)).c_str(), filePath);
}

static void dimensionsFigureSelectedCallback(ConfigItemDimensionsPad *dimensions, const char *filePath, uint8_t index) {
    DEBUG_FUNCTION_LINE_INFO("New dimensions toy selected: %d for %s", index, filePath);
    WUPSStorageAPI_StoreString(nullptr, ("currentDimensions" + std::to_string(index)).c_str(), filePath);
}

WUPSConfigAPICallbackStatus ConfigMenuOpenedCallback(WUPSConfigCategoryHandle rootHandle) {
    // To use the C++ API, we create new WUPSConfigCategory from the root handle!
    WUPSConfigCategory root = WUPSConfigCategory(rootHandle);

    // The functions of the Config API come in two variants: One that throws an exception, and another one which doesn't
    // To use the Config API without exception see the example below this try/catch block.
    try {
        // To select value from an enum WUPSConfigItemMultipleValues fits the best.
        constexpr WUPSConfigItemMultipleValues::ValuePair emulationStatusValues[] = {
                {DISABLED, "Disable Emulated Devices"},
                {ENABLED, "Enable Emulated Devices"},
        };

        EmulationStatus status;
        DeviceToEmulate deviceToEmulate;

        WUPSStorageError storageRes;
        if ((storageRes = WUPSStorageAPI::GetOrStoreDefault(EMULATION_STATUS_CONFIG_ID, status,
                                                            DISABLED)) != WUPS_STORAGE_ERROR_SUCCESS) {
            DEBUG_FUNCTION_LINE_ERR("GetOrStoreDefault failed: %s (%d)",
                                    WUPSStorageAPI_GetStatusStr(storageRes), storageRes);
        }
        if ((storageRes = WUPSStorageAPI::GetOrStoreDefault(EMULATED_DEVICE_CONFIG_ID, deviceToEmulate,
                                                            NONE)) != WUPS_STORAGE_ERROR_SUCCESS) {
            DEBUG_FUNCTION_LINE_ERR("GetOrStoreDefault failed: %s (%d)",
                                    WUPSStorageAPI_GetStatusStr(storageRes), storageRes);
        }
        if ((storageRes = WUPSStorageAPI::SaveStorage()) != WUPS_STORAGE_ERROR_SUCCESS) {
            DEBUG_FUNCTION_LINE_ERR("SaveStorage failed: %s (%d)",
                                    WUPSStorageAPI_GetStatusStr(storageRes), storageRes);
        }

        // It comes in two variants.
        // - "WUPSConfigItemMultipleValues::CreateFromValue" will take a default and current **value**
        // - "WUPSConfigItemMultipleValues::CreateFromIndex" will take a default and current **index**
        root.add(WUPSConfigItemMultipleValues::CreateFromValue(EMULATION_STATUS_CONFIG_ID, "Emulation Status",
                                                               DISABLED, status,
                                                               emulationStatusValues,
                                                               multipleValueItemChanged));

        constexpr WUPSConfigItemMultipleValues::ValuePair deviceToEmulateValues[] = {
                {NONE, "No Device Connected"},
                {SKYLANDER, "Emulate Skylander Portal"},
                {INFINITY, "Emulate Infinity Base"},
                {DIMENSIONS, "Emulate Dimensions Toypad"},
        };

        root.add(WUPSConfigItemMultipleValues::CreateFromValue(EMULATED_DEVICE_CONFIG_ID, "Device to Emulate",
                                                               NONE, deviceToEmulate,
                                                               deviceToEmulateValues,
                                                               multipleValueItemChanged));

        bool passthrough = true;
        if ((storageRes = WUPSStorageAPI::GetOrStoreDefault(PORTAL_PASSTHROUGH_CONFIG_ID, passthrough,
                                                            true)) != WUPS_STORAGE_ERROR_SUCCESS) {
            DEBUG_FUNCTION_LINE_ERR("GetOrStoreDefault failed: %s (%d)",
                                    WUPSStorageAPI_GetStatusStr(storageRes), storageRes);
        }
        sPortalPassthrough = passthrough;
        root.add(WUPSConfigItemBoolean::Create(PORTAL_PASSTHROUGH_CONFIG_ID,
                                               "Physical Portal Passthrough (Skylanders)",
                                               true, passthrough,
                                               boolItemChanged));

        bool writeback = false;
        if ((storageRes = WUPSStorageAPI::GetOrStoreDefault(PORTAL_WRITEBACK_CONFIG_ID, writeback,
                                                            false)) != WUPS_STORAGE_ERROR_SUCCESS) {
            DEBUG_FUNCTION_LINE_ERR("GetOrStoreDefault failed: %s (%d)",
                                    WUPSStorageAPI_GetStatusStr(storageRes), storageRes);
        }
        sPortalWriteback = writeback;
        root.add(WUPSConfigItemBoolean::Create(PORTAL_WRITEBACK_CONFIG_ID,
                                               "  └ Write Saves Back to Physical Figures",
                                               false, writeback,
                                               boolItemChanged));

        bool notifications = false;
        if ((storageRes = WUPSStorageAPI::GetOrStoreDefault(PORTAL_NOTIFICATIONS_CONFIG_ID, notifications,
                                                            false)) != WUPS_STORAGE_ERROR_SUCCESS) {
            DEBUG_FUNCTION_LINE_ERR("GetOrStoreDefault failed: %s (%d)",
                                    WUPSStorageAPI_GetStatusStr(storageRes), storageRes);
        }
        sPortalNotifications = notifications;
        PhysicalPortal::SetNotificationsEnabled(notifications);
        root.add(WUPSConfigItemBoolean::Create(PORTAL_NOTIFICATIONS_CONFIG_ID,
                                               "Show Debug Notifications (on-screen pop-ups)",
                                               false, notifications,
                                               boolItemChanged));

#ifndef SPOOF_BUILD
        bool audio = false;
        if ((storageRes = WUPSStorageAPI::GetOrStoreDefault(PORTAL_AUDIO_CONFIG_ID, audio,
                                                            false)) != WUPS_STORAGE_ERROR_SUCCESS) {
            DEBUG_FUNCTION_LINE_ERR("GetOrStoreDefault failed: %s (%d)",
                                    WUPSStorageAPI_GetStatusStr(storageRes), storageRes);
        }
        sPortalAudio = audio;
        AudioPlayer::SetEnabled(audio);
        root.add(WUPSConfigItemBoolean::Create(PORTAL_AUDIO_CONFIG_ID,
                                               "Play Portal Audio on GamePad",
                                               false, audio,
                                               boolItemChanged));
#endif

#ifdef SPOOF_BUILD
        // Figure Spoof / replacer (Skylanders): scan a figure in-game, then map it
        // to a replacement .sky here. Disabled => passthrough behaves normally.
        bool replacer = false;
        if ((storageRes = WUPSStorageAPI::GetOrStoreDefault(FIGURE_REPLACER_ENABLED_CONFIG_ID, replacer,
                                                            false)) != WUPS_STORAGE_ERROR_SUCCESS) {
            DEBUG_FUNCTION_LINE_ERR("GetOrStoreDefault failed: %s (%d)",
                                    WUPSStorageAPI_GetStatusStr(storageRes), storageRes);
        }
        sFigureReplacer = replacer;
        FigureSpoof::SetEnabled(replacer);

        auto spoofCategory = WUPSConfigCategory::Create("Figure Spoof (Skylanders)");
        spoofCategory.add(WUPSConfigItemBoolean::Create(FIGURE_REPLACER_ENABLED_CONFIG_ID,
                                                        "Enable Figure Replacer",
                                                        false, replacer,
                                                        boolItemChanged));
        spoofCategory.add(WUPSConfigItemStub::Create("Scan a figure in-game, then set its replacement below"));
        // (Live status -- last-scanned figure + mapping count -- is shown as the
        // value of the replacement picker below.)
        //  select a replacement file for the last-scanned figure;  clears it.
        ConfigItemSelectSkylander_AddSpoofToCategory(spoofCategory.getHandle(), "spoof_replacement",
                                                     "Replacement for last-scanned figure",
                                                     TAG_EMULATION_PATH.c_str(), spoofReplacementSelectedCallback);
        spoofCategory.add(WUPSConfigItemBoolean::Create(FIGURE_SPOOF_CLEAR_CONFIG_ID,
                                                        "Clear ALL mappings (toggle on)",
                                                        false, false,
                                                        boolItemChanged));
        root.add(std::move(spoofCategory));
#endif

        auto skylanderCategory = WUPSConfigCategory::Create("Skylander Manager");
        skylanderCategory.add(WUPSConfigItemStub::Create("Press \ue002 to Remove Skylander From Slot"));
        skylanderCategory.add(WUPSConfigItemStub::Create("Press \ue003 to Create Skylander In Slot"));
        for (int i = 0; i < 16; i++) {
            char *currentPath    = new char[1024];
            WUPSStorageError err = WUPSStorageAPI_GetString(nullptr, ("currentSkylanderPath" + std::to_string(i)).c_str(), currentPath, 1024, nullptr);
            DEBUG_FUNCTION_LINE_VERBOSE("Adding skylander config: %d", i);
            if (err == WUPS_STORAGE_ERROR_SUCCESS) {
                if (!ConfigItemSelectSkylander_AddToCategory(skylanderCategory.getHandle(), ("select_skylander" + std::to_string(i)).c_str(), ("Select Skylander " + std::to_string(i + 1)).c_str(), i, TAG_EMULATION_PATH.c_str(), currentPath, skylanderSelectedCallback)) {
                    return WUPSCONFIG_API_CALLBACK_RESULT_ERROR;
                }
            } else {
                if (!ConfigItemSelectSkylander_AddToCategory(skylanderCategory.getHandle(), ("select_skylander" + std::to_string(i)).c_str(), ("Select Skylander " + std::to_string(i + 1)).c_str(), i, TAG_EMULATION_PATH.c_str(), TAG_EMULATION_PATH.c_str(), skylanderSelectedCallback)) {
                    return WUPSCONFIG_API_CALLBACK_RESULT_ERROR;
                }
            }
        }

        root.add(std::move(skylanderCategory));

        auto infinityCategory = WUPSConfigCategory::Create("Infinity Manager");
        infinityCategory.add(WUPSConfigItemStub::Create("Press \ue002 to Remove Infinity Toy From Slot"));
        ConfigItemSelectInfinity_AddToCategory(infinityCategory.getHandle(), "playset_powerdisc", "Play Set/Power Disc", 0, TAG_EMULATION_PATH.c_str(), TAG_EMULATION_PATH.c_str(), infinityToySelectedCallback);
        ConfigItemSelectInfinity_AddToCategory(infinityCategory.getHandle(), "powerdisc_two", "Power Disc Two", 1, TAG_EMULATION_PATH.c_str(), TAG_EMULATION_PATH.c_str(), infinityToySelectedCallback);
        ConfigItemSelectInfinity_AddToCategory(infinityCategory.getHandle(), "powerdisc_three", "Power Disc Three", 2, TAG_EMULATION_PATH.c_str(), TAG_EMULATION_PATH.c_str(), infinityToySelectedCallback);
        ConfigItemSelectInfinity_AddToCategory(infinityCategory.getHandle(), "player_one", "Player One", 3, TAG_EMULATION_PATH.c_str(), TAG_EMULATION_PATH.c_str(), infinityToySelectedCallback);
        ConfigItemSelectInfinity_AddToCategory(infinityCategory.getHandle(), "p1_ability_one", "Ability One (P1)", 4, TAG_EMULATION_PATH.c_str(), TAG_EMULATION_PATH.c_str(), infinityToySelectedCallback);
        ConfigItemSelectInfinity_AddToCategory(infinityCategory.getHandle(), "p1_ability_two", "Ability Two (P1)", 5, TAG_EMULATION_PATH.c_str(), TAG_EMULATION_PATH.c_str(), infinityToySelectedCallback);
        ConfigItemSelectInfinity_AddToCategory(infinityCategory.getHandle(), "player_two", "Player Two", 6, TAG_EMULATION_PATH.c_str(), TAG_EMULATION_PATH.c_str(), infinityToySelectedCallback);
        ConfigItemSelectInfinity_AddToCategory(infinityCategory.getHandle(), "p2_ability_one", "Ability One (P2)", 7, TAG_EMULATION_PATH.c_str(), TAG_EMULATION_PATH.c_str(), infinityToySelectedCallback);
        ConfigItemSelectInfinity_AddToCategory(infinityCategory.getHandle(), "p2_ability_two", "Ability Two (P2)", 8, TAG_EMULATION_PATH.c_str(), TAG_EMULATION_PATH.c_str(), infinityToySelectedCallback);

        root.add(std::move(infinityCategory));

        auto dimensionsCategory = WUPSConfigCategory::Create("Dimensions Manager");
        ConfigItemDimensionsPad_AddToCategory(dimensionsCategory.getHandle(), "dimensions_toypad", "Dimensions Toypad", TAG_EMULATION_PATH.c_str(), TAG_EMULATION_PATH.c_str(), dimensionsFigureSelectedCallback);

        root.add(std::move(dimensionsCategory));
    } catch (std::exception &e) {
        DEBUG_FUNCTION_LINE_ERR("Creating config menu failed: %s", e.what());
        return WUPSCONFIG_API_CALLBACK_RESULT_ERROR;
    }

    return WUPSCONFIG_API_CALLBACK_RESULT_SUCCESS;
}

void ConfigMenuClosedCallback() {
    DEBUG_FUNCTION_LINE("Saving config of re_nsyshid");
    WUPSStorageAPI::SaveStorage();
}

/**
    Gets called ONCE when the plugin was loaded.
**/
INITIALIZE_PLUGIN() {
    initLogging();
    DEBUG_FUNCTION_LINE("INITIALIZE_PLUGIN of re_nsyshid!");

    WUPSConfigAPIOptionsV1 configOptions = {.name = "re_nsyshid"};
    if (WUPSConfigAPI_Init(configOptions, ConfigMenuOpenedCallback, ConfigMenuClosedCallback) != WUPSCONFIG_API_RESULT_SUCCESS) {
        DEBUG_FUNCTION_LINE_ERR("Failed to init config api");
    }

    FSUtils::Initialize();

    // Set up on-screen debug notifications and restore their saved on/off state.
    PhysicalPortal::InitNotifications();
    bool notifications = false;
    if (WUPSStorageAPI::GetOrStoreDefault(PORTAL_NOTIFICATIONS_CONFIG_ID, notifications, false) == WUPS_STORAGE_ERROR_SUCCESS) {
        sPortalNotifications = notifications;
        PhysicalPortal::SetNotificationsEnabled(notifications);
    }
#ifndef SPOOF_BUILD
    bool audio = false;
    if (WUPSStorageAPI::GetOrStoreDefault(PORTAL_AUDIO_CONFIG_ID, audio, false) == WUPS_STORAGE_ERROR_SUCCESS) {
        sPortalAudio = audio;
        AudioPlayer::SetEnabled(audio);
    }
#endif
#ifdef SPOOF_BUILD
    // Restore the figure replacer state (enabled flag + saved mappings) so it's
    // active from the moment a game launches, before the config menu is opened.
    bool replacer = false;
    if (WUPSStorageAPI::GetOrStoreDefault(FIGURE_REPLACER_ENABLED_CONFIG_ID, replacer, false) == WUPS_STORAGE_ERROR_SUCCESS) {
        sFigureReplacer = replacer;
        FigureSpoof::SetEnabled(replacer);
    }
    FigureSpoof::Init();
#endif

    deinitLogging();
}

/**
    Gets called when the plugin will be unloaded.
**/
DEINITIALIZE_PLUGIN() {
    // Remove all button combos from this plugin.
    DEBUG_FUNCTION_LINE("DEINITIALIZE_PLUGIN of re_nsyshid!");
    PhysicalPortal::DeinitNotifications();
    FSUtils::Finalize();
}

/**
    Gets called when an application starts.
**/
ON_APPLICATION_START() {
    initLogging();
    FSUtils::Initialize();

    DEBUG_FUNCTION_LINE("ON_APPLICATION_START of re_nsyshid!");

    // Spin up the physical portal passthrough engine. It checks the config and
    // only does anything when a Skylander portal is being emulated.
    PhysicalPortal::Start();
}

/**
 * Gets called when an application actually ends
 */
ON_APPLICATION_ENDS() {
    DEBUG_FUNCTION_LINE("ON_APPLICATION_ENDS of re_nsyshid!");
#ifndef SPOOF_BUILD
    AudioPlayer::Shutdown();
#endif
    PhysicalPortal::Stop();
    ResetClientLibrary();
    deinitLogging();
}

/**
    Gets called when an application request to exit.
**/
ON_APPLICATION_REQUESTS_EXIT() {
    DEBUG_FUNCTION_LINE_INFO("ON_APPLICATION_REQUESTS_EXIT of re_nsyshid!");
}

ON_ACQUIRED_FOREGROUND() {
    // Fully re-establish the portal connection on resume. The USB handle goes
    // stale across the HOME-menu suspend, so a simple "unpause" leaves us with a
    // dead handle; a clean Stop()+Start() re-runs the exact path that works on a
    // fresh launch. Stop() is safe here because the worker is idle (paused), not
    // blocked in a USB read.
    PhysicalPortal::Stop();
    PhysicalPortal::Start();
    FireAttachCallbacks();
}

ON_RELEASE_FOREGROUND() {
    FireDetachCallbacks();
    // Just pause the worker; tearing the real USB stack down / joining the worker
    // during the HOME-menu transition crashes the console. The real Stop() now
    // happens on the way back in (ON_ACQUIRED_FOREGROUND).
    PhysicalPortal::Pause();
}
