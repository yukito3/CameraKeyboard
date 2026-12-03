#pragma once
#include "Common.h"

// フォーカスのあるウィンドウへ SendInput でキーボード入力を送る。
// 送信は専用スレッドで行い、終わったら WM_APP_TYPED を通知する。
class Typer {
public:
    ~Typer();
    // keystroke = false: Unicode 文字として送る（IME の状態に左右されない）
    // keystroke = true : 実キーと同じ仮想キー / スキャンコードで送る（RDP・仮想マシン向け）
    bool Start(std::wstring text, bool keystroke, HWND notify);
    bool Busy() const { return busy_; }

private:
    std::thread thread_;
    std::atomic<bool> busy_{false};
    std::atomic<bool> cancel_{false};
};
