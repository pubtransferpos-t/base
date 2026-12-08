#include "HydraMenu.hpp"
#include "HydraRuntime.hpp"
#include "RpcCalls.hpp"
#include <algorithm>
#include <cctype>
#include <cwchar>
#include <cstdlib>
#include <cmath>
#include <iterator>

#include <uxtheme.h>
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "uxtheme.lib")

namespace hydra {
namespace {
// NameMod-style look: one Segoe UI font, scaled for the monitor's DPI the
// same way NameMod's own menu.cpp does (CreateFontW height against 72 dpu,
// control geometry against the 96 dpu baseline), applied to every child
// control instead of the Win32 default GUI font.
int Scale(int dpi, int value) { return MulDiv(value, dpi, 96); }


// Dark theme palette (COLORREF is 0x00BBGGRR).
constexpr COLORREF kBg = RGB(24, 25, 32), kPanel = RGB(35, 37, 48), kInput = RGB(44, 46, 60);
constexpr COLORREF kText = RGB(228, 230, 240), kDim = RGB(125, 130, 150);
constexpr COLORREF kAccent = RGB(124, 92, 255), kAccentHi = RGB(150, 124, 255);
constexpr COLORREF kOn = RGB(92, 214, 140), kOff = RGB(150, 154, 172), kBorder = RGB(62, 65, 84);
HBRUSH gBgBrush = nullptr, gPanelBrush = nullptr, gInputBrush = nullptr;
void EnsureBrushes() {
    if (!gBgBrush) { gBgBrush = CreateSolidBrush(kBg); gPanelBrush = CreateSolidBrush(kPanel); gInputBrush = CreateSolidBrush(kInput); }
}
bool GetChk(HWND h) { return GetPropW(h, L"hchk") != nullptr; }
void SetChk(HWND h, bool on) { if (on) SetPropW(h, L"hchk", reinterpret_cast<HANDLE>(1)); else RemovePropW(h, L"hchk"); }
bool IsCheckId(int id) { return id == 1012 || id == 1013; }

void FillRound(HDC dc, const RECT& r, COLORREF fill, COLORREF border, int radius) {
    HBRUSH b = CreateSolidBrush(fill); HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radius, radius);
    SelectObject(dc, ob); SelectObject(dc, op); DeleteObject(b); DeleteObject(pen);
}

void DrawOwnerButton(const DRAWITEMSTRUCT* d, HFONT font, int dpi, bool header, bool open) {
    HDC dc = d->hDC; RECT r = d->rcItem;
    SetBkMode(dc, TRANSPARENT);
    FillRect(dc, &r, gBgBrush);
    HGDIOBJ of = font ? SelectObject(dc, font) : nullptr;
    wchar_t text[256]{}; GetWindowTextW(d->hwndItem, text, 255);
    const bool hot = (d->itemState & ODS_SELECTED) != 0, focus = (d->itemState & ODS_FOCUS) != 0;
    if (IsCheckId(static_cast<int>(d->CtlID))) {
        const int box = MulDiv(16, dpi, 96); RECT b{r.left + 2, (r.top + r.bottom - box) / 2, r.left + 2 + box, (r.top + r.bottom + box) / 2};
        const bool on = GetChk(d->hwndItem);
        FillRound(dc, b, on ? kAccent : kInput, on ? kAccentHi : kBorder, 6);
        if (on) {
            HPEN pen = CreatePen(PS_SOLID, MulDiv(2, dpi, 96), RGB(255, 255, 255)); HGDIOBJ op = SelectObject(dc, pen);
            const int w = b.right - b.left;
            MoveToEx(dc, b.left + w * 22 / 100, b.top + w * 52 / 100, nullptr);
            LineTo(dc, b.left + w * 42 / 100, b.top + w * 72 / 100);
            LineTo(dc, b.left + w * 78 / 100, b.top + w * 28 / 100);
            SelectObject(dc, op); DeleteObject(pen);
        }
        RECT t{b.right + MulDiv(8, dpi, 96), r.top, r.right, r.bottom};
        SetTextColor(dc, kText); DrawTextW(dc, text, -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    } else if (header) {
        FillRound(dc, r, open ? kAccent : kPanel, open ? kAccentHi : kBorder, 8);
        RECT t{r.left + MulDiv(12, dpi, 96), r.top, r.right - 8, r.bottom};
        SetTextColor(dc, open ? RGB(255, 255, 255) : kText);
        DrawTextW(dc, text, -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    } else {
        const bool disabled = (d->itemState & ODS_DISABLED) != 0;
        FillRound(dc, r, hot ? kAccent : kInput, focus ? kAccentHi : kBorder, 8);
        SetTextColor(dc, disabled ? kDim : kText);
        DrawTextW(dc, text, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    if (of) SelectObject(dc, of);
}

void DrawListItem(const DRAWITEMSTRUCT* d, HFONT font, int dpi) {
    if (d->itemID == static_cast<UINT>(-1)) return;
    HDC dc = d->hDC; RECT r = d->rcItem;
    wchar_t text[256]{}; SendMessageW(d->hwndItem, LB_GETTEXT, d->itemID, reinterpret_cast<LPARAM>(text));
    const bool sel = (d->itemState & ODS_SELECTED) != 0;
    HBRUSH b = CreateSolidBrush(sel ? RGB(58, 52, 104) : kPanel); FillRect(dc, &r, b); DeleteObject(b);
    HGDIOBJ of = font ? SelectObject(dc, font) : nullptr;
    SetBkMode(dc, TRANSPARENT);
    std::wstring t = text; const bool on = t.rfind(L"[ON]", 0) == 0;
    const bool unported = t.find(L"[not ported]") != std::wstring::npos;
    std::wstring name = t;
    if (t.rfind(L"[ON]", 0) == 0 || t.rfind(L"[OFF]", 0) == 0) name = t.substr(t.find(L']') + 1);
    while (!name.empty() && name.front() == L' ') name.erase(name.begin());
    const int pad = MulDiv(10, dpi, 96), dot = MulDiv(8, dpi, 96);
    const int cy = (r.top + r.bottom) / 2;
    HBRUSH db = CreateSolidBrush(on ? kOn : kBorder); HGDIOBJ ob = SelectObject(dc, db); HGDIOBJ np = SelectObject(dc, GetStockObject(NULL_PEN));
    Ellipse(dc, r.left + pad, cy - dot / 2, r.left + pad + dot, cy + dot / 2 + 1);
    SelectObject(dc, ob); SelectObject(dc, np); DeleteObject(db);
    RECT tr{r.left + pad * 2 + dot, r.top, r.right - 4, r.bottom};
    SetTextColor(dc, unported ? kDim : (on ? kOn : kText));
    DrawTextW(dc, name.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (of) SelectObject(dc, of);
}

BOOL CALLBACK ApplyMenuFont(HWND child, LPARAM font) {
    SendMessageW(child, WM_SETFONT, static_cast<WPARAM>(font), TRUE);
    return TRUE;
}

// Every named value from the supplied metadata's SystemTypes field order
// (metadata/RpcCalls.hpp). Not every one of these is a sabotage-capable
// system on every map; this lists the real, metadata-derived names rather
// than guessing which subset applies, so the dropdown shows system names,
// not just raw numbers.
struct SystemTypeEntry { const wchar_t* label; hydra::metadata::SystemType value; };
constexpr SystemTypeEntry kSystemTypes[] = {
    {L"Hallway", hydra::metadata::SystemType::Hallway}, {L"Storage", hydra::metadata::SystemType::Storage},
    {L"Cafeteria", hydra::metadata::SystemType::Cafeteria}, {L"Reactor", hydra::metadata::SystemType::Reactor},
    {L"UpperEngine", hydra::metadata::SystemType::UpperEngine}, {L"Nav", hydra::metadata::SystemType::Nav},
    {L"Admin", hydra::metadata::SystemType::Admin}, {L"Electrical", hydra::metadata::SystemType::Electrical},
    {L"LifeSupp", hydra::metadata::SystemType::LifeSupp}, {L"Shields", hydra::metadata::SystemType::Shields},
    {L"MedBay", hydra::metadata::SystemType::MedBay}, {L"Security", hydra::metadata::SystemType::Security},
    {L"Weapons", hydra::metadata::SystemType::Weapons}, {L"LowerEngine", hydra::metadata::SystemType::LowerEngine},
    {L"Comms", hydra::metadata::SystemType::Comms}, {L"ShipTasks", hydra::metadata::SystemType::ShipTasks},
    {L"Doors", hydra::metadata::SystemType::Doors}, {L"Sabotage", hydra::metadata::SystemType::Sabotage},
    {L"Decontamination", hydra::metadata::SystemType::Decontamination}, {L"Launchpad", hydra::metadata::SystemType::Launchpad},
    {L"LockerRoom", hydra::metadata::SystemType::LockerRoom}, {L"Laboratory", hydra::metadata::SystemType::Laboratory},
    {L"Balcony", hydra::metadata::SystemType::Balcony}, {L"Office", hydra::metadata::SystemType::Office},
    {L"Greenhouse", hydra::metadata::SystemType::Greenhouse}, {L"Dropship", hydra::metadata::SystemType::Dropship},
    {L"Decontamination2", hydra::metadata::SystemType::Decontamination2}, {L"Outside", hydra::metadata::SystemType::Outside},
    {L"Specimens", hydra::metadata::SystemType::Specimens}, {L"BoilerRoom", hydra::metadata::SystemType::BoilerRoom},
    {L"VaultRoom", hydra::metadata::SystemType::VaultRoom}, {L"Cockpit", hydra::metadata::SystemType::Cockpit},
    {L"Armory", hydra::metadata::SystemType::Armory}, {L"Kitchen", hydra::metadata::SystemType::Kitchen},
    {L"ViewingDeck", hydra::metadata::SystemType::ViewingDeck}, {L"HallOfPortraits", hydra::metadata::SystemType::HallOfPortraits},
    {L"CargoBay", hydra::metadata::SystemType::CargoBay}, {L"Ventilation", hydra::metadata::SystemType::Ventilation},
    {L"Showers", hydra::metadata::SystemType::Showers}, {L"Engine", hydra::metadata::SystemType::Engine},
    {L"Brig", hydra::metadata::SystemType::Brig}, {L"MeetingRoom", hydra::metadata::SystemType::MeetingRoom},
    {L"Records", hydra::metadata::SystemType::Records}, {L"Lounge", hydra::metadata::SystemType::Lounge},
    {L"GapRoom", hydra::metadata::SystemType::GapRoom}, {L"MainHall", hydra::metadata::SystemType::MainHall},
    {L"Medical", hydra::metadata::SystemType::Medical}, {L"Decontamination3", hydra::metadata::SystemType::Decontamination3},
    {L"Zipline", hydra::metadata::SystemType::Zipline}, {L"MiningPit", hydra::metadata::SystemType::MiningPit},
    {L"FishingDock", hydra::metadata::SystemType::FishingDock}, {L"RecRoom", hydra::metadata::SystemType::RecRoom},
    {L"Lookout", hydra::metadata::SystemType::Lookout}, {L"Beach", hydra::metadata::SystemType::Beach},
    {L"Highlands", hydra::metadata::SystemType::Highlands}, {L"Jungle", hydra::metadata::SystemType::Jungle},
    {L"SleepingQuarters", hydra::metadata::SystemType::SleepingQuarters},
    {L"MushroomMixupSabotage", hydra::metadata::SystemType::MushroomMixupSabotage},
    {L"HeliSabotage", hydra::metadata::SystemType::HeliSabotage},
};
struct SabotageTarget { const wchar_t* label; hydra::metadata::SystemType value; };
constexpr SabotageTarget kSabotageTargets[] = {
    {L"Reactor", hydra::metadata::SystemType::Reactor}, {L"Oxygen (LifeSupp)", hydra::metadata::SystemType::LifeSupp},
    {L"Lights (Electrical)", hydra::metadata::SystemType::Electrical}, {L"Communications", hydra::metadata::SystemType::Comms},
    {L"Polus seismic (Laboratory)", hydra::metadata::SystemType::Laboratory}, {L"Airship crash (HeliSabotage)", hydra::metadata::SystemType::HeliSabotage},
    {L"Fungle mushroom mixup", hydra::metadata::SystemType::MushroomMixupSabotage},
};
constexpr wchar_t kMenuClass[] = L"HydraNativeMenuWindow";
constexpr wchar_t kOverlayClass[] = L"HydraNativeTelemetryOverlay";
constexpr wchar_t kEspOverlayClass[] = L"HydraNativeEspOverlay";
constexpr int kCategory = 1001, kList = 1002, kToggle = 1003, kStatus = 1004;
constexpr int kSpeedEdit = 1005, kSave = 1006, kMinLevelEdit = 1007, kSpoofLevelEdit = 1008, kSpectateIdEdit = 1009;
constexpr int kSpoofVersionEdit = 1010, kSpoofPlatformEdit = 1011, kUseModdedProtocol = 1012, kAnticheat = 1013;
constexpr int kPlayersCombo = 1014, kNormalVotekick = 1015, kLobbyExtension = 1016;
constexpr int kMurderSelected = 1025;
constexpr int kBotPuidEdit = 1017, kBotFriendCodeEdit = 1018, kBotNoteEdit = 1019;
constexpr int kBotUseSelected = 1020, kBotAddEntry = 1021, kBotModerate = 1022, kBotStatus = 1023, kBotReload = 1024;
constexpr int kSearch = 1029;
constexpr int kSabotageSystemCombo = 1026, kSabotageAmountEdit = 1027, kSabotageTrigger = 1028;
constexpr int kRoleCombo = 1040, kApplyRole = 1041, kFixAll = 1042, kUnlockDoors = 1043, kHostKick = 1044, kHostBan = 1045, kAutoRole = 1046;
constexpr UINT_PTR kPlayerRefreshTimer = 2;
constexpr int kSectionBase = 1100;
constexpr int kContentWidth = 500;   // unscaled client-area content width
constexpr int kMargin = 10, kHeaderHeight = 28, kGap = 4;
const wchar_t* const kSectionTitles[kSectionCount] = {
    L"Modules", L"General", L"Spoof", L"Players", L"Bot Watchlist", L"Sabotage", L"Roles"};
// Unscaled height of each section's body.
constexpr int kSectionBody[kSectionCount] = {284, 176, 176, 214, 182, 168, 190};
bool ContainsNoCase(const char* text, const std::string& lowerNeedle) {
    if (lowerNeedle.empty()) return true;
    std::string lowered;
    for (const char* c = text; c && *c; ++c) lowered += static_cast<char>(tolower(static_cast<unsigned char>(*c)));
    return lowered.find(lowerNeedle) != std::string::npos;
}
std::wstring Widen(const char* text) {
    if (!text) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    if (n <= 1) return {};
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text, -1, out.data(), n);
    if (!out.empty() && out.back() == L'\0') out.pop_back();
    return out;
}
}

bool NativeMenu::Start(HWND gameWindow, FeatureState& state, const std::wstring& configPath, std::string& error) {
    if (thread_) return true;
    gameWindow_ = gameWindow; state_ = &state; configPath_ = configPath;
    thread_ = CreateThread(nullptr, 0, &ThreadProc, this, 0, &threadId_);
    if (!thread_) { error = "Could not start native menu thread"; return false; }
    return true;
}

void NativeMenu::Stop() {
    if (menuWindow_) PostMessageW(menuWindow_, WM_APP + 9, 0, 0);
    if (thread_) { WaitForSingleObject(thread_, 2000); CloseHandle(thread_); thread_ = nullptr; }
}

DWORD WINAPI NativeMenu::ThreadProc(void* context) {
    auto* self = static_cast<NativeMenu*>(context);
    self->Run();
    return 0;
}

void NativeMenu::Run() {
    HDC screen = GetDC(nullptr);
    if (screen) { dpi_ = GetDeviceCaps(screen, LOGPIXELSY); ReleaseDC(nullptr, screen); }
    font_ = CreateFontW(-MulDiv(9, dpi_, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                        DEFAULT_QUALITY, DEFAULT_PITCH, L"Segoe UI");

    WNDCLASSEXW wc{}; wc.cbSize = sizeof(wc); wc.lpfnWndProc = &WindowProc;
    wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = kMenuClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW); EnsureBrushes(); wc.hbrBackground = gBgBrush;
    RegisterClassExW(&wc);
    menuWindow_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_CONTROLPARENT, kMenuClass,
        L"Hydra Native 2.3 - F9 to toggle", WS_POPUP | WS_CAPTION | WS_SYSMENU,
        40, 60, Scale(dpi_, 540), Scale(dpi_, 400), gameWindow_, nullptr, wc.hInstance, this);
    if (!menuWindow_) { Log("Native menu window creation failed"); return; }
    if (HMODULE dwm = LoadLibraryW(L"dwmapi.dll")) {
        using SetAttr = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
        if (auto fn = reinterpret_cast<SetAttr>(GetProcAddress(dwm, "DwmSetWindowAttribute"))) {
            const BOOL dark = TRUE; fn(menuWindow_, 20, &dark, sizeof(dark));
        }
    }
    CreateOverlay();
    CreateEspOverlay();
    RegisterHotKey(menuWindow_, 1, MOD_NOREPEAT, VK_F9);
    SetTimer(menuWindow_, kPlayerRefreshTimer, 200, nullptr);
    ShowWindow(menuWindow_, SW_HIDE);
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (IsDialogMessageW(menuWindow_, &msg)) continue;
        TranslateMessage(&msg); DispatchMessageW(&msg);
    }
    UnregisterHotKey(menuWindow_, 1);
    if (overlayWindow_) { DestroyWindow(overlayWindow_); overlayWindow_ = nullptr; }
    if (espOverlayWindow_) { DestroyWindow(espOverlayWindow_); espOverlayWindow_ = nullptr; }
    if (font_) { DeleteObject(font_); font_ = nullptr; }
    menuWindow_ = nullptr;
}

LRESULT CALLBACK NativeMenu::WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    NativeMenu* self = reinterpret_cast<NativeMenu*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<NativeMenu*>(cs->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (!self) return DefWindowProcW(window, message, wParam, lParam);
    switch (message) {
    case WM_CREATE:
        self->BuildControls(window);
        return 0;
    case WM_TIMER:
        if (wParam == kPlayerRefreshTimer) {
            if (self->showing_) self->PopulatePlayers(window);
            self->UpdateOverlay();
            self->UpdateEspOverlay();
        }
        return 0;
    case WM_HOTKEY:
        if (wParam == 1) {
            self->showing_ = !self->showing_;
            if (self->showing_) {
                // Center over the game window and bring to front, the way
                // NameMod's own F8 menu positions itself when it opens.
                RECT game{}, menu{};
                GetWindowRect(self->gameWindow_, &game);
                GetWindowRect(window, &menu);
                const int x = (game.left + game.right - (menu.right - menu.left)) / 2;
                const int y = (game.top + game.bottom - (menu.bottom - menu.top)) / 2;
                SetWindowPos(window, HWND_TOPMOST, x, y, 0, 0, SWP_NOSIZE | SWP_SHOWWINDOW);
                SetForegroundWindow(window);
                self->UpdateSelection(window);
                self->PopulatePlayers(window);
            } else {
                ShowWindow(window, SW_HIDE);
            }
        }
        return 0;
    case WM_CTLCOLORSTATIC:
        SetTextColor(reinterpret_cast<HDC>(wParam), kText); SetBkColor(reinterpret_cast<HDC>(wParam), kBg);
        return reinterpret_cast<LRESULT>(gBgBrush);
    case WM_CTLCOLOREDIT:
        SetTextColor(reinterpret_cast<HDC>(wParam), kText); SetBkColor(reinterpret_cast<HDC>(wParam), kInput);
        return reinterpret_cast<LRESULT>(gInputBrush);
    case WM_CTLCOLORLISTBOX:
        SetTextColor(reinterpret_cast<HDC>(wParam), kText); SetBkColor(reinterpret_cast<HDC>(wParam), kInput);
        return reinterpret_cast<LRESULT>(gInputBrush);
    case WM_MEASUREITEM: {
        auto* m = reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
        if (m->CtlType == ODT_LISTBOX) { m->itemHeight = Scale(self->dpi_, 22); return TRUE; }
        break;
    }
    case WM_DRAWITEM: {
        auto* d = reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
        if (d->CtlType == ODT_LISTBOX) { DrawListItem(d, self->font_, self->dpi_); return TRUE; }
        if (d->CtlType == ODT_BUTTON) {
            const int id = static_cast<int>(d->CtlID);
            const bool header = id >= kSectionBase && id < kSectionBase + kSectionCount;
            DrawOwnerButton(d, self->font_, self->dpi_, header, header && self->openSection_ == id - kSectionBase);
            return TRUE;
        }
        break;
    }
    case WM_COMMAND:
        if (LOWORD(wParam) >= kSectionBase && LOWORD(wParam) < kSectionBase + kSectionCount) {
            if (HIWORD(wParam) == BN_CLICKED) {
                const int clicked = LOWORD(wParam) - kSectionBase;
                self->openSection_ = (self->openSection_ == clicked) ? -1 : clicked;
                self->Layout(window);
            }
            return 0;
        }
        if (IsCheckId(LOWORD(wParam)) && HIWORD(wParam) == BN_CLICKED) {
            HWND cb = GetDlgItem(window, LOWORD(wParam)); SetChk(cb, !GetChk(cb)); InvalidateRect(cb, nullptr, TRUE);
        }
        switch (LOWORD(wParam)) {
        case kCategory:
            if (HIWORD(wParam) == CBN_SELCHANGE) {
                HWND combo = GetDlgItem(window, kCategory);
                const int index = static_cast<int>(SendMessageW(combo, CB_GETCURSEL, 0, 0));
                wchar_t text[64]{}; SendMessageW(combo, CB_GETLBTEXT, index, reinterpret_cast<LPARAM>(text));
                char category[64]{}; WideCharToMultiByte(CP_UTF8, 0, text, -1, category, sizeof(category), nullptr, nullptr);
                self->PopulateModules(window, category);
            }
            return 0;
        case kSearch:
            if (HIWORD(wParam) == EN_CHANGE) {
                wchar_t text[64]{}; GetWindowTextW(GetDlgItem(window, kSearch), text, 64);
                std::string lowered;
                for (const wchar_t* c = text; *c; ++c) lowered += (*c < 128) ? static_cast<char>(tolower(static_cast<int>(*c))) : '?';
                self->searchText_ = lowered;
                HWND combo = GetDlgItem(window, kCategory);
                const int index = static_cast<int>(SendMessageW(combo, CB_GETCURSEL, 0, 0));
                wchar_t name[64]{};
                if (index >= 0) SendMessageW(combo, CB_GETLBTEXT, index, reinterpret_cast<LPARAM>(name));
                char category[64]{}; WideCharToMultiByte(CP_UTF8, 0, name, -1, category, sizeof(category), nullptr, nullptr);
                self->PopulateModules(window, category);
            }
            return 0;
        case kList:
            if (HIWORD(wParam) == LBN_SELCHANGE) self->UpdateSelection(window);
            return 0;
        case kPlayersCombo:
            if (HIWORD(wParam) == CBN_SELCHANGE) self->UpdateBotWatchlistStatus(window);
            return 0;
        case kBotUseSelected:
            if (HIWORD(wParam) == BN_CLICKED) self->UseSelectedPlayerForBotInfo(window);
            return 0;
        case kBotAddEntry:
            if (HIWORD(wParam) == BN_CLICKED) self->AddBotInfoFromMenu(window);
            return 0;
        case kBotModerate:
            if (HIWORD(wParam) == BN_CLICKED) self->ModerateSelectedWatchlistedPlayer(window);
            return 0;
        case kBotReload:
            if (HIWORD(wParam) == BN_CLICKED) {
                std::string error;
                if (self->state_->LoadBotInfo(GamePath(L"botinfo.txt"), error)) {
                    Log("Reloaded botinfo.txt: " + std::to_string(self->state_->BotInfoCount()) + " entries");
                    self->PopulatePlayers(window);
                } else {
                    const std::wstring errorText(error.begin(), error.end());
                    MessageBoxW(window, errorText.c_str(), L"Could not reload botinfo.txt", MB_OK | MB_ICONWARNING);
                }
            }
            return 0;
        case kSabotageSystemCombo:
            if (HIWORD(wParam) == CBN_SELCHANGE) {
                const int i = static_cast<int>(SendMessageW(GetDlgItem(window, kSabotageSystemCombo), CB_GETCURSEL, 0, 0));
                if (i >= 0 && i < static_cast<int>(std::size(kSabotageTargets)))
                    self->state_->SetHudSabotage(static_cast<std::uint8_t>(kSabotageTargets[i].value));
            }
            return 0;
        case kFixAll:
            if (HIWORD(wParam) == BN_CLICKED) self->state_->QueueFixAll();
            return 0;
        case kUnlockDoors:
            if (HIWORD(wParam) == BN_CLICKED) self->state_->QueueUnlockDoors();
            return 0;
        case kSabotageTrigger:
            if (HIWORD(wParam) == BN_CLICKED) self->TriggerSabotage(window);
            return 0;
        case kRoleCombo:
            if (HIWORD(wParam) == CBN_SELCHANGE) {
                const int i = static_cast<int>(SendMessageW(GetDlgItem(window, kRoleCombo), CB_GETCURSEL, 0, 0));
                if (i >= 0 && i < kRoleChoiceCount) self->state_->SetAssignedRole(i);
            }
            return 0;
        case kAutoRole:
            if (HIWORD(wParam) == BN_CLICKED) {
                const bool on = !self->state_->IsEnabled("AssignRoles");
                self->state_->SetEnabled("AssignRoles", on);
                SetWindowTextW(GetDlgItem(window, kAutoRole), on ? L"Auto-apply at match start: ON" : L"Auto-apply at match start: OFF");
                Log(on ? "AssignRoles enabled from the Roles section" : "AssignRoles disabled from the Roles section");
            }
            return 0;
        case kApplyRole:
            if (HIWORD(wParam) == BN_CLICKED) {
                const int index = static_cast<int>(SendMessageW(GetDlgItem(window, kRoleCombo), CB_GETCURSEL, 0, 0));
                if (index < 0 || index >= kRoleChoiceCount) {
                    MessageBoxW(window, L"Pick a role first.", L"Apply role", MB_OK | MB_ICONINFORMATION);
                } else {
                    self->state_->QueueRoleChange(index);   // applied on the game thread within ~100 ms
                    Log("Role change requested from the menu");
                }
            }
            return 0;
        case kToggle:
            self->ToggleSelection(window); return 0;
        case kSave:
            self->state_->Save(self->configPath_); Log("Settings saved from native menu"); return 0;
        case kLobbyExtension:
            if (HIWORD(wParam) == BN_CLICKED) {
                if (!self->state_->IsEnabled("ExtendLobbyTimer")) {
                    Log("Lobby timer extension is disabled in the module list");
                    return 0;
                }
                if (!self->state_->QueueLobbyTimerExtension())
                    Log("Lobby timer extension: a request is already queued");
                else
                    Log("Lobby timer extension request queued for the Unity game thread");
            }
            return 0;
        case kNormalVotekick:
            if (HIWORD(wParam) == BN_CLICKED) {
                HWND combo = GetDlgItem(window, kPlayersCombo);
                const int index = static_cast<int>(SendMessageW(combo, CB_GETCURSEL, 0, 0));
                if (index < 0 || index >= static_cast<int>(self->visiblePlayers_.size())) {
                    Log("Votekick: select an online player first");
                    return 0;
                }
                const auto& target = self->visiblePlayers_[static_cast<std::size_t>(index)];
                if (!self->state_->QueueNormalVotekick(target.clientId)) {
                    Log("Votekick: a request is already queued or the client ID is invalid");
                    return 0;
                }
                Log("Votekick request queued for client " + std::to_string(target.clientId) +
                    ". The game's normal vote threshold still applies.");
            }
            return 0;
        case kHostKick:
        case kHostBan:
            if (HIWORD(wParam) == BN_CLICKED) {
                const bool ban = LOWORD(wParam) == kHostBan;
                const int index = static_cast<int>(SendMessageW(GetDlgItem(window, kPlayersCombo), CB_GETCURSEL, 0, 0));
                if (index < 0 || index >= static_cast<int>(self->visiblePlayers_.size())) {
                    Log("Kick: select an online player first");
                    return 0;
                }
                const auto& target = self->visiblePlayers_[static_cast<std::size_t>(index)];
                if (ban && MessageBoxW(window, L"Ban the selected player from this lobby?", L"Ban (host)",
                                       MB_YESNO | MB_ICONQUESTION) != IDYES) return 0;
                if (!self->state_->QueueHostKick(target.clientId, ban))
                    Log("Kick: a request is already queued or the client ID is invalid");
            }
            return 0;
        case kMurderSelected:
            if (HIWORD(wParam) == BN_CLICKED) self->MurderSelectedPlayer(window);
            return 0;
        case kUseModdedProtocol:
            if (HIWORD(wParam) == BN_CLICKED) {
                const bool checked = GetChk(GetDlgItem(window, kUseModdedProtocol));
                self->state_->SetUseModdedProtocol(checked);
                self->state_->Save(self->configPath_);
            }
            return 0;
        case kAnticheat:
            if (HIWORD(wParam) == BN_CLICKED) {
                const bool checked = GetChk(GetDlgItem(window, kAnticheat));
                self->state_->SetAnticheatEnabled(checked);
                self->state_->Save(self->configPath_);
                Log(checked ? "Anticheat enabled: other players' RPCs are validated in online/local lobbies"
                            : "Anticheat disabled");
            }
            return 0;
        case kSpoofVersionEdit:
            if (HIWORD(wParam) == EN_KILLFOCUS) {
                wchar_t text[32]{}; GetWindowTextW(GetDlgItem(window, kSpoofVersionEdit), text, 32);
                wchar_t* end = nullptr; const long value = wcstol(text, &end, 10);
                if (end != text && value >= 0 && value <= 100000) self->state_->SetSpoofedVersion(static_cast<std::int32_t>(value));
                else SetWindowTextW(GetDlgItem(window, kSpoofVersionEdit), L"0");
                self->state_->Save(self->configPath_);
            }
            return 0;
        case kSpoofPlatformEdit:
            if (HIWORD(wParam) == EN_KILLFOCUS) {
                wchar_t text[32]{}; GetWindowTextW(GetDlgItem(window, kSpoofPlatformEdit), text, 32);
                wchar_t* end = nullptr; const long value = wcstol(text, &end, 10);
                if (end != text && value >= -1 && value <= 10) self->state_->SetSpoofedPlatform(static_cast<std::int32_t>(value));
                else SetWindowTextW(GetDlgItem(window, kSpoofPlatformEdit), L"-1");
                self->state_->Save(self->configPath_);
            }
            return 0;
        case kSpectateIdEdit:
            if (HIWORD(wParam) == EN_KILLFOCUS) {
                wchar_t text[32]{}; GetWindowTextW(GetDlgItem(window, kSpectateIdEdit), text, 32);
                wchar_t* end = nullptr; const long value = wcstol(text, &end, 10);
                if (end != text && value >= -1 && value <= 254) self->state_->SetSpectatePlayerId(static_cast<std::int32_t>(value));
                else SetWindowTextW(GetDlgItem(window, kSpectateIdEdit), L"-1");
                self->state_->Save(self->configPath_);
            }
            return 0;
        case kMinLevelEdit:
            if (HIWORD(wParam) == EN_KILLFOCUS) {
                wchar_t text[32]{}; GetWindowTextW(GetDlgItem(window, kMinLevelEdit), text, 32);
                wchar_t* end = nullptr; const unsigned long value = wcstoul(text, &end, 10);
                if (end != text && value <= 200) self->state_->SetMinLevel(static_cast<std::uint32_t>(value));
                else SetWindowTextW(GetDlgItem(window, kMinLevelEdit), L"20");
                self->state_->Save(self->configPath_);
            }
            return 0;
        case kSpoofLevelEdit:
            if (HIWORD(wParam) == EN_KILLFOCUS) {
                wchar_t text[32]{}; GetWindowTextW(GetDlgItem(window, kSpoofLevelEdit), text, 32);
                wchar_t* end = nullptr; const unsigned long value = wcstoul(text, &end, 10);
                if (end != text && value >= 1 && value <= 200) self->state_->SetSpoofedLevel(static_cast<std::uint32_t>(value));
                else SetWindowTextW(GetDlgItem(window, kSpoofLevelEdit), L"200");
                self->state_->Save(self->configPath_);
            }
            return 0;
        case kSpeedEdit:
            if (HIWORD(wParam) == EN_KILLFOCUS) {
                wchar_t text[64]{}; GetWindowTextW(GetDlgItem(window, kSpeedEdit), text, 64);
                wchar_t* end = nullptr; const double v = wcstod(text, &end);
                if (end != text && v >= 0.1 && v <= 10.0) self->state_->SetSpeedMultiplier(static_cast<float>(v));
                else SetWindowTextW(GetDlgItem(window, kSpeedEdit), L"1.0");
                self->state_->Save(self->configPath_);
            }
            return 0;
        }
        break;
    case WM_CLOSE:
        self->showing_ = false; ShowWindow(window, SW_HIDE); return 0;
    case WM_APP + 9:
        DestroyWindow(window); return 0;
    case WM_DESTROY:
        KillTimer(window, kPlayerRefreshTimer);
        PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

HWND NativeMenu::AddControl(HWND parent, int section, const wchar_t* cls, const wchar_t* text,
                            DWORD style, DWORD exStyle, int x, int y, int w, int h, int id) {
    DWORD flags = WS_CHILD | style;
    if (!wcscmp(cls, L"BUTTON") || !wcscmp(cls, L"EDIT") || !wcscmp(cls, L"COMBOBOX") || !wcscmp(cls, L"LISTBOX"))
        flags |= WS_TABSTOP;
    HWND h_ = CreateWindowExW(exStyle, cls, text, flags, 0, 0, 10, 10, parent,
        id ? reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)) : nullptr, nullptr, nullptr);
    controls_.push_back({h_, section, x, y, w, h});
    return h_;
}

LRESULT CALLBACK NativeMenu::OverlayWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    NativeMenu* self = reinterpret_cast<NativeMenu*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<NativeMenu*>(cs->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (!self) return DefWindowProcW(window, message, wParam, lParam);
    if (message == WM_ERASEBKGND) return 1;
    if (message == WM_PAINT) { self->PaintOverlay(window); return 0; }
    return DefWindowProcW(window, message, wParam, lParam);
}

void NativeMenu::CreateOverlay() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &OverlayWindowProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kOverlayClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);
    overlayWindow_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT,
        kOverlayClass, L"Hydra Native Radar", WS_POPUP, 0, 0, Scale(dpi_, 260), Scale(dpi_, 260),
        gameWindow_, nullptr, wc.hInstance, this);
    if (!overlayWindow_) { Log("Radar/replay overlay window could not be created"); return; }
    SetLayeredWindowAttributes(overlayWindow_, RGB(0, 0, 0), 0, LWA_COLORKEY);
    Log("Local radar/replay overlay initialized (hidden until enabled in a private/local session).");
}

