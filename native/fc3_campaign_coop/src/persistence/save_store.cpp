#include "save_store.h"

#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>

namespace fc3coop {

namespace {

std::string json_escape(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (char c : in) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back(c);
        } else if (static_cast<unsigned char>(c) >= 0x20) {
            out.push_back(c);
        }
    }
    return out;
}

bool read_file_text(const std::wstring& path, std::string& out) {
    FILE* fp = _wfopen(path.c_str(), L"rb");
    if (!fp) return false;
    std::fseek(fp, 0, SEEK_END);
    long sz = std::ftell(fp);
    if (sz <= 0 || sz > 4 * 1024 * 1024) {
        std::fclose(fp);
        return false;
    }
    std::fseek(fp, 0, SEEK_SET);
    out.resize(static_cast<size_t>(sz));
    size_t got = std::fread(out.data(), 1, static_cast<size_t>(sz), fp);
    std::fclose(fp);
    if (got != static_cast<size_t>(sz)) return false;
    return true;
}

bool atomic_write_with_backup(const std::wstring& path, const std::string& content) {
    const std::wstring tmp_path = path + L".tmp";
    const std::wstring bak_path = path + L".bak";

    HANDLE h = CreateFileW(tmp_path.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    DWORD written = 0;
    BOOL ok = WriteFile(h, content.data(), static_cast<DWORD>(content.size()), &written, nullptr);
    if (ok) {
        FlushFileBuffers(h);
    }
    CloseHandle(h);

    if (!ok || written != static_cast<DWORD>(content.size())) {
        DeleteFileW(tmp_path.c_str());
        return false;
    }

    // Rotate existing valid primary file into .bak before replacing
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        CopyFileW(path.c_str(), bak_path.c_str(), FALSE);
    }

    if (!MoveFileExW(tmp_path.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp_path.c_str());
        return false;
    }
    return true;
}

bool find_json_value_start(const std::string& json, const char* key, size_t& out_pos) {
    const std::string needle = std::string("\"") + key + "\"";
    size_t p = json.find(needle);
    if (p == std::string::npos) return false;
    p = json.find(':', p + needle.size());
    if (p == std::string::npos) return false;
    ++p;
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t' || json[p] == '\r' || json[p] == '\n')) ++p;
    if (p >= json.size()) return false;
    out_pos = p;
    return true;
}

bool parse_u32(const std::string& json, const char* key, uint32_t& out) {
    size_t p = 0;
    if (!find_json_value_start(json, key, p)) return false;
    char* end = nullptr;
    unsigned long v = std::strtoul(json.c_str() + p, &end, 10);
    if (end == json.c_str() + p) return false;
    out = static_cast<uint32_t>(v);
    return true;
}

bool parse_i32(const std::string& json, const char* key, int& out) {
    size_t p = 0;
    if (!find_json_value_start(json, key, p)) return false;
    char* end = nullptr;
    long v = std::strtol(json.c_str() + p, &end, 10);
    if (end == json.c_str() + p) return false;
    out = static_cast<int>(v);
    return true;
}

bool parse_bool(const std::string& json, const char* key, bool& out) {
    size_t p = 0;
    if (!find_json_value_start(json, key, p)) return false;
    if (json.compare(p, 4, "true") == 0) { out = true; return true; }
    if (json.compare(p, 5, "false") == 0) { out = false; return true; }
    return false;
}

bool parse_string(const std::string& json, const char* key, std::string& out) {
    size_t p = 0;
    if (!find_json_value_start(json, key, p) || json[p] != '"') return false;
    ++p;
    std::string res;
    while (p < json.size() && json[p] != '"') {
        if (json[p] == '\\' && p + 1 < json.size()) {
            ++p;
        }
        res.push_back(json[p++]);
    }
    if (p >= json.size() || json[p] != '"') return false;
    out = std::move(res);
    return true;
}

