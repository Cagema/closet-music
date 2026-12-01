#include "updater.h"

#include <windows.h>
#include <shobjidl.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <wrl/client.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <string>
#include <vector>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")

namespace {

constexpr wchar_t kRepo[] = L"Cagema/closet-music";

struct HttpResponse {
    DWORD status = 0;
    std::wstring location;
    std::string body;
};

std::wstring LastErrorText(const wchar_t* what) {
    wchar_t buffer[256];
    swprintf_s(buffer, L"%s: 0x%08X", what, GetLastError());
    return buffer;
}

std::wstring Trim(std::wstring value) {
    while (!value.empty() && iswspace(value.front())) value.erase(value.begin());
    while (!value.empty() && iswspace(value.back())) value.pop_back();
    return value;
}

bool HttpRequest(const std::wstring& url, bool no_redirect, bool read_body,
                 HttpResponse& response, std::wstring& error) {
    URL_COMPONENTS components{};
    components.dwStructSize = sizeof(components);
    components.dwHostNameLength = static_cast<DWORD>(-1);
    components.dwUrlPathLength = static_cast<DWORD>(-1);
    components.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &components) ||
        !components.lpszHostName || !components.lpszUrlPath ||
        components.dwHostNameLength == 0) {
        error = LastErrorText(L"WinHttpCrackUrl");
        return false;
    }

    const std::wstring host(components.lpszHostName, components.dwHostNameLength);
    std::wstring path(components.lpszUrlPath, components.dwUrlPathLength);
    if (components.dwExtraInfoLength > 0 && components.lpszExtraInfo) {
        path.append(components.lpszExtraInfo, components.dwExtraInfoLength);
    }

    HINTERNET session = WinHttpOpen(
        (std::wstring(L"ClosetMusic/") + kAppVersion).c_str(),
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        error = LastErrorText(L"WinHttpOpen");
        return false;
    }
    WinHttpSetTimeouts(session, 4000, 4000, 4000, 8000);

    HINTERNET connection =
        WinHttpConnect(session, host.c_str(), components.nPort, 0);
    if (!connection) {
        error = LastErrorText(L"WinHttpConnect");
        WinHttpCloseHandle(session);
        return false;
    }

    HINTERNET request = WinHttpOpenRequest(
        connection, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        components.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (!request) {
        error = LastErrorText(L"WinHttpOpenRequest");
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return false;
    }

    if (no_redirect) {
        DWORD feature = WINHTTP_DISABLE_REDIRECTS;
        WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &feature, sizeof(feature));
    }
    WinHttpAddRequestHeaders(request, L"User-Agent: ClosetMusic\r\n", static_cast<DWORD>(-1),
                             WINHTTP_ADDREQ_FLAG_ADD);

    bool ok = WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                 WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
              WinHttpReceiveResponse(request, nullptr);
    if (!ok) {
        error = LastErrorText(L"WinHTTP запрос");
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        return false;
    }

    DWORD status = 0;
    DWORD size = sizeof(status);
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
                        WINHTTP_NO_HEADER_INDEX);
    response.status = status;

    wchar_t location[2048] = {};
    size = sizeof(location);
    if (WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX,
                            location, &size, WINHTTP_NO_HEADER_INDEX)) {
        response.location.assign(location, size / sizeof(wchar_t));
        while (!response.location.empty() && response.location.back() == L'\0') {
            response.location.pop_back();
        }
    }

    if (read_body) {
        constexpr size_t kMaxBody = 64u * 1024u * 1024u;
        DWORD available = 0;
        for (;;) {
            if (!WinHttpQueryDataAvailable(request, &available)) {
                error = LastErrorText(L"WinHttpQueryDataAvailable");
                WinHttpCloseHandle(request);
                WinHttpCloseHandle(connection);
                WinHttpCloseHandle(session);
                return false;
            }
            if (available == 0) break;
            if (response.body.size() + available > kMaxBody) {
                error = L"Слишком большой ответ сервера";
                WinHttpCloseHandle(request);
                WinHttpCloseHandle(connection);
                WinHttpCloseHandle(session);
                return false;
            }
            std::vector<char> chunk(available);
            DWORD read = 0;
            if (!WinHttpReadData(request, chunk.data(), available, &read)) {
                error = LastErrorText(L"WinHttpReadData");
                WinHttpCloseHandle(request);
                WinHttpCloseHandle(connection);
                WinHttpCloseHandle(session);
                return false;
            }
            response.body.append(chunk.data(), read);
        }
    }

    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return true;
}

