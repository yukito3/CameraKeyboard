#include "Ocr.h"

#include <unknwn.h> // winrt より先に: 従来の COM インターフェイスとの相互運用を有効にする

#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Globalization.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>

#include <MemoryBuffer.h>

using namespace winrt;
using namespace winrt::Windows::Graphics::Imaging;
using winrt::Windows::Globalization::Language;
using winrt::Windows::Media::Ocr::OcrEngine; // OcrResult / OcrLine は自前の型と名前がぶつかるので個別に取り込む

namespace {

OcrEngine CreateEngine(const std::wstring& tag) {
    OcrEngine engine{nullptr};
    if (!tag.empty()) {
        try {
            engine = OcrEngine::TryCreateFromLanguage(Language(tag));
        } catch (...) {
        }
    }
    if (!engine) engine = OcrEngine::TryCreateFromUserProfileLanguages();
    if (!engine) {
        auto langs = OcrEngine::AvailableRecognizerLanguages();
        if (langs.Size() > 0) engine = OcrEngine::TryCreateFromLanguage(langs.GetAt(0));
    }
    return engine;
}

SoftwareBitmap ToBitmap(const Frame& f) {
    SoftwareBitmap bmp(BitmapPixelFormat::Bgra8, f.w, f.h, BitmapAlphaMode::Ignore);
    {
        BitmapBuffer buffer = bmp.LockBuffer(BitmapBufferAccessMode::Write);
        auto ref = buffer.CreateReference();
        auto access = ref.as<::Windows::Foundation::IMemoryBufferByteAccess>();
        uint8_t* data = nullptr;
        uint32_t capacity = 0;
        check_hresult(access->GetBuffer(&data, &capacity));
        BitmapPlaneDescription desc = buffer.GetPlaneDescription(0);
        const size_t rowBytes = (size_t)f.w * 4;
        for (int y = 0; y < f.h; ++y) {
            memcpy(data + desc.StartIndex + (size_t)y * desc.Stride, f.px.data() + (size_t)y * rowBytes, rowBytes);
        }
    }
    return bmp;
}

bool IsVerticalLine(const OcrLine& l) {
    const auto& ws = l.words;
    if (ws.size() >= 2) {
        const auto& a = ws.front();
        const auto& b = ws.back();
        return std::fabs((b.y + b.h / 2) - (a.y + a.h / 2)) > std::fabs((b.x + b.w / 2) - (a.x + a.w / 2));
    }
    // 1 語だけの行: 横向きの英数字は縦長の箱になる（日本語の 1 文字は正方形に近いので数えない）
    return ws.size() == 1 && ws[0].text.size() >= 2 && ws[0].h > ws[0].w * 1.5f;
}

// 読めた度合い。縦に並んだ行は、横向きの文字を無理に読んだものかもしれないので割り引く。
float ReadScore(const OcrResult& r) {
    float s = 0;
    for (const auto& l : r.lines) {
        int n = 0;
        for (const auto& w : l.words) n += (int)w.text.size();
        s += IsVerticalLine(l) ? n * 0.6f : (float)n;
    }
    return s;
}

OcrResult Recognize(const OcrEngine& engine, const Frame& frame) {
    OcrResult r;
    r.lang = engine.RecognizerLanguage().LanguageTag();
    auto res = engine.RecognizeAsync(ToBitmap(frame)).get();
    for (auto const& line : res.Lines()) {
        OcrLine ol;
        for (auto const& word : line.Words()) {
            auto rc = word.BoundingRect();
            std::wstring text(word.Text());
            if (text.empty() || rc.Width <= 0 || rc.Height <= 0) continue;
            r.charCount += (int)text.size();
            ol.words.push_back({std::move(text), rc.X, rc.Y, rc.Width, rc.Height});
        }
        if (!ol.words.empty()) r.lines.push_back(std::move(ol));
    }
    r.ok = true;
    return r;
}

} // namespace

int SidewaysChars(const OcrResult& r) {
    int n = 0;
    for (const auto& l : r.lines)
        if (IsVerticalLine(l))
            for (const auto& w : l.words) n += (int)w.text.size();
    return n;
}