bool parse_float_array(const std::string& json, const char* key, float* out, size_t count) {
    size_t p = 0;
    if (!find_json_value_start(json, key, p) || json[p] != '[') return false;
    ++p;
    for (size_t i = 0; i < count; ++i) {
        while (p < json.size() && (json[p] == ' ' || json[p] == ',' || json[p] == '\n' || json[p] == '\r')) ++p;
        char* end = nullptr;
        out[i] = std::strtof(json.c_str() + p, &end);
        if (end == json.c_str() + p) return false;
        p = static_cast<size_t>(end - json.c_str());
    }
    return true;
}

template <typename T>
void parse_uint_array(const std::string& json, const char* key, std::vector<T>& out) {
    out.clear();
    size_t p = 0;
    if (!find_json_value_start(json, key, p) || json[p] != '[') return;
    ++p;
    while (p < json.size()) {
        while (p < json.size() && (json[p] == ' ' || json[p] == ',' || json[p] == '\n' || json[p] == '\r')) ++p;
        if (p >= json.size() || json[p] == ']') break;
        char* end = nullptr;
        unsigned long long v = std::strtoull(json.c_str() + p, &end, 10);
        if (end == json.c_str() + p) break;
        out.push_back(static_cast<T>(v));
        p = static_cast<size_t>(end - json.c_str());
    }
}

std::string serialize_campaign_body(const CampaignSaveData& d) {
    std::ostringstream oss;
    char pos_buf[128] = {};
    std::snprintf(pos_buf, sizeof(pos_buf), "[%.3f, %.3f, %.3f, %.3f]",
                  d.host_pos[0], d.host_pos[1], d.host_pos[2], d.host_pos[3]);

    oss << "  \"format_version\": " << d.format_version << ",\n"
        << "  \"host_name\": \"" << json_escape(d.host_name.empty() ? "Player" : d.host_name) << "\",\n"
        << "  \"last_mission_hash\": " << d.last_mission_hash << ",\n"
        << "  \"last_stage_hash\": " << d.last_stage_hash << ",\n"
        << "  \"last_mission_state\": " << static_cast<unsigned>(d.last_mission_state) << ",\n"
        << "  \"has_host_pos\": " << (d.has_host_pos ? "true" : "false") << ",\n"
        << "  \"host_pos\": " << pos_buf << ",\n"
        << "  \"has_world_time\": " << (d.has_world_time ? "true" : "false") << ",\n"
        << "  \"world_time\": [" << static_cast<unsigned>(d.world_hour) << ", "
        << static_cast<unsigned>(d.world_minute) << ", " << static_cast<unsigned>(d.world_second) << "],\n"
        << "  \"completed_items\": [";
    for (size_t i = 0; i < d.completed_items.size(); ++i) {
        if (i > 0) oss << ", ";
        oss << d.completed_items[i];
    }
    oss << "],\n  \"dead_entities\": [";
    for (size_t i = 0; i < d.dead_entities.size(); ++i) {
        if (i > 0) oss << ", ";
        oss << d.dead_entities[i];
    }
    oss << "]";
    return oss.str();
}

