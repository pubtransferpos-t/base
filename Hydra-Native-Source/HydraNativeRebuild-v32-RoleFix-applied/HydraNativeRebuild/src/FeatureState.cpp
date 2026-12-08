#include "HydraFeatures.hpp"
#include <algorithm>
#include <cctype>
#include <cwchar>
#include <cstdlib>
#include <utility>

namespace hydra {
void FeatureState::InitializeDefaults() {
    states_.clear();
    for (const auto& m : ModuleCatalog())
        states_.push_back(State{m.name, false, m.implemented});
    for (const auto& r : RoutineCatalog())
        states_.push_back(State{r.name, false, r.implemented});
}

bool FeatureState::IsEnabled(const char* name) const {
    if (!name) return false;
    AcquireSRWLockShared(&lock_);
    auto it = std::find_if(states_.begin(), states_.end(), [&](const State& s) { return s.name == name; });
    const bool result = it != states_.end() && it->enabled;
    ReleaseSRWLockShared(&lock_);
    return result;
}

bool FeatureState::SetEnabled(const char* name, bool enabled) {
    if (!name) return false;
    AcquireSRWLockExclusive(&lock_);
    auto it = std::find_if(states_.begin(), states_.end(), [&](const State& s) { return s.name == name; });
    if (it == states_.end() || !it->implemented) { ReleaseSRWLockExclusive(&lock_); return false; }
    it->enabled = enabled;
    ReleaseSRWLockExclusive(&lock_);
    return true;
}

bool FeatureState::IsImplemented(const char* name) const {
    if (!name) return false;
    AcquireSRWLockShared(&lock_);
    auto it = std::find_if(states_.begin(), states_.end(), [&](const State& s) { return s.name == name; });
    const bool result = it != states_.end() && it->implemented;
    ReleaseSRWLockShared(&lock_);
    return result;
}

void FeatureState::SetPlayerChoices(std::vector<PlayerChoice> choices) {
    AcquireSRWLockExclusive(&lock_);
    playerChoices_ = std::move(choices);
    ReleaseSRWLockExclusive(&lock_);
}

std::vector<PlayerChoice> FeatureState::GetPlayerChoices() const {
    AcquireSRWLockShared(&lock_);
    auto copy = playerChoices_;
    ReleaseSRWLockShared(&lock_);
    return copy;
}

void FeatureState::SetLocalWorldPosition(float x, float y, bool valid) {
    AcquireSRWLockExclusive(&lock_);
    localWorldX_ = x; localWorldY_ = y; localWorldValid_ = valid;
    ReleaseSRWLockExclusive(&lock_);
}

bool FeatureState::GetLocalWorldPosition(float& x, float& y) const {
    AcquireSRWLockShared(&lock_);
    const bool valid = localWorldValid_;
    x = localWorldX_; y = localWorldY_;
    ReleaseSRWLockShared(&lock_);
    return valid;
}

void FeatureState::RecordReplayFrame(std::uint64_t timestampMs) {
    AcquireSRWLockExclusive(&lock_);
    if (!localWorldValid_) { ReleaseSRWLockExclusive(&lock_); return; }
    if (!replayFrames_.empty() && timestampMs >= replayFrames_.back().timestampMs &&
        timestampMs - replayFrames_.back().timestampMs < 200) {
        ReleaseSRWLockExclusive(&lock_); return;
    }
    ReplayFrame frame{};
    frame.timestampMs = timestampMs;
    frame.localX = localWorldX_;
    frame.localY = localWorldY_;
    frame.players.reserve(playerChoices_.size());
    for (const auto& player : playerChoices_)
        frame.players.push_back(ReplayPlayerPoint{player.playerId, player.worldX, player.worldY, player.hasWorldPosition});
    replayFrames_.push_back(std::move(frame));
    if (replayFrames_.size() > 300)
        replayFrames_.erase(replayFrames_.begin(), replayFrames_.begin() + 25);
    ReleaseSRWLockExclusive(&lock_);
}

std::vector<ReplayFrame> FeatureState::GetReplayFrames() const {
    AcquireSRWLockShared(&lock_);
    auto copy = replayFrames_;
    ReleaseSRWLockShared(&lock_);
    return copy;
}

void FeatureState::ClearReplayFrames() {
    AcquireSRWLockExclusive(&lock_);
    replayFrames_.clear();
    ReleaseSRWLockExclusive(&lock_);
}

bool FeatureState::QueueNormalVotekick(std::int32_t clientId) noexcept {
    if (clientId < 0 || clientId > 65535) return false;
    std::int32_t expected = -1;
    return pendingVotekickClientId_.compare_exchange_strong(expected, clientId);
}

bool FeatureState::TakeNormalVotekick(std::int32_t& clientId) noexcept {
    clientId = pendingVotekickClientId_.exchange(-1);
    return clientId >= 0;
}

bool FeatureState::QueueWatchlistModeration(std::int32_t clientId) noexcept {
    if (clientId < 0 || clientId > 65535) return false;
    std::int32_t expected = -1;
    return pendingWatchlistModerationClientId_.compare_exchange_strong(expected, clientId);
}

bool FeatureState::TakeWatchlistModeration(std::int32_t& clientId) noexcept {
    clientId = pendingWatchlistModerationClientId_.exchange(-1);
    return clientId >= 0;
}

bool FeatureState::LoadBotInfo(const std::wstring& path, std::string& error) {
    return botWatchlist_.Load(path, error);
}

bool FeatureState::AddBotInfo(const std::wstring& puid, const std::wstring& friendCode,
                              const std::wstring& note, std::string& error) {
    return botWatchlist_.AddOrUpdate(puid, friendCode, note, error);
}

bool FeatureState::MatchBotInfo(const std::wstring& puid, const std::wstring& friendCode,
                                BotInfoEntry* result, const char** matchedBy) const {
    return botWatchlist_.Match(puid, friendCode, result, matchedBy);
}

std::size_t FeatureState::BotInfoCount() const {
    return botWatchlist_.Count();
}

bool FeatureState::QueueLobbyTimerExtension() noexcept {
    bool expected = false;
    return pendingLobbyTimerExtension_.compare_exchange_strong(expected, true);
}

bool FeatureState::TakeLobbyTimerExtension() noexcept {
    return pendingLobbyTimerExtension_.exchange(false);
}

bool FeatureState::QueueMurderRequest(std::int32_t clientId) noexcept {
    if (clientId < 0 || clientId > 65535) return false;
    std::int32_t expected = -1;
    return pendingMurderClientId_.compare_exchange_strong(expected, clientId);
}

bool FeatureState::TakeMurderRequest(std::int32_t& clientId) noexcept {
    clientId = pendingMurderClientId_.exchange(-1);
    return clientId >= 0;
}

bool FeatureState::QueueSabotageRequest(std::int32_t systemType, std::uint8_t amount) noexcept {
    if (systemType < 0 || systemType > 255) return false;
    const std::int32_t packed = systemType | (static_cast<std::int32_t>(amount) << 8);
    std::int32_t expected = -1;
    return pendingSabotage_.compare_exchange_strong(expected, packed);
}

bool FeatureState::TakeSabotageRequest(std::int32_t& systemType, std::uint8_t& amount) noexcept {
    const std::int32_t packed = pendingSabotage_.exchange(-1);
    if (packed < 0) return false;
    systemType = packed & 0xFF;
    amount = static_cast<std::uint8_t>((packed >> 8) & 0xFF);
    return true;
}

bool FeatureState::IsHookDisabled(const std::string& typeAndMethod) const {
    if (allHooksDisabled_) return true;
    std::string key = typeAndMethod;
    for (char& ch : key) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return std::find(disabledHooks_.begin(), disabledHooks_.end(), key) != disabledHooks_.end();
}

bool FeatureState::Load(const std::wstring& path) {
    {
        wchar_t list[4096]{};
        GetPrivateProfileStringW(L"Hooks", L"Disabled", L"", list, 4096, path.c_str());
        std::string narrow;
        for (const wchar_t* c = list; *c; ++c) narrow.push_back(*c < 128 ? static_cast<char>(*c) : '?');
        disabledHooks_.clear();
        allHooksDisabled_ = false;
        std::string token;
        auto flush = [&]() {
            while (!token.empty() && token.back() == ' ') token.pop_back();
            std::size_t first = token.find_first_not_of(' ');
            token = first == std::string::npos ? std::string() : token.substr(first);
            if (token == "*") allHooksDisabled_ = true;
            else if (!token.empty()) {
                for (char& ch : token) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                disabledHooks_.push_back(token);
            }
            token.clear();
        };
        for (char ch : narrow) { if (ch == ',' || ch == ';') flush(); else token.push_back(ch); }
        flush();
    }
    AcquireSRWLockExclusive(&lock_);
    for (auto& state : states_) {
        if (!state.implemented) continue;
        const int value = GetPrivateProfileIntW(L"Modules", std::wstring(state.name.begin(), state.name.end()).c_str(), state.enabled ? 1 : 0, path.c_str());
        state.enabled = value != 0;
    }
    wchar_t speed[64]{};
    GetPrivateProfileStringW(L"Settings", L"SpeedMultiplier", L"1.0", speed, 64, path.c_str());
    wchar_t* end = nullptr;
    const double parsed = wcstod(speed, &end);
    if (end != speed && parsed >= 0.1 && parsed <= 10.0) speedMultiplier_.store(static_cast<float>(parsed));
    minLevel_.store(static_cast<std::uint32_t>(GetPrivateProfileIntW(L"Settings", L"MinLevel", 20, path.c_str())));
    SetSpoofedLevel(static_cast<std::uint32_t>(GetPrivateProfileIntW(L"Settings", L"SpoofedLevel", 200, path.c_str())));
    SetSpectatePlayerId(GetPrivateProfileIntW(L"Settings", L"SpectatePlayerId", -1, path.c_str()));
    SetSpoofedVersion(GetPrivateProfileIntW(L"Settings", L"SpoofedVersion", 0, path.c_str()));
    SetUseModdedProtocol(GetPrivateProfileIntW(L"Settings", L"UseModdedProtocol", 0, path.c_str()) != 0);
    SetAnticheatEnabled(GetPrivateProfileIntW(L"Settings", L"Anticheat", 0, path.c_str()) != 0);
    SetSpoofedPlatform(GetPrivateProfileIntW(L"Settings", L"SpoofedPlatform", -1, path.c_str()));
    ReleaseSRWLockExclusive(&lock_);
    return true;
}

bool FeatureState::Save(const std::wstring& path) const {
    AcquireSRWLockShared(&lock_);
    bool ok = true;
    for (const auto& state : states_) {
        if (!state.implemented) continue;
        const auto value = state.enabled ? L"1" : L"0";
        ok = WritePrivateProfileStringW(L"Modules", std::wstring(state.name.begin(), state.name.end()).c_str(), value, path.c_str()) != FALSE && ok;
    }
    wchar_t speed[64]{};
    swprintf_s(speed, L"%.3f", speedMultiplier_.load());
    ok = WritePrivateProfileStringW(L"Settings", L"SpeedMultiplier", speed, path.c_str()) != FALSE && ok;
    wchar_t level[32]{};
    swprintf_s(level, L"%u", minLevel_.load());
    ok = WritePrivateProfileStringW(L"Settings", L"MinLevel", level, path.c_str()) != FALSE && ok;
    swprintf_s(level, L"%u", spoofedLevel_.load());
    ok = WritePrivateProfileStringW(L"Settings", L"SpoofedLevel", level, path.c_str()) != FALSE && ok;
    swprintf_s(level, L"%d", spectatePlayerId_.load());
    ok = WritePrivateProfileStringW(L"Settings", L"SpectatePlayerId", level, path.c_str()) != FALSE && ok;
    swprintf_s(level, L"%d", spoofedVersion_.load());
    ok = WritePrivateProfileStringW(L"Settings", L"SpoofedVersion", level, path.c_str()) != FALSE && ok;
    swprintf_s(level, L"%d", anticheat_.load() ? 1 : 0);
    ok = WritePrivateProfileStringW(L"Settings", L"Anticheat", level, path.c_str()) != FALSE && ok;
    swprintf_s(level, L"%d", useModdedProtocol_.load() ? 1 : 0);
    ok = WritePrivateProfileStringW(L"Settings", L"UseModdedProtocol", level, path.c_str()) != FALSE && ok;
    swprintf_s(level, L"%d", spoofedPlatform_.load());
    ok = WritePrivateProfileStringW(L"Settings", L"SpoofedPlatform", level, path.c_str()) != FALSE && ok;
    ReleaseSRWLockShared(&lock_);
    return ok;
}

void FeatureState::SetSpeedMultiplier(float value) noexcept {
    if (value < 0.1f) value = 0.1f;
    if (value > 10.0f) value = 10.0f;
    speedMultiplier_.store(value);
}
} // namespace hydra