void NativeMenu::UpdateOverlay() {
    if (!overlayWindow_ || !state_) return;
    const bool enabled = state_->IsPrivateOrLocalSession() &&
        (state_->IsEnabled("Radar") || state_->IsEnabled("Replay"));
    if (!enabled) {
        if (IsWindowVisible(overlayWindow_)) ShowWindow(overlayWindow_, SW_HIDE);
        return;
    }
    RECT client{};
    if (!GetClientRect(gameWindow_, &client)) return;
    POINT origin{client.left, client.top};
    if (!ClientToScreen(gameWindow_, &origin)) return;
    const int width = Scale(dpi_, 260), height = Scale(dpi_, 260);
    const int gameWidth = client.right - client.left;
    const int x = origin.x + (gameWidth > width + Scale(dpi_, 12) ? gameWidth - width - Scale(dpi_, 12) : 0);
    const int y = origin.y + Scale(dpi_, 12);
    SetWindowPos(overlayWindow_, HWND_TOPMOST, x, y, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(overlayWindow_, nullptr, FALSE);
}

void NativeMenu::PaintOverlay(HWND window) {
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(window, &ps);
    RECT rc{};
    GetClientRect(window, &rc);
    HBRUSH transparent = CreateSolidBrush(RGB(0, 0, 0));
    FillRect(dc, &rc, transparent);
    DeleteObject(transparent);
    SetBkMode(dc, TRANSPARENT);

    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    const int cx = w / 2, cy = h / 2;
    const int radius = Scale(dpi_, 104);
    const bool radar = state_ && state_->IsEnabled("Radar");
    const bool replay = state_ && state_->IsEnabled("Replay");
    HPEN grid = CreatePen(PS_SOLID, 1, RGB(65, 75, 92));
    HGDIOBJ oldPen = SelectObject(dc, grid);
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
    Ellipse(dc, cx - radius, cy - radius, cx + radius, cy + radius);
    Ellipse(dc, cx - radius / 2, cy - radius / 2, cx + radius / 2, cy + radius / 2);
    MoveToEx(dc, cx - radius, cy, nullptr); LineTo(dc, cx + radius, cy);
    MoveToEx(dc, cx, cy - radius, nullptr); LineTo(dc, cx, cy + radius);
    SelectObject(dc, oldPen); DeleteObject(grid);

    float localX = 0.0f, localY = 0.0f;
    const bool localValid = state_ && state_->GetLocalWorldPosition(localX, localY);
    const float scale = static_cast<float>(radius) / 12.0f;
    if (localValid && replay) {
        const auto frames = state_->GetReplayFrames();
        for (std::size_t i = 1; i < frames.size(); ++i) {
            const auto& before = frames[i - 1];
            const auto& after = frames[i];
            for (const auto& a : before.players) {
                if (!a.hasWorldPosition) continue;
                const auto b = std::find_if(after.players.begin(), after.players.end(),
                    [&](const ReplayPlayerPoint& p) { return p.playerId == a.playerId && p.hasWorldPosition; });
                if (b == after.players.end()) continue;
                const float ax = static_cast<float>(cx) + (a.worldX - localX) * scale;
                const float ay = static_cast<float>(cy) - (a.worldY - localY) * scale;
                const float bx = static_cast<float>(cx) + (b->worldX - localX) * scale;
                const float by = static_cast<float>(cy) - (b->worldY - localY) * scale;
                if (std::abs(ax - cx) > radius || std::abs(ay - cy) > radius ||
                    std::abs(bx - cx) > radius || std::abs(by - cy) > radius) continue;
                const COLORREF colors[] = {RGB(100,190,255), RGB(255,150,100), RGB(160,230,130),
                    RGB(220,160,255), RGB(255,220,110), RGB(110,220,210)};
                HPEN trail = CreatePen(PS_SOLID, 2, colors[a.playerId % 6]);
                HGDIOBJ previous = SelectObject(dc, trail);
                MoveToEx(dc, static_cast<int>(ax), static_cast<int>(ay), nullptr);
                LineTo(dc, static_cast<int>(bx), static_cast<int>(by));
                SelectObject(dc, previous); DeleteObject(trail);
            }
        }
    }

    if (localValid && radar) {
        const auto players = state_->GetPlayerChoices();
        const COLORREF colors[] = {RGB(100,190,255), RGB(255,150,100), RGB(160,230,130),
            RGB(220,160,255), RGB(255,220,110), RGB(110,220,210)};
        for (const auto& player : players) {
            if (!player.hasWorldPosition) continue;
            const int px = cx + static_cast<int>((player.worldX - localX) * scale);
            const int py = cy - static_cast<int>((player.worldY - localY) * scale);
            if (std::abs(px - cx) > radius || std::abs(py - cy) > radius) continue;
            HBRUSH dot = CreateSolidBrush(colors[player.playerId % 6]);
            HGDIOBJ previous = SelectObject(dc, dot);
            SelectObject(dc, GetStockObject(NULL_PEN));
            Ellipse(dc, px - 4, py - 4, px + 5, py + 5);
            SelectObject(dc, previous); DeleteObject(dot);
            if (!player.isDead) {
                SetTextColor(dc, RGB(230, 235, 245));
                TextOutW(dc, px + 6, py - 7, player.playerName.c_str(),
                         static_cast<int>(std::min<std::size_t>(player.playerName.size(), 24)));
            }
        }
    }
    SetTextColor(dc, RGB(220, 225, 240));
    const wchar_t* title = replay && radar ? L"HYDRA  |  RADAR + REPLAY" : (replay ? L"HYDRA  |  REPLAY" : L"HYDRA  |  RADAR");
    TextOutW(dc, Scale(dpi_, 8), Scale(dpi_, 6), title, static_cast<int>(wcslen(title)));
    if (!localValid) {
        const wchar_t* waiting = L"Waiting for local player position...";
        TextOutW(dc, Scale(dpi_, 8), cy, waiting, static_cast<int>(wcslen(waiting)));
    }
    if (replay) {
        const auto frames = state_->GetReplayFrames();
        const std::wstring count = L"Replay: " + std::to_wstring(frames.size()) + L"/300 frames";
        TextOutW(dc, Scale(dpi_, 8), h - Scale(dpi_, 22), count.c_str(), static_cast<int>(count.size()));
    }
    SelectObject(dc, oldBrush);
    EndPaint(window, &ps);
}

LRESULT CALLBACK NativeMenu::EspOverlayWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    NativeMenu* self = reinterpret_cast<NativeMenu*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<NativeMenu*>(cs->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (!self) return DefWindowProcW(window, message, wParam, lParam);
    if (message == WM_ERASEBKGND) return 1;
    if (message == WM_PAINT) { self->PaintEspOverlay(window); return 0; }
    return DefWindowProcW(window, message, wParam, lParam);
}

void NativeMenu::CreateEspOverlay() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &EspOverlayWindowProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kEspOverlayClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);
    espOverlayWindow_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT,
        kEspOverlayClass, L"Hydra Native ESP", WS_POPUP, 0, 0, 1, 1,
        gameWindow_, nullptr, wc.hInstance, this);
    if (!espOverlayWindow_) { Log("ESP overlay window could not be created"); return; }
    SetLayeredWindowAttributes(espOverlayWindow_, RGB(0, 0, 0), 0, LWA_COLORKEY);
    Log("Local ESP overlay initialized (hidden until enabled in a private/local session).");
}

