#include "HydraFeatures.hpp"
#include "HydraMethodManifest.hpp"
#include "RpcCalls.hpp"
#include <cstring>
#include <cmath>
#include <sstream>
#include <algorithm>
#include <utility>

namespace hydra {
FeatureHooks* FeatureHooks::active_ = nullptr;
static bool ReadWorldPosition(const Il2CppRuntime& runtime, void* component, float (&out)[3]);
static bool ReadScreenPosition(const Il2CppRuntime& runtime, void* camera, const float (&world)[3],
                               float clientWidth, float clientHeight, float (&out)[2]);
static bool GetUnityClientSize(float& width, float& height);

namespace {
// Logs once per call site the first time a detour actually runs, so the log proves hooks are live.
#define HYDRA_FIRST_HIT(label) do { static bool hydraSeen_ = false; if (!hydraSeen_) { hydraSeen_ = true; Log("Detour firing: " label); } } while (0)

const metadata::MethodKey* FindKey(const char* type, const char* method) {
    for (const auto& key : metadata::kHarmonyTargets) {
        if (std::strcmp(key.type, type) == 0 && std::strcmp(key.method, method) == 0 && key.token)
            return &key;
    }
    return nullptr;
}

struct Il2CppArrayView {
    void* klass;
    void* monitor;
    void* bounds;
    std::uintptr_t maxLength;
    void* vector[1];
};

void* ArrayObjectAt(void* array, std::uintptr_t index, const Il2CppRuntime& runtime) {
    if (!array || index >= runtime.ArrayLengthOf(array)) return nullptr;
    auto* view = reinterpret_cast<Il2CppArrayView*>(array);
    return view->vector[index];
}

// Token lookup with a name + arity fallback, for game builds whose metadata tokens have shifted.
const void* FindMethodCompat(const Il2CppRuntime& runtime, void* klass, std::uint32_t token, const char* name, int arity) {
    if (const void* m = runtime.FindMethod(klass, token, name, static_cast<std::uint8_t>(arity))) return m;
    return runtime.FindMethodInClass(klass, name, arity);
}

const void* Resolve(Il2CppRuntime& runtime, const char* type, const char* method, std::string& error) {
    // The metadata tokens in the manifest belong to one specific GameAssembly.dll build. When the game
    // updates, tokens shift, so try the token first and then fall back to an exact name + arity match
    // on the declaring class. Ambiguous overloads are refused rather than guessed.
    const auto* key = FindKey(type, method);
    const char* image = key ? key->image : "Assembly-CSharp.dll";
    const char* namespc = key ? key->namespc : "";
    const char* typeName = key ? key->type : type;
    const int arity = key ? static_cast<int>(key->parameterCount) : (std::strcmp(method, "HandleRpc") == 0 ? 2 : -1);
    void* klass = runtime.FindClass(image, namespc, typeName);
    if (!klass && !key) klass = runtime.FindClass(image, "InnerNet", typeName);
    if (!klass) { error = std::string("IL2CPP class not found: ") + typeName; return nullptr; }
    if (key) {
        if (const void* info = runtime.FindMethod(klass, key->token, key->method, key->parameterCount)) return info;
    }
    if (const void* info = runtime.FindMethodInClass(klass, method, arity)) {
        Log(std::string("Resolved by name (token mismatch): ") + type + "::" + method);
        return info;
    }
    error = std::string("IL2CPP method not found or ambiguous: ") + typeName + "::" + method;
    return nullptr;
}
}

bool FeatureHooks::Install(Il2CppRuntime& runtime, MethodPointerHooks& hooks, FeatureState& state,
                           std::string& error) {
    // Refuse to patch a function the compiler shared between several methods: the patch would silently change
    // every one of them (e.g. a folded "return constant" stub), not just the method we mean to hook.
    {
        hooks.SetInstallGuard([&runtime, &state](const void* methodInfo) -> std::string {
            if (state.AllHooksDisabled()) return "disabled by HydraNative.ini [Hooks] Disabled=*";
            const int sharers = runtime.CountCodeSharers(methodInfo);
            if (sharers > 0)
                return "its native code is shared with " + std::to_string(sharers) +
                       " other method(s) (compiler folded identical code); hooking it would affect unrelated game logic";
            return std::string();
        });
    }
    if (active_ && active_ != this) { error = "Only one FeatureHooks dispatcher may be installed"; return false; }
    if (!runtime.EnsureCurrentThreadAttached(error)) return false;
    active_ = this; runtime_ = &runtime; hooks_ = &hooks; state_ = &state;

    BuildHookTable();
    // Assume the game is already running when hooks are installed (AntiCrash only blocks reports during a
    // CoStartGame -> StartGame window, which the two game-start hooks track once they are installed).
    fullyLoaded_.store(true);
    SyncHooks();
    return true;
}

void FeatureHooks::BuildHookTable() {
    hookTable_.clear();
    auto add = [&](const char* type, const char* method, void* detour, void** original, const char* modules,
                   const char* ns = "", int arity = -1, int paramIndex = -1, const char* paramType = nullptr,
                   bool classOnly = false) {
        hookTable_.push_back(HookEntry{type, method, detour, original, modules, ns, arity, paramIndex, paramType,
                                       classOnly, nullptr, false, false});
    };
    auto fn = [](auto* function) { return reinterpret_cast<void*>(function); };
    add("AmongUsClient", "CoStartGame", fn(&CoStartGame), &originalCoStartGame_, "AntiCrash");
    add("GameManager", "StartGame", fn(&GameStart), &originalGameStart_, "AntiCrash");
    add("PlayerControl", "ReportDeadBody", fn(&ReportDeadBody), &originalReportDeadBody_, "AntiCrash|DisableMeetings");
    add("GameManager", "RpcEndGame", fn(&RpcEndGame), &originalRpcEndGame_, "DisableGameEnd");
    add("PlayerControl", "CheckSporeTrigger", fn(&CheckSporeTrigger), &originalCheckSporeTrigger_, "DisableSporeTriggers");
    add("PlayerControl", "CheckUseZipline", fn(&CheckUseZipline), &originalCheckUseZipline_, "DisableZipline");
    add("InnerNetClient", "CanBan", fn(&CanBan), &originalCanBan_, "BanMidGame");
    add("LogicOptionsNormal", "GetAnonymousVotes", fn(&GetAnonymousVotes), &originalGetAnonymousVotes_, "ShowAnonymousVotes");
    add("LogicOptionsHnS", "GetCrewmateLeadTime", fn(&GetCrewmateLeadTime), &originalGetCrewmateLeadTime_, "NoSeekerAnimation");
    add("PlayerPhysics", "get_TrueSpeed", fn(&GetTrueSpeed), &originalGetTrueSpeed_, "SpeedModifier");
    add("PlayerBanData", "get_BanMinutesLeft", fn(&GetBanMinutesLeft), &originalGetBanMinutesLeft_, "BypassDisconnectPenalty");
    add("PlayerControl", "get_CanMove", fn(&GetCanMove), &originalGetCanMove_, "MoveInVents");
    add("Vent", "CanUse", fn(&VentCanUse), &originalVentCanUse_, "VentAsCrewmate");
    add("PlayerControl", "set_Visible", fn(&SetVisible), &originalSetVisible_, "ShowGhosts");
    add("ChatController", "SetVisible", fn(&SetChatVisible), &originalSetChatVisible_, "AlwaysVisibleChat");
    add("MatchInfoHudButton", "Update", fn(&MatchInfoUpdate), &originalMatchInfoUpdate_, "AlwaysVisibleChat");
    add("GameData", "ShowNotification", fn(&ShowDisconnectNotification), &originalShowDisconnectNotification_, "AccurateDisconnectReason");
    add("PlayerStatsData", "ValidateStat", fn(&ValidateStat), &originalValidateStat_, "UpdateStatsFreeplay");
    add("ShhhBehaviour", "PlayAnimation", fn(&PlayShhhAnimation), &originalPlayShhhAnimation_, "SkipShhhAnimation");
    add("PlayerControl", "HandleRpc", fn(&PlayerControlHandleRpc), &originalPlayerControlHandleRpc_, "@anticheat");
    add("PlayerPhysics", "HandleRpc", fn(&PlayerPhysicsHandleRpc), &originalPlayerPhysicsHandleRpc_, "@anticheat");
    add("VoteBanSystem", "HandleRpc", fn(&VoteBanSystemHandleRpc), &originalVoteBanSystemHandleRpc_, "AntiKick|@anticheat");
    add("InnerNetClient", "HandleGameData", fn(&HandleGameData), &originalHandleGameData_, "AntiOverload");
    add("ShipStatus", "HandleRpc", fn(&ShipStatusHandleRpc), &originalShipStatusHandleRpc_, "AntiKick|BlockUnauthorizedUpdates|@anticheat");
    add("MeetingHud", "HandleRpc", fn(&MeetingHudHandleRpc), &originalMeetingHudHandleRpc_, "AntiOverload|RealtimeVotes");
    add("MeetingHud", "CastVote", fn(&MeetingCastVote), &originalMeetingCastVote_, "RealtimeVotes|VoteImmune");
    add("VentilationSystem", "Update", fn(&VentilationUpdate), &originalVentilationUpdate_, "Immortality", "", 2);
    add("MeetingHud", "Deserialize", fn(&MeetingDeserialize), &originalMeetingDeserialize_, "RealtimeVotes");
    add("CustomNetworkTransform", "HandleRpc", fn(&CustomNetworkTransformHandleRpc), &originalCustomNetworkTransformHandleRpc_, "BlockServerTeleports|@anticheat");
    add("MessageReader", "ReadPackedUInt32", fn(&ReadPackedUInt32), &originalReadPackedUInt32_, "AntiOverload");
    add("ShipStatus", "CloseDoorsOfType", fn(&CloseDoorsOfType), &originalCloseDoorsOfType_, "DisableCloseDoors");
    add("Ladder", "SetDestinationCooldown", fn(&LadderSetDestinationCooldown), &originalLadderSetDestinationCooldown_, "NoLadderCooldown");
    add("ZiplineBehaviour", "ResetTarget", fn(&ZiplineResetTarget), &originalZiplineResetTarget_, "NoZiplineCooldown");
    add("PlayerControl", "CmdCheckShapeshift", fn(&CmdCheckShapeshift), &originalCmdCheckShapeshift_, "NoShapeshiftAnimation");
    add("PlayerControl", "CmdCheckRevertShapeshift", fn(&CmdCheckRevertShapeshift), &originalCmdCheckRevertShapeshift_, "NoShapeshiftAnimation");
    add("ChatController", "AddChat", fn(&ChatAdd), &originalChatAdd_, "ChatLogger|ShowGhostMessages");
    add("PlayerControl", "TurnOnProtection", fn(&TurnOnProtection), &originalTurnOnProtection_, "ShowProtections");
    add("PlayerControl", "SetLevel", fn(&SetLevel), &originalSetLevel_, "BlockLowLevels");
    add("PlayerControl", "RpcSetLevel", fn(&RpcSetLevel), &originalRpcSetLevel_, "SpoofLevel");
    add("VentilationSystem", "PerformVentOp", fn(&PerformVentOp), &originalPerformVentOp_, "DisableVentClean");
    add("InnerNetClient", "SetEndpoint", fn(&SetEndpoint), &originalSetEndpoint_, "ForceDTLS");
    add("Constants", "GetBroadcastVersion", fn(&GetBroadcastVersion), &originalGetBroadcastVersion_, "SpoofVersion");
    add("Constants", "IsVersionModded", fn(&IsVersionModded), &originalIsVersionModded_, "SpoofVersion");
    add("PlatformSpecificData", "Serialize", fn(&PlatformSerialize), &originalPlatformSerialize_, "SpoofDevice");
    add("EmergencyMinigame", "Begin", fn(&EmergencyMinigameBegin), &originalEmergencyMinigameBegin_, "UnlimitedMeetings", "", 1);
    add("InnerNetClient", "HandleGameDataInner", fn(&HandleGameDataInner), &originalHandleGameDataInner_, "AntiOverload|@anticheat", "InnerNet", 2);
    add("LogicOptionsNormal", "GetVisualTasks", fn(&GetVisualTasksNormal), &originalGetVisualTasksNormal_, "AlwaysShowTaskAnimations", "", 0);
    add("LogicOptionsHnS", "GetVisualTasks", fn(&GetVisualTasksHnS), &originalGetVisualTasksHnS_, "AlwaysShowTaskAnimations", "", 0);
    add("PlayerControl", "CmdCheckAppear", fn(&CmdCheckAppear), &originalCmdCheckAppear_, "NoPhantomAnimation", "", 1);
    add("PlayerControl", "MurderPlayer", fn(&MurderPlayer), &originalMurderPlayer_, "AutoReportBodies", "", 2);
    // KillButton.DoClick must be the button's OWN override: a lookup that falls back to the inherited ActionButton
    // method would hook every action button (vent, use, ability...) and swallow their clicks.
    add("KillButton", "DoClick", fn(&KillButtonDoClick), &originalKillButtonDoClick_, "NoKillChecks", "", 0, -1, nullptr, true);
    add("SabotageButton", "DoClick", fn(&SabotageButtonDoClick), &originalSabotageDoClick_, "UnlockSabotageButton", "", 0, -1, nullptr, true);
    add("InfectedOverlay", "get_CanUseSabotage", fn(&CanUseSabotage), &originalCanUseSabotage_, "NoSabotageCooldown", "", 0);
    // HudManager.Update runs every frame: the game re-evaluates which HUD buttons a role gets continuously, so the
    // crewmate vent / sabotage / kill buttons are re-applied right after it (like the reference mods do).
    add("VentButton", "DoClick", fn(&VentButtonDoClick), &originalVentButtonDoClick_, "VentAsCrewmate", "", 0, -1, nullptr, true);
    add("HudManager", "Update", fn(&HudManagerUpdate), &originalHudManagerUpdate_,
        "VentAsCrewmate|UnlockSabotageButton|NoKillChecks", "", 0, -1, nullptr, true);
    // The infected-overlay map sends RpcUpdateSystem(Sabotage, <target>); a vanilla host rejects that from a
    // non-impostor or during cooldown, so it is turned into a direct system update (see MapSabotageTarget).
    add("ShipStatus", "RpcUpdateSystem", fn(&ShipRpcUpdateSystem), &originalShipRpcUpdateSystem_,
        "UnlockSabotageButton|NoSabotageCooldown", "", 2, 1, "Byte");
}

namespace {
bool AnyModuleEnabled(const FeatureState& state, const char* list) {
    for (const char* p = list; p && *p;) {
        const char* q = p;
        while (*q && *q != '|') ++q;
        const std::string token(p, q);
        if (!token.empty() && (token == "@anticheat" ? state.AnticheatEnabled() : state.IsEnabled(token.c_str())))
            return true;
        p = *q ? q + 1 : q;
    }
    return false;
}
}

void FeatureHooks::SyncHooks() {
    if (!runtime_ || !state_ || !hooks_) return;
    for (auto& entry : hookTable_) {
        const std::string name = std::string(entry.type) + "::" + entry.method;
        const bool wanted = !state_->AllHooksDisabled() && !state_->IsHookDisabled(name) &&
                            AnyModuleEnabled(*state_, entry.modules);
        if (wanted && !entry.installed && !entry.failed) {
            std::string local;
            const void* method = nullptr;
            if (entry.arity >= 0) {
                void* klass = runtime_->FindClass("Assembly-CSharp.dll", entry.ns, entry.type);
                if (entry.paramType)
                    method = klass ? runtime_->FindMethodWithParamType(klass, entry.method, entry.arity,
                                                                       static_cast<std::uint32_t>(entry.paramIndex), entry.paramType) : nullptr;
                else if (entry.classOnly)
                    method = klass ? runtime_->FindMethodInClass(klass, entry.method, entry.arity) : nullptr;
                else
                    method = klass ? runtime_->FindMethodByName(klass, entry.method, entry.arity) : nullptr;
                if (!method) local = entry.classOnly ? "IL2CPP method not declared on this class (inherited or missing)"
                                                      : "IL2CPP method not found or ambiguous";
            } else {
                method = Resolve(*runtime_, entry.type, entry.method, local);
            }
            if (!method || !hooks_->Install(method, entry.detour, entry.original, local)) {
                entry.failed = true;   // do not retry every tick; the reason is logged once
                Log("Feature hook unavailable: " + name + " (" + local + ")");
                continue;
            }
            entry.methodInfo = method;
            entry.installed = true;
            installed_.push_back(method);
            Log("Hook installed: " + name);
        } else if (!wanted && entry.installed) {
            std::string error;
            if (hooks_->Remove(entry.methodInfo, error)) {
                entry.installed = false;
                Log("Hook removed (no enabled module needs it): " + name);
            } else {
                Log("Hook removal failed for " + name + ": " + error);
                entry.failed = true;
            }
        }
    }
}

void FeatureHooks::Reset() noexcept { active_ = nullptr; runtime_ = nullptr; hooks_ = nullptr; state_ = nullptr; }

void FeatureHooks::Tick() {
    if (!runtime_ || !state_) return;
    SyncHooks();
    const bool privateOrLocal = IsPrivateOrLocalGame();
    state_->SetPrivateOrLocalSession(privateOrLocal);
    RefreshPlayerChoices();
    if (privateOrLocal && state_->IsEnabled("Replay")) state_->RecordReplayFrame(GetTickCount64());
    else state_->ClearReplayFrames();
    ProcessNormalVotekick();
    ProcessWatchlistModeration();
    ProcessLobbyTimerExtension();
    ProcessMurderRequest();
    ProcessSabotageRequest();
    ProcessSabotageRepairs();
    ProcessHostKick();
    ProcessRoleChange();
    if (state_->IsEnabled("VentAsCrewmate") || state_->IsEnabled("UnlockSabotageButton") ||
        state_->IsEnabled("NoKillChecks") || state_->IsEnabled("NoSabotageCooldown"))
        privateOrLocalCached_.store(IsPrivateOrLocalGame(), std::memory_order_release);
    {
        // Fallback: the HudManager.Update detour applies these every frame when it is installed.
        void* hud = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "HudManager", "Instance");
        if (hud) ApplyHudOverrides(hud);
    }
    CleanupHudOverrides();
    {
        // Only touch the shadow layer when the setting actually changes; forcing it every tick fights the game.
        const bool wantFullbright = state_->IsEnabled("Fullbright") || state_->IsEnabled("SpectatePlayer");
        if (wantFullbright || fullbrightApplied_) SetFullbright(wantFullbright);
        fullbrightApplied_ = wantFullbright;
    }
    LogTaskDiagnostics();
    ApplySpectatePlayer();
    ApplyImmortality();
    ApplyAssignRoles();
    UpdateRealtimeVotes();
    RunRoutines();
    const bool unlimited = state_->IsEnabled("UnlimitedMeetings");
    if (!unlimited && unlimitedMeetingsWasEnabled_) RestoreEmergencyMeetings();
    unlimitedMeetingsWasEnabled_ = unlimited;
}

// Troubleshooting aid: records the game's own task counters whenever they change, so a log shows whether
// the local player really has no tasks, what role they have, and which mode/map the game is in.
void FeatureHooks::LogTaskDiagnostics() {
    if (!runtime_) return;
    void* gameData = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "GameData", "Instance");
    void* local = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
    if (!gameData || !local) return;
    std::int32_t total = -1, completed = -1, localTasks = -1;
    runtime_->GetValueField(gameData, "TotalTasks", &total, sizeof(total));
    runtime_->GetValueField(gameData, "CompletedTasks", &completed, sizeof(completed));
    void* data = runtime_->InvokeByName(local, "get_Data", 0);
    void* tasks = data ? runtime_->GetObjectField(data, "Tasks") : nullptr;
    if (tasks) runtime_->InvokeInt(tasks, "get_Count", localTasks);
    const bool impostor = IsPlayerImpostor(local);
    void* client = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "AmongUsClient", "Instance");
    std::int32_t mode = -1;
    if (client) runtime_->GetValueField(client, "NetworkMode", &mode, sizeof(mode));
    const std::int32_t packed[5] = { total, completed, localTasks, impostor ? 1 : 0, mode };
    if (std::memcmp(packed, lastTaskDiagnostics_, sizeof(packed)) == 0) return;
    std::memcpy(lastTaskDiagnostics_, packed, sizeof(packed));
    Log("TaskDiagnostics: GameData.TotalTasks=" + std::to_string(total) + " CompletedTasks=" + std::to_string(completed) +
        " localPlayerTasks=" + std::to_string(localTasks) + " localIsImpostor=" + (impostor ? "yes" : "no") +
        " networkMode=" + std::to_string(mode) + " mapId=" + std::to_string(CurrentMapId()));
}

void FeatureHooks::RefreshPlayerChoices() {
    if (!runtime_ || !state_) return;
    void* players = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "AllPlayerControls");
    if (!players) {
        state_->SetLocalWorldPosition(0.0f, 0.0f, false);
        state_->SetPlayerChoices({});
        return;
    }

    std::int32_t count = 0;
    if (!runtime_->InvokeInt(players, "get_Count", count) || count < 0 || count > 32) {
        state_->SetLocalWorldPosition(0.0f, 0.0f, false);
        state_->SetPlayerChoices({});
        return;
    }

    void* localPlayer = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
    std::int32_t localOwnerId = -1;
    if (localPlayer) runtime_->GetValueField(localPlayer, "OwnerId", &localOwnerId, sizeof(localOwnerId));

    const bool allowLocalTelemetry = state_->IsPrivateOrLocalSession();
    float localPosition[3]{};
    const bool localPositionValid = allowLocalTelemetry && localPlayer && ReadWorldPosition(*runtime_, localPlayer, localPosition);
    float clientWidth = 0.0f, clientHeight = 0.0f;
    void* camera = nullptr;
    if (allowLocalTelemetry && GetUnityClientSize(clientWidth, clientHeight)) {
        void* cameraClass = runtime_->FindClass("UnityEngine.CoreModule.dll", "UnityEngine", "Camera");
        const void* getMain = cameraClass ? runtime_->FindMethodByName(cameraClass, "get_main", 0) : nullptr;
        camera = getMain ? runtime_->Invoke(getMain, nullptr, nullptr) : nullptr;
        if (!camera) LogOnce("ESP: UnityEngine.Camera.main unavailable; screen-space ESP is disabled for this game build");
    }
    state_->SetLocalWorldPosition(localPosition[0], localPosition[1], localPositionValid);

    std::vector<PlayerChoice> snapshot;
    snapshot.reserve(static_cast<std::size_t>(count));
    for (std::int32_t i = 0; i < count; ++i) {
        void* indexArgs[] = { &i };
        void* player = runtime_->InvokeByName(players, "get_Item", 1, indexArgs);
        if (!player || player == localPlayer) continue;

        std::int32_t ownerId = -1;
        std::uint8_t playerId = 255;
        if (!runtime_->GetValueField(player, "OwnerId", &ownerId, sizeof(ownerId)) ||
            !runtime_->GetValueField(player, "PlayerId", &playerId, sizeof(playerId)) ||
            ownerId < 0 || ownerId > 65535 || ownerId == localOwnerId) continue;

        void* data = runtime_->InvokeByName(player, "get_Data", 0);
        if (!data) continue;
        bool disconnected = false;
        if (runtime_->GetValueField(data, "Disconnected", &disconnected, sizeof(disconnected)) && disconnected) continue;
        void* nameObject = runtime_->InvokeByName(data, "get_PlayerName", 0);
        std::wstring name = nameObject ? runtime_->ReadString(nameObject) : L"Unknown player";
        if (name.empty()) name = L"Unknown player";

        // Hydra's source reads NetworkedPlayerInfo.Puid and FriendCode. These
        // fields are used as identifiers; display names are deliberately not
        // used for watchlist matching because names can be changed or spoofed.
        void* puidObject = runtime_->GetObjectField(data, "Puid");
        void* friendCodeObject = runtime_->GetObjectField(data, "FriendCode");
        std::wstring puid = puidObject ? runtime_->ReadString(puidObject) : L"";
        std::wstring friendCode = friendCodeObject ? runtime_->ReadString(friendCodeObject) : L"";
        BotInfoEntry matchedEntry{};
        const char* matchedBy = nullptr;
        const bool watchlisted = state_->MatchBotInfo(puid, friendCode, &matchedEntry, &matchedBy);
        std::wstring note;
        if (!matchedEntry.note.empty()) {
            const int needed = MultiByteToWideChar(CP_UTF8, 0, matchedEntry.note.data(),
                static_cast<int>(matchedEntry.note.size()), nullptr, 0);
            if (needed > 0) {
                note.resize(static_cast<std::size_t>(needed));
                MultiByteToWideChar(CP_UTF8, 0, matchedEntry.note.data(),
                    static_cast<int>(matchedEntry.note.size()), note.data(), needed);
            }
        }
        PlayerChoice choice{};
        choice.clientId = ownerId;
        choice.playerId = playerId;
        choice.playerName = std::move(name);
        choice.puid = std::move(puid);
        choice.friendCode = std::move(friendCode);
        choice.watchlistNote = std::move(note);
        choice.watchlisted = watchlisted;
        bool isDead = false;
        runtime_->GetValueField(data, "IsDead", &isDead, sizeof(isDead));
        choice.isDead = isDead;
        float worldPosition[3]{};
        choice.hasWorldPosition = allowLocalTelemetry && ReadWorldPosition(*runtime_, player, worldPosition);
        if (choice.hasWorldPosition) {
            choice.worldX = worldPosition[0];
            choice.worldY = worldPosition[1];
            float screenPosition[2]{};
            choice.hasScreenPosition = camera && ReadScreenPosition(*runtime_, camera, worldPosition,
                clientWidth, clientHeight, screenPosition);
            if (choice.hasScreenPosition) {
                choice.screenX = screenPosition[0];
                choice.screenY = screenPosition[1];
            }
        }
        if (matchedBy) choice.matchedBy = (std::strcmp(matchedBy, "PUID") == 0) ? L"PUID" : L"friend code";
        snapshot.push_back(std::move(choice));
    }
    state_->SetPlayerChoices(std::move(snapshot));
}