std::vector<int> ParseVersion(const std::wstring& value) {
    std::vector<int> parts;
    int current = 0;
    bool has_digit = false;
    for (wchar_t ch : value) {
        if (iswdigit(ch)) {
            current = current * 10 + (ch - L'0');
            has_digit = true;
        } else if (ch == L'.') {
            parts.push_back(has_digit ? current : 0);
            current = 0;
            has_digit = false;
        }
    }
    parts.push_back(has_digit ? current : 0);
    return parts;
}

bool IsNewer(const std::wstring& candidate, const std::wstring& current) {
    const auto a = ParseVersion(candidate);
    const auto b = ParseVersion(current);
    const size_t count = std::max(a.size(), b.size());
    for (size_t i = 0; i < count; ++i) {
        const int av = i < a.size() ? a[i] : 0;
        const int bv = i < b.size() ? b[i] : 0;
        if (av != bv) return av > bv;
    }
    return false;
}

std::wstring Sha256(const std::vector<unsigned char>& data) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    unsigned char digest[32] = {};
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM,
                                                    nullptr, 0))) {
        return L"";
    }
    ULONG object_size = 0;
    ULONG result = 0;
    if (!BCRYPT_SUCCESS(BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH,
                                          reinterpret_cast<PUCHAR>(&object_size),
                                          sizeof(object_size), &result, 0))) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        return L"";
    }
    std::vector<unsigned char> object(object_size);
    if (!BCRYPT_SUCCESS(BCryptCreateHash(algorithm, &hash, object.data(), object_size,
                                         nullptr, 0, 0))) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        return L"";
    }
    if (!BCRYPT_SUCCESS(BCryptHashData(hash, const_cast<PUCHAR>(data.data()),
                                       static_cast<ULONG>(data.size()), 0)) ||
        !BCRYPT_SUCCESS(BCryptFinishHash(hash, digest, sizeof(digest), 0))) {
        BCryptDestroyHash(hash);
        BCryptCloseAlgorithmProvider(algorithm, 0);
        return L"";
    }
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);

    wchar_t text[65] = {};
    for (int i = 0; i < 32; ++i) {
        swprintf_s(text + i * 2, 3, L"%02x", digest[i]);
    }
    return text;
}

bool ReadFileBytes(const std::wstring& path, std::vector<unsigned char>& data,
                   std::wstring& error) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = LastErrorText(L"CreateFile (update)");
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 ||
        size.QuadPart > 128LL * 1024 * 1024) {
        CloseHandle(file);
        error = L"Некорректный размер обновления";
        return false;
    }
    data.resize(static_cast<size_t>(size.QuadPart));
    DWORD total = 0;
    while (total < data.size()) {
        DWORD read = 0;
        if (!ReadFile(file, data.data() + total, static_cast<DWORD>(data.size() - total),
                      &read, nullptr) ||
            read == 0) {
            CloseHandle(file);
            error = LastErrorText(L"ReadFile (update)");
            return false;
        }
        total += read;
    }
    CloseHandle(file);
    return true;
}

std::wstring EnvPath(const wchar_t* name) {
    const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
    if (size == 0) return L"";
    std::wstring value(size, L'\0');
    const DWORD written = GetEnvironmentVariableW(name, value.data(), size);
    if (written == 0 || written >= size) return L"";
    value.resize(written);
    return value;
}

bool UpdateShortcut(const std::wstring& path, const std::wstring& target) {
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    Microsoft::WRL::ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(link.GetAddressOf())))) {
        return false;
    }
    Microsoft::WRL::ComPtr<IPersistFile> file;
    if (FAILED(link.As(&file))) return false;
    if (FAILED(file->Load(path.c_str(), STGM_READWRITE))) return false;
    link->SetPath(target.c_str());
    link->SetWorkingDirectory(
        std::filesystem::path(target).parent_path().wstring().c_str());
    link->SetIconLocation(target.c_str(), 0);
    return SUCCEEDED(file->Save(path.c_str(), TRUE));
}

