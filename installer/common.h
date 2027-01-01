#pragma once

#include <Windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <objbase.h>

#include <string>
#include <vector>

namespace setup {

constexpr wchar_t kAppExeName[] = L"Aswain.exe";
constexpr wchar_t kUninstallerExeName[] = L"Uninstall Aswain.exe";
constexpr wchar_t kUninstallRegPath[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Aswain";

inline std::wstring getEnvVar(const wchar_t* name) {
    const DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
    if (n == 0) return {};
    std::wstring out(n, L'\0');
    const DWORD got = GetEnvironmentVariableW(name, out.data(), n);
    out.resize(got);
    return out;
}

inline std::wstring knownFolder(REFKNOWNFOLDERID id) {
    PWSTR path = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &path)) && path) {
        std::wstring out(path);
        CoTaskMemFree(path);
        return out;
    }
    return {};
}

inline std::wstring defaultInstallDir() {
    std::wstring base = getEnvVar(L"LOCALAPPDATA");
    if (base.empty()) base = knownFolder(FOLDERID_LocalAppData);
    if (base.empty()) base = getEnvVar(L"USERPROFILE") + L"\\AppData\\Local";
    return base + L"\\Programs\\Aswain";
}

inline std::wstring defaultUpdateTempDir() {
    std::wstring base = getEnvVar(L"TEMP");
    if (base.empty()) base = getEnvVar(L"TMP");
    if (base.empty()) base = knownFolder(FOLDERID_LocalAppData) + L"\\Temp";
    return base + L"\\aswain-update";
}

inline bool fileExists(const std::wstring& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

inline bool dirExists(const std::wstring& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

inline bool writeAllBytes(const std::wstring& path, const void* data, size_t size) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const BYTE* p = static_cast<const BYTE*>(data);
    size_t remaining = size;
    bool ok = true;
    while (remaining > 0) {
        const DWORD chunk = remaining > 0x10000000u ? 0x10000000u : static_cast<DWORD>(remaining);
        DWORD written = 0;
        if (!WriteFile(h, p, chunk, &written, nullptr) || written == 0) {
            ok = false;
            break;
        }
        p += written;
        remaining -= written;
    }
    CloseHandle(h);
    if (!ok) DeleteFileW(path.c_str());
    return ok;
}

inline bool extractResourceToFile(HMODULE mod, int resId, const std::wstring& path) {
    HRSRC res = FindResourceW(mod, MAKEINTRESOURCEW(resId), RT_RCDATA);
    if (!res) return false;
    const DWORD size = SizeofResource(mod, res);
    HGLOBAL global = LoadResource(mod, res);
    if (!global || size == 0) return false;
    const void* data = LockResource(global);
    if (!data) return false;
    const std::wstring tmp = path + L".new";
    if (!writeAllBytes(tmp, data, size)) return false;
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

inline bool createShortcut(
    const std::wstring& lnkPath,
    const std::wstring& target,
    const std::wstring& workDir,
    const std::wstring& description,
    const std::wstring& iconPath) {
    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, reinterpret_cast<void**>(&link))) || !link) {
        return false;
    }
    link->SetPath(target.c_str());
    link->SetWorkingDirectory(workDir.c_str());
    if (!description.empty()) link->SetDescription(description.c_str());
    if (!iconPath.empty()) link->SetIconLocation(iconPath.c_str(), 0);
    IPersistFile* file = nullptr;
    bool ok = false;
    if (SUCCEEDED(link->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&file))) && file) {
        ok = SUCCEEDED(file->Save(lnkPath.c_str(), TRUE));
        file->Release();
    }
    link->Release();
    return ok;
}

inline std::wstring startMenuShortcutPath() {
    std::wstring dir = knownFolder(FOLDERID_Programs);
    if (dir.empty()) dir = getEnvVar(L"APPDATA") + L"\\Microsoft\\Windows\\Start Menu\\Programs";
    return dir + L"\\Aswain.lnk";
}

inline std::wstring desktopShortcutPath() {
    std::wstring dir = knownFolder(FOLDERID_Desktop);
    if (dir.empty()) dir = getEnvVar(L"USERPROFILE") + L"\\Desktop";
    return dir + L"\\Aswain.lnk";
}

inline void deleteAppShortcuts() {
    DeleteFileW(startMenuShortcutPath().c_str());
    DeleteFileW(desktopShortcutPath().c_str());
}

