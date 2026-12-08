#include "BotWatchlist.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <sstream>
#include <unordered_map>
#include <utility>

namespace hydra {
namespace {
constexpr const char* kHeader =
    "# botinfo.txt - local Among Us bot watchlist\r\n"
    "# Community-sourced entries from augl.net/SpamBots (pasted snapshot: Updated Nov 28).\r\n"
    "# The source says this list is not comprehensive. A match is a lead, not proof.\r\n"
    "# Format: PUID<TAB>FriendCode<TAB>Optional note\r\n";

std::string StripBom(std::string value) {
    if (value.size() >= 3 &&
        static_cast<unsigned char>(value[0]) == 0xEF &&
        static_cast<unsigned char>(value[1]) == 0xBB &&
        static_cast<unsigned char>(value[2]) == 0xBF) {
        value.erase(0, 3);
    }
    return value;
}

std::wstring Utf8ToWide(const std::string& value) {
    if (value.empty()) return {};
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                                          static_cast<int>(value.size()), nullptr, 0);
    if (count <= 0) return {};
    std::wstring out(static_cast<std::size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                        static_cast<int>(value.size()), out.data(), count);
    return out;
}

std::string SanitizeColumn(std::string value) {
    for (char& c : value) {
        if (c == '\t' || c == '\r' || c == '\n') c = ' ';
    }
    return value;
}
} // namespace

std::string BotWatchlist::ToUtf8(const std::wstring& value) {
    if (value.empty()) return {};
    const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                                          static_cast<int>(value.size()), nullptr, 0,
                                          nullptr, nullptr);
    if (count <= 0) return {};
    std::string out(static_cast<std::size_t>(count), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                        static_cast<int>(value.size()), out.data(), count,
                        nullptr, nullptr);
    return out;
}

std::string BotWatchlist::Trim(std::string value) {
    const auto first = std::find_if_not(value.begin(), value.end(), [](unsigned char c) {
        return std::isspace(c) != 0;
    });
    const auto last = std::find_if_not(value.rbegin(), value.rend(), [](unsigned char c) {
        return std::isspace(c) != 0;
    }).base();
    if (first >= last) return {};
    return std::string(first, last);
}

std::string BotWatchlist::LowerAscii(std::string value) {
    for (char& c : value) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return value;
}

bool BotWatchlist::ValidPuid(const std::string& value) {
    return value.size() == 32 && std::all_of(value.begin(), value.end(), [](unsigned char c) {
        return std::isxdigit(c) != 0;
    });
}

bool BotWatchlist::ValidFriendCode(const std::string& value) {
    if (value.empty() || value.size() > 96) return false;
    return std::none_of(value.begin(), value.end(), [](unsigned char c) {
        return std::isspace(c) != 0;
    });
}