void FeatureHooks::ProcessNormalVotekick() {
    if (!runtime_ || !state_) return;
    std::int32_t clientId = -1;
    if (!state_->TakeNormalVotekick(clientId)) return;

    // Use the same built-in VoteBanSystem.CmdAddVote call used by Hydra's
    // original PlayersSection. This submits one ordinary vote; it is not a
    // direct ban command and never bypasses host/server authority.
    if (!IsOnlineGame() || !IsInLobby()) {
        Log("Votekick ignored: the built-in vote-ban system is only available in an online lobby");
        return;
    }

    const auto players = state_->GetPlayerChoices();
    const auto target = std::find_if(players.begin(), players.end(), [clientId](const PlayerChoice& p) {
        return p.clientId == clientId;
    });
    if (target == players.end()) {
        Log("Votekick ignored: selected client is no longer in the lobby");
        return;
    }

    void* voteSystem = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "VoteBanSystem", "Instance");
    void* voteClass = runtime_->FindClass("Assembly-CSharp.dll", "", "VoteBanSystem");
    const void* method = voteClass ? FindMethodCompat(*runtime_, voteClass, 0x06001457u, "CmdAddVote", 1) : nullptr;
    if (!voteSystem || !method) {
        Log("Votekick failed: VoteBanSystem.Instance or CmdAddVote was not found in this game build");
        return;
    }

    void* args[] = { &clientId };
    std::string error;
    runtime_->Invoke(method, voteSystem, args, &error);
    if (!error.empty()) {
        Log("Votekick failed: " + error);
        return;
    }
    Log("Submitted one normal in-game votekick vote for client " + std::to_string(clientId));
}

void FeatureHooks::ProcessWatchlistModeration() {
    if (!runtime_ || !state_) return;
    std::int32_t clientId = -1;
    if (!state_->TakeWatchlistModeration(clientId)) return;
    if (!IsOnlineGame() || !IsInLobby()) {
        Log("Bot watchlist moderation ignored: join an online lobby first");
        return;
    }

    const auto players = state_->GetPlayerChoices();
    const auto target = std::find_if(players.begin(), players.end(), [clientId](const PlayerChoice& player) {
        return player.clientId == clientId;
    });
    if (target == players.end() || !target->watchlisted) {
        Log("Bot watchlist moderation cancelled: the player is no longer present or no longer matches botinfo.txt");
        return;
    }

    if (!IsHost()) {
        if (state_->QueueNormalVotekick(clientId)) {
            Log("Bot watchlist match: you are not the host, so one normal in-game votekick vote was submitted instead of a direct ban");
        } else {
            Log("Bot watchlist match: votekick could not be queued");
        }
        return;
    }

    void* client = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "AmongUsClient", "Instance");
    bool canBan = false;
    if (!client || !runtime_->InvokeBool(client, "CanBan", canBan) || !canBan) {
        Log("Bot watchlist ban rejected: Among Us reports that this client cannot ban players");
        return;
    }

    // Use the game's ordinary host-authorized InnerNetClient.KickPlayer(clientId, ban)
    // path. No RPC is forged and no non-host ban authority is added.
    void* innerNetClass = runtime_->FindClass("Assembly-CSharp.dll", "InnerNet", "InnerNetClient");
    const void* kickPlayer = innerNetClass ? runtime_->FindMethodByName(innerNetClass, "KickPlayer", 2) : nullptr;
    if (!kickPlayer) {
        Log("Bot watchlist ban failed: InnerNetClient.KickPlayer(int, bool) was not found");
        return;
    }
    bool ban = true;
    void* args[] = { &clientId, &ban };
    std::string error;
    runtime_->Invoke(kickPlayer, client, args, &error);
    if (!error.empty()) {
        Log("Bot watchlist ban failed: " + error);
    } else {
        Log("Host issued the game's normal ban for a botinfo.txt match (client " + std::to_string(clientId) + ")");
    }
}

void FeatureHooks::ProcessLobbyTimerExtension() {
    if (!runtime_ || !state_ || !state_->TakeLobbyTimerExtension()) return;
    if (!state_->IsEnabled("ExtendLobbyTimer")) {
        Log("Lobby timer extension ignored: module is disabled");
        return;
    }
    if (!IsHost()) {
        Log("Lobby timer extension rejected: Among Us requires the lobby host");
        return;
    }
    if (!IsOnlineGame() || !IsInLobby()) {
        Log("Lobby timer extension rejected: join an online lobby first");
        return;
    }

    void* lobby = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "LobbyBehaviour", "Instance");
    void* lobbyClass = runtime_->FindClass("Assembly-CSharp.dll", "", "LobbyBehaviour");
    const void* method = lobbyClass ? FindMethodCompat(*runtime_, lobbyClass, 0x06001FC0u, "RpcExtendLobbyTimer", 0) : nullptr;
    if (!lobby || !method) {
        Log("Lobby timer extension failed: LobbyBehaviour.RpcExtendLobbyTimer was not found");
        return;
    }
    std::string error;
    runtime_->Invoke(method, lobby, nullptr, &error);
    if (!error.empty()) Log("Lobby timer extension failed: " + error);
    else Log("Requested the normal in-game lobby timer extension (host-only; server availability applies)");
}

void FeatureHooks::ProcessMurderRequest() {
    if (!runtime_ || !state_) return;
    std::int32_t clientId = -1;
    if (!state_->TakeMurderRequest(clientId)) return;

    if (!(IsOnlineGame() || IsFreePlayGame())) {
        Log("Murder action rejected: no active online match or practice session");
        return;
    }
    const bool privateOrLocal = IsPrivateOrLocalGame();

    const auto choices = state_->GetPlayerChoices();
    const auto selected = std::find_if(choices.begin(), choices.end(), [clientId](const PlayerChoice& item) {
        return item.clientId == clientId;
    });
    if (selected == choices.end()) {
        Log("Murder action cancelled: selected player is no longer in the live player list");
        return;
    }

    void* localPlayer = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
    void* players = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "AllPlayerControls");
    if (!localPlayer || !players) {
        Log("Murder action failed: local player or live player collection is unavailable");
        return;
    }

    void* gameManagerClass = runtime_->FindClass("Assembly-CSharp.dll", "", "GameManager");
    const void* getInstance = gameManagerClass ? runtime_->FindMethodByName(gameManagerClass, "get_Instance", 0) : nullptr;
    void* gameManager = getInstance ? runtime_->Invoke(getInstance, nullptr, nullptr) : nullptr;
    bool gameStarted = false;
    if (!gameManager || !runtime_->InvokeBool(gameManager, "get_GameHasStarted", gameStarted) || !gameStarted) {
        Log("Murder action rejected: the game must have started");
        return;
    }
    if (runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "MeetingHud", "Instance") && MeetingActive()) {
        Log("Murder action rejected: kills are unavailable during a meeting");
        return;
    }
    if (IsPlayerDead(localPlayer)) {
        Log("Murder action rejected: the local player is dead");
        return;
    }

    std::int32_t count = 0;
    if (!runtime_->InvokeInt(players, "get_Count", count) || count < 0 || count > 32) {
        Log("Murder action failed: could not read the live player collection");
        return;
    }

    void* target = nullptr;
    for (std::int32_t i = 0; i < count; ++i) {
        void* args[] = { &i };
        void* candidate = runtime_->InvokeByName(players, "get_Item", 1, args);
        std::int32_t candidateClientId = -1;
        if (candidate && runtime_->GetValueField(candidate, "OwnerId", &candidateClientId, sizeof(candidateClientId)) &&
            candidateClientId == clientId) {
            target = candidate;
            break;
        }
    }
    if (!target || target == localPlayer) {
        Log("Murder action cancelled: selected player could not be revalidated");
        return;
    }

    void* targetData = runtime_->InvokeByName(target, "get_Data", 0);
    bool disconnected = true;
    bool targetDead = true;
    if (!targetData ||
        !runtime_->GetValueField(targetData, "Disconnected", &disconnected, sizeof(disconnected)) ||
        !runtime_->GetValueField(targetData, "IsDead", &targetDead, sizeof(targetDead)) ||
        disconnected || targetDead) {
        Log("Murder action cancelled: target is disconnected, dead, or has incomplete player data");
        return;
    }

    // Public/official lobbies must retain vanilla role and server authorization:
    // only the actual Impostor may submit the game's CmdCheckMurder request.
    // The private/local branch retains the original Hydra permission paths.
    const bool localIsImpostor = IsPlayerImpostor(localPlayer);
    if (!privateOrLocal) {
        if (!localIsImpostor) {
            Log("Public-lobby murder rejected: only the actual Impostor may submit CheckMurder");
            return;
        }
        void* args[] = { target };
        std::string error;
        runtime_->InvokeByName(localPlayer, "CmdCheckMurder", 1, args, &error);
        if (!error.empty()) Log("Public-lobby murder CheckMurder failed: " + error);
        else Log("Public-lobby murder submitted through the game's normal CmdCheckMurder path for client " + std::to_string(clientId));
        return;
    }

    // In private/local sessions, preserve the original PlayersSection::AttemptMurder permission branches.
    // Host authority or a server without vanilla anti-cheat uses the normal RPC;
    // otherwise the ordinary CheckMurder path is available only to impostors.
    if (IsHost() || !IsVanillaAnticheatPresent()) {
        bool didSucceed = true;
        void* args[] = { target, &didSucceed };
        std::string error;
        runtime_->InvokeByName(localPlayer, "RpcMurderPlayer", 2, args, &error);
        if (!error.empty()) Log("Murder action RPC failed: " + error);
        else Log("Murder action sent through the game's normal RpcMurderPlayer path for client " + std::to_string(clientId));
        return;
    }

    if (!localIsImpostor) {
        Log("Murder action rejected: on vanilla anti-cheat servers, only an impostor may use CheckMurder");
        return;
    }

    void* args[] = { target };
    std::string error;
    runtime_->InvokeByName(localPlayer, "CmdCheckMurder", 1, args, &error);
    if (!error.empty()) Log("Murder action CheckMurder failed: " + error);
    else Log("Murder action submitted through the game's normal CmdCheckMurder path for client " + std::to_string(clientId));
}

// UnlockSabotageButton / NoSabotageCooldown: unlike the murder and vent actions
// above, this is not restricted to private/local games, matching the original
// Hydra source (both modules default to enabled-by-default with no lobby
// guard in the supplied inventory). It calls the game's own RpcUpdateSystem
// directly on the local ShipStatus instance (metadata token 0x06002BEC),
// instead of trying to re-enable the vanilla SabotageButton GameObject, since
// the button only exists on the Impostor HUD and faking its presence for a
// crewmate is not covered by the supplied metadata.
//
// Caveats, matching the project's own "parity gap" disclosures elsewhere:
//  - The "amount" byte's meaning is system-specific and is not documented in
//    the supplied metadata dump, so it is passed through from the menu as a
//    raw value rather than guessed here.
//  - ShipStatus::HandleRpc(UpdateSystem) on the receiving side normally
//    revalidates sabotage permission (see rpc_validation_inventory.csv), so
//    an unmodified host may simply ignore this call when the sender is not
//    the host and not an impostor; it is most reliably effective when you
//    are host yourself.
// ---- cancel sabotages / unlock doors (original Hydra Sabotage.FixSabotage / UnlockDoor) -----------------------------
// MeetingHud.Instance can keep pointing at the destroyed meeting object after it closes, which made every
// "is a meeting running" check stay true and switch the crewmate buttons off for good. Only count a meeting
// whose object is still alive and enabled (a destroyed Unity object throws on the call, which counts as "no").
bool FeatureHooks::MeetingActive() {
    void* meeting = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "MeetingHud", "Instance");
    bool active = false;
    if (meeting) {
        std::string error;
        void* gameObject = runtime_->InvokeByName(meeting, "get_gameObject", 0, nullptr, &error);
        if (gameObject && error.empty()) {
            if (!runtime_->InvokeBool(gameObject, "get_activeInHierarchy", active)) active = false;
        }
    }
    if (active != meetingWasActive_) {
        if (!active) meetingEnded_ = true;
        meetingWasActive_ = active;
        Log(active ? "Meeting detected: crewmate HUD overrides paused" : "Meeting over: crewmate HUD overrides resumed");
    }
    return active;
}

// ---- Immortality (original Hydra): tell the server we are inside a vent that does not exist -----------------------
// The server decides whether a kill is valid from the VentilationSystem, so a permanent "Enter vent 50" makes
// kill checks against us fail. Our client's real vent operations are blocked while it is on (as in the original).
constexpr std::int32_t kImmortalVentId = 50;

void __fastcall FeatureHooks::VentilationUpdate(std::int32_t op, std::int32_t ventId, const void* method) {
    HYDRA_FIRST_HIT("VentilationUpdate");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(std::int32_t, std::int32_t, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalVentilationUpdate_) : nullptr;
    if (p && p->state_->IsEnabled("Immortality") && ventId != kImmortalVentId &&
        (op == p->ventOpEnter_ || op == p->ventOpExit_ || op == p->ventOpMove_)) {
        LogOnce("Immortality: blocked one of our own vent operations");
        return;
    }
    if (fn) fn(op, ventId, method);
}

void FeatureHooks::SendImmortalVent(bool enter) {
    void* ventClass = runtime_->FindClass("Assembly-CSharp.dll", "", "VentilationSystem");
    if (!ventClass) { LogOnce("Immortality: VentilationSystem class not found"); return; }
    if (ventOpEnter_ < 0) {   // resolve VentilationSystem.Operation by name, with the documented ordinals as fallback
        void* ops = runtime_->FindNestedClass(ventClass, "Operation");
        std::int32_t v = 0;
        ventOpEnter_ = (ops && runtime_->GetStaticValueFieldOfClass(ops, "Enter", &v)) ? v : 1;
        ventOpExit_ = (ops && runtime_->GetStaticValueFieldOfClass(ops, "Exit", &v)) ? v : 2;
        ventOpMove_ = (ops && runtime_->GetStaticValueFieldOfClass(ops, "Move", &v)) ? v : 3;
        Log("Immortality: VentilationSystem.Operation Enter=" + std::to_string(ventOpEnter_) + " Exit=" +
            std::to_string(ventOpExit_) + " Move=" + std::to_string(ventOpMove_));
    }
    const void* update = runtime_->FindMethodByName(ventClass, "Update", 2);
    if (!update) { LogOnce("Immortality: VentilationSystem.Update(op, ventId) not found"); return; }
    std::int32_t op = enter ? ventOpEnter_ : ventOpExit_, id = kImmortalVentId;
    void* args[] = { &op, &id };
    std::string error;
    runtime_->Invoke(update, nullptr, args, &error);
    if (!error.empty()) Log("Immortality: VentilationSystem.Update failed: " + error);
}

void FeatureHooks::ApplyImmortality() {
    const bool want = state_->IsEnabled("Immortality");
    if (!want) {
        if (immortalSent_) { immortalSent_ = false; immortalShip_ = nullptr; SendImmortalVent(false); Log("Immortality off: left the fake vent"); }
        return;
    }
    void* local = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
    void* ship = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "ShipStatus", "Instance");
    if (!local || !ship || IsPlayerDead(local) || MeetingActive()) return;
    if (!immortalSent_ || ship != immortalShip_ || meetingEnded_) {   // new match, or the meeting reset our vent state
        SendImmortalVent(true);
        immortalSent_ = true; immortalShip_ = ship; meetingEnded_ = false;
        Log("Immortality: sent Enter vent 50");
    }
}

// ---- ShowImpostors: impostor names in orange (only where this client actually knows the roles) --------------------
void FeatureHooks::ApplyImpostorNames() {
    if (!state_->IsEnabled("ShowImpostors")) return;
    void* players = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "AllPlayerControls");
    std::int32_t count = 0;
    if (!players || !runtime_->InvokeInt(players, "get_Count", count) || count <= 0 || count > 32) return;
    float orange[4] = { 1.0f, 0.55f, 0.0f, 1.0f };
    std::vector<std::int8_t> impostorIds;
    for (std::int32_t i = 0; i < count; ++i) {
        void* args[] = { &i };
        void* player = runtime_->InvokeByName(players, "get_Item", 1, args);
        if (!player || !IsPlayerImpostor(player)) continue;
        std::uint8_t id = 255;
        if (runtime_->GetValueField(player, "PlayerId", &id, sizeof(id))) impostorIds.push_back(static_cast<std::int8_t>(id));
        void* cosmetics = runtime_->GetObjectField(player, "cosmetics");
        void* nameText = cosmetics ? runtime_->GetObjectField(cosmetics, "nameText") : nullptr;
        if (nameText) { void* a[] = { orange }; runtime_->InvokeByName(nameText, "set_color", 1, a); }
    }
    if (impostorIds.empty() || !MeetingActive()) return;
    void* meeting = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "MeetingHud", "Instance");
    void* states = meeting ? runtime_->GetObjectField(meeting, "playerStates") : nullptr;
    const std::uintptr_t n = states ? runtime_->ArrayLengthOf(states) : 0;
    for (std::uintptr_t i = 0; i < n && i < 32; ++i) {
        void* area = ArrayObjectAt(states, i, *runtime_);
        std::int8_t id = -1;
        std::uint8_t areaId = 255;
        if (!area || !runtime_->GetValueField(area, "<PlayerId>k__BackingField", &areaId, sizeof(areaId))) continue;
        id = static_cast<std::int8_t>(areaId);
        if (std::find(impostorIds.begin(), impostorIds.end(), id) == impostorIds.end()) continue;
        void* nameText = runtime_->GetObjectField(area, "NameText");
        if (nameText) { void* a[] = { orange }; runtime_->InvokeByName(nameText, "set_color", 1, a); }
    }
}

// Menu Kick / Ban: the game's ordinary host-authorized InnerNetClient.KickPlayer(clientId, ban). Non-hosts are told
// to use the votekick button instead (no kick authority is forged).
void FeatureHooks::ProcessHostKick() {
    if (!runtime_ || !state_) return;
    std::int32_t clientId = -1;
    bool ban = false;
    if (!state_->TakeHostKick(clientId, ban)) return;
    void* client = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "AmongUsClient", "Instance");
    bool canBan = false;
    if (!client || !runtime_->InvokeBool(client, "CanBan", canBan) || !canBan) {
        Log("Kick rejected: only the lobby host can kick or ban. Use \"Submit vote\" to start a normal votekick instead.");
        return;
    }
    std::int32_t ownId = -2;
    runtime_->GetValueField(client, "ClientId", &ownId, sizeof(ownId));
    if (clientId == ownId) { Log("Kick rejected: that is your own client"); return; }
    void* innerNetClass = runtime_->FindClass("Assembly-CSharp.dll", "InnerNet", "InnerNetClient");
    const void* kickPlayer = innerNetClass ? runtime_->FindMethodByName(innerNetClass, "KickPlayer", 2) : nullptr;
    if (!kickPlayer) { Log("Kick failed: InnerNetClient.KickPlayer(int, bool) was not found"); return; }
    void* args[] = { &clientId, &ban };
    std::string error;
    runtime_->Invoke(kickPlayer, client, args, &error);
    Log(error.empty() ? std::string(ban ? "Host banned" : "Host kicked") + " client " + std::to_string(clientId)
                      : "Kick failed: " + error);
}

void FeatureHooks::SendUpdateSystem(void* ship, std::int32_t system, std::uint8_t amount) {
    void* shipClass = runtime_->FindClass("Assembly-CSharp.dll", "", "ShipStatus");
    const void* rpc = shipClass ? runtime_->FindMethodWithParamType(shipClass, "RpcUpdateSystem", 2, 1, "Byte") : nullptr;
    if (!rpc) { LogOnce("Sabotage repair: ShipStatus.RpcUpdateSystem(systemType, amount) was not found"); return; }
    void* args[] = { &system, &amount };
    std::string error;
    runtime_->Invoke(rpc, ship, args, &error);
    if (!error.empty()) Log("Sabotage repair: RpcUpdateSystem failed: " + error);
}

void FeatureHooks::FixAllSabotages(void* ship) {
    using metadata::SystemType;
    auto sys = [](SystemType t) { return static_cast<std::int32_t>(t); };
    // ShipStatus.RepairCriticalSabotages uses amount 16 to instantly fix these.
    SendUpdateSystem(ship, sys(SystemType::Reactor), 16);
    SendUpdateSystem(ship, sys(SystemType::Laboratory), 16);
    SendUpdateSystem(ship, sys(SystemType::LifeSupp), 16);
    // Comms (Mira) and the Airship crash need two updates to complete.
    for (SystemType t : { SystemType::Comms, SystemType::HeliSabotage }) {
        SendUpdateSystem(ship, sys(t), 16 | 0);
        SendUpdateSystem(ship, sys(t), 16 | 1);
    }
    // Lights: toggle every switch that differs from its expected position in one message (bit 7 = bitmask).
    void* systems = runtime_->GetObjectField(ship, "Systems");
    if (!systems) systems = runtime_->InvokeByName(ship, "get_Systems", 0);
    std::int32_t key = sys(SystemType::Electrical);
    void* getArgs[] = { &key };
    void* switches = systems ? runtime_->InvokeByName(systems, "get_Item", 1, getArgs) : nullptr;
    std::uint8_t actual = 0, expected = 0;
    if (switches && runtime_->GetValueField(switches, "ActualSwitches", &actual, 1) &&
        runtime_->GetValueField(switches, "ExpectedSwitches", &expected, 1)) {
        const std::uint8_t diff = static_cast<std::uint8_t>(actual ^ expected);
        if (diff) SendUpdateSystem(ship, sys(SystemType::Electrical), static_cast<std::uint8_t>(diff | 128));
    } else {
        LogOnce("Sabotage repair: could not read the lights switch state (Systems[Electrical]); lights not fixed");
    }
    Log("Sabotage repair: sent the fix for reactor / oxygen / lab / comms / crash / lights");
}

