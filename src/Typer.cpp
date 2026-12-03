#include "Typer.h"

#include <mmsystem.h>

namespace {

INPUT KeyInput(WORD vk, WORD scan, DWORD flags) {
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.wScan = scan;
    in.ki.dwFlags = flags;
    return in;
}

void Send(std::vector<INPUT>& v) {
    if (!v.empty()) SendInput((UINT)v.size(), v.data(), sizeof(INPUT));
    v.clear();
}

void PushVk(std::vector<INPUT>& v, WORD vk) {
    WORD sc = (WORD)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    v.push_back(KeyInput(vk, sc, 0));
    v.push_back(KeyInput(vk, sc, KEYEVENTF_KEYUP));
}

void PushUnicode(std::vector<INPUT>& v, wchar_t c) {
    v.push_back(KeyInput(0, c, KEYEVENTF_UNICODE));
    v.push_back(KeyInput(0, c, KEYEVENTF_UNICODE | KEYEVENTF_KEYUP));
}

bool ModifierDown() {
    for (int vk : {VK_CONTROL, VK_MENU, VK_SHIFT, VK_LWIN, VK_RWIN}) {
        if (GetAsyncKeyState(vk) & 0x8000) return true;
    }
    return false;
}

// 入力先が最初のキーを処理し終えるのを待つ。
//
// Unicode 入力（VK_PACKET）は、受け手が WM_KEYDOWN を文字に変換する時点で「最後に読んだパケット」の
// 文字が使われる。フォーカスを得たばかりのウィンドウは最初のキーで IME などの初期化が走り、その間に
// 後続のパケットまで読まれてしまうと 1 文字目が後ろの文字に化ける（実測で確認した）。
// そこで 1 文字目だけ単独で送り、受け手が落ち着いてから残りを送る。
void WaitForTarget() {
    Sleep(45);
    HWND target = GetForegroundWindow();
    GUITHREADINFO gti{sizeof(gti)};
    if (target && GetGUIThreadInfo(GetWindowThreadProcessId(target, nullptr), &gti) && gti.hwndFocus) target = gti.hwndFocus;
    if (target) {
        // 受け手のスレッドがメッセージを汲み上げるまで戻らない（固まっていても 250ms で諦める）
        DWORD_PTR result = 0;
        SendMessageTimeoutW(target, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 250, &result);
    }
    Sleep(15);
}

} // namespace

Typer::~Typer() {
    cancel_ = true;
    if (thread_.joinable()) thread_.join();
}

bool Typer::Start(std::wstring text, bool keystroke, HWND notify) {
    if (busy_.exchange(true)) return false;
    if (thread_.joinable()) thread_.join();
    cancel_ = false;
    thread_ = std::thread([this, text = std::move(text), keystroke, notify] {
        // Ctrl や Alt が押されたままだとショートカットとして解釈されてしまうので、離されるのを待つ
        for (int i = 0; i < 150 && ModifierDown() && !cancel_; ++i) Sleep(10);

        timeBeginPeriod(1); // Sleep(1) を本当に 1ms 程度にする
        HKL layout = GetKeyboardLayout(GetWindowThreadProcessId(GetForegroundWindow(), nullptr));
        const WORD shiftScan = (WORD)MapVirtualKeyW(VK_SHIFT, MAPVK_VK_TO_VSC);
        std::vector<INPUT> batch;
        size_t typed = 0;
        for (size_t i = 0; i < text.size() && !cancel_; ++i) {
            const wchar_t c = text[i];
            if (c == L'\r') continue;
            int pause = 1; // 1 文字ずつ間を空ける: 受け手のキューにパケットを溜め込まない
            if (c == L'\n') {
                PushVk(batch, VK_RETURN);
                pause = 6;
            } else if (c == L'\t') {
                PushVk(batch, VK_TAB);
                pause = 6;
            } else {
                bool sent = false;
                if (keystroke) {
                    const SHORT r = VkKeyScanExW(c, layout);
                    const BYTE mods = HIBYTE(r);
                    if (r != -1 && (mods & ~1) == 0) { // Shift だけで打てる文字
                        const WORD vk = LOBYTE(r);
                        const WORD sc = (WORD)MapVirtualKeyExW(vk, MAPVK_VK_TO_VSC, layout);
                        if (mods & 1) batch.push_back(KeyInput(VK_SHIFT, shiftScan, 0));
                        batch.push_back(KeyInput(vk, sc, 0));
                        batch.push_back(KeyInput(vk, sc, KEYEVENTF_KEYUP));
                        if (mods & 1) batch.push_back(KeyInput(VK_SHIFT, shiftScan, KEYEVENTF_KEYUP));
                        sent = true;
                        pause = 3;
                    }
                }
                if (!sent) {
                    PushUnicode(batch, c);
                    // サロゲートペアは 2 つで 1 文字なので続けて送る
                    if (c >= 0xD800 && c <= 0xDBFF && i + 1 < text.size() && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF)
                        PushUnicode(batch, text[++i]);
                }
            }
            Send(batch);
            if (++typed == 1) WaitForTarget();
            else Sleep(pause);
        }
        timeEndPeriod(1);
        busy_ = false;
        PostMessageW(notify, WM_APP_TYPED, (WPARAM)typed, 0);
    });
    return true;
}