bool CreateShortcut(const std::wstring& path, const std::wstring& target) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    Microsoft::WRL::ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(link.GetAddressOf())))) {
        return false;
    }
    Microsoft::WRL::ComPtr<IPersistFile> file;
    if (FAILED(link.As(&file))) return false;
    link->SetPath(target.c_str());
    link->SetWorkingDirectory(
        std::filesystem::path(target).parent_path().wstring().c_str());
    link->SetIconLocation(target.c_str(), 0);
    link->SetDescription(L"Closet Music — музыка из соседней комнаты");
    return SUCCEEDED(file->Save(path.c_str(), TRUE));
}

void UpdateShortcuts(const std::wstring& target) {
    const std::wstring appdata = EnvPath(L"APPDATA");
    const std::wstring profile = EnvPath(L"USERPROFILE");
    if (appdata.empty() || profile.empty()) return;

    const std::wstring start_dir =
        appdata + L"\\Microsoft\\Windows\\Start Menu\\Programs\\Closet Music";
    const std::wstring start_nested = start_dir + L"\\Closet Music.lnk";
    const std::wstring start_flat =
        appdata + L"\\Microsoft\\Windows\\Start Menu\\Programs\\Closet Music.lnk";
    const std::wstring desktop = profile + L"\\Desktop\\Closet Music.lnk";
    const std::wstring pinned =
        appdata + L"\\Microsoft\\Internet Explorer\\Quick Launch\\User Pinned\\TaskBar\\Closet Music.lnk";

    bool start_updated = UpdateShortcut(start_nested, target);
    start_updated = UpdateShortcut(start_flat, target) || start_updated;
    UpdateShortcut(desktop, target);
    UpdateShortcut(pinned, target);
    if (!start_updated) CreateShortcut(start_nested, target);
}

bool ApplyUpdatePerUser(const std::wstring& downloaded, std::wstring& error) {
    const std::wstring local = EnvPath(L"LOCALAPPDATA");
    if (local.empty()) {
        error = L"Не удалось определить LOCALAPPDATA";
        return false;
    }

    const std::filesystem::path dir =
        std::filesystem::path(local) / L"Programs" / L"Closet Music";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        error = L"Не удалось создать пользовательскую папку приложения";
        return false;
    }

    const std::wstring unique =
        std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    const std::wstring staging = (dir / (L"ClosetMusic.new-" + unique + L".exe")).wstring();
    if (!CopyFileW(downloaded.c_str(), staging.c_str(), FALSE)) {
        error = LastErrorText(L"Не удалось скопировать обновление");
        return false;
    }
    DeleteFileW(downloaded.c_str());

    std::wstring target = (dir / L"ClosetMusic.exe").wstring();
    if (!MoveFileExW(staging.c_str(), target.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
        target = (dir / (L"ClosetMusic-" + unique + L".exe")).wstring();
        if (!MoveFileExW(staging.c_str(), target.c_str(), MOVEFILE_COPY_ALLOWED)) {
            DeleteFileW(staging.c_str());
            error = LastErrorText(L"Не удалось установить обновление в пользовательскую папку");
            return false;
        }
    }

    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    UpdateShortcuts(target);
    if (SUCCEEDED(com)) CoUninitialize();

    std::wstring command = L"\"" + target + L"\" --updated";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const std::wstring directory = dir.wstring();
    if (!CreateProcessW(target.c_str(), command.data(), nullptr, nullptr, FALSE,
                        DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP, nullptr,
                        directory.c_str(), &startup, &process)) {
        error = LastErrorText(L"Обновление установлено, но не удалось перезапустить");
        return false;
    }
    if (process.hProcess) CloseHandle(process.hProcess);
    if (process.hThread) CloseHandle(process.hThread);
    return true;
}

}  // namespace

std::wstring CurrentExePath() {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, path.data(),
                                                static_cast<DWORD>(path.size()));
        if (length == 0) return L"";
        if (length < path.size()) {
            path.resize(length);
            return path;
        }
        path.resize(path.size() * 2);
    }
}