void FeatureHooks::UnlockAllDoors(void* ship) {
    void* doors = runtime_->GetObjectField(ship, "AllDoors");
    if (!doors) doors = runtime_->InvokeByName(ship, "get_AllDoors", 0);
    if (!doors) { LogOnce("Door unlock: ShipStatus.AllDoors was not found (this map may have no doors)"); return; }
    std::int32_t count = 0;
    std::vector<void*> list;
    if (runtime_->InvokeInt(doors, "get_Count", count) && count > 0 && count < 64) {
        for (std::int32_t i = 0; i < count; ++i) { void* a[] = { &i }; list.push_back(runtime_->InvokeByName(doors, "get_Item", 1, a)); }
    } else {
        const std::uintptr_t n = runtime_->ArrayLengthOf(doors);
        for (std::uintptr_t i = 0; i < n && i < 64; ++i) list.push_back(ArrayObjectAt(doors, i, *runtime_));
    }
    const bool host = IsHost();
    int done = 0;
    for (void* door : list) {
        if (!door) continue;
        std::int32_t id = 0;
        runtime_->GetValueField(door, "Id", &id, sizeof(id));
        if (host) {   // host: open it locally like the original (SetDoorway(true)); others: ask the host
            bool open = true;
            void* a[] = { &open };
            std::string error;
            runtime_->InvokeByName(door, "SetDoorway", 1, a, &error);
            if (!error.empty()) LogOnce("Door unlock: SetDoorway failed: " + error);
        }
        SendUpdateSystem(ship, static_cast<std::int32_t>(metadata::SystemType::Doors), static_cast<std::uint8_t>(id | 64));
        ++done;
    }
    Log("Door unlock: processed " + std::to_string(done) + " doors");
}

void FeatureHooks::ProcessSabotageRepairs() {
    if (!runtime_ || !state_) return;
    const bool fix = state_->TakeFixAll();
    const bool doors = state_->TakeUnlockDoors();
    if (!fix && !doors) return;
    void* ship = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "ShipStatus", "Instance");
    if (!ship) { Log("Sabotage repair: not in a match (no ShipStatus)"); return; }
    if (fix) FixAllSabotages(ship);
    if (doors) UnlockAllDoors(ship);
}

void FeatureHooks::ProcessSabotageRequest() {
    if (!runtime_ || !state_) return;
    std::int32_t systemType = -1;
    std::uint8_t amount = 0;
    if (!state_->TakeSabotageRequest(systemType, amount)) return;

    if (!state_->IsEnabled("UnlockSabotageButton")) {
        Log("Sabotage action ignored: UnlockSabotageButton is disabled in the module list");
        return;
    }

    void* gameManagerClass = runtime_->FindClass("Assembly-CSharp.dll", "", "GameManager");
    const void* getInstance = gameManagerClass ? runtime_->FindMethodByName(gameManagerClass, "get_Instance", 0) : nullptr;
    void* gameManager = getInstance ? runtime_->Invoke(getInstance, nullptr, nullptr) : nullptr;
    bool gameStarted = false;
    if (!gameManager || !runtime_->InvokeBool(gameManager, "get_GameHasStarted", gameStarted) || !gameStarted) {
        Log("Sabotage action rejected: the game must have started");
        return;
    }

    void* shipStatus = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "ShipStatus", "Instance");
    if (!shipStatus) {
        Log("Sabotage action failed: ShipStatus.Instance was not found");
        return;
    }

    // ShipStatus.RpcUpdateSystem is overloaded at this arity: one overload takes
    // (systemType, amount), the one we want; the other takes (systemType,
    // msgWriter), an object reference. A name-only lookup could resolve either
    // one depending on IL2CPP's method ordering, so this resolves the exact
    // (systemType, amount) overload by its metadata token (0x06002BEC, already
    // present in HydraMethodManifest.hpp) instead of InvokeByName.
    void* shipStatusClass = runtime_->FindClass("Assembly-CSharp.dll", "", "ShipStatus");
    const void* rpcUpdateSystem = shipStatusClass
        ? runtime_->FindMethodWithParamType(shipStatusClass, "RpcUpdateSystem", 2, 1, "Byte")
        : nullptr;
    if (!rpcUpdateSystem) {
        Log("Sabotage action failed: ShipStatus.RpcUpdateSystem(systemType, amount) was not found");
        return;
    }

    // SystemTypes is a 4-byte enum: pass an int32. (A pointer to a single byte lets the game read stack garbage for
    // the upper three bytes, which only works when that happens to be zero.)
    std::int32_t system32 = systemType;
    std::uint8_t amount8 = amount;
    if (systemType == static_cast<std::int32_t>(metadata::SystemType::Sabotage)) {
        // Menu / HUD requests are (Sabotage, <target>). Apply the target directly like the original
        // Sabotage.SabotageSystem: the vanilla message is rejected for non-impostors and while on cooldown.
        std::int32_t directSystem = 0;
        std::uint8_t directAmount = 0;
        if (MapSabotageTarget(amount, directSystem, directAmount)) {
            system32 = directSystem;
            amount8 = directAmount;
        } else {
            Log("Sabotage action: this sabotage has no direct path; sending the vanilla request");
        }
    }
    void* args[] = { &system32, &amount8 };
    std::string error;
    runtime_->Invoke(rpcUpdateSystem, shipStatus, args, &error);
    if (!error.empty()) {
        Log("Sabotage action failed: " + error);
    } else {
        Log("Sabotage action sent (system " + std::to_string(system32) + ", amount " + std::to_string(static_cast<int>(amount8)) + ")");
    }
}

// ---- crewmate HUD buttons (vent / sabotage / kill) ------------------------------------------------------
// How the game works (confirmed against the original Hydra and other current mods): HudManager decides which action
// buttons a role gets and re-evaluates that continuously, and the role's own flags (RoleBehaviour.CanVent /
// CanUseKillButton) feed the game's checks. So these features must (a) run every frame, right after the game's own
// HudManager.Update, (b) use the game's ToggleVisible, and (c) set the role flags - a 100 ms timer that merely forces a
// GameObject active loses to the game and flickers.
namespace {
bool ShowHudButton(Il2CppRuntime& runtime, void* hud, const char* fieldName, bool visible) {
    void* button = runtime.GetObjectField(hud, fieldName);
    if (!button) return false;
    bool value = visible;
    void* args[] = { &value };
    if (runtime.Functions().object_get_class) {
        void* klass = runtime.Functions().object_get_class(button);
        if (const void* toggle = runtime.FindMethodByNameQuiet(klass, "ToggleVisible", 1)) {
            std::string error;
            runtime.Invoke(toggle, button, args, &error);
            if (error.empty()) return true;
        }
    }
    void* gameObject = runtime.InvokeByName(button, "get_gameObject", 0);
    if (!gameObject) return false;
    runtime.InvokeByName(gameObject, "SetActive", 1, args);
    return true;
}
}

bool FeatureHooks::ForceRoleFlag(void* role, const char* field, void** trackedRole, bool* forced) {
    if (!role) return false;
    bool current = false;
    if (!runtime_->GetValueField(role, field, &current, sizeof(current))) {
        LogOnce(std::string("HUD override: RoleBehaviour.") + field + " is not readable as a field");
        return false;
    }
    if (current) return true;   // already on (the game's own, or ours from an earlier frame)
    const bool on = true;
    if (!runtime_->SetValueField(role, field, &on, sizeof(on))) return false;
    *trackedRole = role;
    *forced = true;
    return true;
}

void FeatureHooks::ReleaseRoleFlag(void* currentRole, const char* field, void** trackedRole, bool* forced) {
    if (!*forced) return;
    if (currentRole && currentRole == *trackedRole) {   // only undo it on the same role object we changed
        const bool off = false;
        runtime_->SetValueField(currentRole, field, &off, sizeof(off));
    }
    *trackedRole = nullptr;
    *forced = false;
}

void FeatureHooks::LogCapabilityProbe() {
    if (capabilityProbeDone_ || !runtime_) return;
    capabilityProbeDone_ = true;
    const auto& api = runtime_->Functions();
    auto hasField = [&](const char* cls, const char* field) {
        void* k = runtime_->FindClass("Assembly-CSharp.dll", "", cls);
        return k && api.class_get_field_from_name && api.class_get_field_from_name(k, field) != nullptr;
    };
    auto declares = [&](const char* cls, const char* method, int arity) {
        void* k = runtime_->FindClass("Assembly-CSharp.dll", "", cls);
        return k && runtime_->FindMethodInClass(k, method, arity) != nullptr;
    };
    auto hasMethod = [&](const char* cls, const char* method, int arity) {
        void* k = runtime_->FindClass("Assembly-CSharp.dll", "", cls);
        return k && runtime_->FindMethodByNameQuiet(k, method, arity) != nullptr;
    };
    void* optionsClass = runtime_->FindClass("Assembly-CSharp.dll", "", "MapOptions");
    void* modes = runtime_->FindNestedClass(optionsClass, "Modes");
    std::int32_t sabotageMode = -1;
    const bool modeOk = modes && runtime_->GetStaticValueFieldOfClass(modes, "Sabotage", &sabotageMode);
    std::int32_t mask = 0;
    auto yn = [](bool v) { return v ? "yes" : "NO"; };
    Log(std::string("Capability probe: RoleBehaviour.CanVent field=") + yn(hasField("RoleBehaviour", "CanVent")) +
        ", CanUseKillButton field=" + yn(hasField("RoleBehaviour", "CanUseKillButton")) +
        ", HudManager.Update declared=" + yn(declares("HudManager", "Update", 0)) +
        ", KillButton.DoClick declared=" + yn(declares("KillButton", "DoClick", 0)) +
        ", SabotageButton.DoClick declared=" + yn(declares("SabotageButton", "DoClick", 0)) +
        ", ToggleVisible(bool)=" + yn(hasMethod("ActionButton", "ToggleVisible", 1) || hasMethod("KillButton", "ToggleVisible", 1)) +
        ", MapOptions.Modes.Sabotage=" + (modeOk ? std::to_string(sabotageMode) : std::string("NO")) +
        ", RoleBehaviour.FindClosestTarget=" + yn(hasMethod("RoleBehaviour", "FindClosestTarget", 0)) +
        ", PhysicsHelpers.AnythingBetween/5=" + yn(hasMethod("PhysicsHelpers", "AnythingBetween", 5)) +
        ", Constants.ShipOnlyMask=" + yn(runtime_->GetStaticValueField("Assembly-CSharp.dll", "", "Constants", "ShipOnlyMask", &mask, sizeof(mask))));
}

// Runs every frame from the HudManager.Update detour (and as a fallback from Tick).
void FeatureHooks::ApplyHudOverrides(void* hud) {
    if (!runtime_ || !state_ || !hud) return;
    const bool wantVent = state_->IsEnabled("VentAsCrewmate");
    const bool wantSabotage = state_->IsEnabled("UnlockSabotageButton");
    const bool wantKill = state_->IsEnabled("NoKillChecks"); // button is displayed in any lobby
    if (!wantVent && !wantSabotage && !wantKill) return;
    LogCapabilityProbe();

    void* local = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
    void* data = local ? runtime_->InvokeByName(local, "get_Data", 0) : nullptr;
    if (!data || IsPlayerDead(local)) return;
    if (MeetingActive()) return;   // HUD is hidden anyway
    if (wantKill) {   // no kill cooldown (the HUD re-reads this every frame)
        const float zero = 0.0f;
        runtime_->SetValueField(local, "killTimer", &zero, sizeof(zero));
    }
    if (IsPlayerImpostor(local)) return;   // impostors already have all three buttons
    void* role = runtime_->GetObjectField(data, "Role");

    if (wantVent) {
        ForceRoleFlag(role, "CanVent", &ventFlagRole_, &ventFlagForced_);
        if (ShowHudButton(*runtime_, hud, "ImpostorVentButton", true)) ventForced_ = true;
        // Inside a vent, keep the hop arrows switched on (Vent.SetButtons); the game only shows them for roles it thinks can vent.
        bool inVent = false;
        runtime_->GetValueField(local, "inVent", &inVent, sizeof(inVent));
        if (inVent) {
            void* current = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "Vent", "currentVent");
            const bool fromStatic = current != nullptr;
            if (!current) current = lastVent_;
            std::string setError;
            if (current) {
                bool on = true;
                void* onArgs[] = { &on };
                runtime_->InvokeByName(current, "SetButtons", 1, onArgs, &setError);
            }
            void* nearby = current ? runtime_->GetObjectField(current, "NearbyVents") : nullptr;
            LogOnce(std::string("Vent diagnostics (inside a vent): Vent.currentVent=") + (fromStatic ? "ok" : "NULL") +
                    " lastVent=" + (lastVent_ ? "ok" : "NULL") + " SetButtons=" + (setError.empty() ? "ok" : setError) +
                    " NearbyVents=" + (nearby ? "ok" : "NULL"));
        }
    }
    if (wantSabotage && ShowHudButton(*runtime_, hud, "SabotageButton", true)) sabotageForced_ = true;
    if (wantKill) {
        ForceRoleFlag(role, "CanUseKillButton", &killFlagRole_, &killFlagForced_);
        if (ShowHudButton(*runtime_, hud, "KillButton", true)) killForced_ = true;
        // Feed the button its target every frame (the game only does this for roles that can kill), so the
        // vanilla click handler has something to kill even if the DoClick detour is not installed.
        if (void* killButton = runtime_->GetObjectField(hud, "KillButton")) {
            void* target = FindKillTarget(local, role);
            void* setArgs[] = { target };
            runtime_->InvokeByName(killButton, "SetTarget", 1, setArgs);
        }
    }
}

// Undoes what ApplyHudOverrides did once its module is switched off (or the game stops being private/local).
void FeatureHooks::CleanupHudOverrides() {
    if (!runtime_ || !state_) return;
    const bool allowed = true;   // any lobby; the server remains authoritative for the murder request
    const bool dropVent = (ventForced_ || ventFlagForced_) && (!allowed || !state_->IsEnabled("VentAsCrewmate"));
    const bool dropSabotage = sabotageForced_ && (!allowed || !state_->IsEnabled("UnlockSabotageButton"));
    const bool dropKill = (killForced_ || killFlagForced_) && (!allowed || !state_->IsEnabled("NoKillChecks"));
    if (!dropVent && !dropSabotage && !dropKill) return;

    void* local = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
    void* data = local ? runtime_->InvokeByName(local, "get_Data", 0) : nullptr;
    void* role = data ? runtime_->GetObjectField(data, "Role") : nullptr;
    void* hud = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "HudManager", "Instance");
    const bool impostor = local && IsPlayerImpostor(local);   // an impostor's buttons belong to the game

    if (dropSabotage) {
        if (hud && !impostor) ShowHudButton(*runtime_, hud, "SabotageButton", false);
        sabotageForced_ = false;
    }
    if (dropKill) {
        ReleaseRoleFlag(role, "CanUseKillButton", &killFlagRole_, &killFlagForced_);
        if (hud && !impostor) ShowHudButton(*runtime_, hud, "KillButton", false);
        killForced_ = false;
    }
    if (dropVent) {
        ReleaseRoleFlag(role, "CanVent", &ventFlagRole_, &ventFlagForced_);
        if (hud && !impostor) ShowHudButton(*runtime_, hud, "ImpostorVentButton", false);
        ventForced_ = false;
        void* currentVent = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "Vent", "currentVent");
        if (currentVent && local && !impostor) {   // do not leave the player stuck inside a vent they can no longer leave
            bool hideButtons = false;
            void* buttonArgs[] = { &hideButtons };
            runtime_->InvokeByName(currentVent, "SetButtons", 1, buttonArgs);
            void* physics = runtime_->GetObjectField(local, "MyPhysics");
            std::int32_t ventId = -1;
            if (physics && runtime_->GetValueField(currentVent, "Id", &ventId, sizeof(ventId))) {
                void* exitArgs[] = { &ventId };
                std::string error;
                runtime_->InvokeByName(physics, "RpcExitVent", 1, exitArgs, &error);
                if (!error.empty()) Log("VentAsCrewmate: could not exit current vent after disabling: " + error);
            }
        }
    }
}

// Opens the sabotage map exactly like the vanilla button: HudManager.ToggleMapVisible(new MapOptions { Mode = Sabotage }).
bool FeatureHooks::OpenSabotageMap() {
    // HudManager.Instance lives on a generic singleton base and reads back null; the Update detour's `self` is the real one.
    void* hud = hudInstance_ ? hudInstance_ : runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "HudManager", "Instance");
    void* hudClass = runtime_->FindClass("Assembly-CSharp.dll", "", "HudManager");
    void* optionsClass = runtime_->FindClass("Assembly-CSharp.dll", "", "MapOptions");
    const void* toggle = nullptr;
    if (hudClass) {
        toggle = runtime_->FindMethodWithParamType(hudClass, "ToggleMapVisible", 1, 0, "MapOptions");
        if (!toggle) toggle = runtime_->FindMethodByNameQuiet(hudClass, "ToggleMapVisible", 1);
    }
    void* options = optionsClass ? runtime_->NewObject(optionsClass) : nullptr;
    LogOnce(std::string("Sabotage map: hud=") + (hud ? "ok" : "NULL") + " ToggleMapVisible=" + (toggle ? "ok" : "NULL") +
            " MapOptions=" + (options ? "ok" : "NULL"));
    if (hud && toggle && options) {
        // Resolve MapOptions.Modes.Sabotage by name; only fall back to the documented ordinal if that fails.
        std::int32_t mode = -1;
        void* modes = runtime_->FindNestedClass(optionsClass, "Modes");
        if (!modes || !runtime_->GetStaticValueFieldOfClass(modes, "Sabotage", &mode) || mode < 0) {
            mode = 3;   // logged by the capability probe on a real build: Sabotage=3
            LogOnce("UnlockSabotageButton: MapOptions.Modes.Sabotage not resolvable by name; assuming 3");
        }
        if (const void* ctor = runtime_->FindMethodByNameQuiet(optionsClass, ".ctor", 0)) runtime_->Invoke(ctor, options, nullptr);
        if (runtime_->SetValueField(options, "Mode", &mode, sizeof(mode))) {
            void* args[] = { options };
            std::string error;
            runtime_->Invoke(toggle, hud, args, &error);
            if (error.empty()) return true;
            Log("UnlockSabotageButton: ToggleMapVisible failed: " + error);
        } else {
            LogOnce("UnlockSabotageButton: MapOptions.Mode is not a settable field");
        }
    }
    // Fallback: the map behaviour's own sabotage view (what older game builds called from the button).
    void* mapClass = runtime_->FindClass("Assembly-CSharp.dll", "", "MapBehaviour");
    void* map = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "MapBehaviour", "Instance");
    const void* show = mapClass ? runtime_->FindMethodByNameQuiet(mapClass, "ShowSabotageMap", 0) : nullptr;
    LogOnce(std::string("Sabotage map fallback: MapBehaviour.Instance=") + (map ? "ok" : "NULL") +
            " ShowSabotageMap=" + (show ? "ok" : "NULL"));
    if (map && show) {
        std::string error;
        runtime_->Invoke(show, map, nullptr, &error);
        if (error.empty()) return true;
        Log("UnlockSabotageButton: ShowSabotageMap failed: " + error);
    }
    return false;
}

// Turns "sabotage <target>" into the direct system update the original Hydra uses (Sabotage.SabotageSystem): the
// vanilla RpcUpdateSystem(Sabotage, <target>) is rejected for non-impostors and while on cooldown.
bool FeatureHooks::MapSabotageTarget(std::uint8_t target, std::int32_t& system, std::uint8_t& amount) {
    using metadata::SystemType;
    const SystemType t = static_cast<SystemType>(target);
    system = static_cast<std::int32_t>(t);
    amount = 128;
    switch (t) {
    case SystemType::Reactor: case SystemType::Laboratory: case SystemType::HeliSabotage:
    case SystemType::LifeSupp: case SystemType::Comms:
        return true;
    case SystemType::Electrical: {
        static std::uint32_t seed = static_cast<std::uint32_t>(GetTickCount());
        amount = 4;
        for (int i = 0; i < 5; ++i) {
            seed = seed * 1664525u + 1013904223u;
            if ((seed >> 16) & 1u) amount = static_cast<std::uint8_t>(amount | (1u << i));
        }
        amount = static_cast<std::uint8_t>(amount | 128);
        return true;
    }
    case SystemType::MushroomMixupSabotage: {
        void* klass = runtime_->FindClass("Assembly-CSharp.dll", "", "MushroomMixupSabotageSystem");
        void* operation = runtime_->FindNestedClass(klass, "Operation");
        std::int32_t trigger = -1;
        if (!operation || !runtime_->GetStaticValueFieldOfClass(operation, "TriggerSabotage", &trigger) || trigger < 0 || trigger > 255)
            return false;
        amount = static_cast<std::uint8_t>(trigger);
        return true;
    }
    default:
        return false;
    }
}

void __fastcall FeatureHooks::HudManagerUpdate(void* self, const void* method) {
    HYDRA_FIRST_HIT("HudManager::Update");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalHudManagerUpdate_) : nullptr;
    if (fn) fn(self, method);
    if (p) { p->hudInstance_ = self; p->ApplyHudOverrides(self); p->ApplyImpostorNames(); p->PollHotkeys(); }   // after the game's own update
}

void __fastcall FeatureHooks::SabotageButtonDoClick(void* self, const void* method) {
    HYDRA_FIRST_HIT("SabotageButton::DoClick");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalSabotageDoClick_) : nullptr;
    if (p && p->state_->IsEnabled("UnlockSabotageButton")) {
        void* local = p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
        if (local && !p->IsPlayerImpostor(local)) {
            // A crewmate standing in a vent keeps the vanilla behaviour: the exit-vent button shares this position.
            bool inVent = false;
            p->runtime_->GetValueField(local, "inVent", &inVent, sizeof(inVent));
            if (!inVent) {
                if (!p->OpenSabotageMap())   // could not open the map: still do something useful with the click
                    p->state_->QueueSabotageRequest(static_cast<std::int32_t>(hydra::metadata::SystemType::Sabotage), p->state_->HudSabotage());
                return;
            }
        }
    }
    if (fn) fn(self, method);
}

bool __fastcall FeatureHooks::CanUseSabotage(void* self, const void* method) {
    FeatureHooks* p = active_;
    using Fn = bool (__fastcall*)(void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalCanUseSabotage_) : nullptr;
    if (p && p->state_->IsEnabled("NoSabotageCooldown")) { HYDRA_FIRST_HIT("InfectedOverlay::CanUseSabotage"); return true; }
    return fn ? fn(self, method) : false;
}

void __fastcall FeatureHooks::ShipRpcUpdateSystem(void* self, std::int32_t systemType, std::uint8_t amount, const void* method) {
    HYDRA_FIRST_HIT("ShipStatus::RpcUpdateSystem");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, std::int32_t, std::uint8_t, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalShipRpcUpdateSystem_) : nullptr;
    if (!fn) return;
    // The infected-overlay map sends RpcUpdateSystem(Sabotage, <target system>); only that message is rewritten.
    if (p->state_ && systemType == static_cast<std::int32_t>(metadata::SystemType::Sabotage)) {
        void* local = p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
        const bool impostor = local && p->IsPlayerImpostor(local);
        const bool direct = p->state_->IsEnabled("NoSabotageCooldown") ||
                            (p->state_->IsEnabled("UnlockSabotageButton") && !impostor);
        std::int32_t directSystem = 0;
        std::uint8_t directAmount = 0;
        if (direct && p->MapSabotageTarget(amount, directSystem, directAmount)) {
            Log("Map sabotage applied directly (system " + std::to_string(directSystem) + ", amount " + std::to_string(directAmount) + ")");
            fn(self, directSystem, directAmount, method);
            return;
        }
    }
    fn(self, systemType, amount, method);
}

static bool GetUnityClientSize(float& width, float& height) {
    HWND window = FindWindowW(L"UnityWndClass", nullptr);
    DWORD processId = 0;
    if (!window || GetWindowThreadProcessId(window, &processId) != GetCurrentThreadId() ||
        processId != GetCurrentProcessId()) return false;
    RECT client{};
    if (!GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0) return false;
    width = static_cast<float>(client.right);
    height = static_cast<float>(client.bottom);
    return true;
}

