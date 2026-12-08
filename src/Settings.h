#pragma once
#include "Common.h"

// %APPDATA%\CameraKeyboard\settings.ini に保存する設定
struct Settings {
    std::wstring cameraId, cameraName;
    std::wstring ocrLang; // 空 = Windows の言語設定に従う
    bool autoPause = true;
    bool autoClose = false;
    bool stayInTray = true;
    bool keystrokeMode = false;
    bool totpMode = false; // 「123 456」形式の認証コードを見つけたら自動で入力する
    bool totpEnter = true; // TOTP 入力後に Enter キーを送る
    bool autoRotate = true; // 横向きにかざした文字を見つけたら、映像を回して正しい向きにする
    bool autoZoom = true; // 止めたとき、読み取った文字の範囲を拡大して表示する
    bool blurVideo = true; // 映像をぼかし、認識した文字のまわりだけ鮮明に見せる（顔や背景を映さない）
    int newlineMode = 0; // 0: Enter, 1: スペース, 2: 連結
    int unit = 0;        // 0: 単語, 1: 行
    UINT hotkeyMods = MOD_CONTROL | MOD_ALT;
    UINT hotkeyVk = 'K';
    int winX = 0, winY = 0, winW = 0, winH = 0;

    void Load();
    void Save() const;

    static bool GetAutoStart();
    static void SetAutoStart(bool on);
};
