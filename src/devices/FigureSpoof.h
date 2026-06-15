#pragma once

#include <cstdint>
#include <string>

//
// Figure spoofing / replacer (Skylanders).
//
// When a physical figure is read via the portal passthrough, its character is
// identified by (skyId, skyVar). If the replacer is enabled and a mapping exists
// for that character, the passthrough loads a different figure's .sky dump
// instead -- e.g. "scan Golden Queen, load an Earth Trap".
//
// Safety: a spoofed figure is always loaded as if it were file-loaded (never
// tagged with a physical slot), so the game's save-writes are never forwarded to
// the real toy on the portal. The physical figure is only a read-only trigger.
//
namespace FigureSpoof {

// Master on/off (driven by the config toggle). When off, Lookup() returns "".
void SetEnabled(bool enabled);
bool IsEnabled();

// Load the saved mappings from plugin storage. Call once at plugin init.
void Init();

// Return the replacement .sky file path mapped to this character, or "" if the
// replacer is disabled or there's no mapping.
std::string Lookup(uint16_t skyId, uint16_t skyVar);

// Record the most recently scanned physical figure (so the config menu can offer
// "set a replacement for the last-scanned figure").
void RecordScanned(uint16_t skyId, uint16_t skyVar);

// True if a figure has been scanned this session (fills id/var).
bool GetLastScanned(uint16_t &skyId, uint16_t &skyVar);

// Friendly name of the last-scanned figure (e.g. "Golden Queen"), or "" if none.
std::string LastScannedName();

// Map the last-scanned figure to a replacement .sky file and persist it.
// No-op if nothing has been scanned yet.
void AddMappingForLastScanned(const std::string &replacementFile);

// Remove the mapping for the last-scanned figure (if any) and persist.
void ClearLastScannedMapping();

// Remove every mapping and persist.
void ClearAll();

// Number of configured mappings.
uint32_t Count();

// A short human-readable summary of the current state, for the config display.
std::string Summary();

} // namespace FigureSpoof