// Camera.WorldToScreenPoint returns bottom-left-origin screen coordinates; convert to client coordinates.
static bool ReadScreenPosition(const Il2CppRuntime& runtime, void* camera, const float (&world)[3],
                               float clientWidth, float clientHeight, float (&out)[2]) {
    if (!camera || !runtime.Functions().object_unbox || clientWidth <= 0.0f || clientHeight <= 0.0f) return false;
    float position[3] = {world[0], world[1], world[2]};
    void* args[] = { position };
    void* boxed = runtime.InvokeByName(camera, "WorldToScreenPoint", 1, args);
    const float* projected = boxed ? static_cast<const float*>(runtime.Functions().object_unbox(boxed)) : nullptr;
    if (!projected || !std::isfinite(projected[0]) || !std::isfinite(projected[1]) ||
        !std::isfinite(projected[2]) || projected[2] <= 0.1f ||
        projected[0] < 0.0f || projected[0] >= clientWidth ||
        projected[1] < 0.0f || projected[1] >= clientHeight) return false;
    out[0] = projected[0];
    out[1] = clientHeight - projected[1];
    return true;
}

// Reads a Transform's world position (Vector3 boxed by the runtime).
static bool ReadWorldPosition(const Il2CppRuntime& runtime, void* component, float (&out)[3]) {
    if (!component || !runtime.Functions().object_unbox) return false;
    void* transform = runtime.InvokeByName(component, "get_transform", 0);
    void* boxed = transform ? runtime.InvokeByName(transform, "get_position", 0) : nullptr;
    const float* v = boxed ? static_cast<const float*>(runtime.Functions().object_unbox(boxed)) : nullptr;
    if (!v) return false;
    out[0] = v[0]; out[1] = v[1]; out[2] = v[2];
    return true;
}

// Nearest living player in kill range: the role's own FindClosestTarget first, then a plain distance scan
// (a crewmate role can return nothing even with someone standing next to you).
void* FeatureHooks::FindKillTarget(void* local, void* role) {
    if (!runtime_ || !local) return nullptr;
    if (role) {
        if (void* t = runtime_->InvokeByName(role, "FindClosestTarget", 0)) return t;
    }
    void* players = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "AllPlayerControls");
    std::int32_t count = 0;
    float me[3]{};
    if (!players || !runtime_->InvokeInt(players, "get_Count", count) || count <= 0 || count > 32 ||
        !ReadWorldPosition(*runtime_, local, me)) return nullptr;
    const float range = 2.0f;   // world units; vanilla kill distance is about 1 (short) to 2.5 (long)
    void* best = nullptr;
    float bestDistance = range;
    for (std::int32_t i = 0; i < count; ++i) {
        void* args[] = { &i };
        void* other = runtime_->InvokeByName(players, "get_Item", 1, args);
        if (!other || other == local) continue;
        void* data = runtime_->InvokeByName(other, "get_Data", 0);
        bool dead = true, gone = true, inVent = false;
        if (!data || !runtime_->GetValueField(data, "IsDead", &dead, sizeof(dead)) ||
            !runtime_->GetValueField(data, "Disconnected", &gone, sizeof(gone)) || dead || gone) continue;
        runtime_->GetValueField(other, "inVent", &inVent, sizeof(inVent));
        if (inVent) continue;
        float pos[3]{};
        if (!ReadWorldPosition(*runtime_, other, pos)) continue;
        const float dx = pos[0] - me[0], dy = pos[1] - me[1];
        const float d = std::sqrt(dx * dx + dy * dy);
        if (d < bestDistance) { bestDistance = d; best = other; }
    }
    return best;
}

// VentAsCrewmate: a click on the vent button enters / leaves the nearest usable vent through the game's own
// RpcEnterVent / RpcExitVent, so it works even when the game never gave the crewmate button a target.
bool FeatureHooks::DoCrewmateVent() {
    if (!runtime_) return false;
    void* local = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
    if (!local || IsPlayerImpostor(local) || IsPlayerDead(local)) return false;
    bool inVent = false;
    runtime_->GetValueField(local, "inVent", &inVent, sizeof(inVent));
    std::string error;
    // Vent.Use() silently refuses for a crewmate (its own CanUse check still says no), so go through the physics RPCs
    // like the game does internally, then switch the hop arrows on / off ourselves (Use() normally does that part).
    void* physics = runtime_->GetObjectField(local, "MyPhysics");
    auto useVent = [&](void* vent, bool enter) {
        std::int32_t id = -1;
        if (!physics || !runtime_->GetValueField(vent, "Id", &id, sizeof(id))) { LogOnce("VentAsCrewmate: no MyPhysics or vent Id"); return false; }
        void* args[] = { &id };
        runtime_->InvokeByName(physics, enter ? "RpcEnterVent" : "RpcExitVent", 1, args, &error);
        if (!error.empty()) { Log(std::string("VentAsCrewmate: ") + (enter ? "RpcEnterVent" : "RpcExitVent") + " failed: " + error); return false; }
        bool buttons = enter;
        void* bArgs[] = { &buttons };
        runtime_->InvokeByName(vent, "SetButtons", 1, bArgs);
        return true;
    };
    if (inVent) {
        void* current = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "Vent", "currentVent");
        if (!current) current = lastVent_;
        if (!current) { LogOnce("VentAsCrewmate: inside a vent but its object is unknown, cannot exit"); return false; }
        useVent(current, false);
        return true;
    }
    void* ship = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "ShipStatus", "Instance");
    void* vents = ship ? runtime_->InvokeByName(ship, "get_AllVents", 0) : nullptr;
    if (!vents && ship) vents = runtime_->GetObjectField(ship, "AllVents");
    const std::uintptr_t count = vents ? runtime_->ArrayLengthOf(vents) : 0;
    void* best = nullptr;
    float bestDistance = 1e9f;
    for (std::uintptr_t i = 0; i < count && i < 128; ++i) {
        void* vent = ArrayObjectAt(vents, i, *runtime_);
        float distance = 0.0f;
        bool usable = false;
        if (vent && ComputeVentUsability(vent, local, distance, usable) && usable && distance < bestDistance) {
            bestDistance = distance; best = vent;
        }
    }
    if (!best) { LogOnce("VentAsCrewmate: no usable vent in range for the button click"); return true; }
    lastVent_ = best;
    useVent(best, true);
    return true;
}

void __fastcall FeatureHooks::VentButtonDoClick(void* self, const void* method) {
    HYDRA_FIRST_HIT("VentButton::DoClick");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalVentButtonDoClick_) : nullptr;
    if (p && p->state_->IsEnabled("VentAsCrewmate") &&
        p->DoCrewmateVent()) return;
    if (fn) fn(self, method);
}

// Keyboard shortcuts for the crewmate buttons: Q = kill, V = vent, X = sabotage. Only while the game window has focus
// (not the Hydra menu) and the chat is closed. Each key press runs the same code as clicking the button.
void FeatureHooks::PollHotkeys() {
    if (!state_ || !runtime_) return;
    const bool anyOn = state_->IsEnabled("NoKillChecks") || state_->IsEnabled("VentAsCrewmate") ||
                       state_->IsEnabled("UnlockSabotageButton");
    if (!anyOn) return;
    HWND fg = GetForegroundWindow();
    wchar_t cls[64]{};
    if (!fg || !GetClassNameW(fg, cls, 63) || wcscmp(cls, L"UnityWndClass") != 0) { hotkeyDown_[0] = hotkeyDown_[1] = hotkeyDown_[2] = hotkeyDown_[3] = true; return; }
    if (hudInstance_) {
        void* chat = runtime_->GetObjectField(hudInstance_, "Chat");
        bool open = false;
        if (chat && runtime_->InvokeBool(chat, "get_IsOpenOrOpening", open) && open) return;
    }
    if (!anyOn) return;
    const int keys[3] = { 'Q', 'V', 'X' };
    bool down[3];
    for (int i = 0; i < 3; ++i) down[i] = (GetAsyncKeyState(keys[i]) & 0x8000) != 0;
    void* local = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
    const bool crewmate = local && !IsPlayerImpostor(local) && !IsPlayerDead(local) &&
        !MeetingActive();
    if (crewmate) {
        if (down[0] && !hotkeyDown_[0] && state_->IsEnabled("NoKillChecks")) DoCrewmateKill();
        if (down[1] && !hotkeyDown_[1] && state_->IsEnabled("VentAsCrewmate")) DoCrewmateVent();
        if (down[2] && !hotkeyDown_[2] && state_->IsEnabled("UnlockSabotageButton")) {
            bool inVent = false;
            runtime_->GetValueField(local, "inVent", &inVent, sizeof(inVent));
            if (!inVent && !OpenSabotageMap())
                state_->QueueSabotageRequest(static_cast<std::int32_t>(hydra::metadata::SystemType::Sabotage), state_->HudSabotage());
        }
    }
    // Arrow keys hop between connected vents while inside one: Left / Right / Up (center) call the vent's own click handlers.
    static bool arrowDown[3] = { true, true, true };
    const int arrowKeys[3] = { VK_LEFT, VK_RIGHT, VK_UP };
    const char* arrowCalls[3] = { "ClickLeft", "ClickRight", "ClickCenter" };
    bool localInVent = false;
    if (local) runtime_->GetValueField(local, "inVent", &localInVent, sizeof(localInVent));
    for (int i = 0; i < 3; ++i) {
        const bool pressed = (GetAsyncKeyState(arrowKeys[i]) & 0x8000) != 0;
        if (pressed && !arrowDown[i] && localInVent && state_->IsEnabled("VentAsCrewmate")) {
            void* current = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "Vent", "currentVent");
            if (!current) current = lastVent_;
            std::string error;
            const char* arrowFields[3] = { "Left", "Right", "Center" };
            void* next = current ? runtime_->GetObjectField(current, arrowFields[i]) : nullptr;
            if (current) runtime_->InvokeByName(current, arrowCalls[i], 0, nullptr, &error);
            if (current && next && error.empty()) lastVent_ = next;   // Vent.currentVent is not tracked for crewmates
            LogOnce(std::string("Vent arrow key pressed: ") + arrowCalls[i] + (current ? "" : " (no current vent)") +
                    (error.empty() ? " ok" : " FAILED " + error));
            if (!error.empty()) Log(std::string("VentAsCrewmate: ") + arrowCalls[i] + " failed: " + error);
        }
        arrowDown[i] = pressed;
    }
    const bool z = (GetAsyncKeyState('Z') & 0x8000) != 0;
    if (z && !hotkeyDown_[3] && state_->IsEnabled("UnlockSabotageButton")) { state_->QueueFixAll(); state_->QueueUnlockDoors(); }
    hotkeyDown_[3] = z;
    for (int i = 0; i < 3; ++i) hotkeyDown_[i] = down[i];
}

// NoKillChecks: show a crewmate kill button in any lobby, but send only through
// the game's normal authority paths. The host can use RpcMurderPlayer; a
// non-host can use that RPC only when the vanilla server anti-cheat is absent.
// Official public servers reject non-host crewmate kills at the server boundary.
bool FeatureHooks::DoCrewmateKill() {
    if (!runtime_) return false;
    void* localPlayer = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
    if (!localPlayer || IsPlayerImpostor(localPlayer) || IsPlayerDead(localPlayer)) return false;
    void* data = runtime_->InvokeByName(localPlayer, "get_Data", 0);
    void* role = data ? runtime_->GetObjectField(data, "Role") : nullptr;
    void* target = FindKillTarget(localPlayer, role);
    if (!target) { LogOnce("NoKillChecks: no living player within kill range"); return true; }
    void* targetData = runtime_->InvokeByName(target, "get_Data", 0);
    bool dead = true;
    if (!targetData || !runtime_->GetValueField(targetData, "IsDead", &dead, sizeof(dead)) || dead) return true;

    

    // Mirror Hydra's source permission branch: a non-host on a vanilla
    // anti-cheat server must use the game's own command path; this native
    // helper does not attempt to replace that path with a direct RPC.
    if (!IsHost() && IsVanillaAnticheatPresent()) {
        Log("NoKillChecks: vanilla anti-cheat enforces server authorization; direct murder RPC disabled for non-host");
        return true;
    }

    bool didSucceed = true;
    void* args[] = { target, &didSucceed };
    std::string error;
    runtime_->InvokeByName(localPlayer, "RpcMurderPlayer", 2, args, &error);
    if (!error.empty()) Log("NoKillChecks: RpcMurderPlayer failed: " + error);
    else Log("NoKillChecks: murder request sent through RpcMurderPlayer");
    return true;
}

void __fastcall FeatureHooks::KillButtonDoClick(void* self, const void* method) {
    HYDRA_FIRST_HIT("KillButton::DoClick");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalKillButtonDoClick_) : nullptr;
    if (p && p->state_->IsEnabled("NoKillChecks") && p->DoCrewmateKill()) return;
    if (fn) fn(self, method);
}

// ---- local role change ---------------------------------------------------------------------------------------
// The original menu's "Apply Role": RoleManager.SetRole(local player, role). The real Impostor role brings the game's
// own Kill, Vent and Sabotage buttons. Only in practice / local / private games; synced when you are the host.
void FeatureHooks::ProcessRoleChange() {
    const std::int32_t index = state_->TakeRoleChange();
    if (index < 0) return;
    if (index >= kRoleChoiceCount) { Log("Role change ignored: unknown role index"); return; }
    ApplyLocalRole(kRoleChoices[index].enumName, true);
}

// AssignRoles (original Hydra): give yourself the chosen role when a match starts, in any lobby. The original
// edits the host's role list; this applies the role shortly after the ship spawns instead (works as host or not).
void FeatureHooks::ApplyAssignRoles() {
    const bool on = state_->IsEnabled("AssignRoles");
    void* ship = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "ShipStatus", "Instance");
    const bool present = ship != nullptr;
    if (present && !assignShipSeen_) assignAtMs_ = GetTickCount64() + 2500;   // let the game finish its own role setup
    if (!present) assignAtMs_ = 0;
    assignShipSeen_ = present;
    if (!on || !present || assignAtMs_ == 0 || GetTickCount64() < assignAtMs_) return;
    assignAtMs_ = 0;
    const std::int32_t index = state_->AssignedRole();
    if (index < 0 || index >= kRoleChoiceCount) return;
    Log(std::string("AssignRoles: applying ") + kRoleChoices[index].enumName);
    ApplyLocalRole(kRoleChoices[index].enumName, true);
}

void FeatureHooks::ApplyLocalRole(const char* enumName, bool anywhere) {
    if (!anywhere && !IsPrivateOrLocalGame()) {
        Log("Role change rejected: it is only available in practice, local and private games");
        return;
    }
    void* local = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
    void* roleManager = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "RoleManager", "Instance");
    void* roleTypes = runtime_->FindClass("Assembly-CSharp.dll", "AmongUs.GameOptions", "RoleTypes");
    // Enum members are compile-time constants, so reading them as static fields returns garbage (the log showed
    // -65535). Use the game's RoleTypes numbering; the field read is only a fallback for names not listed here.
    struct RoleValue { const char* name; std::int32_t value; };
    static const RoleValue kRoleValues[] = {
        {"Crewmate", 0}, {"Impostor", 1}, {"Scientist", 2}, {"Engineer", 3}, {"GuardianAngel", 4}, {"Shapeshifter", 5},
        {"Noisemaker", 8}, {"Phantom", 9}, {"Tracker", 10}};
    std::int32_t role = -1;
    for (const auto& rv : kRoleValues) if (std::strcmp(rv.name, enumName) == 0) role = rv.value;
    if (role < 0 && roleTypes) { std::int32_t read = -1; if (runtime_->GetStaticValueFieldOfClass(roleTypes, enumName, &read) && read >= 0 && read < 64) role = read; }
    if (!local || !roleManager || role < 0) {
        Log(std::string("Role change failed: local=") + (local ? "ok" : "NULL") + " RoleManager=" + (roleManager ? "ok" : "NULL") +
            " RoleTypes=" + (roleTypes ? "ok" : "NULL") + " value=" + std::to_string(role) + " (" + enumName + ")");
        return;
    }
    if (void* hud = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "HudManager", "Instance"))
        ShowHudButton(*runtime_, hud, "ReportButton", true);   // the game hides it while roles change
    std::string error;
    void* args[] = { local, &role };
    // RoleManager.SetRole(PlayerControl, RoleTypes): pick the overload whose first parameter is a PlayerControl.
    void* roleManagerClass = runtime_->FindClass("Assembly-CSharp.dll", "", "RoleManager");
    const void* setRole = roleManagerClass ? runtime_->FindMethodWithParamType(roleManagerClass, "SetRole", 2, 0, "PlayerControl") : nullptr;
    if (!setRole && roleManagerClass) setRole = runtime_->FindMethodByName(roleManagerClass, "SetRole", 2);
    if (!setRole) { Log("Role change failed: RoleManager.SetRole(PlayerControl, RoleTypes) was not found"); return; }
    runtime_->Invoke(setRole, roleManager, args, &error);
    if (!error.empty()) { Log("Role change failed: " + error); return; }
    if (IsHost()) {
        bool canOverride = true;
        void* rpcArgs[] = { &role, &canOverride };
        runtime_->InvokeByName(local, "RpcSetRole", 2, rpcArgs, &error);
        if (!error.empty()) Log("Role change: RpcSetRole failed: " + error);
    } else if (anywhere && !IsVanillaAnticheatPresent()) {
        // Host-authoritative lobby: also tell everyone, like the original AssignRoles does at game start.
        bool canOverride = false;
        void* rpcArgs[] = { &role, &canOverride };
        runtime_->InvokeByName(local, "RpcSetRole", 2, rpcArgs, &error);
        if (!error.empty()) Log("Role change: RpcSetRole failed: " + error);
    }
    Log(std::string("Role changed to ") + enumName);
}

bool FeatureHooks::ComputeVentUsability(void* vent, void* localPlayer, float& distance, bool& usable) {
    if (!runtime_ || !vent || !localPlayer || !runtime_->Functions().object_unbox) return false;
    auto readVector3 = [&](void* boxed, float (&out)[3]) -> bool {
        if (!boxed) return false;
        const float* v = static_cast<const float*>(runtime_->Functions().object_unbox(boxed));
        if (!v) return false;
        out[0] = v[0]; out[1] = v[1]; out[2] = v[2];
        return true;
    };
    void* collider = runtime_->GetObjectField(localPlayer, "Collider");
    float center[3]{}, position[3]{};
    // UnityEngine.Bounds is { Vector3 center; Vector3 extents; }, so its first three floats are the center.
    if (!collider || !readVector3(runtime_->InvokeByName(collider, "get_bounds", 0), center)) {
        LogOnce("VentAsCrewmate: could not read the player collider bounds; using the game's own vent check");
        return false;
    }
    void* transform = runtime_->InvokeByName(vent, "get_transform", 0);
    if (!transform || !readVector3(runtime_->InvokeByName(transform, "get_position", 0), position)) {
        LogOnce("VentAsCrewmate: could not read the vent position; using the game's own vent check");
        return false;
    }
    const float dx = center[0] - position[0], dy = center[1] - position[1];
    distance = std::sqrt(dx * dx + dy * dy);
    float usableDistance = 0.0f;
    if (!runtime_->InvokeFloat(vent, "get_UsableDistance", usableDistance) || usableDistance <= 0.0f) {
        if (!runtime_->GetValueField(vent, "UsableDistance", &usableDistance, sizeof(usableDistance)) || usableDistance <= 0.0f)
            usableDistance = 0.75f;   // the vanilla vent range
    }

    std::int32_t shipMask = 0;
    void* helpers = runtime_->FindClass("Assembly-CSharp.dll", "", "PhysicsHelpers");
    const void* anythingBetween = helpers ? runtime_->FindMethodByName(helpers, "AnythingBetween", 5) : nullptr;
    if (!anythingBetween || !runtime_->GetStaticValueField("Assembly-CSharp.dll", "", "Constants", "ShipOnlyMask", &shipMask, sizeof(shipMask))) {
        LogOnce("VentAsCrewmate: PhysicsHelpers.AnythingBetween / Constants.ShipOnlyMask not found; using the game's own vent check");
        return false;   // without the wall check a crewmate could vent through walls, so do not guess
    }
    float from[2] = { center[0], center[1] }, to[2] = { position[0], position[1] };
    bool useTriggers = false;
    void* args[] = { collider, from, to, &shipMask, &useTriggers };
    std::string error;
    void* boxed = runtime_->Invoke(anythingBetween, nullptr, args, &error);
    if (!error.empty() || !boxed) return false;
    const bool obstructed = *static_cast<bool*>(runtime_->Functions().object_unbox(boxed));
    usable = distance <= usableDistance && !obstructed;
    return true;
}


void FeatureHooks::RunRoutines() {
    if (!runtime_ || !state_) return;
    if (!state_->IsEnabled("AutoTriggerSpores")) {
        autoTriggerSporesElapsedMs_ = 0;
        return;
    }
    if (CurrentMapId() != 5) {
        autoTriggerSporesElapsedMs_ = 0;
        state_->SetEnabled("AutoTriggerSpores", false);
        Log("AutoTriggerSpores disabled: this routine is available only on The Fungle");
        return;
    }
    void* ship = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "ShipStatus", "Instance");
    void* localPlayer = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
    if (!ship || !localPlayer) { autoTriggerSporesElapsedMs_ = 0; return; }
    autoTriggerSporesElapsedMs_ += 100;
    if (autoTriggerSporesElapsedMs_ < 5000) return;
    autoTriggerSporesElapsedMs_ = 0;

    void* mushrooms = runtime_->GetObjectField(ship, "sporeMushrooms");
    if (!mushrooms) { Log("AutoTriggerSpores: Fungle sporeMushrooms collection is unavailable"); return; }
    void* enumerator = runtime_->InvokeByName(mushrooms, "GetEnumerator", 0);
    if (!enumerator) { Log("AutoTriggerSpores: could not get mushroom enumerator"); return; }

    std::uint32_t triggered = 0;
    for (std::uint32_t i = 0; i < 64; ++i) {
        bool hasNext = false;
        if (!runtime_->InvokeBool(enumerator, "MoveNext", hasNext) || !hasNext) break;
        void* entry = runtime_->InvokeByName(enumerator, "get_Current", 0);
        void* mushroom = entry ? runtime_->InvokeByName(entry, "get_Value", 0) : nullptr;
        if (!mushroom) continue;
        void* args[] = { mushroom };
        std::string error;
        runtime_->InvokeByName(localPlayer, "RpcTriggerSpores", 1, args, &error);
        if (error.empty()) ++triggered;
        else Log("AutoTriggerSpores: RpcTriggerSpores failed: " + error);
    }
    runtime_->InvokeByName(enumerator, "Dispose", 0);
    Log("AutoTriggerSpores triggered " + std::to_string(triggered) + " mushroom(s)");
}

void FeatureHooks::ApplySpectatePlayer() {
    if (!runtime_ || !state_) return;
    if (!state_->IsEnabled("SpectatePlayer") && !spectateMovedCamera_) return;

    // The original module uses Camera.main.GetComponent<FollowerCamera>().SetTarget().
    // This reproduces that local-camera behavior without changing network state.
    void* cameraClass = runtime_->FindClass("UnityEngine.CoreModule.dll", "UnityEngine", "Camera");
    const void* mainGetter = cameraClass ? runtime_->FindMethodByName(cameraClass, "get_main", 0) : nullptr;
    void* camera = mainGetter ? runtime_->Invoke(mainGetter, nullptr, nullptr) : nullptr;
    void* followerType = runtime_->TypeObjectForClass("Assembly-CSharp.dll", "", "FollowerCamera");
    if (!camera || !followerType) return;

    void* componentArgs[] = { followerType };
    std::string error;
    void* follower = runtime_->InvokeTyped(camera, "GetComponent", 1, 0, "System.Type", componentArgs, &error);
    if (!follower) {
        if (!error.empty()) Log("SpectatePlayer: could not resolve FollowerCamera component: " + error);
        return;
    }

    void* localPlayer = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
    void* desiredTarget = nullptr;
    const bool enabled = state_->IsEnabled("SpectatePlayer");
    // Never touch the game camera while the module is off and we have not moved it ourselves.
    if (!enabled && !spectateMovedCamera_) return;
    const std::int32_t wantedId = state_->SpectatePlayerId();

    if (enabled && wantedId >= 0) {
        void* players = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "AllPlayerControls");
        std::int32_t count = 0;
        if (players && runtime_->InvokeInt(players, "get_Count", count)) {
            const std::int32_t safeCount = (count < 0 || count > 32) ? 0 : count;
            for (std::int32_t i = 0; i < safeCount; ++i) {
                void* args[] = { &i };
                void* player = runtime_->InvokeByName(players, "get_Item", 1, args);
                std::uint8_t playerId = 255;
                if (player && runtime_->GetValueField(player, "PlayerId", &playerId, sizeof(playerId)) &&
                    static_cast<std::int32_t>(playerId) == wantedId) {
                    desiredTarget = player;
                    break;
                }
            }
        }
    }

    if (!enabled || wantedId < 0) desiredTarget = localPlayer;
    if (!desiredTarget) {
        // A missing selected target is safer as a local-camera fallback than a stale pointer.
        desiredTarget = localPlayer;
    }
    if (!desiredTarget) return;
    if (activeSpectateTarget_ == desiredTarget) return;

    void* targetArgs[] = { desiredTarget };
    error.clear();
    runtime_->InvokeByName(follower, "SetTarget", 1, targetArgs, &error);
    if (error.empty()) {
        activeSpectateTarget_ = desiredTarget;
        spectateMovedCamera_ = enabled;   // once restored to the local player we stop touching the camera
        Log(enabled ? "SpectatePlayer: local camera target changed" : "SpectatePlayer: restored local camera target");
    } else {
        Log("SpectatePlayer: SetTarget failed: " + error);
    }
}