void NativeMenu::UpdateEspOverlay() {
    if (!espOverlayWindow_ || !state_) return;
    const bool enabled = state_->IsPrivateOrLocalSession() && state_->IsEnabled("ESP");
    if (!enabled) {
        if (IsWindowVisible(espOverlayWindow_)) ShowWindow(espOverlayWindow_, SW_HIDE);
        return;
    }
    RECT client{};
    if (!GetClientRect(gameWindow_, &client)) return;
    POINT origin{client.left, client.top};
    if (!ClientToScreen(gameWindow_, &origin)) return;
    const int width = client.right - client.left, height = client.bottom - client.top;
    if (width <= 0 || height <= 0) return;
    SetWindowPos(espOverlayWindow_, HWND_TOPMOST, origin.x, origin.y, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(espOverlayWindow_, nullptr, FALSE);
}

void NativeMenu::PaintEspOverlay(HWND window) {
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(window, &ps);
    RECT rc{};
    GetClientRect(window, &rc);
    HBRUSH transparent = CreateSolidBrush(RGB(0, 0, 0));
    FillRect(dc, &rc, transparent);
    DeleteObject(transparent);
    SetBkMode(dc, TRANSPARENT);
    if (!state_ || !state_->IsPrivateOrLocalSession() || !state_->IsEnabled("ESP")) {
        EndPaint(window, &ps);
        return;
    }

    const auto players = state_->GetPlayerChoices();
    float localX = 0.0f, localY = 0.0f;
    const bool haveLocal = state_->GetLocalWorldPosition(localX, localY);
    const COLORREF colors[] = {RGB(100,190,255), RGB(255,150,100), RGB(160,230,130),
        RGB(220,160,255), RGB(255,220,110), RGB(110,220,210)};
    for (const auto& player : players) {
        if (!player.hasScreenPosition || player.screenX < 0.0f || player.screenY < 0.0f ||
            player.screenX >= static_cast<float>(rc.right) || player.screenY >= static_cast<float>(rc.bottom)) continue;
        const int x = static_cast<int>(player.screenX);
        const int y = static_cast<int>(player.screenY);
        const int boxWidth = 28, boxHeight = 52;
        const int top = y - boxHeight;
        const COLORREF color = player.isDead ? RGB(150, 150, 160) : colors[player.playerId % 6];
        HPEN pen = CreatePen(PS_SOLID, 1, color);
        HGDIOBJ oldPen = SelectObject(dc, pen);
        HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
        Rectangle(dc, x - boxWidth / 2, top, x + boxWidth / 2, y);
        MoveToEx(dc, rc.right / 2, rc.bottom - 8, nullptr);
        LineTo(dc, x, y);
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(pen);

        SetTextColor(dc, color);
        TextOutW(dc, x - boxWidth, top - Scale(dpi_, 18), player.playerName.c_str(),
                 static_cast<int>(std::min<std::size_t>(player.playerName.size(), 24)));
        if (haveLocal && player.hasWorldPosition) {
            const float dx = player.worldX - localX, dy = player.worldY - localY;
            const float distance = std::sqrt(dx * dx + dy * dy);
            wchar_t distanceText[32]{};
            swprintf_s(distanceText, L"%.1f m", distance);
            TextOutW(dc, x - boxWidth / 2, y + 2, distanceText, static_cast<int>(wcslen(distanceText)));
        }
    }
    EndPaint(window, &ps);
}

void NativeMenu::BuildControls(HWND window) {
    auto label = [&](int sec, const wchar_t* t, int x, int y, int w, int h = 20, int id = 0) {
        AddControl(window, sec, L"STATIC", t, 0, 0, x, y, w, h, id);
    };
    auto edit = [&](int sec, const wchar_t* t, int x, int y, int w, int id, DWORD extra = 0) {
        return AddControl(window, sec, L"EDIT", t, ES_AUTOHSCROLL | extra, WS_EX_CLIENTEDGE, x, y, w, 24, id);
    };
    auto button = [&](int sec, const wchar_t* t, int x, int y, int w, int id, DWORD extra = BS_OWNERDRAW, int h = 28) {
        return AddControl(window, sec, L"BUTTON", t, extra, 0, x, y, w, h, id);
    };

    // Section headers (click to open / close).
    for (int i = 0; i < kSectionCount; ++i) {
        headers_[i] = CreateWindowExW(0, L"BUTTON", kSectionTitles[i],
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 10, 10, window,
            reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kSectionBase + i)), nullptr, nullptr);
    }

    // ---- 0: Modules -------------------------------------------------------
    label(0, L"Category", 0, 6, 70);
    AddControl(window, 0, L"COMBOBOX", L"", WS_VSCROLL | CBS_DROPDOWNLIST, 0, 76, 2, 220, 240, kCategory);
    label(0, L"Find", 306, 6, 34);
    edit(0, L"", 342, 2, 158, kSearch);
    AddControl(window, 0, L"LISTBOX", L"", WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS, 0,
               0, 32, kContentWidth, 130, kList);
    label(0, L"Select a module to view its status.", 0, 168, kContentWidth, 70, kStatus);
    button(0, L"Enable / Disable selected", 0, 246, 220, kToggle, BS_OWNERDRAW, 30);

    // ---- 1: General -------------------------------------------------------
    label(1, L"Speed multiplier (0.1-10.0)", 0, 6, 320);
    edit(1, L"1.0", 340, 2, 90, kSpeedEdit);
    label(1, L"Minimum player level (host moderation)", 0, 38, 320);
    edit(1, L"20", 340, 34, 90, kMinLevelEdit);
    label(1, L"Spectate player ID (-1 = off)", 0, 70, 320);
    edit(1, L"-1", 340, 66, 90, kSpectateIdEdit);
    button(1, L"Anticheat: validate other players' RPCs (online only)", 0, 100, 400, kAnticheat, BS_OWNERDRAW, 24);
    button(1, L"Save settings", 0, 136, 150, kSave, BS_OWNERDRAW, 30);

    // ---- 2: Spoof ---------------------------------------------------------
    label(2, L"Spoofed profile level", 0, 6, 320);
    edit(2, L"200", 340, 2, 90, kSpoofLevelEdit);
    label(2, L"Spoofed broadcast version (0 = current)", 0, 38, 320);
    edit(2, L"0", 340, 34, 90, kSpoofVersionEdit);
    button(2, L"Use modded protocol (+25)", 0, 66, 260, kUseModdedProtocol, BS_OWNERDRAW, 24);
    label(2, L"Spoofed platform (-1 = detected, 0-10 = explicit)", 0, 100, 330);
    edit(2, L"-1", 340, 96, 90, kSpoofPlatformEdit);
    button(2, L"Save settings", 0, 136, 150, kSave, BS_OWNERDRAW, 30);

    // ---- 3: Players -------------------------------------------------------
    label(3, L"Normal in-game votekick (uses the game's vote system)", 0, 4, kContentWidth);
    AddControl(window, 3, L"COMBOBOX", L"", WS_VSCROLL | CBS_DROPDOWNLIST, 0, 0, 26, kContentWidth, 180, kPlayersCombo);
    button(3, L"Submit vote", 0, 62, 150, kNormalVotekick);
    button(3, L"Extend lobby (host)", 160, 62, 170, kLobbyExtension);
    button(3, L"Kick (host)", 0, 98, 150, kHostKick);
    button(3, L"Ban (host)", 160, 98, 170, kHostBan);
    button(3, L"Murder selected player", 0, 134, 330, kMurderSelected);
    label(3, L"Public: actual Impostor only, using the game's normal CheckMurder request. "
             L"Private lobbies retain the original permission paths; confirmation required.", 0, 168, kContentWidth, 42);

    // ---- 4: Bot Watchlist -------------------------------------------------
    label(4, L"A community-list match is a lead, not proof. Verify before moderating. "
             L"Uses the player picked in the Players section.", 0, 0, kContentWidth, 34);
    label(4, L"PUID (32 hex)", 0, 38, 220);
    edit(4, L"", 0, 58, 220, kBotPuidEdit);
    label(4, L"Friend code", 228, 38, 120);
    edit(4, L"", 228, 58, 120, kBotFriendCodeEdit);
    label(4, L"Note (optional)", 356, 38, 144);
    edit(4, L"", 356, 58, 144, kBotNoteEdit);
    button(4, L"Use selected player", 0, 92, 122, kBotUseSelected, BS_OWNERDRAW, 30);
    button(4, L"Add / update botinfo.txt", 126, 92, 150, kBotAddEntry, BS_OWNERDRAW, 30);
    button(4, L"Moderate matched player", 280, 92, 140, kBotModerate, BS_OWNERDRAW, 30);
    button(4, L"Reload list", 424, 92, 76, kBotReload, BS_OWNERDRAW, 30);
    label(4, L"Loading botinfo.txt...", 0, 130, kContentWidth, 48, kBotStatus);

    // ---- 5: Sabotage ------------------------------------------------------
    label(5, L"Sabotage system", 0, 6, 100);
    HWND sabotageCombo = AddControl(window, 5, L"COMBOBOX", L"", WS_VSCROLL | CBS_DROPDOWNLIST, 0,
                                    110, 2, 230, 300, kSabotageSystemCombo);
    for (const auto& entry : kSabotageTargets)
        SendMessageW(sabotageCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(entry.label));
    SendMessageW(sabotageCombo, CB_SETCURSEL, 0, 0);
    state_->SetHudSabotage(static_cast<std::uint8_t>(kSabotageTargets[0].value));
    button(5, L"Trigger sabotage", 110, 34, 160, kSabotageTrigger);
    button(5, L"Fix all sabotages", 0, 132, 160, kFixAll);
    button(5, L"Unlock all doors", 170, 132, 160, kUnlockDoors);
    label(5, L"Needs UnlockSabotageButton enabled. Trigger starts the picked sabotage directly (the same way the original "
             L"Hydra does, so it works for crewmates and ignores the cooldown). With UnlockSabotageButton on in a practice, local or "
             L"private game, crewmates also get the real HUD sabotage button, which opens the sabotage map.",
          0, 72, kContentWidth, 54);

    // ---- 6: Roles ---------------------------------------------------------
    label(6, L"Pick a role (works in the lobby before the match). Apply = now. Auto-apply = give it to you every time a match starts.", 0, 4, kContentWidth);
    HWND roleCombo = AddControl(window, 6, L"COMBOBOX", L"", WS_VSCROLL | CBS_DROPDOWNLIST, 0,
                                0, 26, 300, 220, kRoleCombo);
    for (const auto& choice : kRoleChoices)
        SendMessageW(roleCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(choice.label));
    SendMessageW(roleCombo, CB_SETCURSEL, 0, 0);
    button(6, L"Apply role", 310, 24, 120, kApplyRole, BS_OWNERDRAW, 28);
    button(6, state_->IsEnabled("AssignRoles") ? L"Auto-apply at match start: ON" : L"Auto-apply at match start: OFF",
           0, 62, 300, kAutoRole, BS_OWNERDRAW, 28);
    label(6, L"Changes YOUR role (and syncs it if you are the host). The Impostor role gives the real Kill, Vent and "
             L"Sabotage buttons. To give a plain crewmate just one of them, turn on VentAsCrewmate, UnlockSabotageButton or "
             L"NoKillChecks in the Modules list instead.", 0, 98, kContentWidth, 84);

    SendMessageW(GetDlgItem(window, kBotPuidEdit), EM_LIMITTEXT, 32, 0);
    SendMessageW(GetDlgItem(window, kBotFriendCodeEdit), EM_LIMITTEXT, 96, 0);
    SendMessageW(GetDlgItem(window, kBotNoteEdit), EM_LIMITTEXT, 180, 0);

    wchar_t numeric[32]{};
    swprintf_s(numeric, L"%u", state_->MinLevel());
    SetWindowTextW(GetDlgItem(window, kMinLevelEdit), numeric);
    swprintf_s(numeric, L"%u", state_->SpoofedLevel());
    SetWindowTextW(GetDlgItem(window, kSpoofLevelEdit), numeric);
    swprintf_s(numeric, L"%.3f", state_->SpeedMultiplier());
    SetWindowTextW(GetDlgItem(window, kSpeedEdit), numeric);
    swprintf_s(numeric, L"%d", state_->SpectatePlayerId());
    SetWindowTextW(GetDlgItem(window, kSpectateIdEdit), numeric);
    swprintf_s(numeric, L"%d", state_->SpoofedVersion());
    SetWindowTextW(GetDlgItem(window, kSpoofVersionEdit), numeric);
    swprintf_s(numeric, L"%d", state_->SpoofedPlatform());
    SetWindowTextW(GetDlgItem(window, kSpoofPlatformEdit), numeric);
    SetChk(GetDlgItem(window, kUseModdedProtocol), state_->UseModdedProtocol());
    SetChk(GetDlgItem(window, kAnticheat), state_->AnticheatEnabled());

    PopulateCategories(window);
    PopulatePlayers(window);
    EnumChildWindows(window, &ApplyMenuFont, reinterpret_cast<LPARAM>(font_));
    for (const auto& c : controls_) {
        wchar_t cls[32]{}; GetClassNameW(c.hwnd, cls, 31);
        if (!wcscmp(cls, L"COMBOBOX") || !wcscmp(cls, L"EDIT")) SetWindowTheme(c.hwnd, L"DarkMode_CFD", nullptr);
        else if (!wcscmp(cls, L"LISTBOX")) SetWindowTheme(c.hwnd, L"DarkMode_Explorer", nullptr);
    }
    openSection_ = 0;
    Layout(window);
}

