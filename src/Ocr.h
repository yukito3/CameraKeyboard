#pragma once
#include "Common.h"

struct OcrWord {
    std::wstring text;
    float x = 0, y = 0, w = 0, h = 0; // 画像座標
};
struct OcrLine {
    std::vector<OcrWord> words;
};
struct OcrResult {
    bool ok = false;
    std::wstring error;
    std::wstring lang; // 実際に使われた認識言語のタグ
    std::vector<OcrLine> lines;
    int charCount = 0;
};
struct OcrDone {
    FramePtr frame;
    OcrResult result;
    int probeRot = -1; // 向きの試行の結果: 元のフレームをさらに何度回すと一番よく読めたか（試行でなければ -1）
};

// 縦に並んで読めた（= 横向きに置かれている可能性がある）文字の数
int SidewaysChars(const OcrResult& r);
struct OcrLang {
    std::wstring tag, name;
};

// Windows 標準の OCR（Windows.Media.Ocr）をワーカースレッドで回す。
// 同時に処理するのは 1 フレームだけ。結果は WM_APP_OCR で通知する。
class OcrService {
public:
    ~OcrService() { Stop(); }
    static std::vector<OcrLang> Languages();
    void Start(HWND notify);
    void Stop();
    void SetLanguage(const std::wstring& tag); // 空 = Windows の言語設定に従う
    bool Submit(const FramePtr& frame);        // 処理中なら false
    // frame を 0 / 90 / 270 度回してそれぞれ読み、一番よく読めた向きを返す（結果は probeRot 付きで届く）
    bool SubmitProbe(const FramePtr& frame);
    bool Busy() const { return busy_; }

private:
    void ThreadMain();

    HWND notify_ = nullptr;
    std::thread thread_;
    std::mutex m_;
    std::condition_variable cv_;
    FramePtr pending_;
    bool pendingProbe_ = false;
    std::wstring lang_;
    bool stop_ = false;
    std::atomic<bool> busy_{false};
};