UpdateInfo CheckForUpdate(const std::wstring& current_version) {
    UpdateInfo info;

    auto accept_tag = [&](std::wstring tag) -> bool {
        if (!tag.empty() && (tag.front() == L'v' || tag.front() == L'V')) tag.erase(tag.begin());
        tag = Trim(tag);
        if (tag.empty() || tag.size() > 32 ||
            !std::all_of(tag.begin(), tag.end(), [](wchar_t c) {
                return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') ||
                       (c >= L'A' && c <= L'Z') || c == L'.' || c == L'-' || c == L'_';
            }) ||
            !IsNewer(tag, current_version)) {
            return false;
        }
        const std::wstring base = L"https://github.com/" + std::wstring(kRepo) +
                                  L"/releases/download/v" + tag + L"/";
        info.available = true;
        info.version = tag;
        info.page_url = L"https://github.com/" + std::wstring(kRepo) +
                        L"/releases/tag/v" + tag;
        info.exe_url = base + L"ClosetMusic.exe";
        info.sha_url = base + L"ClosetMusic.exe.sha256";
        return true;
    };

    // GitHub API is authoritative and not affected by the CDN cache of the
    // releases/latest redirect. If it is rate-limited or blocked, fall back.
    HttpResponse api;
    std::wstring api_error;
    if (HttpRequest(L"https://api.github.com/repos/" + std::wstring(kRepo) +
                        L"/releases/latest",
                    false, true, api, api_error) &&
        api.status == 200) {
        bool got_tag = false;
        const std::string key = "\"tag_name\"";
        const size_t key_pos = api.body.find(key);
        if (key_pos != std::string::npos) {
            const size_t colon = api.body.find(':', key_pos + key.size());
            const size_t begin = colon == std::string::npos
                                     ? std::string::npos
                                     : api.body.find('"', colon + 1);
            const size_t end = begin == std::string::npos
                                   ? std::string::npos
                                   : api.body.find('"', begin + 1);
            if (begin != std::string::npos && end != std::string::npos) {
                const std::string tag_utf8 = api.body.substr(begin + 1, end - begin - 1);
                accept_tag(std::wstring(tag_utf8.begin(), tag_utf8.end()));
                got_tag = true;
            }
        }
        if (got_tag) return info;
    }

    // Fallback: redirect + cache-buster. The query keeps a stale CDN entry
    // for releases/latest from hiding a newly published release.
    HttpResponse response;
    std::wstring error;
    const std::wstring latest_url =
        L"https://github.com/" + std::wstring(kRepo) + L"/releases/latest?cb=" +
        std::to_wstring(GetTickCount64());
    if (!HttpRequest(latest_url, true, false, response, error)) return info;
    if (response.status < 300 || response.status >= 400 || response.location.empty()) {
        return info;
    }

    const std::wstring marker = L"/releases/tag/";
    const size_t start = response.location.find(marker);
    if (start == std::wstring::npos) return info;
    size_t end = response.location.find_first_of(L"/?#", start + marker.size());
    if (end == std::wstring::npos) end = response.location.size();
    accept_tag(response.location.substr(start + marker.size(),
                                        end - start - marker.size()));
    return info;
}

bool IsNewerVersion(const std::wstring& candidate, const std::wstring& current) {
    return IsNewer(candidate, current);
}