// Positions the headers and the open section's controls, hides everything else,
// and resizes the window to fit so it never grows taller than its content.
void NativeMenu::Layout(HWND window) {
    int y = kMargin;
    int bodyTop = 0;
    for (int i = 0; i < kSectionCount; ++i) {
        std::wstring title = (openSection_ == i ? L"v  " : L">  ");
        title += kSectionTitles[i];
        SetWindowTextW(headers_[i], title.c_str());
        SetWindowPos(headers_[i], nullptr, Scale(dpi_, kMargin), Scale(dpi_, y),
                     Scale(dpi_, kContentWidth), Scale(dpi_, kHeaderHeight), SWP_NOZORDER | SWP_SHOWWINDOW);
        y += kHeaderHeight + kGap;
        if (openSection_ == i) {
            bodyTop = y;
            y += kSectionBody[i] + kGap + 2;
        }
    }
    y += kMargin - kGap;

    for (const auto& c : controls_) {
        if (c.section == openSection_) {
            SetWindowPos(c.hwnd, nullptr, Scale(dpi_, kMargin + c.x), Scale(dpi_, bodyTop + c.y),
                         Scale(dpi_, c.w), Scale(dpi_, c.h), SWP_NOZORDER | SWP_SHOWWINDOW);
        } else {
            ShowWindow(c.hwnd, SW_HIDE);
        }
    }

    RECT frame{0, 0, Scale(dpi_, kContentWidth + kMargin * 2), Scale(dpi_, y)};
    AdjustWindowRectEx(&frame, static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE)), FALSE,
                       static_cast<DWORD>(GetWindowLongPtrW(window, GWL_EXSTYLE)));
    RECT current{}; GetWindowRect(window, &current);
    const int width = frame.right - frame.left, height = frame.bottom - frame.top;
    int top = current.top;
    MONITORINFO mi{}; mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &mi)) {
        if (top + height > mi.rcWork.bottom) top = mi.rcWork.bottom - height;
        if (top < mi.rcWork.top) top = mi.rcWork.top;
    }
    SetWindowPos(window, nullptr, current.left, top, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
    InvalidateRect(window, nullptr, TRUE);
}

