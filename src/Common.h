#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// カメラから取り込んだ 1 フレーム。BGRX・トップダウン・stride = w * 4。
// 一度公開したフレームは書き換えない（UI / OCR スレッドと共有するため）。
struct Frame {
    int w = 0, h = 0;
    std::vector<uint8_t> px;
    uint64_t seq = 0;
    uint32_t session = 0;
    int rotation = 0; // 取り込んだあと時計回りに回した角度
};
using FramePtr = std::shared_ptr<Frame>;

// ワーカースレッド → メインウィンドウへの通知
enum : UINT {
    WM_APP_FRAME = WM_APP + 1, // wParam = session
    WM_APP_CAMERA,             // wParam = session, lParam = CameraEvent*（受信側が delete）
    WM_APP_OCR,                // lParam = OcrDone*（受信側が delete）
    WM_APP_TYPED,              // wParam = 入力した文字数
    WM_APP_HOTKEYREC,          // wParam = MOD_*, lParam = 仮想キー
    WM_APP_HOTKEY,             // 低レベルキーボードフックからホットキー発火
    WM_APP_TRAY,
    WM_APP_SHOW,               // 2 つ目のインスタンスから。wParam: bit0 = --once, bit1 = --totp
};

extern const wchar_t* const kTrayClass;

// BGRX 画像を時計回りに rot 度（0 / 90 / 180 / 270）回して dst へ書く。
// dst の大きさは、90 / 270 のとき縦横が入れ替わる（h × w）。
void RotateBgrx(const uint8_t* src, int w, int h, int rot, uint8_t* dst);
FramePtr RotatedCopy(const Frame& f, int rot);

void LogInit(const std::wstring& path);
void Log(const wchar_t* fmt, ...);
bool LogEnabled();