bool DownloadUpdate(const UpdateInfo& info, const std::wstring& destination,
                    std::wstring& error) {
    HttpResponse exe;
    if (!HttpRequest(info.exe_url, false, true, exe, error) || exe.status != 200 ||
        exe.body.empty()) {
        if (error.empty()) error = L"Не удалось скачать обновление";
        return false;
    }

    HANDLE file = CreateFileW(destination.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = LastErrorText(L"CreateFile (download)");
        return false;
    }
    DWORD written = 0;
    const bool ok = WriteFile(file, exe.body.data(),
                              static_cast<DWORD>(exe.body.size()), &written, nullptr) &&
                    written == exe.body.size();
    CloseHandle(file);
    if (!ok) {
        DeleteFileW(destination.c_str());
        error = LastErrorText(L"WriteFile (download)");
        return false;
    }

    if (info.sha_url.empty()) {
        DeleteFileW(destination.c_str());
        error = L"В релизе отсутствует SHA-256 — обновление отклонено";
        return false;
    }

    HttpResponse sha;
    if (!HttpRequest(info.sha_url, false, true, sha, error) || sha.status != 200) {
        DeleteFileW(destination.c_str());
        if (error.empty()) error = L"Не удалось скачать SHA-256";
        return false;
    }

    std::string expected = sha.body;
    const size_t space = expected.find_first_of(" \t\r\n");
    if (space != std::string::npos) expected.resize(space);
    if (expected.size() != 64 ||
        !std::all_of(expected.begin(), expected.end(), [](char c) {
            return std::isxdigit(static_cast<unsigned char>(c)) != 0;
        })) {
        DeleteFileW(destination.c_str());
        error = L"Некорректный SHA-256 в релизе";
        return false;
    }
    std::wstring wide(expected.begin(), expected.end());
    std::transform(wide.begin(), wide.end(), wide.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });

    std::vector<unsigned char> bytes;
    if (!ReadFileBytes(destination, bytes, error)) {
        DeleteFileW(destination.c_str());
        return false;
    }
    const std::wstring actual = Sha256(bytes);
    if (actual.empty() || actual != wide) {
        DeleteFileW(destination.c_str());
        error = L"Контрольная сумма не совпала";
        return false;
    }
    return true;
}

bool ApplyUpdate(const std::wstring& downloaded, std::wstring& error) {
    const std::wstring exe = CurrentExePath();
    if (exe.empty()) {
        error = L"Не удалось определить путь к приложению";
        return false;
    }
    const std::wstring old = exe + L".old-" +
                             std::to_wstring(GetCurrentProcessId()) + L"-" +
                             std::to_wstring(GetTickCount64());

    bool renamed = false;
    DWORD last_error = 0;
    for (int attempt = 0; attempt < 20; ++attempt) {
        if (MoveFileExW(exe.c_str(), old.c_str(), 0)) {
            renamed = true;
            break;
        }
        last_error = GetLastError();
        if (last_error != ERROR_ACCESS_DENIED && last_error != ERROR_SHARING_VIOLATION) {
            break;
        }
        Sleep(100);
    }
    if (!renamed) {
        if (last_error == ERROR_ACCESS_DENIED || last_error == ERROR_SHARING_VIOLATION) {
            if (ApplyUpdatePerUser(downloaded, error)) return true;
        }
        wchar_t text[160];
        swprintf_s(text, L"Не удалось переименовать текущий exe: 0x%08X", last_error);
        error = text;
        error += L"\n\nЗакрой все копии Closet Music. Если приложение установлено "
                 L"в Program Files, запусти его от администратора или скачай новую "
                 L"версию вручную.";
        return false;
    }
    if (!MoveFileExW(downloaded.c_str(), exe.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
        const DWORD replace_error = GetLastError();
        MoveFileExW(old.c_str(), exe.c_str(), MOVEFILE_REPLACE_EXISTING);
        if (replace_error == ERROR_ACCESS_DENIED || replace_error == ERROR_SHARING_VIOLATION) {
            if (ApplyUpdatePerUser(downloaded, error)) return true;
        }
        error = LastErrorText(L"Не удалось заменить exe");
        return false;
    }

    std::wstring command = L"\"" + exe + L"\" --updated";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const std::wstring directory = std::filesystem::path(exe).parent_path().wstring();
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE,
                        DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP, nullptr,
                        directory.c_str(), &startup, &process)) {
        error = LastErrorText(L"Обновление установлено, но не удалось перезапустить");
        return false;
    }
    if (process.hProcess) CloseHandle(process.hProcess);
    if (process.hThread) CloseHandle(process.hThread);
    return true;
}

void CleanupOldVersion() {
    const std::wstring exe = CurrentExePath();
    if (exe.empty()) return;

    const std::filesystem::path path(exe);
    const std::wstring pattern = (path.parent_path() / (path.filename().wstring() + L".old*")).wstring();
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW(pattern.c_str(), &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring candidate =
                (path.parent_path() / data.cFileName).wstring();
            DeleteFileW(candidate.c_str());
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
    // Python 0.3.x updater used ClosetMusic.old.exe.
    if (exe.size() > 4) {
        DeleteFileW((exe.substr(0, exe.size() - 4) + L".old.exe").c_str());
    }
}