void NativeMenu::PopulateCategories(HWND window) {
    HWND combo = GetDlgItem(window, kCategory);
    const char* cats[] = {"Anticheat", "General", "Host", "Menu", "Movement", "Players",
                          "Protections", "Roles", "Sabotage", "Self", "Spoofer", "Troll", "Visuals", "Routines"};
    for (auto* c : cats) {
        const std::wstring label = Widen(c);
        SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
    }
    SendMessageW(combo, CB_SETCURSEL, 6, 0);
    PopulateModules(window, "Protections");
}

void NativeMenu::PopulateModules(HWND window, const char* category) {
    selectedCategory_ = category ? category : "";
    visibleModules_.clear(); visibleRoutines_.clear();
    HWND list = GetDlgItem(window, kList); SendMessageW(list, LB_RESETCONTENT, 0, 0);
    if (selectedCategory_ == "Routines") {
        for (const auto& r : RoutineCatalog()) {
            if (!ContainsNoCase(r.name, searchText_)) continue;
            visibleRoutines_.push_back(&r);
            std::wstring label = state_->IsEnabled(r.name) ? L"[ON]  " : L"[OFF] ";
            label += Widen(r.name);
            label += r.implemented ? L"  [native]" : L"  [not ported]";
            SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
        }
    } else {
        auto include = [&](const ModuleInfo& m) {
            const std::string n = m.name;
            if (!searchText_.empty()) return ContainsNoCase(n.c_str(), searchText_);   // search ignores the category
            if (selectedCategory_ == "Anticheat") return m.category == std::string("Protections");
            if (selectedCategory_ == "General") return m.category == std::string("Misc");
            if (selectedCategory_ == "Host") return m.category == std::string("Host");
            if (selectedCategory_ == "Movement") return m.category == std::string("Self") &&
                (n == "SpeedModifier" || n == "NoLadderCooldown" || n == "NoZiplineCooldown");
            if (selectedCategory_ == "Players") return (m.category == std::string("Misc") ||
                (m.category == std::string("Visuals") && (n == "ShowGhosts" || n == "ShowGhostMessages" ||
                 n == "SpectatePlayer" || n == "RealtimeVotes")));
            if (selectedCategory_ == "Menu") return false;
            if (selectedCategory_ == "Protections") return m.category == std::string("Protections");
            if (selectedCategory_ == "Roles") return m.category == std::string("Roles");
            if (selectedCategory_ == "Sabotage") return n == "DisableSabotages" || n == "DisableVentClean" ||
                n == "DisableSporeTriggers" || n == "DisableCameras" || n == "DisableCloseDoors" ||
                n == "DisableVents" || n == "NoSabotageCooldown" || n == "UnlockSabotageButton";
            if (selectedCategory_ == "Self") return m.category == std::string("Self");
            if (selectedCategory_ == "Spoofer") return m.category == std::string("Spoofer");
            if (selectedCategory_ == "Troll") return m.category == std::string("Troll");
            if (selectedCategory_ == "Visuals") return m.category == std::string("Visuals");
            return m.category == selectedCategory_;
        };
        if (selectedCategory_ == "Menu" && searchText_.empty()) {
            SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"HydraNative.ini settings"));
        } else {
            for (const auto& m : ModuleCatalog()) {
                if (!include(m)) continue;
                visibleModules_.push_back(&m);
                const bool enabled = state_->IsEnabled(m.name);
                std::wstring label = enabled ? L"[ON]  " : L"[OFF] ";
                label += Widen(m.name);
                label += m.implemented ? L"  [native]" : L"  [not ported]";
                SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
            }
        }
    }
    SendMessageW(list, LB_SETCURSEL, 0, 0);
    UpdateSelection(window);
}