std::vector<OcrLang> OcrService::Languages() {
    std::vector<OcrLang> out;
    try {
        for (auto const& l : OcrEngine::AvailableRecognizerLanguages()) {
            out.push_back({std::wstring(l.LanguageTag()), std::wstring(l.DisplayName())});
        }
    } catch (...) {
    }
    return out;
}

void OcrService::Start(HWND notify) {
    notify_ = notify;
    stop_ = false;
    thread_ = std::thread([this] { ThreadMain(); });
}

void OcrService::Stop() {
    {
        std::lock_guard<std::mutex> lock(m_);
        stop_ = true;
        pending_.reset();
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void OcrService::SetLanguage(const std::wstring& tag) {
    std::lock_guard<std::mutex> lock(m_);
    lang_ = tag;
}

bool OcrService::Submit(const FramePtr& frame) {
    if (!frame || busy_.exchange(true)) return false;
    {
        std::lock_guard<std::mutex> lock(m_);
        pending_ = frame;
        pendingProbe_ = false;
    }
    cv_.notify_one();
    return true;
}

bool OcrService::SubmitProbe(const FramePtr& frame) {
    if (!frame || busy_.exchange(true)) return false;
    {
        std::lock_guard<std::mutex> lock(m_);
        pending_ = frame;
        pendingProbe_ = true;
    }
    cv_.notify_one();
    return true;
}

void OcrService::ThreadMain() {
    init_apartment(apartment_type::multi_threaded);
    {
        OcrEngine engine{nullptr};
        std::wstring engineFor = L"\x01"; // どの設定とも一致しない初期値
        for (;;) {
            FramePtr frame;
            std::wstring tag;
            bool probe = false;
            {
                std::unique_lock<std::mutex> lock(m_);
                cv_.wait(lock, [this] { return stop_ || pending_; });
                if (stop_) break;
                frame = std::move(pending_);
                pending_.reset();
                probe = pendingProbe_;
                tag = lang_;
            }
            auto* done = new OcrDone{frame, {}};
            OcrResult& r = done->result;
            try {
                if (!engine || tag != engineFor) {
                    engine = CreateEngine(tag);
                    engineFor = tag;
                    Log(L"ocr: engine=%s", engine ? engine.RecognizerLanguage().LanguageTag().c_str() : L"(none)");
                }
                if (!engine) {
                    r.error = L"OCR の言語パックがインストールされていません";
                } else if (!probe) {
                    r = Recognize(engine, *frame);
                } else {
                    // 横向きかもしれない: 今の向き・左へ 90 度・右へ 90 度で読み比べる
                    const int rots[3] = {0, 270, 90};
                    FramePtr frames[3];
                    OcrResult results[3];
                    float scores[3];
                    for (int i = 0; i < 3; ++i) {
                        frames[i] = rots[i] ? RotatedCopy(*frame, rots[i]) : frame;
                        results[i] = Recognize(engine, *frames[i]);
                        scores[i] = ReadScore(results[i]);
                        Log(L"ocr: probe rot=%d chars=%d sideways=%d score=%.1f", rots[i], results[i].charCount,
                            SidewaysChars(results[i]), scores[i]);
                    }
                    // 回すのは、はっきり勝ったときだけ。
                    // ・今の向きより 1.25 倍以上よく読める（縦書きの日本語などを誤って回さないため）
                    // ・反対向き（逆さま）より 1.3 倍以上よく読める。逆さまの文字も OCR は何かしら読んでしまうので、
                    //   差が小さいときは向きを取り違えている恐れがある。逆さまに固定すると何も読めなくなるので回さない。
                    int pick = 0;
                    const int better = scores[1] >= scores[2] ? 1 : 2, other = 3 - better;
                    if (scores[better] > scores[0] * 1.25f && scores[better] > scores[other] * 1.3f) pick = better;
                    r = std::move(results[pick]);
                    done->frame = frames[pick];
                    done->probeRot = rots[pick];
                }
            } catch (hresult_error const& e) {
                r.error = e.message();
                Log(L"ocr: failed 0x%08X %s", (unsigned)e.code().value, r.error.c_str());
            } catch (...) {
                r.error = L"OCR に失敗しました";
            }
            busy_ = false;
            if (!PostMessageW(notify_, WM_APP_OCR, 0, (LPARAM)done)) delete done;
        }
    }
    uninit_apartment();
}