void FeatureHooks::RenderOneRealtimeVote(void* meeting, std::uint8_t sourcePlayerId, std::uint8_t suspectPlayerId) {
    if (!runtime_ || !meeting) return;
    void* gameData = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "GameData", "Instance");
    void* meetingClass = runtime_->FindClass("Assembly-CSharp.dll", "", "MeetingHud");
    if (!gameData || !meetingClass) return;

    void* voterArgs[] = { &sourcePlayerId };
    void* voter = runtime_->InvokeByName(gameData, "GetPlayerById", 1, voterArgs);
    if (!voter) return;

    void* parentObject = nullptr;
    if (suspectPlayerId == 255) {
        parentObject = runtime_->GetObjectField(meeting, "SkippedVoting");
    } else {
        void* states = runtime_->GetObjectField(meeting, "playerStates");
        const std::uintptr_t count = runtime_->ArrayLengthOf(states);
        const std::uintptr_t safeCount = count > 32 ? 0 : count;
        for (std::uintptr_t i = 0; i < safeCount; ++i) {
            void* area = ArrayObjectAt(states, i, *runtime_);
            std::uint8_t playerId = 255;
            if (area && runtime_->GetValueField(area, "<PlayerId>k__BackingField", &playerId, sizeof(playerId)) &&
                playerId == suspectPlayerId) {
                parentObject = area;
                break;
            }
        }
    }
    if (!parentObject) return;
    void* parentTransform = runtime_->InvokeByName(parentObject, "get_transform", 0);
    if (!parentTransform) return;

    const void* bloop = runtime_->FindMethodByName(meetingClass, "BloopAVoteIcon", 3);
    if (!bloop) return;
    std::int32_t iconIndex = 0;
    void* args[] = { voter, &iconIndex, parentTransform };
    std::string error;
    runtime_->Invoke(bloop, meeting, args, &error);   // instance method: MeetingHud.Instance.BloopAVoteIcon(...)
    if (!error.empty()) Log("RealtimeVotes: BloopAVoteIcon failed: " + error);
}

void FeatureHooks::RenderRealtimeVotes(void* meeting) {
    if (!runtime_ || !meeting) return;
    void* skipped = runtime_->GetObjectField(meeting, "SkippedVoting");
    void* skippedGameObject = skipped ? runtime_->InvokeByName(skipped, "get_gameObject", 0) : nullptr;
    if (skippedGameObject) {
        bool active = true;
        void* args[] = { &active };
        runtime_->InvokeByName(skippedGameObject, "SetActive", 1, args);
    }

    void* states = runtime_->GetObjectField(meeting, "playerStates");
    const std::uintptr_t count = runtime_->ArrayLengthOf(states);
    const std::uintptr_t safeCount = count > 32 ? 0 : count;
    for (std::uintptr_t i = 0; i < safeCount; ++i) {
        void* area = ArrayObjectAt(states, i, *runtime_);
        bool didVote = false;
        std::uint8_t sourceId = 255;
        std::uint8_t suspectId = 255;
        if (!area || !runtime_->GetValueField(area, "<DidVote>k__BackingField", &didVote, sizeof(didVote)) || !didVote) continue;
        if (!runtime_->GetValueField(area, "<PlayerId>k__BackingField", &sourceId, sizeof(sourceId)) ||
            !runtime_->GetValueField(area, "<VotedForId>k__BackingField", &suspectId, sizeof(suspectId))) continue;
        RenderOneRealtimeVote(meeting, sourceId, suspectId);
    }
}

void FeatureHooks::ClearRealtimeVotes(void* meeting) {
    if (!runtime_ || !meeting) return;
    void* spreaderType = runtime_->TypeObjectForClass("Assembly-CSharp.dll", "", "VoteSpreader");
    if (!spreaderType) return;

    auto clearArea = [&](void* area) {
        if (!area) return;
        void* getComponentArgs[] = { spreaderType };
        void* spreader = runtime_->InvokeTyped(area, "GetComponent", 1, 0, "System.Type", getComponentArgs);
        if (!spreader) return;
        void* votes = runtime_->GetObjectField(spreader, "Votes");
        std::int32_t count = 0;
        if (votes && runtime_->InvokeInt(votes, "get_Count", count)) {
            if (count < 0 || count > 128) count = 0;
            for (std::int32_t i = 0; i < count; ++i) {
                void* args[] = { &i };
                void* renderer = runtime_->InvokeByName(votes, "get_Item", 1, args);
                if (renderer) {
                    bool visible = false;
                    void* enabledArgs[] = { &visible };
                    runtime_->InvokeByName(renderer, "set_enabled", 1, enabledArgs);
                }
            }
            runtime_->InvokeByName(votes, "Clear", 0);
        }
    };

    void* states = runtime_->GetObjectField(meeting, "playerStates");
    const std::uintptr_t count = runtime_->ArrayLengthOf(states);
    const std::uintptr_t safeCount = count > 32 ? 0 : count;
    for (std::uintptr_t i = 0; i < safeCount; ++i) clearArea(ArrayObjectAt(states, i, *runtime_));
    clearArea(runtime_->GetObjectField(meeting, "SkippedVoting"));
    void* skipped = runtime_->GetObjectField(meeting, "SkippedVoting");
    void* skippedGameObject = skipped ? runtime_->InvokeByName(skipped, "get_gameObject", 0) : nullptr;
    if (skippedGameObject) {
        bool active = false;
        void* args[] = { &active };
        runtime_->InvokeByName(skippedGameObject, "SetActive", 1, args);
    }
}

void FeatureHooks::UpdateRealtimeVotes() {
    if (!runtime_ || !state_) return;
    void* meeting = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "MeetingHud", "Instance");
    const bool enabled = state_->IsEnabled("RealtimeVotes");
    if (!meeting) {
        realtimeVotesWasEnabled_ = false;
        realtimeVotesMeeting_ = nullptr;
        return;
    }
    if (enabled && (!realtimeVotesWasEnabled_ || realtimeVotesMeeting_ != meeting)) {
        RenderRealtimeVotes(meeting);
    } else if (!enabled && realtimeVotesWasEnabled_) {
        ClearRealtimeVotes(meeting);
    }
    realtimeVotesWasEnabled_ = enabled;
    realtimeVotesMeeting_ = meeting;
}

void __fastcall FeatureHooks::MeetingCastVote(void* self, std::uint8_t sourcePlayerId,
                                              std::uint8_t suspectPlayerId, const void* method) {
    HYDRA_FIRST_HIT("MeetingCastVote");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, std::uint8_t, std::uint8_t, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalMeetingCastVote_) : nullptr;
    // VoteImmune: a vote against you is recorded as Skip instead.
    if (p && p->state_->IsEnabled("VoteImmune")) {
        void* local = p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
        std::uint8_t localId = 255;
        if (local && p->runtime_->GetValueField(local, "PlayerId", &localId, sizeof(localId)) &&
            suspectPlayerId == localId && sourcePlayerId != localId) {
            suspectPlayerId = 253;   // PlayerVoteArea.SkippedVote
            LogOnce("VoteImmune: changed a vote against you to Skip");
        }
    }
    if (fn) fn(self, sourcePlayerId, suspectPlayerId, method);
    if (p && p->state_->IsEnabled("RealtimeVotes"))
        p->RenderOneRealtimeVote(self, sourcePlayerId, suspectPlayerId);
}

void __fastcall FeatureHooks::MeetingDeserialize(void* self, void* reader, bool initialState, const void* method) {
    HYDRA_FIRST_HIT("MeetingDeserialize");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, void*, bool, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalMeetingDeserialize_) : nullptr;

    (void)initialState;
    if (p && p->state_->IsEnabled("RealtimeVotes") && !p->IsHost() && reader) {
        std::int32_t oldPosition = 0;
        std::int32_t stateCount = 0;
        std::int32_t remaining = 0;
        const bool havePosition = p->ReadPosition(reader, oldPosition);
        if (havePosition && p->ReadPackedInt(reader, stateCount) &&
            p->BytesRemaining(reader, remaining) && stateCount >= 0 && stateCount <= 32 && stateCount <= remaining) {
            for (std::int32_t i = 0; i < stateCount; ++i) {
                void* message = p->runtime_->InvokeByName(reader, "ReadMessage", 0);
                if (!message) break;
                std::uint8_t sourceTag = 255;
                std::uint8_t suspectId = 255;
                if (!p->runtime_->InvokeByte(message, "get_Tag", sourceTag) || sourceTag > 254 ||
                    !p->ReadByte(message, suspectId)) break;

                void* states = p->runtime_->GetObjectField(self, "playerStates");
                const std::uintptr_t areaCount = p->runtime_->ArrayLengthOf(states);
                const std::uintptr_t safeCount = areaCount > 32 ? 0 : areaCount;
                std::uint8_t oldVote = 255;
                for (std::uintptr_t areaIndex = 0; areaIndex < safeCount; ++areaIndex) {
                    void* area = ArrayObjectAt(states, areaIndex, *p->runtime_);
                    std::uint8_t playerId = 255;
                    if (area && p->runtime_->GetValueField(area, "<PlayerId>k__BackingField", &playerId, sizeof(playerId)) &&
                        playerId == sourceTag) {
                        p->runtime_->GetValueField(area, "<VotedForId>k__BackingField", &oldVote, sizeof(oldVote));
                        break;
                    }
                }
                if (oldVote == 255 && suspectId != 255)
                    p->RenderOneRealtimeVote(self, sourceTag, suspectId);
            }
        }
        if (havePosition && !p->SetReadPosition(reader, oldPosition))
            Log("RealtimeVotes: failed to restore MeetingHud.Deserialize reader position");
    }
    if (fn) fn(self, reader, initialState, method);
}

void* __fastcall FeatureHooks::CoStartGame(void* self, const void* method) {
    HYDRA_FIRST_HIT("CoStartGame");
    FeatureHooks* p = active_;
    if (p) p->fullyLoaded_.store(false, std::memory_order_release);
    using Fn = void* (__fastcall*)(void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalCoStartGame_) : nullptr;
    return fn ? fn(self, method) : nullptr;
}

void __fastcall FeatureHooks::GameStart(void* self, const void* method) {
    HYDRA_FIRST_HIT("GameStart");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, const void*);
    if (p) p->fullyLoaded_.store(true, std::memory_order_release);
    auto fn = p ? reinterpret_cast<Fn>(p->originalGameStart_) : nullptr;
    if (fn) fn(self, method);
}

void __fastcall FeatureHooks::ReportDeadBody(void* self, void* target, const void* method) {
    HYDRA_FIRST_HIT("PlayerControl::ReportDeadBody");
    FeatureHooks* p = active_;
    if (!p) return;
    if (p->state_->IsEnabled("AntiCrash") && !p->fullyLoaded_.load(std::memory_order_acquire)) {
        Log("AntiCrash blocked ReportDeadBody during game initialization");
        return;
    }
    if (p->state_->IsEnabled("DisableMeetings")) return;
    using Fn = void (__fastcall*)(void*, void*, const void*);
    auto fn = reinterpret_cast<Fn>(p->originalReportDeadBody_);
    if (fn) fn(self, target, method);
}

void __fastcall FeatureHooks::RpcEndGame(void* self, std::int32_t reason, bool showAd, const void* method) {
    HYDRA_FIRST_HIT("RpcEndGame");
    FeatureHooks* p = active_;
    if (p && p->state_->IsEnabled("DisableGameEnd")) return;
    using Fn = void (__fastcall*)(void*, std::int32_t, bool, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalRpcEndGame_) : nullptr;
    if (fn) fn(self, reason, showAd, method);
}

void __fastcall FeatureHooks::CheckSporeTrigger(void* self, void* mushroom, const void* method) {
    HYDRA_FIRST_HIT("CheckSporeTrigger");
    FeatureHooks* p = active_;
    if (p && p->state_->IsEnabled("DisableSporeTriggers")) return;
    using Fn = void (__fastcall*)(void*, void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalCheckSporeTrigger_) : nullptr;
    if (fn) fn(self, mushroom, method);
}

void __fastcall FeatureHooks::CheckUseZipline(void* self, void* target, void* zipline, bool fromTop, const void* method) {
    HYDRA_FIRST_HIT("CheckUseZipline");
    FeatureHooks* p = active_;
    if (p && p->state_->IsEnabled("DisableZipline")) return;
    using Fn = void (__fastcall*)(void*, void*, void*, bool, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalCheckUseZipline_) : nullptr;
    if (fn) fn(self, target, zipline, fromTop, method);
}

bool __fastcall FeatureHooks::CanBan(void* self, const void* method) {
    HYDRA_FIRST_HIT("CanBan");
    FeatureHooks* p = active_;
    using Fn = bool (__fastcall*)(void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalCanBan_) : nullptr;
    if (!p || !p->state_->IsEnabled("BanMidGame")) return fn ? fn(self, method) : false;
    void* klass = p->runtime_->FindClass("Assembly-CSharp.dll", "InnerNet", "InnerNetClient");
    const void* getter = klass ? p->runtime_->FindMethodByName(klass, "get_AmHost", 0) : nullptr;
    void* boxed = getter ? p->runtime_->Invoke(getter, self, nullptr) : nullptr;
    if (!boxed || !p->runtime_->Functions().object_unbox) {
        Log("BanMidGame: get_AmHost failed; falling back to original CanBan");
        return fn ? fn(self, method) : false;
    }
    return *static_cast<bool*>(p->runtime_->Functions().object_unbox(boxed));
}

bool __fastcall FeatureHooks::GetAnonymousVotes(void* self, const void* method) {
    HYDRA_FIRST_HIT("GetAnonymousVotes");
    FeatureHooks* p = active_;
    using Fn = bool (__fastcall*)(void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalGetAnonymousVotes_) : nullptr;
    if (p && p->state_->IsEnabled("ShowAnonymousVotes")) return false;
    return fn ? fn(self, method) : true;
}

std::int32_t __fastcall FeatureHooks::GetCrewmateLeadTime(void* self, const void* method) {
    HYDRA_FIRST_HIT("GetCrewmateLeadTime");
    FeatureHooks* p = active_;
    using Fn = std::int32_t (__fastcall*)(void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalGetCrewmateLeadTime_) : nullptr;
    if (p && p->state_->IsEnabled("NoSeekerAnimation")) return 0;
    return fn ? fn(self, method) : 0;
}

float __fastcall FeatureHooks::GetTrueSpeed(void* self, const void* method) {
    HYDRA_FIRST_HIT("PlayerPhysics::get_TrueSpeed");
    FeatureHooks* p = active_;
    using Fn = float (__fastcall*)(void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalGetTrueSpeed_) : nullptr;
    const float base = fn ? fn(self, method) : 0.0f;
    return (p && p->state_->IsEnabled("SpeedModifier")) ? base * p->state_->SpeedMultiplier() : base;
}

std::int32_t __fastcall FeatureHooks::GetBanMinutesLeft(void* self, const void* method) {
    HYDRA_FIRST_HIT("GetBanMinutesLeft");
    FeatureHooks* p = active_;
    using Fn = std::int32_t (__fastcall*)(void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalGetBanMinutesLeft_) : nullptr;
    if (p && p->state_->IsEnabled("BypassDisconnectPenalty")) {
        const float zero = 0.0f;
        p->runtime_->SetValueField(self, "banPoints", &zero, sizeof(zero));
        return 0;
    }
    return fn ? fn(self, method) : 0;
}

bool __fastcall FeatureHooks::GetCanMove(void* self, const void* method) {
    HYDRA_FIRST_HIT("PlayerControl::get_CanMove");
    FeatureHooks* p = active_;
    using Fn = bool (__fastcall*)(void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalGetCanMove_) : nullptr;
    if (p && p->state_->IsEnabled("MoveInVents")) {
        bool inVent = false;
        if (p->runtime_->GetValueField(self, "inVent", &inVent, sizeof(inVent)) && inVent) {
            // Do not override movement while the chat window is open.
            void* hud = p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "HudManager", "Instance");
            void* chat = hud ? p->runtime_->GetObjectField(hud, "Chat") : nullptr;
            bool chatOpen = false;
            if (chat && p->runtime_->InvokeBool(chat, "get_IsOpenOrOpening", chatOpen) && !chatOpen)
                return true;
        }
    }
    return fn ? fn(self, method) : false;
}

float __fastcall FeatureHooks::VentCanUse(void* self, void* playerData, bool* canUse,
                                          bool* couldUse, const void* method) {
    HYDRA_FIRST_HIT("VentCanUse");
    FeatureHooks* p = active_;
    using Fn = float (__fastcall*)(void*, void*, bool*, bool*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalVentCanUse_) : nullptr;
    if (!fn) return 0.0f;
    if (!p || !p->state_ || !p->state_->IsEnabled("VentAsCrewmate") ||
        !self || !playerData || !canUse || !couldUse) {
        return fn(self, playerData, canUse, couldUse, method);
    }

    // Only extend the local player's permission.
    void* localPlayer = p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
    void* localData = localPlayer ? p->runtime_->InvokeByName(localPlayer, "get_Data", 0) : nullptr;
    if (!localData || localData != playerData) return fn(self, playerData, canUse, couldUse, method);

    bool dead = true;
    if (!p->runtime_->GetValueField(playerData, "IsDead", &dead, sizeof(dead)) || dead)
        return fn(self, playerData, canUse, couldUse, method);

    // Preferred path: let the game's own Vent.CanUse run (range, walls, cleaning) with the role allowed to vent.
    // ApplyHudOverrides keeps CanVent on every frame; this covers the gap if that has not run yet.
    void* role = p->runtime_->GetObjectField(playerData, "Role");
    bool originalCanVent = false;
    const bool haveField = role && p->runtime_->GetValueField(role, "CanVent", &originalCanVent, sizeof(originalCanVent));
    if (haveField && originalCanVent) return fn(self, playerData, canUse, couldUse, method);
    if (haveField) {
        const bool temporaryPermission = true;
        if (p->runtime_->SetValueField(role, "CanVent", &temporaryPermission, sizeof(temporaryPermission))) {
            const float result = fn(self, playerData, canUse, couldUse, method);
            LogOnce(std::string("VentAsCrewmate: Vent.CanUse ran with CanVent allowed; canUse=") + (*canUse ? "true" : "false") +
                    " couldUse=" + (*couldUse ? "true" : "false"));
            if (!p->ventFlagForced_)   // keep it on if the per-frame override owns it; otherwise restore immediately
                p->runtime_->SetValueField(role, "CanVent", &originalCanVent, sizeof(originalCanVent));
            return result;
        }
    }
    // The role flag is not usable as a field: re-evaluate range and walls ourselves (like the original SkipVentChecks).
    float distance = 0.0f;
    bool usable = false;
    if (!p->ComputeVentUsability(self, localPlayer, distance, usable))
        return fn(self, playerData, canUse, couldUse, method);
    *couldUse = true;
    *canUse = usable;
    return distance;
}


void __fastcall FeatureHooks::SetVisible(void* self, bool visible, const void* method) {
    HYDRA_FIRST_HIT("SetVisible");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, bool, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalSetVisible_) : nullptr;
    if (p && p->state_->IsEnabled("ShowGhosts")) {
        void* data = p->runtime_->InvokeByName(self, "get_Data", 0);
        bool dead = false;
        if (data && p->runtime_->GetValueField(data, "IsDead", &dead, sizeof(dead)) && dead) {
            void* cosmetics = p->runtime_->GetObjectField(self, "cosmetics");
            if (cosmetics) {
                bool forceVisible = true;
                void* args[] = { &forceVisible };
                p->runtime_->InvokeByName(cosmetics, "set_Visible", 1, args);
            }
            return;
        }
    }
    if (fn) fn(self, visible, method);
}

void __fastcall FeatureHooks::SetChatVisible(void* self, bool visible, const void* method) {
    HYDRA_FIRST_HIT("SetChatVisible");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, bool, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalSetChatVisible_) : nullptr;
    if (p && p->state_->IsEnabled("AlwaysVisibleChat")) visible = true;
    if (fn) fn(self, visible, method);
}

void __fastcall FeatureHooks::MatchInfoUpdate(void* self, const void* method) {
    HYDRA_FIRST_HIT("MatchInfoUpdate");
    FeatureHooks* p = active_;
    if (p && p->state_->IsEnabled("AlwaysVisibleChat")) {
        void* position = p->runtime_->GetObjectField(self, "aspectPosition");
        float adjusted = 0.0f;
        if (position && p->runtime_->GetValueField(self, "adjustedDistanceFromEdge", &adjusted, sizeof(adjusted))) {
            p->SetFloatProperty(position, "set_DistanceFromEdge", adjusted);
        }
        // The source Harmony prefix suppresses MatchInfoHudButton.Update while
        // AlwaysVisibleChat is active, preserving the adjusted edge distance.
        return;
    }
    using Fn = void (__fastcall*)(void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalMatchInfoUpdate_) : nullptr;
    if (fn) fn(self, method);
}

void __fastcall FeatureHooks::ShowDisconnectNotification(void* self, void* playerName,
                                                          std::int32_t reason, const void* method) {
    HYDRA_FIRST_HIT("ShowDisconnectNotification");
    FeatureHooks* p = active_;
    if (!p || !p->state_->IsEnabled("AccurateDisconnectReason")) {
        using Fn = void (__fastcall*)(void*, void*, std::int32_t, const void*);
        auto fn = p ? reinterpret_cast<Fn>(p->originalShowDisconnectNotification_) : nullptr;
        if (fn) fn(self, playerName, reason, method);
        return;
    }

    // The original method already handles ExitGame (0), Banned (6),
    // Kicked (7), and Error (14) correctly. Hydra replaces the generic
    // notification for the remaining reasons with a reason-specific message.
    if (reason == 0 || reason == 6 || reason == 7 || reason == 14) {
        using Fn = void (__fastcall*)(void*, void*, std::int32_t, const void*);
        auto fn = reinterpret_cast<Fn>(p->originalShowDisconnectNotification_);
        if (fn) fn(self, playerName, reason, method);
        return;
    }

    const std::wstring name = p->runtime_->ReadString(playerName);
    const wchar_t* description = L"was disconnected for an unknown reason.";
    switch (reason) {
        case 10: description = L"was banned by the Among Us anticheat for hacking."; break;
        case 34: description = L"was kicked due to duplicate login."; break;
        case 44: description = L"was kicked due to timeout."; break;
        default: break;
    }
    std::wstring message = name.empty() ? L"A player " : name + L" ";
    message += description;

    void* hud = p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "HudManager", "Instance");
    void* notifier = hud ? p->runtime_->GetObjectField(hud, "Notifier") : nullptr;
    void* text = p->runtime_->NewString(message);
    if (!notifier || !text) {
        Log("AccurateDisconnectReason: notifier unavailable; using original notification");
        using Fn = void (__fastcall*)(void*, void*, std::int32_t, const void*);
        auto fn = reinterpret_cast<Fn>(p->originalShowDisconnectNotification_);
        if (fn) fn(self, playerName, reason, method);
        return;
    }
    void* args[] = { text };
    std::string error;
    p->runtime_->InvokeByName(notifier, "AddDisconnectMessage", 1, args, &error);
    if (!error.empty()) {
        Log("AccurateDisconnectReason failed: " + error);
        using Fn = void (__fastcall*)(void*, void*, std::int32_t, const void*);
        auto fn = reinterpret_cast<Fn>(p->originalShowDisconnectNotification_);
        if (fn) fn(self, playerName, reason, method);
    }
}