void NativeMenu::PopulatePlayers(HWND window) {
    if (!state_) return;
    HWND combo = GetDlgItem(window, kPlayersCombo);
    if (!combo) return;

    std::int32_t previousClientId = -1;
    const int previousIndex = static_cast<int>(SendMessageW(combo, CB_GETCURSEL, 0, 0));
    if (previousIndex >= 0 && previousIndex < static_cast<int>(visiblePlayers_.size()))
        previousClientId = visiblePlayers_[static_cast<std::size_t>(previousIndex)].clientId;

    visiblePlayers_ = state_->GetPlayerChoices();
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    int selected = -1;
    for (std::size_t i = 0; i < visiblePlayers_.size(); ++i) {
        const auto& player = visiblePlayers_[i];
        std::wstring label = player.watchlisted ? L"[WATCHLIST MATCH] " : L"";
        label += player.playerName + L"  (client " + std::to_wstring(player.clientId) + L")";
        SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
        if (player.clientId == previousClientId) selected = static_cast<int>(i);
    }
    if (visiblePlayers_.empty()) {
        SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"No online lobby players found"));
        SendMessageW(combo, CB_SETCURSEL, 0, 0);
        EnableWindow(GetDlgItem(window, kNormalVotekick), FALSE);
        EnableWindow(GetDlgItem(window, kMurderSelected), FALSE);
    } else {
        if (selected < 0) selected = 0;
        SendMessageW(combo, CB_SETCURSEL, selected, 0);
        EnableWindow(GetDlgItem(window, kNormalVotekick), TRUE);
        EnableWindow(GetDlgItem(window, kMurderSelected), TRUE);
    }
    UpdateBotWatchlistStatus(window);
}

