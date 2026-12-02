#pragma once

#include <functional>
#include <string>

inline constexpr wchar_t kAppVersion[] = L"0.5.0";

struct UpdateInfo {
    bool available = false;
    std::wstring version;
    std::wstring page_url;
    std::wstring exe_url;
    std::wstring sha_url;
};

UpdateInfo CheckForUpdate(const std::wstring& current_version);
bool IsNewerVersion(const std::wstring& candidate, const std::wstring& current);
bool DownloadUpdate(const UpdateInfo& info, const std::wstring& destination,
                    std::wstring& error);
bool ApplyUpdate(const std::wstring& downloaded, std::wstring& error);
void CleanupOldVersion();
std::wstring CurrentExePath();