inline bool writeUninstallRegistry(const std::wstring& installDir, const std::wstring& version) {
    HKEY h = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kUninstallRegPath, 0, nullptr, 0, KEY_WRITE, nullptr, &h, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    auto setSz = [&](const wchar_t* name, const std::wstring& val) {
        RegSetValueExW(
            h,
            name,
            0,
            REG_SZ,
            reinterpret_cast<const BYTE*>(val.c_str()),
            static_cast<DWORD>((val.size() + 1) * sizeof(wchar_t)));
    };
    setSz(L"DisplayName", L"aswain");
    setSz(L"DisplayVersion", version);
    setSz(L"Publisher", L"aswain");
    setSz(L"InstallLocation", installDir);
    setSz(L"DisplayIcon", installDir + L"\\" + kAppExeName + L",0");
    setSz(L"UninstallString", L"\"" + installDir + L"\\" + kUninstallerExeName + L"\"");
    setSz(L"QuietUninstallString", L"\"" + installDir + L"\\" + kUninstallerExeName + L"\" /S");
    const DWORD one = 1;
    RegSetValueExW(h, L"NoModify", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&one), sizeof(one));
    RegSetValueExW(h, L"NoRepair", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&one), sizeof(one));
    const DWORD estimatedKb = 4096;
    RegSetValueExW(h, L"EstimatedSize", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&estimatedKb), sizeof(estimatedKb));
    RegCloseKey(h);
    return true;
}

inline std::wstring readInstallDirFromRegistry() {
    HKEY h = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kUninstallRegPath, 0, KEY_READ, &h) != ERROR_SUCCESS) {
        return {};
    }
    wchar_t buf[1024]{};
    DWORD size = sizeof(buf);
    DWORD type = 0;
    std::wstring out;
    if (RegQueryValueExW(h, L"InstallLocation", nullptr, &type, reinterpret_cast<BYTE*>(buf), &size) == ERROR_SUCCESS && type == REG_SZ) {
        out = buf;
    }
    RegCloseKey(h);
    return out;
}

inline void removeUninstallRegistry() {
    RegDeleteTreeW(HKEY_CURRENT_USER, kUninstallRegPath);
}

inline std::wstring toLowerCopy(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(s.data(), static_cast<DWORD>(s.size()));
    return s;
}

inline int terminateProcessesByImagePath(const std::wstring& exePath) {
    const std::wstring target = toLowerCopy(exePath);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    int killed = 0;
    const DWORD self = GetCurrentProcessId();
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == 0 || pe.th32ProcessID == self) continue;
            if (_wcsicmp(pe.szExeFile, kAppExeName) != 0) continue;
            HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID);
            if (!h) continue;
            wchar_t buf[1024]{};
            DWORD sz = 1024;
            if (QueryFullProcessImageNameW(h, 0, buf, &sz)) {
                if (toLowerCopy(std::wstring(buf, sz)) == target) {
                    if (TerminateProcess(h, 0)) {
                        WaitForSingleObject(h, 3000);
                        ++killed;
                    }
                }
            }
            CloseHandle(h);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return killed;
}

inline bool waitForProcessExit(DWORD pid, DWORD timeoutMs) {
    if (pid == 0) return true;
    HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return true;
    if (WaitForSingleObject(h, timeoutMs) == WAIT_TIMEOUT) {
        TerminateProcess(h, 0);
        WaitForSingleObject(h, 3000);
    }
    CloseHandle(h);
    return true;
}

inline bool launchProcess(const std::wstring& exe, const std::wstring& args, const std::wstring& workDir) {
    std::wstring cmd = L"\"" + exe + L"\"";
    if (!args.empty()) cmd += L" " + args;
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(
            exe.c_str(),
            buf.data(),
            nullptr,
            nullptr,
            FALSE,
            0,
            nullptr,
            workDir.empty() ? nullptr : workDir.c_str(),
            &si,
            &pi)) {
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

inline void scheduledRemoveDirectory(const std::wstring& dir) {
    if (dir.empty()) return;
    const std::wstring tempWork = getEnvVar(L"TEMP");
    std::wstring cmd = L"cmd.exe /d /s /c \"ping -n 3 127.0.0.1 >nul & rmdir /s /q \"" + dir + L"\"\"";
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(
            nullptr,
            buf.data(),
            nullptr,
            nullptr,
            FALSE,
            CREATE_NO_WINDOW,
            nullptr,
            tempWork.empty() ? nullptr : tempWork.c_str(),
            &si,
            &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

inline std::wstring trimTrailingSlashes(std::wstring dir) {
    while (dir.size() > 3 && (dir.back() == L'\\' || dir.back() == L'/')) {
        dir.pop_back();
    }
    return dir;
}

inline std::wstring parentDir(const std::wstring& path) {
    const size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return {};
    return path.substr(0, pos);
}

}  // namespace setup