bool BotWatchlist::Load(const std::wstring& path, std::string& error) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        std::lock_guard<std::mutex> guard(mutex_);
        path_ = path;
        entries_.clear();
        error = "botinfo.txt was not found; create it beside Among Us.exe or copy the supplied file there";
        return false;
    }

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(file, &fileSize) || fileSize.QuadPart < 0 || fileSize.QuadPart > 16 * 1024 * 1024) {
        CloseHandle(file);
        error = "botinfo.txt could not be read or exceeds the 16 MiB safety limit";
        return false;
    }
    std::string contents(static_cast<std::size_t>(fileSize.QuadPart), '\0');
    std::size_t totalRead = 0;
    while (totalRead < contents.size()) {
        const DWORD request = static_cast<DWORD>(std::min<std::size_t>(contents.size() - totalRead, 1u << 20));
        DWORD read = 0;
        if (!ReadFile(file, contents.data() + totalRead, request, &read, nullptr) || read == 0) {
            CloseHandle(file);
            error = "I/O error while reading botinfo.txt";
            return false;
        }
        totalRead += read;
    }
    CloseHandle(file);

    std::vector<BotInfoEntry> parsed;
    std::unordered_map<std::string, std::size_t> byPuid;
    std::unordered_map<std::string, std::size_t> byFriendCode;
    std::istringstream input(contents);
    std::string line;
    std::size_t skipped = 0;
    while (std::getline(input, line)) {
        line = Trim(StripBom(std::move(line)));
        if (line.empty() || line[0] == '#' || line.rfind("```", 0) == 0) continue;

        std::string puid, friendCode, note;
        const auto firstTab = line.find('\t');
        if (firstTab != std::string::npos) {
            puid = Trim(line.substr(0, firstTab));
            const auto secondTab = line.find('\t', firstTab + 1);
            if (secondTab == std::string::npos) {
                friendCode = Trim(line.substr(firstTab + 1));
            } else {
                friendCode = Trim(line.substr(firstTab + 1, secondTab - firstTab - 1));
                note = Trim(line.substr(secondTab + 1));
            }
        } else {
            // Also accept the original source's whitespace-delimited format.
            std::istringstream columns(line);
            if (!(columns >> puid)) { ++skipped; continue; }
            columns >> friendCode;
            std::getline(columns, note);
            note = Trim(std::move(note));
        }
        puid = LowerAscii(Trim(std::move(puid)));
        friendCode = LowerAscii(Trim(std::move(friendCode)));
        if (puid == "-") puid.clear();
        if (friendCode == "-") friendCode.clear();
        if ((!puid.empty() && !ValidPuid(puid)) ||
            (!friendCode.empty() && !ValidFriendCode(friendCode)) ||
            (puid.empty() && friendCode.empty())) { ++skipped; continue; }

        // PUID is the primary key. Friend code is retained as a fallback for
        // builds/records where the PUID field is unavailable.
        if ((!puid.empty() && byPuid.find(puid) != byPuid.end()) ||
            (!friendCode.empty() && byFriendCode.find(friendCode) != byFriendCode.end())) {
            ++skipped;
            continue;
        }
        const std::size_t index = parsed.size();
        if (!puid.empty()) byPuid.emplace(puid, index);
        if (!friendCode.empty()) byFriendCode.emplace(friendCode, index);
        parsed.push_back(BotInfoEntry{ std::move(puid), std::move(friendCode), std::move(note) });
    }

    {
        std::lock_guard<std::mutex> guard(mutex_);
        path_ = path;
        entries_ = std::move(parsed);
    }
    error.clear();
    if (skipped) error = "Loaded with " + std::to_string(skipped) + " invalid or duplicate line(s) skipped";
    return true;
}

bool BotWatchlist::SaveSnapshot(const std::vector<BotInfoEntry>& entries, std::string& error) const {
    std::wstring path;
    {
        std::lock_guard<std::mutex> guard(mutex_);
        path = path_;
    }
    if (path.empty()) {
        error = "botinfo.txt path has not been initialized";
        return false;
    }

    const std::wstring temporary = path + L".tmp";
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = "Could not create temporary botinfo.txt (Win32 error " + std::to_string(GetLastError()) + ")";
        return false;
    }

    auto writeAll = [&](const char* data, std::size_t length) -> bool {
        std::size_t offset = 0;
        while (offset < length) {
            const DWORD request = static_cast<DWORD>(std::min<std::size_t>(length - offset, 1u << 20));
            DWORD written = 0;
            if (!WriteFile(file, data + offset, request, &written, nullptr) || written == 0) return false;
            offset += written;
        }
        return true;
    };

    bool ok = writeAll(kHeader, std::char_traits<char>::length(kHeader));
    for (const auto& entry : entries) {
        if (!ok) break;
        const std::string line = (entry.puid.empty() ? "-" : entry.puid) + "\t" +
            (entry.friendCode.empty() ? "-" : entry.friendCode) + "\t" +
            SanitizeColumn(entry.note) + "\r\n";
        ok = writeAll(line.data(), line.size());
    }
    if (!CloseHandle(file)) ok = false;
    if (!ok) {
        DeleteFileW(temporary.c_str());
        error = "Could not write botinfo.txt";
        return false;
    }
    if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD winError = GetLastError();
        DeleteFileW(temporary.c_str());
        error = "Could not replace botinfo.txt (Win32 error " + std::to_string(winError) + ")";
        return false;
    }
    error.clear();
    return true;
}

