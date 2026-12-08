#include "HydraRuntime.hpp"
#include <iterator>
#include <string>
#include <unordered_set>

namespace hydra {
namespace { SRWLOCK g_logLock = SRWLOCK_INIT; }
std::wstring GamePath(const wchar_t* fileName) {
    wchar_t path[32768]{};
    const DWORD n = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    if (!n || n >= std::size(path)) return {};
    std::wstring result(path, n);
    const auto slash = result.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return fileName ? fileName : L"";
    result.resize(slash + 1);
    if (fileName) result += fileName;
    return result;
}
// Every launch starts a fresh hydranative_log.txt; the previous launch is kept once as hydranative_log.txt.old.
void RotateLogIfLarge() {
    const std::wstring path = GamePath(L"hydranative_log.txt");
    if (path.empty()) return;
    const std::wstring old = path + L".old";
    MoveFileExW(path.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING);
}

namespace {
std::string g_lastLine;
unsigned g_repeats = 0;
std::size_t g_written = 0;
constexpr std::size_t kMaxSessionBytes = 512 * 1024;   // hard cap per launch
void AppendRaw(const std::string& text) {
    const std::wstring path = GamePath(L"hydranative_log.txt");
    if (path.empty()) return;
    HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                              OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    CloseHandle(file);
    g_written += text.size();
}
}

void Log(const std::string& message) {
    AcquireSRWLockExclusive(&g_logLock);
    if (message == g_lastLine) {
        ++g_repeats;                       // collapse identical consecutive lines
    } else if (g_written < kMaxSessionBytes) {
        if (g_repeats) { AppendRaw("  (previous line repeated " + std::to_string(g_repeats) + " more times)\r\n"); g_repeats = 0; }
        g_lastLine = message;
        AppendRaw(message + "\r\n");
        if (g_written >= kMaxSessionBytes) AppendRaw("-- log size limit reached for this launch; further lines dropped --\r\n");
    }
    ReleaseSRWLockExclusive(&g_logLock);
}

void LogOnce(const std::string& message) {
    static std::unordered_set<std::string> seen;
    static SRWLOCK lock = SRWLOCK_INIT;
    AcquireSRWLockExclusive(&lock);
    const bool first = seen.insert(message).second;
    ReleaseSRWLockExclusive(&lock);
    if (first) Log(message);
}
}
