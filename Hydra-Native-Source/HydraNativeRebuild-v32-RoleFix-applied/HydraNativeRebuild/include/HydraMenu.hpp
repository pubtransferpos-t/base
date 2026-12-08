#pragma once
#include "HydraFeatures.hpp"

namespace hydra {
constexpr int kSectionCount = 7;
class NativeMenu {
public:
    bool Start(HWND gameWindow, FeatureState& state, const std::wstring& configPath, std::string& error);
    void Stop();
private:
    static DWORD WINAPI ThreadProc(void* context);
    static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK OverlayWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK EspOverlayWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    void Run();
    void CreateOverlay();
    void UpdateOverlay();
    void PaintOverlay(HWND window);
    void CreateEspOverlay();
    void UpdateEspOverlay();
    void PaintEspOverlay(HWND window);
    void BuildControls(HWND window);
    void Layout(HWND window);
    HWND AddControl(HWND parent, int section, const wchar_t* cls, const wchar_t* text, DWORD style,
                    DWORD exStyle, int x, int y, int w, int h, int id = 0);
    void PopulateCategories(HWND window);
    void PopulateModules(HWND window, const char* category);
    void PopulatePlayers(HWND window);
    void UpdateBotWatchlistStatus(HWND window);
    void UseSelectedPlayerForBotInfo(HWND window);
    void AddBotInfoFromMenu(HWND window);
    void ModerateSelectedWatchlistedPlayer(HWND window);
    void MurderSelectedPlayer(HWND window);
    void TriggerSabotage(HWND window);
    void UpdateSelection(HWND window);
    void ToggleSelection(HWND window);
    HWND gameWindow_{};
    HWND menuWindow_{};
    HWND overlayWindow_{};
    HWND espOverlayWindow_{};
    FeatureState* state_{};
    std::wstring configPath_;
    HANDLE thread_{};
    DWORD threadId_{};
    HFONT font_{};
    int dpi_{96};
    std::string selectedCategory_;
    std::string searchText_;   // lower-case module filter; non-empty = search across all categories
    std::vector<const ModuleInfo*> visibleModules_;
    std::vector<const RoutineInfo*> visibleRoutines_;
    std::vector<PlayerChoice> visiblePlayers_;
    struct SectionControl { HWND hwnd; int section; int x, y, w, h; };
    std::vector<SectionControl> controls_;
    HWND headers_[kSectionCount]{};
    int openSection_{0};
    bool showing_{};
};
}