bool BotWatchlist::AddOrUpdate(const std::wstring& puidWide, const std::wstring& friendCodeWide,
                               const std::wstring& noteWide, std::string& error) {
    std::string puid = LowerAscii(Trim(ToUtf8(puidWide)));
    std::string friendCode = LowerAscii(Trim(ToUtf8(friendCodeWide)));
    std::string note = Trim(ToUtf8(noteWide));
    if (!puid.empty() && !ValidPuid(puid)) {
        error = "PUID must be exactly 32 hexadecimal characters";
        return false;
    }
    if (!friendCode.empty() && !ValidFriendCode(friendCode)) {
        error = "Friend code must be a single non-empty token (for example name#1234)";
        return false;
    }
    if (puid.empty() && friendCode.empty()) {
        error = "Enter a PUID or a friend code";
        return false;
    }

    std::vector<BotInfoEntry> snapshot;
    {
        std::lock_guard<std::mutex> guard(mutex_);
        auto puidOwner = puid.empty() ? entries_.end() : std::find_if(entries_.begin(), entries_.end(),
            [&](const BotInfoEntry& entry) { return entry.puid == puid; });
        auto friendOwner = friendCode.empty() ? entries_.end() : std::find_if(entries_.begin(), entries_.end(),
            [&](const BotInfoEntry& entry) { return entry.friendCode == friendCode; });
        if (puidOwner != entries_.end() && friendOwner != entries_.end() && puidOwner != friendOwner) {
            error = "That PUID and friend code already belong to different watchlist records; review botinfo.txt manually";
            return false;
        }
        auto found = puidOwner != entries_.end() ? puidOwner : friendOwner;
        if (found != entries_.end()) {
            if (!puid.empty()) found->puid = puid;
            if (!friendCode.empty()) found->friendCode = friendCode;
            if (!note.empty()) found->note = note;
        } else {
            entries_.push_back(BotInfoEntry{ std::move(puid), std::move(friendCode), std::move(note) });
        }
        snapshot = entries_;
    }
    return SaveSnapshot(snapshot, error);
}

bool BotWatchlist::Match(const std::wstring& puidWide, const std::wstring& friendCodeWide,
                         BotInfoEntry* result, const char** matchedBy) const {
    const std::string puid = LowerAscii(Trim(ToUtf8(puidWide)));
    const std::string friendCode = LowerAscii(Trim(ToUtf8(friendCodeWide)));
    std::lock_guard<std::mutex> guard(mutex_);

    if (!puid.empty()) {
        const auto it = std::find_if(entries_.begin(), entries_.end(), [&](const BotInfoEntry& entry) {
            return !entry.puid.empty() && entry.puid == puid;
        });
        if (it != entries_.end()) {
            if (result) *result = *it;
            if (matchedBy) *matchedBy = "PUID";
            return true;
        }
    }
    if (!friendCode.empty()) {
        const auto it = std::find_if(entries_.begin(), entries_.end(), [&](const BotInfoEntry& entry) {
            return !entry.friendCode.empty() && entry.friendCode == friendCode;
        });
        if (it != entries_.end()) {
            if (result) *result = *it;
            if (matchedBy) *matchedBy = "friend code";
            return true;
        }
    }
    if (matchedBy) *matchedBy = nullptr;
    return false;
}

std::size_t BotWatchlist::Count() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return entries_.size();
}

std::vector<BotInfoEntry> BotWatchlist::Snapshot() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return entries_;
}

} // namespace hydra
