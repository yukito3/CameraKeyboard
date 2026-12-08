#include "Settings.h"

#include <shlobj.h>

namespace {

const wchar_t* const kSection = L"App";
const wchar_t* const kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const wchar_t* const kRunName = L"CameraKeyboard";

std::wstring IniPath() {
    std::wstring dir;
    PWSTR p = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &p))) dir = p;
    CoTaskMemFree(p);
    dir += L"\\CameraKeyboard";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\settings.ini";
}

// 先に UTF-16 の BOM を書いておくと、プロファイル API が Unicode のまま読み書きする
// （カメラ名に日本語が入っても壊れない）。
void EnsureUnicodeFile(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    const WORD bom = 0xFEFF;
    DWORD n = 0;
    WriteFile(h, &bom, sizeof(bom), &n, nullptr);
    CloseHandle(h);
}

std::wstring ReadStr(const std::wstring& ini, const wchar_t* key) {
    wchar_t buf[1024];
    GetPrivateProfileStringW(kSection, key, L"", buf, 1024, ini.c_str());
    return buf;
}
int ReadInt(const std::wstring& ini, const wchar_t* key, int def) {
    return (int)GetPrivateProfileIntW(kSection, key, def, ini.c_str());
}
void WriteStr(const std::wstring& ini, const wchar_t* key, const std::wstring& v) {
    WritePrivateProfileStringW(kSection, key, v.c_str(), ini.c_str());
}
void WriteInt(const std::wstring& ini, const wchar_t* key, int v) {
    WriteStr(ini, key, std::to_wstring(v));
}

} // namespace

void Settings::Load() {
    const std::wstring ini = IniPath();
    cameraId = ReadStr(ini, L"CameraId");
    cameraName = ReadStr(ini, L"CameraName");
    ocrLang = ReadStr(ini, L"OcrLanguage");
    autoPause = ReadInt(ini, L"AutoPause", 1) != 0;
    autoClose = ReadInt(ini, L"AutoClose", 0) != 0;
    stayInTray = ReadInt(ini, L"StayInTray", 1) != 0;
    keystrokeMode = ReadInt(ini, L"KeystrokeMode", 0) != 0;
    totpMode = ReadInt(ini, L"TotpMode", 0) != 0;
    totpEnter = ReadInt(ini, L"TotpEnter", 1) != 0;
    blurVideo = ReadInt(ini, L"BlurVideo", 1) != 0;
    autoRotate = ReadInt(ini, L"AutoRotate", 1) != 0;
    autoZoom = ReadInt(ini, L"AutoZoom", 1) != 0;
    newlineMode = std::clamp(ReadInt(ini, L"NewlineMode", 0), 0, 2);
    unit = std::clamp(ReadInt(ini, L"Unit", 0), 0, 1);
    hotkeyMods = (UINT)ReadInt(ini, L"HotkeyMods", MOD_CONTROL | MOD_ALT) & (MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN);
    hotkeyVk = (UINT)ReadInt(ini, L"HotkeyVk", 'K') & 0xFF;
    if (!hotkeyVk) {
        hotkeyMods = MOD_CONTROL | MOD_ALT;
        hotkeyVk = 'K';
    }
    winX = ReadInt(ini, L"WinX", 0);
    winY = ReadInt(ini, L"WinY", 0);
    winW = ReadInt(ini, L"WinW", 0);
    winH = ReadInt(ini, L"WinH", 0);
}

void Settings::Save() const {
    const std::wstring ini = IniPath();
    EnsureUnicodeFile(ini);
    WriteStr(ini, L"CameraId", cameraId);
    WriteStr(ini, L"CameraName", cameraName);
    WriteStr(ini, L"OcrLanguage", ocrLang);
    WriteInt(ini, L"AutoPause", autoPause);
    WriteInt(ini, L"AutoClose", autoClose);
    WriteInt(ini, L"StayInTray", stayInTray);
    WriteInt(ini, L"KeystrokeMode", keystrokeMode);
    WriteInt(ini, L"TotpMode", totpMode);
    WriteInt(ini, L"TotpEnter", totpEnter);
    WriteInt(ini, L"BlurVideo", blurVideo);
    WriteInt(ini, L"AutoRotate", autoRotate);
    WriteInt(ini, L"AutoZoom", autoZoom);
    WriteInt(ini, L"NewlineMode", newlineMode);
    WriteInt(ini, L"Unit", unit);
    WriteInt(ini, L"HotkeyMods", (int)hotkeyMods);
    WriteInt(ini, L"HotkeyVk", (int)hotkeyVk);
    WriteInt(ini, L"WinX", winX);
    WriteInt(ini, L"WinY", winY);
    WriteInt(ini, L"WinW", winW);
    WriteInt(ini, L"WinH", winH);
}

bool Settings::GetAutoStart() {
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunName, RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}

void Settings::SetAutoStart(bool on) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return;
    if (on) {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --tray";
        RegSetValueExW(key, kRunName, 0, REG_SZ, (const BYTE*)cmd.c_str(), (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(key, kRunName);
    }
    RegCloseKey(key);
}