void __fastcall FeatureHooks::ValidateStat(void* self, std::int32_t stat, const void* method) {
    HYDRA_FIRST_HIT("ValidateStat");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, std::int32_t, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalValidateStat_) : nullptr;
    if (p && p->state_->IsEnabled("UpdateStatsFreeplay")) {
        const bool tracking = true;
        if (!p->runtime_->SetValueField(self, "isTrackingStats", &tracking, sizeof(tracking))) {
            Log("UpdateStatsFreeplay: could not set PlayerStatsData.isTrackingStats");
        }
    }
    if (fn) fn(self, stat, method);
}

// ShhhBehaviour.PlayAnimation is a coroutine: it returns an IEnumerator the game then runs, so the
// detour must forward the original's return value (or return null when skipping, like the C# prefix does).
void* __fastcall FeatureHooks::PlayShhhAnimation(void* self, const void* method) {
    HYDRA_FIRST_HIT("PlayShhhAnimation");
    FeatureHooks* p = active_;
    if (p && p->state_->IsEnabled("SkipShhhAnimation")) return nullptr;
    using Fn = void* (__fastcall*)(void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalPlayShhhAnimation_) : nullptr;
    return fn ? fn(self, method) : nullptr;
}


bool FeatureHooks::IsFreePlayGame() const {
    if (!runtime_) return false;
    void* client = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "AmongUsClient", "Instance");
    std::int32_t mode = -1;
    return client && runtime_->GetValueField(client, "NetworkMode", &mode, sizeof(mode)) && mode == 2;
}

bool FeatureHooks::IsOnlineGame() const {
    if (!runtime_) return false;
    void* client = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "AmongUsClient", "Instance");
    if (!client) return false;
    // NetworkModes: LocalGame=0, OnlineGame=1, FreePlay=2 in metadata v31.
    std::int32_t mode = -1;
    return runtime_->GetValueField(client, "NetworkMode", &mode, sizeof(mode)) && mode == 1;
}

// RPC / game-data validation exists to police OTHER players on a network. It must never run in practice
// (FreePlay) mode, where there is no remote party, and never against the local player's own messages
// (the original Anticheat.Flag explicitly refuses to flag the local player for the same reason). A check
// that wrongly rejects a legitimate message silently drops it, which can break tasks, doors, and more.
bool FeatureHooks::ShouldValidateRpcFrom(void* sourcePlayer) const {
    if (!runtime_ || !state_ || !state_->AnticheatEnabled()) return false;   // opt-in via the menu / ini
    void* client = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "AmongUsClient", "Instance");
    std::int32_t mode = -1;
    if (!client || !runtime_->GetValueField(client, "NetworkMode", &mode, sizeof(mode))) return false;
    if (mode == 2) return false;   // NetworkModes.FreePlay
    if (sourcePlayer) {
        void* local = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
        if (local && sourcePlayer == local) return false;
    }
    return true;
}

bool FeatureHooks::IsPrivateOrLocalGame() const {
    if (!runtime_) return false;
    void* client = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "AmongUsClient", "Instance");
    std::int32_t mode = -1;
    if (!client || !runtime_->GetValueField(client, "NetworkMode", &mode, sizeof(mode))) return false;
    // NetworkModes: LocalGame=0, OnlineGame=1, FreePlay=2 in the bundled metadata.
    if (mode == 0 || mode == 2) return true;
    if (mode != 1) return false;
    // For online sessions, fail closed unless the game's own getter confirms a private room.
    bool isPublic = true;
    if (!runtime_->InvokeBool(client, "get_IsGamePublic", isPublic)) return false;
    return !isPublic;
}

bool FeatureHooks::IsHost() const {
    if (!runtime_) return false;
    void* instance = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "AmongUsClient", "Instance");
    void* klass = runtime_->FindClass("Assembly-CSharp.dll", "InnerNet", "InnerNetClient");
    const void* getter = klass ? runtime_->FindMethodByName(klass, "get_AmHost", 0) : nullptr;
    if (!instance || !getter) return false;
    void* boxed = runtime_->Invoke(getter, instance, nullptr);
    if (!boxed || !runtime_->Functions().object_unbox) return false;
    return *static_cast<bool*>(runtime_->Functions().object_unbox(boxed));
}

bool FeatureHooks::ReadByte(void* reader, std::uint8_t& value) const {
    if (!reader || !runtime_) return false;
    void* boxed = runtime_->InvokeByName(reader, "ReadByte", 0);
    if (!boxed || !runtime_->Functions().object_unbox) return false;
    value = *static_cast<std::uint8_t*>(runtime_->Functions().object_unbox(boxed));
    return true;
}

bool FeatureHooks::ReadPosition(void* reader, std::int32_t& value) const {
    return reader && runtime_ && runtime_->InvokeInt(reader, "get_Position", value);
}

bool FeatureHooks::SetReadPosition(void* reader, std::int32_t value) const {
    if (!reader || !runtime_) return false;
    void* args[] = { &value };
    std::string error;
    return runtime_->InvokeByName(reader, "set_Position", 1, args, &error) != nullptr || error.empty();
}

bool FeatureHooks::BytesRemaining(void* reader, std::int32_t& value) const {
    return reader && runtime_ && runtime_->InvokeInt(reader, "get_BytesRemaining", value);
}


bool FeatureHooks::ReadPackedUInt(void* reader, std::uint32_t& value) const {
    if (!reader || !runtime_) return false;
    void* boxed = runtime_->InvokeByName(reader, "ReadPackedUInt32", 0);
    if (!boxed || !runtime_->Functions().object_unbox) return false;
    value = *static_cast<std::uint32_t*>(runtime_->Functions().object_unbox(boxed));
    return true;
}

bool FeatureHooks::ReadPackedInt(void* reader, std::int32_t& value) const {
    if (!reader || !runtime_) return false;
    void* boxed = runtime_->InvokeByName(reader, "ReadPackedInt32", 0);
    if (!boxed || !runtime_->Functions().object_unbox) return false;
    value = *static_cast<std::int32_t*>(runtime_->Functions().object_unbox(boxed));
    return true;
}

bool FeatureHooks::ReadInt32(void* reader, std::int32_t& value) const {
    if (!reader || !runtime_) return false;
    void* boxed = runtime_->InvokeByName(reader, "ReadInt32", 0);
    if (!boxed || !runtime_->Functions().object_unbox) return false;
    value = *static_cast<std::int32_t*>(runtime_->Functions().object_unbox(boxed));
    return true;
}

bool FeatureHooks::ReadUInt32(void* reader, std::uint32_t& value) const {
    if (!reader || !runtime_) return false;
    void* boxed = runtime_->InvokeByName(reader, "ReadUInt32", 0);
    if (!boxed || !runtime_->Functions().object_unbox) return false;
    value = *static_cast<std::uint32_t*>(runtime_->Functions().object_unbox(boxed));
    return true;
}

bool FeatureHooks::ReadBoolean(void* reader, bool& value) const {
    if (!reader || !runtime_) return false;
    void* boxed = runtime_->InvokeByName(reader, "ReadBoolean", 0);
    if (!boxed || !runtime_->Functions().object_unbox) return false;
    value = *static_cast<bool*>(runtime_->Functions().object_unbox(boxed));
    return true;
}

bool FeatureHooks::ReadSByte(void* reader, std::int8_t& value) const {
    if (!reader || !runtime_) return false;
    void* boxed = runtime_->InvokeByName(reader, "ReadSByte", 0);
    if (!boxed || !runtime_->Functions().object_unbox) return false;
    value = *static_cast<std::int8_t*>(runtime_->Functions().object_unbox(boxed));
    return true;
}

bool FeatureHooks::ReadString(void* reader, std::wstring& value) const {
    if (!reader || !runtime_) return false;
    void* stringObject = runtime_->InvokeByName(reader, "ReadString", 0);
    if (!stringObject) return false;
    value = runtime_->ReadString(stringObject);
    return true;
}

bool FeatureHooks::IsInLobby() const {
    return runtime_ && runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "LobbyBehaviour", "Instance") != nullptr;
}

bool FeatureHooks::IsHideAndSeek() const {
    if (!runtime_) return false;
    void* klass = runtime_->FindClass("Assembly-CSharp.dll", "", "GameManager");
    const void* getter = klass ? runtime_->FindMethodByName(klass, "get_Instance", 0) : nullptr;
    void* manager = getter ? runtime_->Invoke(getter, nullptr, nullptr) : nullptr;
    bool result = false;
    return manager && runtime_->InvokeBool(manager, "IsHideAndSeek", result) && result;
}

bool FeatureHooks::IsPlayerDead(void* player) const {
    if (!runtime_ || !player) return false;
    void* data = runtime_->InvokeByName(player, "get_Data", 0);
    bool dead = false;
    if (data && runtime_->GetValueField(data, "IsDead", &dead, sizeof(dead))) return dead;
    return false;
}

bool FeatureHooks::IsPlayerImpostor(void* player) const {
    if (!runtime_ || !player) return false;
    void* data = runtime_->InvokeByName(player, "get_Data", 0);
    void* role = data ? runtime_->GetObjectField(data, "Role") : nullptr;
    bool impostor = false;
    if (role && runtime_->InvokeBool(role, "get_IsImpostor", impostor)) return impostor;
    return false;
}

bool FeatureHooks::IsVanillaAnticheatPresent() const {
    if (!runtime_) return false;
    // Match Utilities.IsAnticheatPresent from the supplied source: modded
    // protocol and local/Freeplay ownership are not treated as vanilla server mode.
    void* constants = runtime_->FindClass("Assembly-CSharp.dll", "", "Constants");
    const void* moddedGetter = constants ? runtime_->FindMethodByName(constants, "IsVersionModded", 0) : nullptr;
    if (!moddedGetter || !runtime_->Functions().object_unbox) return false;
    void* boxedModded = runtime_->Invoke(moddedGetter, nullptr, nullptr);
    if (!boxedModded) return false;
    const bool isModded = *static_cast<bool*>(runtime_->Functions().object_unbox(boxedModded));
    if (isModded) return false;

    void* localPlayer = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
    void* data = localPlayer ? runtime_->InvokeByName(localPlayer, "get_Data", 0) : nullptr;
    std::int32_t ownerId = -2;
    if (!data || !runtime_->GetValueField(data, "OwnerId", &ownerId, sizeof(ownerId))) return false;
    return ownerId != -2; // OwnerIds.Host is -2 in the original source.
}

void* FeatureHooks::FindNetObjectById(void* client, std::uint32_t netId) const {
    if (!runtime_ || !client) return nullptr;
    void* objects = runtime_->GetObjectField(client, "allObjects");
    if (!objects) return nullptr;
    void* args[] = { &netId };
    std::string error;
    void* result = runtime_->InvokeByName(objects, "get_Item", 1, args, &error);
    return error.empty() ? result : nullptr;
}

bool FeatureHooks::PlayerCanVent(void* player) const {
    if (!runtime_ || !player) return false;
    void* data = runtime_->InvokeByName(player, "get_Data", 0);
    void* role = data ? runtime_->GetObjectField(data, "Role") : nullptr;
    bool canVent = false;
    return role && runtime_->GetValueField(role, "CanVent", &canVent, sizeof(canVent)) && canVent;
}

bool FeatureHooks::VisualTasksEnabled() const {
    if (!runtime_) return false;
    void* klass = runtime_->FindClass("Assembly-CSharp.dll", "", "GameManager");
    const void* getter = klass ? runtime_->FindMethodByName(klass, "get_Instance", 0) : nullptr;
    void* manager = getter ? runtime_->Invoke(getter, nullptr, nullptr) : nullptr;
    void* logic = manager ? runtime_->InvokeByName(manager, "get_LogicOptions", 0) : nullptr;
    bool enabled = false;
    return logic && runtime_->InvokeBool(logic, "GetVisualTasks", enabled) && enabled;
}

std::int32_t FeatureHooks::CurrentMapId() const {
    if (!runtime_) return -1;
    void* managerClass = runtime_->FindClass("Assembly-CSharp.dll", "", "GameOptionsManager");
    const void* getter = managerClass ? runtime_->FindMethodByName(managerClass, "get_Instance", 0) : nullptr;
    void* manager = getter ? runtime_->Invoke(getter, nullptr, nullptr) : nullptr;
    void* options = manager ? runtime_->InvokeByName(manager, "get_CurrentGameOptions", 0) : nullptr;
    std::int32_t id = -1;
    if (options && runtime_->InvokeInt(options, "get_MapId", id)) return id;
    void* client = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "AmongUsClient", "Instance");
    if (client && runtime_->GetValueField(client, "TutorialMapId", &id, sizeof(id))) return id;
    return -1;
}

void __fastcall FeatureHooks::PlayerControlHandleRpc(void* self, std::uint8_t callId,
                                                       void* reader, const void* method) {
    HYDRA_FIRST_HIT("PlayerControlHandleRpc");
    FeatureHooks* p = active_;
    if (!p) return;
    {
        void* rpcSource = self;
        if (!p->ShouldValidateRpcFrom(rpcSource)) {
            using PassFn = void (__fastcall*)(void*, std::uint8_t, void*, const void*);
            if (auto passthrough = reinterpret_cast<PassFn>(p->originalPlayerControlHandleRpc_)) passthrough(self, callId, reader, method);
            return;
        }
    }
    using metadata::RpcCall;
    constexpr auto kExiled = static_cast<std::uint8_t>(RpcCall::Exiled);
    constexpr auto kCheckName = static_cast<std::uint8_t>(RpcCall::CheckName);
    constexpr auto kReportDeadBody = static_cast<std::uint8_t>(RpcCall::ReportDeadBody);
    constexpr auto kSetStartCounter = static_cast<std::uint8_t>(RpcCall::SetStartCounter);
    constexpr auto kSetLevel = static_cast<std::uint8_t>(RpcCall::SetLevel);

    // These are source-derived validations from Hydra's original RPC checks.
    // No punishment is issued here: invalid messages are dropped locally and logged.
    if (callId == kExiled) {
        Log("Anticheat blocked unused Exiled RPC");
        return;
    }
    if (callId == kCheckName) {
        std::int32_t position = 0;
        std::wstring name;
        if (!p->ReadPosition(reader, position) || !p->ReadString(reader, name)) {
            Log("Anticheat dropped malformed CheckName RPC");
            return;
        }
        const bool restored = p->SetReadPosition(reader, position);
        if (!restored) { Log("Anticheat dropped CheckName RPC because reader restore failed"); return; }
        if (name.size() > 10 || name.find(L'<') != std::wstring::npos) {
            Log("Anticheat blocked invalid CheckName payload");
            return;
        }
    }
    if (callId == kReportDeadBody && p->IsHideAndSeek()) {
        Log("Anticheat blocked ReportDeadBody in Hide and Seek");
        return;
    }
    if (callId == kSetStartCounter) {
        std::int32_t position = 0;
        std::int32_t clientId = 0;
        std::int8_t counter = 0;
        if (!p->ReadPosition(reader, position) || !p->ReadPackedInt(reader, clientId) || !p->ReadSByte(reader, counter)) {
            Log("Anticheat dropped malformed SetStartCounter RPC");
            return;
        }
        const bool restored = p->SetReadPosition(reader, position);
        if (!restored) { Log("Anticheat dropped SetStartCounter RPC because reader restore failed"); return; }
        void* client = p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "AmongUsClient", "Instance");
        std::int32_t hostId = -1;
        std::int32_t ownerId = -1;
        const bool haveIds = client && p->runtime_->GetValueField(client, "HostId", &hostId, sizeof(hostId)) &&
                             p->runtime_->GetValueField(self, "OwnerId", &ownerId, sizeof(ownerId));
        if (haveIds && ownerId != hostId && counter != -1) {
            Log("Anticheat blocked non-host SetStartCounter RPC");
            return;
        }
    }
    if (callId == kSetLevel) {
        std::int32_t position = 0;
        std::uint32_t level = 0;
        if (!p->ReadPosition(reader, position) || !p->ReadPackedUInt(reader, level)) {
            Log("Anticheat dropped malformed SetLevel RPC");
            return;
        }
        const bool restored = p->SetReadPosition(reader, position);
        if (!restored) { Log("Anticheat dropped SetLevel RPC because reader restore failed"); return; }
        const bool inGame = p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "ShipStatus", "Instance") != nullptr;
        if (level > 10000 || inGame) {
            Log("Anticheat blocked invalid SetLevel RPC");
            return;
        }
    }
    if (callId == static_cast<std::uint8_t>(RpcCall::CompleteTask)) { // CompleteTask
        std::int32_t position = 0;
        std::uint32_t taskIndex = 0;
        if (!p->ReadPosition(reader, position) || !p->ReadPackedUInt(reader, taskIndex)) {
            Log("Anticheat dropped malformed CompleteTask RPC");
            return;
        }
        const bool restored = p->SetReadPosition(reader, position);
        if (!restored) { Log("Anticheat dropped CompleteTask RPC because reader restore failed"); return; }
        void* data = p->runtime_->InvokeByName(self, "get_Data", 0);
        void* tasks = data ? p->runtime_->GetObjectField(data, "Tasks") : nullptr;
        std::int32_t taskCount = 0;
        const bool hasShip = p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "ShipStatus", "Instance") != nullptr;
        if (!hasShip || p->IsPlayerImpostor(self) || !tasks || !p->runtime_->InvokeInt(tasks, "get_Count", taskCount) ||
            static_cast<std::uint64_t>(taskIndex) + 1u > static_cast<std::uint64_t>(taskCount)) {
            Log("Anticheat blocked invalid CompleteTask RPC");
            return;
        }
    }
    if (callId == static_cast<std::uint8_t>(RpcCall::SetColor)) { // SetColor; host-only in Hydra's original check.
        std::int32_t position = 0;
        std::uint32_t netId = 0;
        std::uint8_t color = 0;
        if (!p->ReadPosition(reader, position) || !p->ReadUInt32(reader, netId) || !p->ReadByte(reader, color)) {
            Log("Anticheat dropped malformed SetColor RPC");
            return;
        }
        const bool restored = p->SetReadPosition(reader, position);
        if (!restored) { Log("Anticheat dropped SetColor RPC because reader restore failed"); return; }
        void* data = p->runtime_->InvokeByName(self, "get_Data", 0);
        std::uint32_t expectedNetId = 0;
        bool haveNetId = data && p->runtime_->GetValueField(data, "NetId", &expectedNetId, sizeof(expectedNetId));
        void* colors = p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "Palette", "ColorNames");
        const auto colorCount = colors ? p->runtime_->ArrayLengthOf(colors) : 0;
        void* client = p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "AmongUsClient", "Instance");
        std::int32_t hostId = -1, ownerId = -1;
        const bool knownOwner = client && p->runtime_->GetValueField(client, "HostId", &hostId, sizeof(hostId)) &&
                                p->runtime_->GetValueField(self, "OwnerId", &ownerId, sizeof(ownerId));
        if ((knownOwner && ownerId != hostId && p->IsHost()) ||
            (haveNetId && netId != expectedNetId) || (colorCount && color >= colorCount)) {
            Log("Anticheat blocked invalid or unauthorized SetColor RPC");
            return;
        }
    }
    if (callId == static_cast<std::uint8_t>(RpcCall::SetName)) { // SetName
        std::int32_t position = 0;
        std::uint32_t netId = 0;
        std::wstring name;
        if (!p->ReadPosition(reader, position) || !p->ReadUInt32(reader, netId) || !p->ReadString(reader, name)) {
            Log("Anticheat dropped malformed SetName RPC");
            return;
        }
        const bool restored = p->SetReadPosition(reader, position);
        if (!restored) { Log("Anticheat dropped SetName RPC because reader restore failed"); return; }
        void* data = p->runtime_->InvokeByName(self, "get_Data", 0);
        std::uint32_t expectedDataNetId = 0;
        const bool haveDataNetId = data && p->runtime_->GetValueField(data, "NetId", &expectedDataNetId, sizeof(expectedDataNetId));
        std::uint32_t playerNetId = 0;
        const bool havePlayerNetId = p->runtime_->GetValueField(self, "NetId", &playerNetId, sizeof(playerNetId));
        void* client = p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "AmongUsClient", "Instance");
        std::int32_t hostId = -1, ownerId = -1;
        const bool knownOwner = client && p->runtime_->GetValueField(client, "HostId", &hostId, sizeof(hostId)) &&
                                p->runtime_->GetValueField(self, "OwnerId", &ownerId, sizeof(ownerId));
        if (name.size() > 12 || name.find(L'<') != std::wstring::npos ||
            (p->IsHost() && knownOwner && ownerId != hostId && haveDataNetId && netId != expectedDataNetId) ||
            (p->IsHost() && knownOwner && ownerId == hostId && havePlayerNetId && netId != playerNetId)) {
            Log("Anticheat blocked invalid or unauthorized SetName RPC");
            return;
        }
    }
    if (callId == static_cast<std::uint8_t>(RpcCall::SetScanner)) { // SetScanner
        std::int32_t position = 0;
        bool scanning = false;
        if (!p->ReadPosition(reader, position) || !p->ReadBoolean(reader, scanning)) {
            Log("Anticheat dropped malformed SetScanner RPC");
            return;
        }
        const bool restored = p->SetReadPosition(reader, position);
        if (!restored) { Log("Anticheat dropped SetScanner RPC because reader restore failed"); return; }
        if (scanning && (!p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "ShipStatus", "Instance") ||
                         p->IsPlayerImpostor(self) || !p->VisualTasksEnabled())) {
            Log("Anticheat blocked invalid SetScanner RPC");
            return;
        }
    }

    using Fn = void (__fastcall*)(void*, std::uint8_t, void*, const void*);
    auto fn = reinterpret_cast<Fn>(p->originalPlayerControlHandleRpc_);
    if (fn) fn(self, callId, reader, method);
}

void __fastcall FeatureHooks::PlayerPhysicsHandleRpc(void* self, std::uint8_t callId,
                                                      void* reader, const void* method) {
    HYDRA_FIRST_HIT("PlayerPhysicsHandleRpc");
    FeatureHooks* p = active_;
    if (!p) return;
    {
        void* rpcSource = p->runtime_->GetObjectField(self, "myPlayer");
        if (!p->ShouldValidateRpcFrom(rpcSource)) {
            using PassFn = void (__fastcall*)(void*, std::uint8_t, void*, const void*);
            if (auto passthrough = reinterpret_cast<PassFn>(p->originalPlayerPhysicsHandleRpc_)) passthrough(self, callId, reader, method);
            return;
        }
    }
    using metadata::RpcCall;
    constexpr auto kPlayAnimation = static_cast<std::uint8_t>(RpcCall::PlayAnimation);
    constexpr auto kEnterVent = static_cast<std::uint8_t>(RpcCall::EnterVent);
    constexpr auto kExitVent = static_cast<std::uint8_t>(RpcCall::ExitVent);
    constexpr auto kClimbLadder = static_cast<std::uint8_t>(RpcCall::ClimbLadder);
    constexpr auto kUsePlatform = static_cast<std::uint8_t>(RpcCall::UsePlatform);

    void* player = p->runtime_->GetObjectField(self, "myPlayer");
    if (callId == kPlayAnimation && (p->IsInLobby() || p->IsPlayerImpostor(player) || !p->VisualTasksEnabled())) {
        Log("Anticheat blocked invalid PlayAnimation RPC");
        return;
    }
    if ((callId == kEnterVent || callId == kExitVent || callId == kClimbLadder || callId == kUsePlatform) &&
        !p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "ShipStatus", "Instance")) {
        Log("Anticheat blocked game-world RPC while ShipStatus is unavailable");
        return;
    }
    if ((callId == kEnterVent || callId == kExitVent) && player && !p->IsPlayerDead(player) && !p->PlayerCanVent(player)) {
        Log("Anticheat blocked vent RPC from a role that cannot vent");
        return;
    }
    if ((callId == kEnterVent || callId == kExitVent) && player && p->IsHideAndSeek() && p->IsPlayerImpostor(player)) {
        Log("Anticheat blocked seeker vent RPC in Hide and Seek");
        return;
    }
    if (callId == kClimbLadder) {
        const std::int32_t map = p->CurrentMapId();
        if ((map != 4 && map != 5) || (player && p->IsPlayerDead(player))) {
            Log("Anticheat blocked ClimbLadder RPC outside Airship/Fungle or from a dead player");
            return;
        }
    }
    if (callId == kUsePlatform && (p->CurrentMapId() != 4 || p->IsHideAndSeek())) {
        Log("Anticheat blocked UsePlatform RPC outside Airship or in Hide and Seek");
        return;
    }
    using Fn = void (__fastcall*)(void*, std::uint8_t, void*, const void*);
    auto fn = reinterpret_cast<Fn>(p->originalPlayerPhysicsHandleRpc_);
    if (fn) fn(self, callId, reader, method);
}

