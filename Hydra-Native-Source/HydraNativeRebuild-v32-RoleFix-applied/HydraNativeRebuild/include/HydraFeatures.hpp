#pragma once
#include "HydraRuntime.hpp"
#include "BotWatchlist.hpp"
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace hydra {

struct ModuleInfo {
    const char* category;
    const char* name;
    bool defaultEnabled;
    bool implemented;
    const char* note;
};

struct RoutineInfo {
    const char* name;
    bool defaultEnabled;
    bool implemented;
    const char* note;
};

struct PlayerChoice {
    std::int32_t clientId{};
    std::uint8_t playerId{};
    std::wstring playerName;
    std::wstring puid;
    std::wstring friendCode;
    std::wstring watchlistNote;
    bool watchlisted{};
    std::wstring matchedBy;
    float worldX{}, worldY{};
    bool hasWorldPosition{};
    bool isDead{};
};

struct ReplayPlayerPoint {
    std::uint8_t playerId{};
    float worldX{}, worldY{};
    bool hasWorldPosition{};
};

struct ReplayFrame {
    std::uint64_t timestampMs{};
    float localX{}, localY{};
    std::vector<ReplayPlayerPoint> players;
};

const std::vector<ModuleInfo>& ModuleCatalog();
const std::vector<RoutineInfo>& RoutineCatalog();

class FeatureState {
public:
    void InitializeDefaults();
    bool IsEnabled(const char* name) const;
    bool SetEnabled(const char* name, bool enabled);
    bool IsImplemented(const char* name) const;
    // HydraNative.ini [Hooks] Disabled=* (every hook) or Disabled=Type::Method,Type::Method (troubleshooting).
    bool AllHooksDisabled() const noexcept { return allHooksDisabled_; }
    // Validation of other players' RPC / game-data messages. Off by default; it has no module of its own.
    bool AnticheatEnabled() const noexcept { return anticheat_.load(); }
    void SetAnticheatEnabled(bool value) noexcept { anticheat_.store(value); }
    bool IsHookDisabled(const std::string& typeAndMethod) const;
    void SetPlayerChoices(std::vector<PlayerChoice> choices);
    std::vector<PlayerChoice> GetPlayerChoices() const;
    void SetLocalWorldPosition(float x, float y, bool valid);
    bool GetLocalWorldPosition(float& x, float& y) const;
    void SetPrivateOrLocalSession(bool value) noexcept { privateOrLocalSession_.store(value); }
    bool IsPrivateOrLocalSession() const noexcept { return privateOrLocalSession_.load(); }
    void SetClearReplayAfterMeeting(bool value) noexcept { clearReplayAfterMeeting_.store(value); }
    void SetMeetingActive(bool value) noexcept {
        const bool previous = meetingActive_.exchange(value);
        if (previous && !value && clearReplayAfterMeeting_.load()) ClearReplayFrames();
    }
    bool IsMeetingActive() const noexcept { return meetingActive_.load(); }
    void RecordReplayFrame(std::uint64_t timestampMs);
    std::vector<ReplayFrame> GetReplayFrames() const;
    void ClearReplayFrames();
    // Menu -> game thread: index into kRoleChoices of the local role to apply (-1 = none).
    void QueueRoleChange(std::int32_t index) noexcept { pendingRole_.store(index); }
    std::int32_t TakeRoleChange() noexcept { return pendingRole_.exchange(-1); }
    void SetAssignedRole(std::int32_t index) noexcept { assignedRole_.store(index); }
    std::int32_t AssignedRole() const noexcept { return assignedRole_.load(); }
    bool QueueHostKick(std::int32_t clientId, bool ban) noexcept {
        if (clientId < 0 || clientId > 65535) return false;
        std::int32_t expected = -1;
        if (!pendingKick_.compare_exchange_strong(expected, clientId * 2 + (ban ? 1 : 0))) return false;
        return true;
    }
    bool TakeHostKick(std::int32_t& clientId, bool& ban) noexcept {
        const std::int32_t v = pendingKick_.exchange(-1);
        if (v < 0) return false;
        clientId = v / 2; ban = (v & 1) != 0; return true;
    }
    bool QueueNormalVotekick(std::int32_t clientId) noexcept;
    bool TakeNormalVotekick(std::int32_t& clientId) noexcept;
    bool QueueWatchlistModeration(std::int32_t clientId) noexcept;
    bool TakeWatchlistModeration(std::int32_t& clientId) noexcept;
    bool LoadBotInfo(const std::wstring& path, std::string& error);
    bool AddBotInfo(const std::wstring& puid, const std::wstring& friendCode,
                    const std::wstring& note, std::string& error);
    bool MatchBotInfo(const std::wstring& puid, const std::wstring& friendCode,
                      BotInfoEntry* result = nullptr, const char** matchedBy = nullptr) const;
    std::size_t BotInfoCount() const;
    bool QueueLobbyTimerExtension() noexcept;
    bool TakeLobbyTimerExtension() noexcept;
    bool QueueMurderRequest(std::int32_t clientId) noexcept;
    bool TakeMurderRequest(std::int32_t& clientId) noexcept;
    void SetHudSabotage(std::uint8_t v) noexcept { hudSabotage_.store(v); }
    std::uint8_t HudSabotage() const noexcept { return hudSabotage_.load(); }
    void QueueFixAll() noexcept { pendingFixAll_.store(true); }
    void QueueUnlockDoors() noexcept { pendingUnlockDoors_.store(true); }
    bool TakeFixAll() noexcept { return pendingFixAll_.exchange(false); }
    bool TakeUnlockDoors() noexcept { return pendingUnlockDoors_.exchange(false); }
    bool QueueSabotageRequest(std::int32_t systemType, std::uint8_t amount) noexcept;
    bool TakeSabotageRequest(std::int32_t& systemType, std::uint8_t& amount) noexcept;
    bool Load(const std::wstring& path);
    bool Save(const std::wstring& path) const;
    float SpeedMultiplier() const noexcept { return speedMultiplier_.load(); }
    void SetSpeedMultiplier(float value) noexcept;
    std::uint32_t MinLevel() const noexcept { return minLevel_.load(); }
    void SetMinLevel(std::uint32_t value) noexcept { minLevel_.store(value); }
    std::uint32_t SpoofedLevel() const noexcept { return spoofedLevel_.load(); }
    void SetSpoofedLevel(std::uint32_t value) noexcept { spoofedLevel_.store(value > 200 ? 200 : (value < 1 ? 1 : value)); }
    std::int32_t SpectatePlayerId() const noexcept { return spectatePlayerId_.load(); }
    void SetSpectatePlayerId(std::int32_t value) noexcept { spectatePlayerId_.store(value < -1 ? -1 : (value > 254 ? 254 : value)); }
    std::int32_t SpoofedVersion() const noexcept { return spoofedVersion_.load(); }
    void SetSpoofedVersion(std::int32_t value) noexcept { spoofedVersion_.store(value < 0 ? 0 : (value > 100000 ? 100000 : value)); }
    bool UseModdedProtocol() const noexcept { return useModdedProtocol_.load(); }
    void SetUseModdedProtocol(bool value) noexcept { useModdedProtocol_.store(value); }
    std::int32_t SpoofedPlatform() const noexcept { return spoofedPlatform_.load(); }
    void SetSpoofedPlatform(std::int32_t value) noexcept { spoofedPlatform_.store(value < -1 ? -1 : (value > 10 ? 10 : value)); }
private:
    struct State { std::string name; bool enabled; bool implemented; };
    std::vector<State> states_;
    std::vector<PlayerChoice> playerChoices_;
    std::vector<ReplayFrame> replayFrames_;
    float localWorldX_{}, localWorldY_{};
    bool localWorldValid_{};
    std::atomic_bool privateOrLocalSession_{false};
    std::atomic_bool meetingActive_{false};
    std::atomic_bool clearReplayAfterMeeting_{false};
    std::atomic<std::int32_t> pendingVotekickClientId_{-1};
    std::atomic<std::int32_t> pendingWatchlistModerationClientId_{-1};
    BotWatchlist botWatchlist_;
    std::atomic_bool pendingLobbyTimerExtension_{false};
    std::atomic<std::int32_t> pendingMurderClientId_{-1};
    std::atomic<std::uint8_t> hudSabotage_{3};
    // Packed (systemType | (amount << 8)); both fields are bytes, so -1 is a safe "empty" sentinel.
    std::atomic<std::int32_t> pendingSabotage_{-1};
    std::atomic<std::int32_t> pendingKick_{-1};
    std::atomic_bool pendingFixAll_{false}, pendingUnlockDoors_{false};
    std::vector<std::string> disabledHooks_;   // lower-case "type::method"
    bool allHooksDisabled_{};
    std::atomic_bool anticheat_{false};
    std::atomic<std::int32_t> pendingRole_{-1};
    std::atomic<std::int32_t> assignedRole_{0};
    mutable SRWLOCK lock_ = SRWLOCK_INIT;
    std::atomic<float> speedMultiplier_{1.0f};
    std::atomic<std::uint32_t> minLevel_{20};
    std::atomic<std::uint32_t> spoofedLevel_{200};
    std::atomic<std::int32_t> spectatePlayerId_{-1};
    std::atomic<std::int32_t> spoofedVersion_{0}; // 0 means use the game's current broadcast version
    std::atomic_bool useModdedProtocol_{false};
    std::atomic<std::int32_t> spoofedPlatform_{-1}; // -1 preserves the platform detected by the game
};

// Roles the menu can apply to the local player. enumName is the field name inside AmongUs.GameOptions.RoleTypes,
// so the numeric value is read from the game instead of being hard-coded.
struct RoleChoice { const wchar_t* label; const char* enumName; };
inline constexpr RoleChoice kRoleChoices[] = {
    {L"Impostor (kill, vent, sabotage)", "Impostor"}, {L"Shapeshifter", "Shapeshifter"}, {L"Phantom", "Phantom"},
    {L"Crewmate", "Crewmate"}, {L"Engineer (vent)", "Engineer"}, {L"Scientist", "Scientist"},
    {L"Noisemaker", "Noisemaker"}, {L"Tracker", "Tracker"}};
inline constexpr int kRoleChoiceCount = static_cast<int>(sizeof(kRoleChoices) / sizeof(kRoleChoices[0]));

class FeatureHooks {
public:
    bool Install(Il2CppRuntime& runtime, MethodPointerHooks& hooks, FeatureState& state,
                 std::string& error);
    void Reset() noexcept;
    void Tick();
    void SyncHooks();   // installs a hook while any module that uses it is on, removes it afterwards
    bool FullyLoaded() const noexcept { return fullyLoaded_.load(); }
private:
    static void* __fastcall CoStartGame(void* self, const void* method);
    static void __fastcall GameStart(void* self, const void* method);
    static void __fastcall ReportDeadBody(void* self, void* target, const void* method);
    static void __fastcall RpcEndGame(void* self, std::int32_t reason, bool showAd, const void* method);
    static void __fastcall CheckSporeTrigger(void* self, void* mushroom, const void* method);
    static void __fastcall CheckUseZipline(void* self, void* target, void* zipline, bool fromTop, const void* method);
    static bool __fastcall CanBan(void* self, const void* method);
    static bool __fastcall GetAnonymousVotes(void* self, const void* method);
    static std::int32_t __fastcall GetCrewmateLeadTime(void* self, const void* method);
    static float __fastcall GetTrueSpeed(void* self, const void* method);
    static std::int32_t __fastcall GetBanMinutesLeft(void* self, const void* method);
    static bool __fastcall GetCanMove(void* self, const void* method);
    static void __fastcall SetVisible(void* self, bool visible, const void* method);
    static void __fastcall SetChatVisible(void* self, bool visible, const void* method);
    static void __fastcall MatchInfoUpdate(void* self, const void* method);
    static void __fastcall ShowDisconnectNotification(void* self, void* playerName, std::int32_t reason, const void* method);
    static void __fastcall ValidateStat(void* self, std::int32_t stat, const void* method);
    static void* __fastcall PlayShhhAnimation(void* self, const void* method);
    static void __fastcall PlayerControlHandleRpc(void* self, std::uint8_t callId, void* reader, const void* method);
    static void __fastcall PlayerPhysicsHandleRpc(void* self, std::uint8_t callId, void* reader, const void* method);
    static void __fastcall VoteBanSystemHandleRpc(void* self, std::uint8_t callId, void* reader, const void* method);
    static void __fastcall MeetingCastVote(void* self, std::uint8_t sourcePlayerId, std::uint8_t suspectPlayerId, const void* method);
    static void __fastcall MeetingDeserialize(void* self, void* reader, bool initialState, const void* method);
    static void __fastcall HandleGameData(void* self, void* parentReader, const void* method);
    static void __fastcall ShipStatusHandleRpc(void* self, std::uint8_t callId, void* reader, const void* method);
    static void __fastcall MeetingHudHandleRpc(void* self, std::uint8_t callId, void* reader, const void* method);
    static void __fastcall CustomNetworkTransformHandleRpc(void* self, std::uint8_t callId, void* reader, const void* method);
    static std::uint32_t __fastcall ReadPackedUInt32(void* self, const void* method);
    static void __fastcall CloseDoorsOfType(void* self, std::int32_t room, const void* method);
    static void __fastcall LadderSetDestinationCooldown(void* self, const void* method);
    static void __fastcall ZiplineResetTarget(void* self, void* player, const void* method);
    static void __fastcall CmdCheckShapeshift(void* self, void* target, bool shouldAnimate, const void* method);
    static void __fastcall CmdCheckRevertShapeshift(void* self, bool shouldAnimate, const void* method);
    static void __fastcall ChatAdd(void* self, void* sourcePlayer, void* chatText, bool censor, const void* method);
    static void __fastcall TurnOnProtection(void* self, bool visible, std::uint8_t colorId,
                                            std::uint8_t guardianPlayerId, const void* method);
    static void __fastcall SetLevel(void* self, std::uint32_t level, const void* method);
    static void __fastcall PerformVentOp(void* self, std::uintptr_t playerId, std::uintptr_t operation,
                                         std::uintptr_t ventId, void* sequenceBuffer, const void* method);
    static void __fastcall SetEndpoint(void* self, void* address, std::uintptr_t port, bool dtls, const void* method);
    static void __fastcall MurderPlayer(void* self, void* target, std::int32_t resultFlags, const void* method);
    static void __fastcall SabotageButtonDoClick(void* self, const void* method);
    static void __fastcall KillButtonDoClick(void* self, const void* method);
    static void __fastcall VentilationUpdate(std::int32_t op, std::int32_t ventId, const void* method);
    static void __fastcall VentButtonDoClick(void* self, const void* method);
    static bool __fastcall CanUseSabotage(void* self, const void* method);
    static void __fastcall HudManagerUpdate(void* self, const void* method);
    static void __fastcall ShipRpcUpdateSystem(void* self, std::int32_t systemType, std::uint8_t amount, const void* method);
    static float __fastcall VentCanUse(void* self, void* playerData, bool* canUse, bool* couldUse, const void* method);
    static void __fastcall RpcSetLevel(void* self, std::uint32_t level, const void* method);
    static void __fastcall EmergencyMinigameBegin(void* self, void* task, const void* method);
    static void* __fastcall HandleGameDataInner(void* self, void* reader, std::int32_t msgNum, const void* method);
    static bool __fastcall GetVisualTasksNormal(void* self, const void* method);
    static bool __fastcall GetVisualTasksHnS(void* self, const void* method);
    static void __fastcall CmdCheckAppear(void* self, bool shouldAnimate, const void* method);
    static void __fastcall PlatformSerialize(void* self, void* writer, const void* method);
    static std::int32_t __fastcall GetBroadcastVersion(const void* method);
    static bool __fastcall IsVersionModded(const void* method);

    bool IsFreePlayGame() const;
    bool DoCrewmateKill();
    bool DoCrewmateVent();
    void* lastVent_{};
    void PollHotkeys();
    void ApplyImmortality();
    void SendImmortalVent(bool enter);
    void ApplyImpostorNames();
    bool MeetingActive();
    bool meetingWasActive_{};
    void* FindKillTarget(void* local, void* role);
    bool OpenSabotageMap();
    bool MapSabotageTarget(std::uint8_t target, std::int32_t& system, std::uint8_t& amount);
    void ApplyHudOverrides(void* hud);     // crewmate vent / sabotage / kill HUD, every frame
    void CleanupHudOverrides();
    bool ForceRoleFlag(void* role, const char* field, void** trackedRole, bool* forced);
    void ReleaseRoleFlag(void* currentRole, const char* field, void** trackedRole, bool* forced);
    bool ComputeVentUsability(void* vent, void* localPlayer, float& distance, bool& usable);
    void LogCapabilityProbe();
    void ProcessRoleChange();
    void ApplyLocalRole(const char* enumName, bool anywhere = false);
    void ApplyAssignRoles();
    bool assignShipSeen_{};
    unsigned long long assignAtMs_{};
    bool IsHost() const;
    bool IsOnlineGame() const;
    bool IsPrivateOrLocalGame() const;
    bool ShouldValidateRpcFrom(void* sourcePlayer) const;
    bool ReadByte(void* reader, std::uint8_t& value) const;
    bool ReadPackedUInt(void* reader, std::uint32_t& value) const;
    bool ReadPackedInt(void* reader, std::int32_t& value) const;
    bool ReadInt32(void* reader, std::int32_t& value) const;
    bool ReadUInt32(void* reader, std::uint32_t& value) const;
    bool ReadBoolean(void* reader, bool& value) const;
    bool ReadSByte(void* reader, std::int8_t& value) const;
    bool ReadString(void* reader, std::wstring& value) const;
    bool IsHideAndSeek() const;
    bool IsInLobby() const;
    bool IsPlayerDead(void* player) const;
    bool IsPlayerImpostor(void* player) const;
    bool IsVanillaAnticheatPresent() const;
    void* FindNetObjectById(void* client, std::uint32_t netId) const;
    bool PlayerCanVent(void* player) const;
    bool VisualTasksEnabled() const;
    std::int32_t CurrentMapId() const;
    bool ReadPosition(void* reader, std::int32_t& value) const;
    bool SetReadPosition(void* reader, std::int32_t value) const;
    bool BytesRemaining(void* reader, std::int32_t& value) const;
    bool SetFloatProperty(void* instance, const char* setter, float value) const;
    bool CreateGhostChatBubble(void* chatController, void* sourcePlayer, void* chatText) const;
    void SetFullbright(bool enabled) const;
    void ApplySpectatePlayer();
    void RefreshPlayerChoices();
    void LogTaskDiagnostics();
    void ProcessNormalVotekick();
    void ProcessWatchlistModeration();
    void ProcessLobbyTimerExtension();
    void ProcessMurderRequest();
    void ProcessSabotageRequest();
    void ProcessSabotageRepairs();
    void ProcessHostKick();
    void SendUpdateSystem(void* ship, std::int32_t system, std::uint8_t amount);
    void FixAllSabotages(void* ship);
    void UnlockAllDoors(void* ship);
    void RunRoutines();
    void RestoreEmergencyMeetings();
    void UpdateRealtimeVotes();
    void RenderRealtimeVotes(void* meeting);
    void ClearRealtimeVotes(void* meeting);
    void RenderOneRealtimeVote(void* meeting, std::uint8_t sourcePlayerId, std::uint8_t suspectPlayerId);

    static FeatureHooks* active_;
    Il2CppRuntime* runtime_{};
    MethodPointerHooks* hooks_{};
    FeatureState* state_{};
    std::atomic_bool fullyLoaded_{false};
    std::vector<const void*> installed_;
    struct HookEntry {
        const char* type; const char* method; void* detour; void** original;
        const char* modules;   // '|'-separated module names; "@anticheat" = the standalone anticheat switch
        const char* ns;        // namespace, only used when arity >= 0
        int arity;             // >= 0: look up by class + name + arity; -1: use the generated manifest
        int paramIndex;        // with paramType: pick the overload whose parameter at this index...
        const char* paramType; // ...has a type name containing this text (nullptr = not used)
        bool classOnly;        // true: only a method declared on the class itself, never an inherited one
        const void* methodInfo; bool installed; bool failed;
    };
    std::vector<HookEntry> hookTable_;
    void BuildHookTable();
    void* originalCoStartGame_{};
    void* originalGameStart_{};
    void* originalReportDeadBody_{};
    void* originalRpcEndGame_{};
    void* originalCheckSporeTrigger_{};
    void* originalCheckUseZipline_{};
    void* originalCanBan_{};
    void* originalGetAnonymousVotes_{};
    void* originalGetCrewmateLeadTime_{};
    void* originalGetTrueSpeed_{};
    void* originalGetBanMinutesLeft_{};
    void* originalGetCanMove_{};
    void* originalSetVisible_{};
    void* originalSetChatVisible_{};
    void* originalMatchInfoUpdate_{};
    void* originalShowDisconnectNotification_{};
    void* originalValidateStat_{};
    void* originalPlayShhhAnimation_{};
    void* originalPlayerControlHandleRpc_{};
    void* originalPlayerPhysicsHandleRpc_{};
    void* originalVoteBanSystemHandleRpc_{};
    void* originalHandleGameData_{};
    void* originalShipStatusHandleRpc_{};
    void* originalMeetingHudHandleRpc_{};
    void* originalCustomNetworkTransformHandleRpc_{};
    void* originalReadPackedUInt32_{};
    void* originalCloseDoorsOfType_{};
    void* originalLadderSetDestinationCooldown_{};
    void* originalZiplineResetTarget_{};
    void* originalCmdCheckShapeshift_{};
    void* originalCmdCheckRevertShapeshift_{};
    void* originalChatAdd_{};
    void* originalTurnOnProtection_{};
    void* originalSetLevel_{};
    void* originalRpcSetLevel_{};
    void* originalPerformVentOp_{};
    void* originalSetEndpoint_{};
    void* originalMurderPlayer_{};
    void* originalVentCanUse_{};
    void* originalSabotageDoClick_{};
    void* originalKillButtonDoClick_{};
    void* originalVentButtonDoClick_{};
    void* originalVentilationUpdate_{};
    std::int32_t ventOpEnter_{-1}, ventOpExit_{-1}, ventOpMove_{-1};
    bool immortalSent_{}, meetingEnded_{};
    void* immortalShip_{};
    void* hudInstance_{};
    bool hotkeyDown_[4]{true, true, true, true};
    void* originalHudManagerUpdate_{};
    void* originalShipRpcUpdateSystem_{};
    bool ventForced_{}, sabotageForced_{}, killForced_{};          // HUD buttons we switched on
    bool ventFlagForced_{}, killFlagForced_{};                       // role flags we switched on
    void* ventFlagRole_{};
    void* killFlagRole_{};
    bool capabilityProbeDone_{};
    std::atomic_bool privateOrLocalCached_{false};
    void* originalCanUseSabotage_{};
    void* activeSpectateTarget_{};
    bool spectateMovedCamera_{};
    bool fullbrightApplied_{};
    std::int32_t lastTaskDiagnostics_[5]{-9, -9, -9, -9, -9};
    bool realtimeVotesWasEnabled_{};
    void* realtimeVotesMeeting_{};
    void* originalMeetingCastVote_{};
    void* originalMeetingDeserialize_{};
    void* originalEmergencyMinigameBegin_{};
    void* originalHandleGameDataInner_{};
    void* originalGetVisualTasksNormal_{};
    void* originalGetVisualTasksHnS_{};
    void* originalCmdCheckAppear_{};
    void* originalPlatformSerialize_{};
    void* originalGetBroadcastVersion_{};
    void* originalIsVersionModded_{};
    bool unlimitedMeetingsWasEnabled_{};
    std::uint32_t autoTriggerSporesElapsedMs_{};
};

} // namespace hydra