bool parse_and_verify_campaign(const std::string& text, CampaignSaveData& out) {
    uint32_t fmt = 0;
    if (!parse_u32(text, "format_version", fmt) || fmt < 1 || fmt > 2) return false;

    if (fmt >= 2) {
        uint32_t stored_crc = 0;
        if (!parse_u32(text, "checksum_fnv1a", stored_crc)) return false;
        const size_t body_start = text.find("  \"format_version\"");
        const size_t crc_marker = text.find(",\n  \"checksum_fnv1a\"");
        if (body_start == std::string::npos || crc_marker == std::string::npos || crc_marker <= body_start) {
            return false;
        }
        const std::string body = text.substr(body_start, crc_marker - body_start);
        if (SaveStore::compute_fnv1a(body) != stored_crc) {
            return false;
        }
    }

    CampaignSaveData d{};
    d.format_version = fmt;
    parse_string(text, "host_name", d.host_name);
    parse_u32(text, "last_mission_hash", d.last_mission_hash);
    parse_u32(text, "last_stage_hash", d.last_stage_hash);
    uint32_t mstate = 0;
    if (parse_u32(text, "last_mission_state", mstate)) {
        d.last_mission_state = static_cast<uint8_t>(mstate & 0xFFu);
    }
    parse_bool(text, "has_host_pos", d.has_host_pos);
    parse_float_array(text, "host_pos", d.host_pos, 4);
    parse_bool(text, "has_world_time", d.has_world_time);
    std::vector<uint32_t> wt;
    parse_uint_array(text, "world_time", wt);
    if (wt.size() >= 3) {
        d.world_hour = static_cast<uint8_t>(wt[0] % 24);
        d.world_minute = static_cast<uint8_t>(wt[1] % 60);
        d.world_second = static_cast<uint8_t>(wt[2] % 60);
    }
    parse_uint_array(text, "completed_items", d.completed_items);
    parse_uint_array(text, "dead_entities", d.dead_entities);
    out = std::move(d);
    return true;
}

} // namespace

uint32_t SaveStore::compute_fnv1a(const std::string& data) {
    uint32_t h = 2166136261u;
    for (unsigned char c : data) {
        h ^= c;
        h *= 16777619u;
    }
    return h;
}

bool SaveStore::save_campaign(const std::wstring& path, const CampaignSaveData& data) {
    CampaignSaveData copy = data;
    copy.format_version = 2;
    const std::string body = serialize_campaign_body(copy);
    const uint32_t crc = compute_fnv1a(body);

    std::ostringstream full;
    full << "{\n" << body << ",\n  \"checksum_fnv1a\": " << crc << "\n}\n";
    return atomic_write_with_backup(path, full.str());
}

bool SaveStore::load_campaign(const std::wstring& path, CampaignSaveData& out, bool* out_used_backup) {
    if (out_used_backup) *out_used_backup = false;
    std::string text;
    if (read_file_text(path, text) && parse_and_verify_campaign(text, out)) {
        return true;
    }
    // Primary missing or corrupted -> fall back to rolling .bak
    const std::wstring bak_path = path + L".bak";
    if (read_file_text(bak_path, text) && parse_and_verify_campaign(text, out)) {
        if (out_used_backup) *out_used_backup = true;
        return true;
    }
    return false;
}

bool SaveStore::save_profile(const std::wstring& path, const PersonalProfileData& data) {
    std::ostringstream oss;
    oss << "{\n"
        << "  \"format_version\": 2,\n"
        << "  \"player_name\": \"" << json_escape(data.player_name.empty() ? "Player" : data.player_name) << "\",\n"
        << "  \"money\": " << data.money << ",\n"
        << "  \"syringes\": " << data.syringes << ",\n"
        << "  \"last_mission_hash\": " << data.last_mission_hash << ",\n"
        << "  \"shared_items_count\": " << data.shared_items_count << "\n"
        << "}\n";
    return atomic_write_with_backup(path, oss.str());
}

bool SaveStore::load_profile(const std::wstring& path, PersonalProfileData& out) {
    std::string text;
    if (!read_file_text(path, text) || text.find("\"player_name\"") == std::string::npos) {
        if (!read_file_text(path + L".bak", text) || text.find("\"player_name\"") == std::string::npos) {
            return false;
        }
    }
    PersonalProfileData p{};
    parse_u32(text, "format_version", p.format_version);
    parse_string(text, "player_name", p.player_name);
    parse_i32(text, "money", p.money);
    parse_i32(text, "syringes", p.syringes);
    parse_u32(text, "last_mission_hash", p.last_mission_hash);
    parse_u32(text, "shared_items_count", p.shared_items_count);
    out = std::move(p);
    return true;
}

} // namespace fc3coop
