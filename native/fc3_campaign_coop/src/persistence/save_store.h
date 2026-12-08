#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace fc3coop {

struct CampaignSaveData {
    uint32_t format_version = 2;
    std::string host_name;
    uint32_t last_mission_hash = 0;
    uint32_t last_stage_hash = 0;
    uint8_t last_mission_state = 0;
    bool has_host_pos = false;
    float host_pos[4] = {}; // x, y, z, yaw
    uint8_t world_hour = 12;
    uint8_t world_minute = 0;
    uint8_t world_second = 0;
    bool has_world_time = false;
    std::vector<uint32_t> completed_items;
    std::vector<uint64_t> dead_entities;
};

struct PersonalProfileData {
    uint32_t format_version = 2;
    std::string player_name;
    int money = 0;
    int syringes = 0;
    uint32_t last_mission_hash = 0;
    uint32_t shared_items_count = 0;
};

// Atomic, versioned, integrity-checked persistence layer with .bak fallback recovery.
class SaveStore {
public:
    static uint32_t compute_fnv1a(const std::string& data);

    // Atomic write-to-temp + rolling .bak backup + MoveFileExW(REPLACE_EXISTING | WRITE_THROUGH)
    static bool save_campaign(const std::wstring& path, const CampaignSaveData& data);
    // Loads primary file; verifies FNV-1a checksum. If missing or corrupted, automatically falls back to <path>.bak.
    static bool load_campaign(const std::wstring& path, CampaignSaveData& out, bool* out_used_backup = nullptr);

    static bool save_profile(const std::wstring& path, const PersonalProfileData& data);
    static bool load_profile(const std::wstring& path, PersonalProfileData& out);
};

} // namespace fc3coop