void __fastcall FeatureHooks::VoteBanSystemHandleRpc(void* self, std::uint8_t callId,
                                                        void* reader, const void* method) {
    HYDRA_FIRST_HIT("VoteBanSystemHandleRpc");
    FeatureHooks* p = active_;
    if (!p) return;
    const bool validate = p->ShouldValidateRpcFrom(nullptr);
    if (!validate && !p->state_->IsEnabled("AntiKick")) {
        using PassFn = void (__fastcall*)(void*, std::uint8_t, void*, const void*);
        if (auto passthrough = reinterpret_cast<PassFn>(p->originalVoteBanSystemHandleRpc_)) passthrough(self, callId, reader, method);
        return;
    }
    constexpr auto kAddVote = static_cast<std::uint8_t>(metadata::RpcCall::AddVote);
    if (callId == kAddVote) {
        std::int32_t position = 0;
        std::int32_t sourceClientId = -1;
        std::int32_t targetClientId = -1;
        if (!p->ReadPosition(reader, position) || !p->ReadInt32(reader, sourceClientId) ||
            !p->ReadInt32(reader, targetClientId)) {
            Log("Anticheat dropped malformed AddVote RPC");
            return;
        }
        const bool restored = p->SetReadPosition(reader, position);
        if (!restored) { Log("Anticheat dropped AddVote RPC because reader restore failed"); return; }
        void* client = p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "AmongUsClient", "Instance");
        void* lookupClass = p->runtime_->FindClass("Assembly-CSharp.dll", "InnerNet", "InnerNetClient");
        const void* findClient = lookupClass ? p->runtime_->FindMethodByName(lookupClass, "FindClientById", 1) : nullptr;
        void* args[] = { &sourceClientId };
        if (p->state_->IsEnabled("AntiKick") && p->IsHost() && client) {
            std::int32_t localClientId = -1;
            if (p->runtime_->GetValueField(client, "ClientId", &localClientId, sizeof(localClientId)) &&
                targetClientId == localClientId) {
                Log("AntiKick blocked a votekick targeting the local host");
                return;
            }
        }
        void* clientData = findClient ? p->runtime_->Invoke(findClient, client, args) : nullptr;
        void* character = clientData ? p->runtime_->GetObjectField(clientData, "Character") : nullptr;
        void* meeting = p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "MeetingHud", "Instance");
        if (validate && (!clientData || !character || p->IsPlayerDead(character) || !meeting)) {
            Log("Anticheat blocked AddVote RPC from an unknown/dead player or outside a meeting");
            return;
        }
        (void)targetClientId; // target is part of the vote payload; source validation is the security boundary.
    }
    using Fn = void (__fastcall*)(void*, std::uint8_t, void*, const void*);
    auto fn = reinterpret_cast<Fn>(p->originalVoteBanSystemHandleRpc_);
    if (fn) fn(self, callId, reader, method);
}

void __fastcall FeatureHooks::HandleGameData(void* self, void* parentReader, const void* method) {
    HYDRA_FIRST_HIT("InnerNetClient::HandleGameData");
    FeatureHooks* p = active_;
    if (!p) return;
    if (p->state_->IsEnabled("AntiOverload") && parentReader) {
        std::int32_t length = 0;
        if (p->runtime_->GetValueField(parentReader, "Length", &length, sizeof(length)) && length > 1400) {
            // MessageReader.Recycle is the same cleanup Hydra uses for oversized game data.
            p->runtime_->InvokeByName(parentReader, "Recycle", 0);
            Log("AntiOverload recycled incoming game-data message larger than 1400 bytes");
            return;
        }
        if (length < 0) {
            p->runtime_->InvokeByName(parentReader, "Recycle", 0);
            Log("AntiOverload recycled game-data message with negative length");
            return;
        }
    }
    using Fn = void (__fastcall*)(void*, void*, const void*);
    auto fn = reinterpret_cast<Fn>(p->originalHandleGameData_);
    if (fn) fn(self, parentReader, method);
}

void __fastcall FeatureHooks::ShipStatusHandleRpc(void* self, std::uint8_t callId,
                                                   void* reader, const void* method) {
    HYDRA_FIRST_HIT("ShipStatusHandleRpc");
    FeatureHooks* p = active_;
    if (!p) return;
    const bool validate = p->ShouldValidateRpcFrom(nullptr);
    if (!validate && !p->state_->IsEnabled("BlockUnauthorizedUpdates") && !p->state_->IsEnabled("AntiKick")) {
        using PassFn = void (__fastcall*)(void*, std::uint8_t, void*, const void*);
        if (auto passthrough = reinterpret_cast<PassFn>(p->originalShipStatusHandleRpc_)) passthrough(self, callId, reader, method);
        return;
    }
    constexpr auto kUpdateSystem = static_cast<std::uint8_t>(metadata::RpcCall::UpdateSystem);
    constexpr auto kCloseDoorsOfType = static_cast<std::uint8_t>(metadata::RpcCall::CloseDoorsOfType);
    constexpr auto kVentilationSystem = static_cast<std::uint8_t>(metadata::SystemType::Ventilation);

    if (validate && callId == kCloseDoorsOfType && p->IsHideAndSeek()) {
        Log("Anticheat blocked CloseDoorsOfType in Hide and Seek");
        return;
    }

    if (p->state_->IsEnabled("BlockUnauthorizedUpdates") && !p->IsHost() &&
        (callId == kUpdateSystem || callId == kCloseDoorsOfType)) {
        Log("BlockUnauthorizedUpdates suppressed non-host ShipStatus update");
        return;
    }

    if (validate && callId == kUpdateSystem) {
        // Hydra's UpdateSystem check reads a SystemTypes byte followed by a
        // Networked PlayerControl reference. Hazel ReadNetObject<T> encodes the
        // reference as the packed uint32 net id, so resolve it through allObjects.
        std::int32_t oldPosition = 0;
        std::int32_t payloadPosition = 0;
        std::uint8_t systemId = 0;
        std::uint32_t playerNetId = 0;
        if (!p->ReadPosition(reader, oldPosition) || !p->ReadByte(reader, systemId) ||
            !p->ReadPackedUInt(reader, playerNetId) || !p->ReadPosition(reader, payloadPosition)) {
            Log("Anticheat dropped malformed UpdateSystem RPC header");
            return;
        }
        if (!p->SetReadPosition(reader, oldPosition)) {
            Log("Anticheat dropped UpdateSystem RPC because reader position could not be restored");
            return;
        }
        auto peekSystemPayloadByte = [&](std::uint8_t& value) -> bool {
            if (!p->SetReadPosition(reader, payloadPosition)) return false;
            const bool read = p->ReadByte(reader, value);
            const bool restored = p->SetReadPosition(reader, oldPosition);
            return read && restored;
        };
        void* client = p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "AmongUsClient", "Instance");
        void* player = p->FindNetObjectById(client, playerNetId);
        if (!player) {
            Log("Anticheat blocked UpdateSystem from an unknown player net id");
            return;
        }

        void* systems = p->runtime_->GetObjectField(self, "Systems");
        bool hasSystem = false;
        if (systems) {
            void* containsArgs[] = { &systemId };
            std::string containsError;
            void* boxed = p->runtime_->InvokeByName(systems, "ContainsKey", 1, containsArgs, &containsError);
            if (boxed && p->runtime_->Functions().object_unbox)
                hasSystem = *static_cast<bool*>(p->runtime_->Functions().object_unbox(boxed));
        }
        if (!hasSystem) {
            Log("Anticheat blocked UpdateSystem for a system absent from the current map");
            return;
        }

        using metadata::SystemType;
        const auto system = static_cast<SystemType>(systemId);
        if (p->IsPlayerDead(player) && system != SystemType::MedBay && system != SystemType::Sabotage &&
            system != SystemType::Security && system != SystemType::Ventilation) {
            Log("Anticheat blocked UpdateSystem from a dead player for a system that ghosts cannot update");
            return;
        }
        if (system == SystemType::MushroomMixupSabotage) {
            Log("Anticheat blocked client UpdateSystem for host-only Mushroom Mixup sabotage");
            return;
        }
        if (system == SystemType::Sabotage) {
            std::uint8_t sabotageSystem = 0;
            if (!peekSystemPayloadByte(sabotageSystem)) {
                Log("Anticheat dropped malformed SabotageSystem payload");
                return;
            }
            const auto map = p->CurrentMapId();
            bool validSabotage = false;
            switch (map) {
            case 0: case 1: case 3: // Skeld, Mira HQ, Dleks
                validSabotage = sabotageSystem == static_cast<std::uint8_t>(SystemType::Reactor) ||
                    sabotageSystem == static_cast<std::uint8_t>(SystemType::LifeSupp) ||
                    sabotageSystem == static_cast<std::uint8_t>(SystemType::Electrical) ||
                    sabotageSystem == static_cast<std::uint8_t>(SystemType::Comms);
                break;
            case 2: // Polus
                validSabotage = sabotageSystem == static_cast<std::uint8_t>(SystemType::Laboratory) ||
                    sabotageSystem == static_cast<std::uint8_t>(SystemType::Electrical) ||
                    sabotageSystem == static_cast<std::uint8_t>(SystemType::Comms);
                break;
            case 4: // Airship
                validSabotage = sabotageSystem == static_cast<std::uint8_t>(SystemType::HeliSabotage) ||
                    sabotageSystem == static_cast<std::uint8_t>(SystemType::Electrical) ||
                    sabotageSystem == static_cast<std::uint8_t>(SystemType::Comms);
                break;
            case 5: // Fungle
                validSabotage = sabotageSystem == static_cast<std::uint8_t>(SystemType::Reactor) ||
                    sabotageSystem == static_cast<std::uint8_t>(SystemType::Comms) ||
                    sabotageSystem == static_cast<std::uint8_t>(SystemType::MushroomMixupSabotage);
                break;
            default: break;
            }
            bool inVent = false;
            p->runtime_->GetValueField(player, "inVent", &inVent, sizeof(inVent));
            if (!validSabotage || !p->IsPlayerImpostor(player) || p->IsHideAndSeek() || inVent) {
                Log("Anticheat blocked invalid SabotageSystem update");
                return;
            }
        } else if (system == SystemType::Reactor || system == SystemType::Laboratory ||
                   system == SystemType::HeliSabotage || system == SystemType::LifeSupp) {
            std::uint8_t operation = 0;
            if (!peekSystemPayloadByte(operation)) {
                Log("Anticheat dropped malformed Reactor/LifeSupp update payload");
                return;
            }
            if ((operation & 16u) != 0 || (operation & 128u) != 0) {
                Log("Anticheat blocked unauthorized Reactor/LifeSupp fix or sabotage operation");
                return;
            }
        } else if (system == SystemType::Electrical) {
            std::uint8_t switches = 0;
            if (!peekSystemPayloadByte(switches)) {
                Log("Anticheat dropped malformed SwitchSystem update payload");
                return;
            }
            if ((switches & 128u) != 0 || switches > 5) {
                Log("Anticheat blocked bulk or invalid switch update");
                return;
            }
            void* electrical = nullptr;
            void* systemArgs[] = { &systemId };
            std::string systemError;
            electrical = p->runtime_->InvokeByName(systems, "get_Item", 1, systemArgs, &systemError);
            bool active = false;
            const bool hasActiveState = electrical && p->runtime_->InvokeBool(electrical, "get_IsActive", active);
            void* meeting = p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "MeetingHud", "Instance");
            if ((hasActiveState && !active) || meeting) {
                Log("Anticheat blocked switch update while lights are inactive or a meeting is active");
                return;
            }
        }
    }

    if (p->state_->IsEnabled("AntiKick") && callId == kUpdateSystem && !p->IsHost()) {
        std::int32_t oldPosition = 0;
        std::uint8_t system = 0;
        if (p->ReadPosition(reader, oldPosition) && p->ReadByte(reader, system)) {
            const bool restoreOk = p->SetReadPosition(reader, oldPosition);
            if (system == kVentilationSystem) {
                Log("AntiKick blocked unauthorised non-host VentilationSystem update");
                return;
            }
            if (!restoreOk) {
                Log("AntiKick could not restore MessageReader position; dropped ambiguous RPC");
                return;
            }
        }
    }

    using Fn = void (__fastcall*)(void*, std::uint8_t, void*, const void*);
    auto fn = reinterpret_cast<Fn>(p->originalShipStatusHandleRpc_);
    if (fn) fn(self, callId, reader, method);
}

void __fastcall FeatureHooks::MeetingHudHandleRpc(void* self, std::uint8_t callId,
                                                  void* reader, const void* method) {
    HYDRA_FIRST_HIT("MeetingHudHandleRpc");
    FeatureHooks* p = active_;
    if (!p) return;
    constexpr auto kVotingComplete = static_cast<std::uint8_t>(metadata::RpcCall::VotingComplete);
    if (p->state_->IsEnabled("RealtimeVotes") && callId == kVotingComplete) p->ClearRealtimeVotes(self);
    if (p->state_->IsEnabled("AntiOverload") && callId == kVotingComplete) {
        std::int32_t oldPosition = 0;
        std::int32_t arrayLength = 0;
        std::int32_t remaining = 0;
        if (p->ReadPosition(reader, oldPosition)) {
            const bool readOk = p->runtime_->InvokeInt(reader, "ReadPackedInt32", arrayLength);
            const bool remainingOk = p->BytesRemaining(reader, remaining);
            const bool restoreOk = p->SetReadPosition(reader, oldPosition);
            if (!readOk || !remainingOk || !restoreOk) {
                Log("AntiOverload: could not safely inspect VotingComplete payload; dropped it");
                return;
            }
            if (arrayLength < 0 || arrayLength > 1024 || arrayLength > remaining) {
                Log("AntiOverload blocked oversized or malformed VotingComplete payload");
                return;
            }
        }
    }
    using Fn = void (__fastcall*)(void*, std::uint8_t, void*, const void*);
    auto fn = reinterpret_cast<Fn>(p->originalMeetingHudHandleRpc_);
    if (fn) fn(self, callId, reader, method);
}

void __fastcall FeatureHooks::CustomNetworkTransformHandleRpc(void* self, std::uint8_t callId,
                                                                void* reader, const void* method) {
    HYDRA_FIRST_HIT("CustomNetworkTransformHandleRpc");
    FeatureHooks* p = active_;
    if (!p) return;
    const bool validate = p->ShouldValidateRpcFrom(p->runtime_->GetObjectField(self, "myPlayer"));
    if (!validate && !p->state_->IsEnabled("BlockServerTeleports")) {
        using PassFn = void (__fastcall*)(void*, std::uint8_t, void*, const void*);
        if (auto passthrough = reinterpret_cast<PassFn>(p->originalCustomNetworkTransformHandleRpc_)) passthrough(self, callId, reader, method);
        return;
    }
    constexpr auto kSnapTo = static_cast<std::uint8_t>(metadata::RpcCall::SnapTo);
    if (validate && callId == kSnapTo && p->IsInLobby()) {
        Log("Anticheat blocked SnapTo RPC in lobby");
        return;
    }
    if (p->state_->IsEnabled("BlockServerTeleports") && callId == kSnapTo) {
        void* myPlayer = p->runtime_->GetObjectField(self, "myPlayer");
        void* localPlayer = p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
        if (myPlayer && localPlayer && myPlayer == localPlayer) {
            Log("BlockServerTeleports suppressed SnapTo for local player");
            return;
        }
    }
    using Fn = void (__fastcall*)(void*, std::uint8_t, void*, const void*);
    auto fn = reinterpret_cast<Fn>(p->originalCustomNetworkTransformHandleRpc_);
    if (fn) fn(self, callId, reader, method);
}

std::uint32_t __fastcall FeatureHooks::ReadPackedUInt32(void* self, const void* method) {
    HYDRA_FIRST_HIT("ReadPackedUInt32");
    FeatureHooks* p = active_;
    using Fn = std::uint32_t (__fastcall*)(void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalReadPackedUInt32_) : nullptr;
    if (!p || !p->state_->IsEnabled("AntiOverload")) return fn ? fn(self, method) : 0;

    // Hardened, bounded 7-bit varint decoder. Never shifts by 32 or consumes
    // more than five bytes for a UInt32 value.
    std::uint32_t output = 0;
    for (unsigned index = 0; index < 5; ++index) {
        std::int32_t remaining = 0;
        std::uint8_t byte = 0;
        if (!p->BytesRemaining(self, remaining) || remaining <= 0 || !p->ReadByte(self, byte)) {
            Log("AntiOverload: truncated packed UInt32 payload");
            return output;
        }
        if (index == 4 && (byte & 0xF0u) != 0) {
            Log("AntiOverload: packed UInt32 overflow rejected");
            return output;
        }
        output |= (static_cast<std::uint32_t>(byte & 0x7Fu) << (index * 7));
        if ((byte & 0x80u) == 0) return output;
    }
    Log("AntiOverload: packed UInt32 exceeded five-byte limit");
    return output;
}


bool FeatureHooks::SetFloatProperty(void* instance, const char* setter, float value) const {
    if (!instance || !runtime_ || !setter) return false;
    void* args[] = { &value };
    std::string error;
    runtime_->InvokeByName(instance, setter, 1, args, &error);
    return error.empty();
}

bool FeatureHooks::CreateGhostChatBubble(void* chatController, void* sourcePlayer, void* chatText) const {
    if (!runtime_ || !chatController || !sourcePlayer || !chatText) return false;
    void* playerInfo = runtime_->InvokeByName(sourcePlayer, "get_Data", 0);
    if (!playerInfo) return false;

    void* bubble = runtime_->InvokeByName(chatController, "GetPooledBubble", 0);
    if (!bubble) return false;
    auto reclaim = [&]() {
        void* pool = runtime_->GetObjectField(chatController, "chatBubblePool");
        if (pool) {
            void* args[] = { bubble };
            std::string ignored;
            runtime_->InvokeByName(pool, "Reclaim", 1, args, &ignored);
        }
    };

    void* scroller = runtime_->GetObjectField(chatController, "scroller");
    void* inner = scroller ? runtime_->GetObjectField(scroller, "Inner") : nullptr;
    void* transform = runtime_->InvokeByName(bubble, "get_transform", 0);
    if (!inner || !transform) { reclaim(); return false; }

    std::string error;
    void* parentArgs[] = { inner };
    runtime_->InvokeByName(transform, "SetParent", 1, parentArgs, &error);
    if (!error.empty()) { reclaim(); return false; }

    struct Vector3 { float x, y, z; } one{ 1.0f, 1.0f, 1.0f };
    void* scaleArgs[] = { &one };
    error.clear();
    runtime_->InvokeByName(transform, "set_localScale", 1, scaleArgs, &error);
    if (!error.empty()) { reclaim(); return false; }

    error.clear();
    runtime_->InvokeByName(bubble, sourcePlayer == runtime_->GetStaticObjectField(
        "Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer") ? "SetRight" : "SetLeft", 0, nullptr, &error);
    if (!error.empty()) { reclaim(); return false; }

    void* cosmeticsArgs[] = { playerInfo };
    error.clear();
    runtime_->InvokeByName(bubble, "SetCosmetics", 1, cosmeticsArgs, &error);
    if (!error.empty()) { reclaim(); return false; }

    void* colorClass = runtime_->FindClass("Assembly-CSharp.dll", "", "PlayerNameColor");
    const void* colorGetter = colorClass ? FindMethodCompat(*runtime_, colorClass, 0x060023DDu, "Get", 1) : nullptr;
    void* colorArgs[] = { playerInfo };
    void* boxedColor = colorGetter ? runtime_->Invoke(colorGetter, nullptr, colorArgs) : nullptr;
    void* colorValue = boxedColor && runtime_->Functions().object_unbox
        ? runtime_->Functions().object_unbox(boxedColor) : nullptr;
    if (!colorValue) { reclaim(); return false; }

    // ChatController.SetChatBubbleName(ChatBubble, NetworkedPlayerInfo, bool,
    // bool, Color, Func<string>) mirrors the original ShowGhostMessages path.
    bool isDead = true;
    bool didVote = false;
    void* nameArgs[] = { bubble, playerInfo, &isDead, &didVote, colorValue, nullptr };
    error.clear();
    runtime_->InvokeByName(chatController, "SetChatBubbleName", 6, nameArgs, &error);
    if (!error.empty()) { reclaim(); return false; }

    void* textArgs[] = { chatText };
    error.clear();
    runtime_->InvokeByName(bubble, "SetText", 1, textArgs, &error);
    if (!error.empty()) { reclaim(); return false; }
    error.clear();
    runtime_->InvokeByName(bubble, "AlignChildren", 0, nullptr, &error);
    if (!error.empty()) { reclaim(); return false; }
    error.clear();
    runtime_->InvokeByName(chatController, "AlignAllBubbles", 0, nullptr, &error);
    if (!error.empty()) { reclaim(); return false; }

    void* notification = runtime_->GetObjectField(chatController, "chatNotification");
    if (notification) {
        void* setupArgs[] = { sourcePlayer, chatText };
        error.clear();
        runtime_->InvokeByName(notification, "SetUp", 2, setupArgs, &error);
        if (!error.empty()) Log("ShowGhostMessages notification badge setup failed: " + error);
    }
    return true;
}

void FeatureHooks::SetFullbright(bool enabled) const {
    if (!runtime_) return;
    void* hud = runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "HudManager", "Instance");
    void* shadow = hud ? runtime_->GetObjectField(hud, "ShadowQuad") : nullptr;
    void* gameObject = shadow ? runtime_->InvokeByName(shadow, "get_gameObject", 0) : nullptr;
    if (!gameObject) return;
    bool active = !enabled;
    void* args[] = { &active };
    std::string error;
    runtime_->InvokeByName(gameObject, "SetActive", 1, args, &error);
    if (!error.empty()) Log("Fullbright could not update ShadowQuad: " + error);
}

void __fastcall FeatureHooks::CloseDoorsOfType(void* self, std::int32_t room, const void* method) {
    HYDRA_FIRST_HIT("CloseDoorsOfType");
    FeatureHooks* p = active_;
    if (p && p->state_->IsEnabled("DisableCloseDoors")) {
        Log("DisableCloseDoors suppressed ShipStatus.CloseDoorsOfType");
        return;
    }
    using Fn = void (__fastcall*)(void*, std::int32_t, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalCloseDoorsOfType_) : nullptr;
    if (fn) fn(self, room, method);
}

void __fastcall FeatureHooks::LadderSetDestinationCooldown(void* self, const void* method) {
    HYDRA_FIRST_HIT("LadderSetDestinationCooldown");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalLadderSetDestinationCooldown_) : nullptr;
    if (fn) fn(self, method);
    if (p && p->state_->IsEnabled("NoLadderCooldown")) {
        const float zero = 0.0f;
        p->SetFloatProperty(self, "set_CoolDown", zero);
        void* destination = p->runtime_->GetObjectField(self, "Destination");
        if (destination) p->SetFloatProperty(destination, "set_CoolDown", zero);
    }
}