void NativeMenu::UpdateBotWatchlistStatus(HWND window) {
    if (!state_) return;
    HWND combo = GetDlgItem(window, kPlayersCombo);
    const int index = combo ? static_cast<int>(SendMessageW(combo, CB_GETCURSEL, 0, 0)) : -1;
    std::wstring status = L"Loaded " + std::to_wstring(state_->BotInfoCount()) + L" botinfo.txt entries. Matches use PUID first, friend code second.";
    if (index >= 0 && index < static_cast<int>(visiblePlayers_.size())) {
        const auto& player = visiblePlayers_[static_cast<std::size_t>(index)];
        if (player.watchlisted) {
            status = L"WATCHLIST MATCH: " + player.playerName + L" (matched by " + player.matchedBy + L"). Verify the identifiers before moderating.";
            if (!player.watchlistNote.empty()) status += L" Note: " + player.watchlistNote;
        } else {
            status = L"No match for selected player. PUID: " + (player.puid.empty() ? L"unavailable" : player.puid) +
                     L" | Friend code: " + (player.friendCode.empty() ? L"unavailable" : player.friendCode);
        }
    }
    SetWindowTextW(GetDlgItem(window, kBotStatus), status.c_str());
    EnableWindow(GetDlgItem(window, kBotModerate), index >= 0 && index < static_cast<int>(visiblePlayers_.size()) &&
                 visiblePlayers_[static_cast<std::size_t>(index)].watchlisted);
}

