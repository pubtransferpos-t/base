#pragma once

#include <cstddef>
#include <mutex>
#include <string>
#include <vector>

namespace hydra {

struct BotInfoEntry {
    std::string puid;
    std::string friendCode;
    std::string note;
};

// Local, offline watchlist. A match is a community-sourced lead, not proof
// that an account is automated. Moderation is always an explicit user action.
class BotWatchlist {
public:
    bool Load(const std::wstring& path, std::string& error);
    bool AddOrUpdate(const std::wstring& puid, const std::wstring& friendCode,
                     const std::wstring& note, std::string& error);
    bool Match(const std::wstring& puid, const std::wstring& friendCode,
               BotInfoEntry* result = nullptr, const char** matchedBy = nullptr) const;
    std::size_t Count() const;
    std::vector<BotInfoEntry> Snapshot() const;

private:
    static std::string ToUtf8(const std::wstring& value);
    static std::string Trim(std::string value);
    static std::string LowerAscii(std::string value);
    static bool ValidPuid(const std::string& value);
    static bool ValidFriendCode(const std::string& value);
    bool SaveSnapshot(const std::vector<BotInfoEntry>& entries, std::string& error) const;

    mutable std::mutex mutex_;
    std::wstring path_;
    std::vector<BotInfoEntry> entries_;
};

} // namespace hydra