void __fastcall FeatureHooks::ZiplineResetTarget(void* self, void* player, const void* method) {
    HYDRA_FIRST_HIT("ZiplineResetTarget");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalZiplineResetTarget_) : nullptr;
    if (fn) fn(self, player, method);
    if (p && p->state_->IsEnabled("NoZiplineCooldown")) {
        const float zero = 0.0f;
        p->SetFloatProperty(self, "set_CoolDown", zero);
        void* console = p->runtime_->GetObjectField(self, "lastUsedConsole");
        if (console) {
            p->SetFloatProperty(console, "set_CoolDown", zero);
            void* destination = p->runtime_->GetObjectField(console, "destination");
            if (destination) p->SetFloatProperty(destination, "set_CoolDown", zero);
        }
    }
}

void __fastcall FeatureHooks::CmdCheckShapeshift(void* self, void* target, bool shouldAnimate, const void* method) {
    HYDRA_FIRST_HIT("CmdCheckShapeshift");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, void*, bool, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalCmdCheckShapeshift_) : nullptr;
    if (p && p->state_->IsEnabled("NoShapeshiftAnimation")) shouldAnimate = false;
    if (fn) fn(self, target, shouldAnimate, method);
}

void __fastcall FeatureHooks::CmdCheckRevertShapeshift(void* self, bool shouldAnimate, const void* method) {
    HYDRA_FIRST_HIT("CmdCheckRevertShapeshift");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, bool, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalCmdCheckRevertShapeshift_) : nullptr;
    if (p && p->state_->IsEnabled("NoShapeshiftAnimation")) shouldAnimate = false;
    if (fn) fn(self, shouldAnimate, method);
}

void __fastcall FeatureHooks::ChatAdd(void* self, void* sourcePlayer, void* chatText, bool censor, const void* method) {
    HYDRA_FIRST_HIT("ChatAdd");
    FeatureHooks* p = active_;
    if (p && p->state_->IsEnabled("ShowGhostMessages") && sourcePlayer && chatText) {
        void* localPlayer = p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
        void* localData = localPlayer ? p->runtime_->InvokeByName(localPlayer, "get_Data", 0) : nullptr;
        void* sourceData = p->runtime_->InvokeByName(sourcePlayer, "get_Data", 0);
        bool localDead = false, sourceDead = false;
        if (localPlayer && localData && sourceData &&
            p->runtime_->GetValueField(localData, "IsDead", &localDead, sizeof(localDead)) &&
            p->runtime_->GetValueField(sourceData, "IsDead", &sourceDead, sizeof(sourceDead)) &&
            !localDead && sourceDead) {
            if (p->CreateGhostChatBubble(self, sourcePlayer, chatText)) {
                Log("ShowGhostMessages displayed a dead-player chat bubble locally");
            }
        }
    }
    if (p && p->state_->IsEnabled("ChatLogger") && sourcePlayer && chatText) {
        void* data = p->runtime_->InvokeByName(sourcePlayer, "get_Data", 0);
        void* nameObject = data ? p->runtime_->InvokeByName(data, "get_PlayerName", 0) : nullptr;
        const std::wstring name = p->runtime_->ReadString(nameObject);
        const std::wstring text = p->runtime_->ReadString(chatText);
        std::string utf8Name, utf8Text;
        auto convert = [](const std::wstring& in, std::string& out) {
            if (in.empty()) return;
            const int needed = WideCharToMultiByte(CP_UTF8, 0, in.data(), static_cast<int>(in.size()), nullptr, 0, nullptr, nullptr);
            if (needed <= 0) return;
            out.resize(static_cast<std::size_t>(needed));
            WideCharToMultiByte(CP_UTF8, 0, in.data(), static_cast<int>(in.size()), out.data(), needed, nullptr, nullptr);
        };
        convert(name, utf8Name); convert(text, utf8Text);
        Log(std::string("[ChatLogger] ") + utf8Name + ": " + utf8Text);
    }
    using Fn = void (__fastcall*)(void*, void*, void*, bool, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalChatAdd_) : nullptr;
    if (fn) fn(self, sourcePlayer, chatText, censor, method);
}


void __fastcall FeatureHooks::TurnOnProtection(void* self, bool visible, std::uint8_t colorId,
                                               std::uint8_t guardianPlayerId, const void* method) {
    HYDRA_FIRST_HIT("TurnOnProtection");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, bool, std::uint8_t, std::uint8_t, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalTurnOnProtection_) : nullptr;
    if (p && p->state_->IsEnabled("ShowProtections")) visible = true;
    if (fn) fn(self, visible, colorId, guardianPlayerId, method);
}

void __fastcall FeatureHooks::SetLevel(void* self, std::uint32_t level, const void* method) {
    HYDRA_FIRST_HIT("SetLevel");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, std::uint32_t, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalSetLevel_) : nullptr;
    if (p && p->state_->IsEnabled("BlockLowLevels") && p->IsHost() && level < p->state_->MinLevel()) {
        void* local = p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
        if (local != self) {
            void* client = p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "AmongUsClient", "Instance");
            void* clientClass = p->runtime_->FindClass("Assembly-CSharp.dll", "InnerNet", "InnerNetClient");
            const void* kickMethod = clientClass ? p->runtime_->FindMethodByName(clientClass, "KickPlayer", 2) : nullptr;
            std::int32_t ownerId = -1;
            bool kickRequested = false;
            if (client && kickMethod && p->runtime_->GetValueField(self, "OwnerId", &ownerId, sizeof(ownerId))) {
                bool ban = false;
                void* args[] = { &ownerId, &ban };
                std::string error;
                p->runtime_->Invoke(kickMethod, client, args, &error);
                if (error.empty()) {
                    kickRequested = true;
                    Log("BlockLowLevels: requested host-authorized kick for player below configured level");
                } else {
                    Log("BlockLowLevels: KickPlayer failed: " + error);
                }
            }
            if (!kickRequested) Log("BlockLowLevels: failed to resolve target owner/client; SetLevel continues");
        }
    }
    if (fn) fn(self, level, method);
}


void __fastcall FeatureHooks::RpcSetLevel(void* self, std::uint32_t level, const void* method) {
    HYDRA_FIRST_HIT("RpcSetLevel");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, std::uint32_t, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalRpcSetLevel_) : nullptr;
    if (p && p->state_->IsEnabled("SpoofLevel")) {
        const std::uint32_t target = p->state_->SpoofedLevel();
        level = target > 0 ? target - 1 : 0;
    }
    if (fn) fn(self, level, method);
}

void __fastcall FeatureHooks::EmergencyMinigameBegin(void* self, void* task, const void* method) {
    HYDRA_FIRST_HIT("EmergencyMinigameBegin");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalEmergencyMinigameBegin_) : nullptr;
    if (fn) fn(self, task, method);
    if (!p || !p->state_ || !p->state_->IsEnabled("UnlimitedMeetings")) return;

    void* localPlayer = p->runtime_->GetStaticObjectField(
        "Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
    const std::int32_t unlimited = 999999;
    if (localPlayer && p->runtime_->SetValueField(localPlayer, "RemainingEmergencies",
                                                   &unlimited, sizeof(unlimited))) {
        Log("UnlimitedMeetings: set local RemainingEmergencies to 999999");
    } else {
        Log("UnlimitedMeetings: could not set PlayerControl.RemainingEmergencies");
    }
}

void FeatureHooks::RestoreEmergencyMeetings() {
    if (!runtime_) return;
    void* localPlayer = runtime_->GetStaticObjectField(
        "Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
    void* gameManagerClass = runtime_->FindClass("Assembly-CSharp.dll", "", "GameManager");
    const void* gameManagerGetter = gameManagerClass ? runtime_->FindMethodByName(gameManagerClass, "get_Instance", 0) : nullptr;
    void* gameManager = gameManagerGetter ? runtime_->Invoke(gameManagerGetter, nullptr, nullptr) : nullptr;
    void* options = gameManager ? runtime_->InvokeByName(gameManager, "get_LogicOptions", 0) : nullptr;
    std::int32_t configured = 1;
    if (options) runtime_->InvokeInt(options, "GetNumEmergencyMeetings", configured);
    if (localPlayer && runtime_->SetValueField(localPlayer, "RemainingEmergencies",
                                                &configured, sizeof(configured))) {
        Log("UnlimitedMeetings: restored configured emergency meeting count");
    }
}



void* __fastcall FeatureHooks::HandleGameDataInner(void* self, void* reader, std::int32_t msgNum,
                                                        const void* method) {
    HYDRA_FIRST_HIT("HandleGameDataInner");
    FeatureHooks* p = active_;
    using Fn = void* (__fastcall*)(void*, void*, std::int32_t, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalHandleGameDataInner_) : nullptr;
    if (!p || !reader || !fn) return fn ? fn(self, reader, msgNum, method) : nullptr;

    // Hydra's DataHandler recycles readers when it rejects a framed message.
    // Mirror that ownership rule so malformed input does not retain pooled buffers.
    auto reject = [&](const char* reason) -> void* {
        Log(reason);
        std::string recycleError;
        p->runtime_->InvokeByName(reader, "Recycle", 0, nullptr, &recycleError);
        if (!recycleError.empty()) Log(std::string("GameData reader recycle failed: ") + recycleError);
        return nullptr;
    };

    // GameDataTypes is a byte enum in Hazel's framed message. Read its exact
    // numeric values from the loaded enum fields instead of hard-coding ordinals.
    const bool validate = p->ShouldValidateRpcFrom(nullptr);   // false in practice mode or when the switch is off
    if (!validate && !p->state_->IsEnabled("AntiOverload")) return fn(self, reader, msgNum, method);

    std::uint8_t tag = 0;
    if (!p->runtime_->GetValueField(reader, "Tag", &tag, sizeof(tag)))
        return fn(self, reader, msgNum, method);

    std::uint8_t readyTag = 0xFF, despawnTag = 0xFF, sceneTag = 0xFF;
    const bool haveReady = p->runtime_->GetStaticValueField(
        "Assembly-CSharp.dll", "AmongUs.InnerNet.GameDataMessages", "GameDataTypes", "ReadyFlag", &readyTag, sizeof(readyTag));
    const bool haveDespawn = p->runtime_->GetStaticValueField(
        "Assembly-CSharp.dll", "AmongUs.InnerNet.GameDataMessages", "GameDataTypes", "DespawnFlag", &despawnTag, sizeof(despawnTag));
    const bool haveScene = p->runtime_->GetStaticValueField(
        "Assembly-CSharp.dll", "AmongUs.InnerNet.GameDataMessages", "GameDataTypes", "SceneChangeFlag", &sceneTag, sizeof(sceneTag));

    if (p->state_->IsEnabled("AntiOverload")) {
        std::uint8_t invalidTag = 0xFF, readyBoundary = 0xFF;
        const bool haveInvalid = p->runtime_->GetStaticValueField(
            "Assembly-CSharp.dll", "AmongUs.InnerNet.GameDataMessages", "GameDataTypes", "Invalid", &invalidTag, sizeof(invalidTag));
        const bool haveBoundary = p->runtime_->GetStaticValueField(
            "Assembly-CSharp.dll", "AmongUs.InnerNet.GameDataMessages", "GameDataTypes", "ReadyFlag", &readyBoundary, sizeof(readyBoundary));
        if ((haveInvalid && tag == invalidTag) || tag == 3 || (haveBoundary && tag > readyBoundary)) {
            return reject("AntiOverload blocked invalid or out-of-range GameDataTypes tag");
        }
    }

    if (!validate) return fn(self, reader, msgNum, method);   // the checks below are the anticheat proper

    std::int32_t oldPosition = 0;
    if (haveReady && tag == readyTag) {
        std::int32_t clientId = -1;
        if (!p->ReadPosition(reader, oldPosition) || !p->ReadPackedInt(reader, clientId)) {
            return reject("Anticheat dropped malformed ClientReady game-data message");
        }
        if (!p->SetReadPosition(reader, oldPosition)) {
            return reject("Anticheat dropped ClientReady message because reader position could not be restored");
        }
        void* klass = p->runtime_->FindClass("Assembly-CSharp.dll", "InnerNet", "InnerNetClient");
        const void* findClient = klass ? p->runtime_->FindMethodByName(klass, "FindClientById", 1) : nullptr;
        void* args[] = { &clientId };
        void* client = findClient ? p->runtime_->Invoke(findClient, self, args) : nullptr;
        if (!client) {
            return reject("Anticheat blocked ClientReady for an unknown client id");
        }
        bool alreadyReady = false;
        if (p->runtime_->GetValueField(client, "IsReady", &alreadyReady, sizeof(alreadyReady)) && alreadyReady) {
            return reject("Anticheat blocked duplicate ClientReady from an already-ready client");
        }
    } else if (haveScene && tag == sceneTag) {
        std::int32_t clientId = -1;
        std::wstring scene;
        if (!p->ReadPosition(reader, oldPosition) || !p->ReadPackedInt(reader, clientId) ||
            !p->ReadString(reader, scene)) {
            return reject("Anticheat dropped malformed SceneChange game-data message");
        }
        if (!p->SetReadPosition(reader, oldPosition)) {
            return reject("Anticheat dropped SceneChange message because reader position could not be restored");
        }
        void* klass = p->runtime_->FindClass("Assembly-CSharp.dll", "InnerNet", "InnerNetClient");
        const void* findClient = klass ? p->runtime_->FindMethodByName(klass, "FindClientById", 1) : nullptr;
        void* args[] = { &clientId };
        void* client = findClient ? p->runtime_->Invoke(findClient, self, args) : nullptr;
        if (!client) {
            return reject("Anticheat blocked SceneChange from an unknown client id");
        }
        if (scene == L"Tutorial") {
            return reject("Anticheat blocked SceneChange to Tutorial");
        }
    } else if (haveDespawn && tag == despawnTag) {
        // Resolve through InnerNetClient.allObjects (Dictionary<uint, InnerNetObject>)
        // instead of trying to invoke the game's open generic FindObjectByNetId<T>.
        std::uint32_t netId = 0;
        if (!p->ReadPosition(reader, oldPosition) || !p->ReadPackedUInt(reader, netId)) {
            return reject("Anticheat dropped malformed DespawnFlag game-data message");
        }
        if (!p->SetReadPosition(reader, oldPosition)) {
            return reject("Anticheat dropped DespawnFlag because reader position could not be restored");
        }
        void* object = p->FindNetObjectById(self, netId);
        // The source permits unknown NetIds, so a dictionary miss is allowed.
        if (object) {
            std::uint32_t spawnId = 0;
            if (p->runtime_->GetValueField(object, "SpawnId", &spawnId, sizeof(spawnId))) {
                constexpr std::uint32_t kNetworkedPlayerInfoSpawnType = 11;
                constexpr std::uint32_t kLobbyBehaviorSpawnType = 2;
                if (spawnId != kNetworkedPlayerInfoSpawnType) {
                    if (p->IsHost()) {
                        return reject("Anticheat blocked DespawnFlag for a net object while local client is host");
                    }
                    if (p->IsVanillaAnticheatPresent()) {
                        bool amOwner = false;
                        const bool ownerKnown = p->runtime_->InvokeBool(object, "get_AmOwner", amOwner);
                        if (ownerKnown && amOwner) {
                            return reject("Anticheat blocked DespawnFlag for a net object owned by the local client");
                        }
                        if (spawnId != kLobbyBehaviorSpawnType) {
                            return reject("Anticheat blocked unexpected DespawnFlag for a vanilla server");
                        }
                    }
                }
            }
        }
    }
    return fn(self, reader, msgNum, method);
}

bool __fastcall FeatureHooks::GetVisualTasksNormal(void* self, const void* method) {
    HYDRA_FIRST_HIT("GetVisualTasksNormal");
    FeatureHooks* p = active_;
    using Fn = bool (__fastcall*)(void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalGetVisualTasksNormal_) : nullptr;
    if (p && p->state_ && p->state_->IsEnabled("AlwaysShowTaskAnimations")) return true;
    return fn ? fn(self, method) : false;
}

bool __fastcall FeatureHooks::GetVisualTasksHnS(void* self, const void* method) {
    HYDRA_FIRST_HIT("GetVisualTasksHnS");
    FeatureHooks* p = active_;
    using Fn = bool (__fastcall*)(void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalGetVisualTasksHnS_) : nullptr;
    if (p && p->state_ && p->state_->IsEnabled("AlwaysShowTaskAnimations")) return true;
    return fn ? fn(self, method) : false;
}

void __fastcall FeatureHooks::CmdCheckAppear(void* self, bool shouldAnimate, const void* method) {
    HYDRA_FIRST_HIT("CmdCheckAppear");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, bool, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalCmdCheckAppear_) : nullptr;
    if (!p || !p->state_ || !p->state_->IsEnabled("NoPhantomAnimation") || !fn) {
        if (fn) fn(self, shouldAnimate, method);
        return;
    }
    void* localPlayer = p->runtime_->GetStaticObjectField(
        "Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
    if (self != localPlayer) {
        fn(self, shouldAnimate, method);
        return;
    }
    // Match the source prefix: suppress the appear animation, then clear the
    // PhantomRole fading flag so local ability buttons do not remain disabled.
    fn(self, false, method);
    void* data = p->runtime_->InvokeByName(self, "get_Data", 0);
    void* role = data ? p->runtime_->GetObjectField(data, "Role") : nullptr;
    if (role) {
        bool fading = false;
        void* args[] = { &fading };
        std::string error;
        p->runtime_->InvokeByName(role, "SetFading", 1, args, &error);
        if (!error.empty()) Log("NoPhantomAnimation: SetFading failed: " + error);
    }
}

void __fastcall FeatureHooks::PerformVentOp(void* self, std::uintptr_t playerId, std::uintptr_t operation,
                                            std::uintptr_t ventId, void* sequenceBuffer, const void* method) {
    HYDRA_FIRST_HIT("PerformVentOp");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, std::uintptr_t, std::uintptr_t, std::uintptr_t, void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalPerformVentOp_) : nullptr;
    if (p && p->state_->IsEnabled("DisableVentClean")) {
        constexpr std::uint32_t kStartCleaning = 0;
        constexpr std::uint32_t kStopCleaning = 2;
        constexpr std::uint32_t kBootImpostors = 10;
        const std::uint32_t op32 = static_cast<std::uint32_t>(operation);   // upper register bits are undefined
        if (op32 == kStartCleaning || op32 == kStopCleaning || op32 == kBootImpostors) {
            Log("DisableVentClean suppressed a vent cleaning/boot operation");
            return;
        }
    }
    if (fn) fn(self, playerId, operation, ventId, sequenceBuffer, method);
}

void __fastcall FeatureHooks::MurderPlayer(void* self, void* target, std::int32_t resultFlags, const void* method) {
    HYDRA_FIRST_HIT("MurderPlayer");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, void*, std::int32_t, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalMurderPlayer_) : nullptr;
    if (fn) fn(self, target, resultFlags, method);

    if (!p || !p->state_->IsEnabled("AutoReportBodies") || !target || (resultFlags & 1) == 0) return;
    // Report only for the Succeeded result flag and after MurderPlayer has completed.
    // This follows Hydra's AutoReportBodies purpose but uses the normal local report API.
    void* victimData = p->runtime_->InvokeByName(target, "get_Data", 0);
    bool victimDead = false;
    if (!victimData || !p->runtime_->GetValueField(victimData, "IsDead", &victimDead, sizeof(victimDead)) || !victimDead) return;
    void* localPlayer = p->runtime_->GetStaticObjectField("Assembly-CSharp.dll", "", "PlayerControl", "LocalPlayer");
    if (!localPlayer) return;
    void* localData = p->runtime_->InvokeByName(localPlayer, "get_Data", 0);
    bool localDead = true;
    if (!localData || !p->runtime_->GetValueField(localData, "IsDead", &localDead, sizeof(localDead)) || localDead) return;
    void* args[] = { victimData };
    std::string error;
    p->runtime_->InvokeByName(localPlayer, "CmdReportDeadBody", 1, args, &error);
    if (error.empty()) Log("AutoReportBodies: reported a confirmed dead body through the normal game command");
    else Log("AutoReportBodies: report command failed: " + error);
}


void __fastcall FeatureHooks::PlatformSerialize(void* self, void* writer, const void* method) {
    HYDRA_FIRST_HIT("PlatformSerialize");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, void*, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalPlatformSerialize_) : nullptr;
    if (p && self && p->state_->IsEnabled("SpoofDevice")) {
        std::int32_t platform = 0;
        if (p->runtime_->GetValueField(self, "Platform", &platform, sizeof(platform))) {
            const std::int32_t configured = p->state_->SpoofedPlatform();
            if (configured >= 0) platform = configured;
            p->runtime_->SetValueField(self, "Platform", &platform, sizeof(platform));
            constexpr std::uint64_t kXboxLiveId = 2584878536129841ull;
            switch (platform) {
            case 4: // StandaloneWin10
                p->runtime_->SetValueField(self, "XboxPlatformId", &kXboxLiveId, sizeof(kXboxLiveId));
                break;
            case 9: { // Xbox
                const std::wstring name = L"Major Nelson";
                void* managedName = p->runtime_->NewString(name);
                p->runtime_->SetObjectField(self, "PlatformName", managedName);
                p->runtime_->SetValueField(self, "XboxPlatformId", &kXboxLiveId, sizeof(kXboxLiveId));
                break;
            }
            case 10: { // Playstation
                void* emptyName = p->runtime_->NewString(L"");
                const std::uint64_t zero = 0;
                p->runtime_->SetObjectField(self, "PlatformName", emptyName);
                p->runtime_->SetValueField(self, "PsnPlatformId", &zero, sizeof(zero));
                break;
            }
            case 8: { // Switch
                void* managedName = p->runtime_->NewString(L"Sus");
                p->runtime_->SetObjectField(self, "PlatformName", managedName);
                break;
            }
            default: {
                void* managedName = p->runtime_->NewString(L"TESTNAME");
                const std::uint64_t zero = 0;
                p->runtime_->SetObjectField(self, "PlatformName", managedName);
                p->runtime_->SetValueField(self, "XboxPlatformId", &zero, sizeof(zero));
                p->runtime_->SetValueField(self, "PsnPlatformId", &zero, sizeof(zero));
                break;
            }
            }
        } else {
            Log("SpoofDevice could not read PlatformSpecificData.Platform; preserving original serialization");
        }
    }
    if (fn) fn(self, writer, method);
}

std::int32_t __fastcall FeatureHooks::GetBroadcastVersion(const void* method) {
    HYDRA_FIRST_HIT("GetBroadcastVersion");
    FeatureHooks* p = active_;
    using Fn = std::int32_t (__fastcall*)(const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalGetBroadcastVersion_) : nullptr;
    const std::int32_t current = fn ? fn(method) : 0;
    if (!p || !p->state_->IsEnabled("SpoofVersion") || !p->IsOnlineGame()) return current;
    const std::int32_t configured = p->state_->SpoofedVersion();
    const std::int32_t base = configured > 0 ? configured : current;
    return base + (p->state_->UseModdedProtocol() ? 25 : 0);
}

bool __fastcall FeatureHooks::IsVersionModded(const void* method) {
    HYDRA_FIRST_HIT("IsVersionModded");
    FeatureHooks* p = active_;
    using Fn = bool (__fastcall*)(const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalIsVersionModded_) : nullptr;
    if (p && p->state_->IsEnabled("SpoofVersion") && p->IsOnlineGame() && p->state_->UseModdedProtocol())
        return true;
    return fn ? fn(method) : false;
}

void __fastcall FeatureHooks::SetEndpoint(void* self, void* address, std::uintptr_t port,
                                          bool dtls, const void* method) {
    HYDRA_FIRST_HIT("SetEndpoint");
    FeatureHooks* p = active_;
    using Fn = void (__fastcall*)(void*, void*, std::uintptr_t, bool, const void*);
    auto fn = p ? reinterpret_cast<Fn>(p->originalSetEndpoint_) : nullptr;
    if (p && p->state_->IsEnabled("ForceDTLS")) dtls = true;
    if (fn) fn(self, address, port, dtls, method);
}

} // namespace hydra