void NativeMenu::UseSelectedPlayerForBotInfo(HWND window) {
    HWND combo = GetDlgItem(window, kPlayersCombo);
    const int index = combo ? static_cast<int>(SendMessageW(combo, CB_GETCURSEL, 0, 0)) : -1;
    if (index < 0 || index >= static_cast<int>(visiblePlayers_.size())) {
        MessageBoxW(window, L"Select a current lobby player first.", L"Bot Watchlist", MB_OK | MB_ICONINFORMATION);
        return;
    }
    const auto& player = visiblePlayers_[static_cast<std::size_t>(index)];
    SetWindowTextW(GetDlgItem(window, kBotPuidEdit), player.puid.c_str());
    SetWindowTextW(GetDlgItem(window, kBotFriendCodeEdit), player.friendCode.c_str());
    SetWindowTextW(GetDlgItem(window, kBotNoteEdit), L"Added from in-game player menu");
}

void NativeMenu::AddBotInfoFromMenu(HWND window) {
    if (!state_) return;
    wchar_t puid[64]{}, friendCode[128]{}, note[256]{};
    GetWindowTextW(GetDlgItem(window, kBotPuidEdit), puid, static_cast<int>(std::size(puid)));
    GetWindowTextW(GetDlgItem(window, kBotFriendCodeEdit), friendCode, static_cast<int>(std::size(friendCode)));
    GetWindowTextW(GetDlgItem(window, kBotNoteEdit), note, static_cast<int>(std::size(note)));
    std::string error;
    if (!state_->AddBotInfo(puid, friendCode, note, error)) {
        const std::wstring message(error.begin(), error.end());
        MessageBoxW(window, message.c_str(), L"Could not update botinfo.txt", MB_OK | MB_ICONWARNING);
        return;
    }
    MessageBoxW(window, L"The entry was saved to botinfo.txt. The current player list will refresh shortly.",
                L"Bot Watchlist", MB_OK | MB_ICONINFORMATION);
    PopulatePlayers(window);
}

void NativeMenu::ModerateSelectedWatchlistedPlayer(HWND window) {
    if (!state_) return;
    HWND combo = GetDlgItem(window, kPlayersCombo);
    const int index = combo ? static_cast<int>(SendMessageW(combo, CB_GETCURSEL, 0, 0)) : -1;
    if (index < 0 || index >= static_cast<int>(visiblePlayers_.size())) return;
    const auto& player = visiblePlayers_[static_cast<std::size_t>(index)];
    if (!player.watchlisted) return;

    std::wstring message = L"The selected player matches botinfo.txt by " + player.matchedBy + L":\r\n\r\n" +
        player.playerName + L"\r\nPUID: " + player.puid + L"\r\nFriend code: " + player.friendCode +
        L"\r\n\r\nThis is a community-sourced report, not proof. Verify the identifiers.\r\n\r\n" +
        L"If you are host, the mod will call the game's normal host-authorized ban function. If not, it will submit one normal votekick vote. Continue?";
    if (MessageBoxW(window, message.c_str(), L"Confirm bot moderation", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
        return;
    if (!state_->QueueWatchlistModeration(player.clientId)) {
        MessageBoxW(window, L"A moderation request is already queued.", L"Bot Watchlist", MB_OK | MB_ICONINFORMATION);
        return;
    }
    Log("User confirmed moderation of a botinfo.txt match; the game-thread handler will revalidate the live player and permissions");
}

void NativeMenu::TriggerSabotage(HWND window) {
    if (!state_) return;
    HWND combo = GetDlgItem(window, kSabotageSystemCombo);
    const int index = combo ? static_cast<int>(SendMessageW(combo, CB_GETCURSEL, 0, 0)) : -1;
    if (index < 0 || index >= static_cast<int>(std::size(kSabotageTargets))) {
        MessageBoxW(window, L"Pick a sabotage first.", L"Trigger sabotage", MB_OK | MB_ICONINFORMATION);
        return;
    }
    const auto& entry = kSabotageTargets[static_cast<std::size_t>(index)];
    std::wstring message = L"Start the sabotage \"" + std::wstring(entry.label) + L"\" in the current game?\r\n\r\n"
        L"A vanilla host may ignore it if you are not the host or an impostor.";
    if (MessageBoxW(window, message.c_str(), L"Confirm sabotage", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
        return;
    // RpcUpdateSystem(SystemTypes.Sabotage, <system to sabotage>), the same request the game's sabotage map sends.
    if (!state_->QueueSabotageRequest(static_cast<std::int32_t>(hydra::metadata::SystemType::Sabotage),
                                      static_cast<std::uint8_t>(entry.value))) {
        MessageBoxW(window, L"A sabotage request is already queued.", L"Trigger sabotage", MB_OK | MB_ICONINFORMATION);
        return;
    }
    Log("User confirmed a sabotage action; the game-thread handler will check UnlockSabotageButton and the game state before sending it");
}

void NativeMenu::MurderSelectedPlayer(HWND window) {
    if (!state_) return;
    HWND combo = GetDlgItem(window, kPlayersCombo);
    const int index = combo ? static_cast<int>(SendMessageW(combo, CB_GETCURSEL, 0, 0)) : -1;
    if (index < 0 || index >= static_cast<int>(visiblePlayers_.size())) {
        MessageBoxW(window, L"Select a current lobby player first.", L"Murder action", MB_OK | MB_ICONINFORMATION);
        return;
    }

    const auto& player = visiblePlayers_[static_cast<std::size_t>(index)];
    std::wstring message = L"Send a murder request for " + player.playerName + L"?\r\n\r\n" +
        L"This action requires confirmation. In public lobbies, only your actual Impostor role can use the game's normal CmdCheckMurder path. "
        L"The game retains its role, range, cooldown, meeting, and server-authority checks.\r\n\r\n" +
        L"Private/local sessions retain the original permission paths.";
    if (MessageBoxW(window, message.c_str(), L"Confirm murder action", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
        return;
    if (!state_->QueueMurderRequest(player.clientId)) {
        MessageBoxW(window, L"A murder request is already queued or the player ID is invalid.",
                    L"Murder action", MB_OK | MB_ICONINFORMATION);
        return;
    }
    Log("User confirmed murder action; the Unity game-thread handler will revalidate the live player and role/server permissions");
}

void NativeMenu::UpdateSelection(HWND window) {
    HWND list = GetDlgItem(window, kList);
    const int index = static_cast<int>(SendMessageW(list, LB_GETCURSEL, 0, 0));
    bool implemented = false;
    std::wstring text;
    if (selectedCategory_ == "Menu" && searchText_.empty()) {
        text = L"Native menu settings are stored in HydraNative.ini. Use Save settings to persist changes.";
    } else if (selectedCategory_ == "Routines") {
        if (index >= 0 && index < static_cast<int>(visibleRoutines_.size())) {
            const auto* r = visibleRoutines_[index];
            implemented = r->implemented;
            text = Widen(r->name); text += L"\r\n"; text += Widen(r->note);
            text += implemented ? L"\r\n\r\nThis routine has a native handler." : L"\r\n\r\nThis routine is intentionally unavailable in this build.";
            text += state_->IsEnabled(r->name) ? L"\r\nStatus: enabled" : L"\r\nStatus: disabled";
        }
    } else if (index >= 0 && index < static_cast<int>(visibleModules_.size())) {
        const auto* m = visibleModules_[index];
        implemented = m->implemented;
        text = Widen(m->name); text += L"\r\n"; text += Widen(m->note);
        text += implemented ? L"\r\n\r\nThis module has a native handler." : L"\r\n\r\nThis item is catalogued but not ported.";
        text += state_->IsEnabled(m->name) ? L"\r\nStatus: enabled" : L"\r\nStatus: disabled";
    }
    SetWindowTextW(GetDlgItem(window, kStatus), text.c_str());
    EnableWindow(GetDlgItem(window, kToggle), implemented && index >= 0);
}

void NativeMenu::ToggleSelection(HWND window) {
    HWND list = GetDlgItem(window, kList);
    const int index = static_cast<int>(SendMessageW(list, LB_GETCURSEL, 0, 0));
    if (index < 0) return;
    const char* name = nullptr;
    bool implemented = false;
    if (selectedCategory_ == "Menu" && searchText_.empty()) return;
    if (selectedCategory_ == "Routines") {
        if (index >= static_cast<int>(visibleRoutines_.size())) return;
        name = visibleRoutines_[index]->name;
        implemented = visibleRoutines_[index]->implemented;
    } else {
        if (index >= static_cast<int>(visibleModules_.size())) return;
        name = visibleModules_[index]->name;
        implemented = visibleModules_[index]->implemented;
    }
    if (!implemented || !name) return;
    state_->SetEnabled(name, !state_->IsEnabled(name));
    Log(std::string("Module ") + name + (state_->IsEnabled(name) ? " enabled" : " disabled"));
    state_->Save(configPath_);
    PopulateModules(window, selectedCategory_.c_str());
    SendMessageW(list, LB_SETCURSEL, index, 0);
    UpdateSelection(window);
}

} // namespace hydra
