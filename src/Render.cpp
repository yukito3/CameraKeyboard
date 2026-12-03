#include "App.h"

using namespace D2D1;

namespace {

// 配色
const uint32_t kBg = 0x0D0F15, kBar = 0x11131A, kVideoBg = 0x06070A, kPanel = 0x151822;
const uint32_t kText = 0xECEEF5, kText2 = 0x9AA3B8, kText3 = 0x626B80;
const uint32_t kAccent1 = 0x8B5CF6, kAccent2 = 0x22D3EE;
const uint32_t kRed = 0xFF4D6A, kGreen = 0x34D399, kAmber = 0xFBBF24;

// Segoe Fluent Icons / Segoe MDL2 Assets のグリフ
const wchar_t* const IC_CLOSE = L"";
const wchar_t* const IC_SETTINGS = L"";
const wchar_t* const IC_VIDEO = L"";
const wchar_t* const IC_PLAY = L"";
const wchar_t* const IC_PAUSE = L"";
const wchar_t* const IC_KEYBOARD = L"";
const wchar_t* const IC_CHECK = L"";
const wchar_t* const IC_REFRESH = L"";
const wchar_t* const IC_WARNING = L"";
const wchar_t* const IC_CHEVRON = L"";
const wchar_t* const IC_GLOBE = L"";
const wchar_t* const IC_CHARS = L"";
const wchar_t* const IC_INFO = L"";
const wchar_t* const IC_ZOOM = L"";
const wchar_t* const IC_LOCK = L"";
const wchar_t* const IC_ROTATE = L"";

inline D2D1_COLOR_F C(uint32_t rgb, float a = 1.f) { return ColorF(rgb, a); }
inline D2D1_RECT_F Inflate(const D2D1_RECT_F& r, float d) { return RectF(r.left - d, r.top - d, r.right + d, r.bottom + d); }
inline float Clamp01(float v) { return std::clamp(v, 0.f, 1.f); }
inline float EaseOut(float t) {
    t = Clamp01(t);
    return 1.f - (1.f - t) * (1.f - t) * (1.f - t);
}

// ぼかし表示用の画像を作る。フレームを幅 160px ほどに縮めてから、ガウスぼかしを掛ける。
//
// 縮めた画像の上で計算するので 1 フレームあたりの負荷が小さく、表示のときに引き伸ばしても、
// ぼかした後なので滑らかに見える。ぼかしの強さは元の映像の幅の約 2%（フル HD で 40px 前後）で、
// 顔や画面の文字は判別できないが、紙やスマホをかざした位置は分かる程度。
// a, b は作業用（毎フレーム確保しないよう呼び出し側が持つ）。out は BGRX。
void MakeBlurred(const Frame& f, std::vector<float>& a, std::vector<float>& b, std::vector<uint8_t>& out, int& ow, int& oh) {
    const int step = std::max(1, f.w / 160);
    ow = std::max(1, f.w / step);
    oh = std::max(1, f.h / step);
    const size_t n = (size_t)ow * oh * 3;
    a.resize(n);
    b.resize(n);

    // 縮小: 各ブロックから最大 4x4 点を拾って平均する
    const int sub = std::max(1, step / 4);
    for (int oy = 0; oy < oh; ++oy) {
        for (int ox = 0; ox < ow; ++ox) {
            int sb = 0, sg = 0, sr = 0, count = 0;
            for (int y = oy * step; y < (oy + 1) * step && y < f.h; y += sub) {
                const uint8_t* row = f.px.data() + (size_t)y * f.w * 4;
                for (int x = ox * step; x < (ox + 1) * step && x < f.w; x += sub) {
                    sb += row[x * 4];
                    sg += row[x * 4 + 1];
                    sr += row[x * 4 + 2];
                    ++count;
                }
            }
            float* d = &a[((size_t)oy * ow + ox) * 3];
            d[0] = sb / (float)count;
            d[1] = sg / (float)count;
            d[2] = sr / (float)count;
        }
    }

    // ガウスぼかし（横 → 縦）。端は外側へ同じ色が続いているものとして扱う
    const float sigma = std::max(1.f, ow / 48.f);
    const int radius = (int)std::ceil(sigma * 2.5f);
    std::vector<float> k(radius + 1);
    float sum = 0;
    for (int i = 0; i <= radius; ++i) {
        k[i] = std::exp(-(i * i) / (2 * sigma * sigma));
        sum += i ? k[i] * 2 : k[i];
    }
    for (float& w : k) w /= sum;
    for (int y = 0; y < oh; ++y) {
        const float* src = &a[(size_t)y * ow * 3];
        float* dst = &b[(size_t)y * ow * 3];
        for (int x = 0; x < ow; ++x) {
            for (int c = 0; c < 3; ++c) {
                float acc = k[0] * src[x * 3 + c];
                for (int i = 1; i <= radius; ++i)
                    acc += k[i] * (src[std::max(0, x - i) * 3 + c] + src[std::min(ow - 1, x + i) * 3 + c]);
                dst[x * 3 + c] = acc;
            }
        }
    }
    out.resize((size_t)ow * oh * 4);
    for (int y = 0; y < oh; ++y) {
        for (int x = 0; x < ow; ++x) {
            uint8_t* d = &out[((size_t)y * ow + x) * 4];
            for (int c = 0; c < 3; ++c) {
                float acc = k[0] * b[((size_t)y * ow + x) * 3 + c];
                for (int i = 1; i <= radius; ++i)
                    acc += k[i] * (b[((size_t)std::max(0, y - i) * ow + x) * 3 + c] + b[((size_t)std::min(oh - 1, y + i) * ow + x) * 3 + c]);
                d[c] = (uint8_t)std::clamp(acc + 0.5f, 0.f, 255.f);
            }
            d[3] = 255;
        }
    }
}

} // namespace

// ---------------------------------------------------------------------------
// リソース
// ---------------------------------------------------------------------------

void App::CreateFormats() {
    // アイコンフォントは Windows 11 なら Fluent、Windows 10 なら MDL2
    const wchar_t* iconFont = L"Segoe MDL2 Assets";
    {
        ComPtr<IDWriteFontCollection> fonts;
        UINT32 index = 0;
        BOOL exists = FALSE;
        if (SUCCEEDED(dw_->GetSystemFontCollection(&fonts)) && SUCCEEDED(fonts->FindFamilyName(L"Segoe Fluent Icons", &index, &exists)) &&
            exists)
            iconFont = L"Segoe Fluent Icons";
    }
    auto make = [&](const wchar_t* family, float size, DWRITE_FONT_WEIGHT weight, ComPtr<IDWriteTextFormat>& out) {
        if (FAILED(dw_->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"ja-jp", &out)))
            return;
        out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        ComPtr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(dw_->CreateEllipsisTrimmingSign(out.Get(), &ellipsis))) {
            DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            out->SetTrimming(&trim, ellipsis.Get());
        }
    };
    const wchar_t* ui = L"Segoe UI Variable Display"; // 日本語は DirectWrite のフォールバックで Yu Gothic UI になる
    make(ui, 14.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fTitle_);
    make(ui, 13.f, DWRITE_FONT_WEIGHT_NORMAL, fBody_);
    make(ui, 13.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fBodyB_);
    make(ui, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, fSmall_);
    make(ui, 11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fSmallB_);
    make(ui, 16.f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fBig_);
    make(iconFont, 15.f, DWRITE_FONT_WEIGHT_NORMAL, fIcon_);
    make(iconFont, 12.f, DWRITE_FONT_WEIGHT_NORMAL, fIconS_);
    make(iconFont, 9.f, DWRITE_FONT_WEIGHT_NORMAL, fIconXS_);
    make(iconFont, 36.f, DWRITE_FONT_WEIGHT_NORMAL, fIconL_);
}

bool App::EnsureTarget() {
    if (!rt_) {
        RECT rc;
        GetClientRect(hwnd_, &rc);
        const auto props = RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                                                  PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), dpi_, dpi_);
        // 垂直同期を待たない: タイマーで間引いているので UI スレッドを止めないほうがよい
        const auto hprops = HwndRenderTargetProperties(hwnd_, SizeU(std::max<LONG>(1, rc.right), std::max<LONG>(1, rc.bottom)),
                                                       D2D1_PRESENT_OPTIONS_IMMEDIATELY);
        if (FAILED(d2d_->CreateHwndRenderTarget(props, hprops, &rt_))) return false;
        rt_->CreateSolidColorBrush(ColorF(0), &brush_);
        const D2D1_GRADIENT_STOP stops[2] = {{0.f, C(kAccent1)}, {1.f, C(kAccent2)}};
        ComPtr<ID2D1GradientStopCollection> sc;
        rt_->CreateGradientStopCollection(stops, 2, &sc);
        rt_->CreateLinearGradientBrush(LinearGradientBrushProperties(Point2F(0, 0), Point2F(1, 0)), sc.Get(), &accent_);
        videoBmp_.Reset();
        blurBmp_.Reset();
        bmpDirty_ = true;
    }
    if (!brush_ || !accent_) return false;
    if (!shown_) {
        videoBmp_.Reset();
        blurBmp_.Reset();
    } else if (bmpDirty_) {
        bmpDirty_ = false;
        auto upload = [this](ComPtr<ID2D1Bitmap>& bmp, const uint8_t* px, int w, int h) {
            const D2D1_SIZE_U sz = SizeU(w, h);
            if (bmp) {
                const auto cur = bmp->GetPixelSize();
                if (cur.width != sz.width || cur.height != sz.height) bmp.Reset();
            }
            if (bmp) bmp->CopyFromMemory(nullptr, px, sz.width * 4);
            else rt_->CreateBitmap(sz, px, sz.width * 4, BitmapProperties(PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE)), &bmp);
        };
        // 鮮明な映像が要るのは、ぼかさない設定のときと、止めて文字を見せるときだけ。
        // ぼかし表示のライブ中は GPU へ送らない（描かないので不要で、そのぶん軽くなる）。
        if (!BlurOn() || mode_ == Mode::Paused) upload(videoBmp_, shown_->px.data(), shown_->w, shown_->h);
        else videoBmp_.Reset();
        if (BlurOn()) {
            int bw = 0, bh = 0;
            MakeBlurred(*shown_, blurA_, blurB_, blurPx_, bw, bh);
            upload(blurBmp_, blurPx_.data(), bw, bh);
        } else {
            blurBmp_.Reset();
        }
    }
    return true;
}

void App::DiscardTarget() {
    videoBmp_.Reset();
    blurBmp_.Reset();
    accent_.Reset();
    brush_.Reset();
    rt_.Reset();
    bmpDirty_ = true;
}

// ---------------------------------------------------------------------------
// 描画ヘルパー
// ---------------------------------------------------------------------------

ID2D1SolidColorBrush* App::B(D2D1_COLOR_F c) {
    brush_->SetColor(c);
    return brush_.Get();
}

void App::FillAccent(const D2D1_ROUNDED_RECT& rr, float opacity) {
    accent_->SetStartPoint(Point2F(rr.rect.left, rr.rect.top));
    accent_->SetEndPoint(Point2F(rr.rect.right, rr.rect.bottom));
    accent_->SetOpacity(opacity);
    rt_->FillRoundedRectangle(rr, accent_.Get());
}

void App::Txt(const std::wstring& s, const D2D1_RECT_F& rc, IDWriteTextFormat* f, D2D1_COLOR_F col, DWRITE_TEXT_ALIGNMENT align) {
    if (!f || s.empty() || rc.right <= rc.left) return;
    f->SetTextAlignment(align);
    rt_->DrawText(s.c_str(), (UINT32)s.size(), f, rc, B(col), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void App::Ico(const wchar_t* glyph, const D2D1_RECT_F& rc, IDWriteTextFormat* f, D2D1_COLOR_F col) {
    if (!f) return;
    f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    rt_->DrawText(glyph, (UINT32)wcslen(glyph), f, rc, B(col), D2D1_DRAW_TEXT_OPTIONS_NONE);
}

float App::TextW(const std::wstring& s, IDWriteTextFormat* f) {
    if (!f || s.empty()) return 0;
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dw_->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, 4096.f, 64.f, &layout))) return 0;
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    return std::ceil(m.widthIncludingTrailingWhitespace);
}

void App::AddHot(const D2D1_RECT_F& rc, int id) {
    D2D1_RECT_F r = rc;
    if (hotClipOn_) {
        r.left = std::max(r.left, hotClip_.left);
        r.top = std::max(r.top, hotClip_.top);
        r.right = std::min(r.right, hotClip_.right);
        r.bottom = std::min(r.bottom, hotClip_.bottom);
        if (r.right <= r.left || r.bottom <= r.top) return;
    }
    hots_.push_back({r, id});
}

float App::Hov(int id) const {
    const auto it = hov_.find(id);
    float v = it == hov_.end() ? 0.f : it->second;
    if (pressed_ == id) v = 1.f;
    return v;
}

float App::Tog(int id, bool state) {
    return tog_.try_emplace(id, state ? 1.f : 0.f).first->second;
}

void App::DrawSpinner(float cx, float cy, float r, D2D1_COLOR_F col) {
    const int n = 10;
    const float phase = (float)std::fmod(now_ * 1.3, 1.0) * n;
    for (int i = 0; i < n; ++i) {
        const float a = 6.2831853f * i / n;
        const float k = std::fmod(i - phase + n, (float)n) / n; // 先頭ほど濃い
        D2D1_COLOR_F c = col;
        c.a *= 0.15f + 0.85f * k;
        rt_->FillEllipse(Ellipse(Point2F(cx + std::cos(a) * r, cy + std::sin(a) * r), r * 0.2f, r * 0.2f), B(c));
    }
}

void App::DrawSegmented(const D2D1_RECT_F& rc, const std::vector<std::pair<std::wstring, int>>& items, int selId) {
    rt_->FillRoundedRectangle(RoundedRect(rc, 9, 9), B(C(0xFFFFFF, 0.06f)));
    const float pad = 3;
    const float w = (rc.right - rc.left - pad * 2) / items.size();
    float x = rc.left + pad;
    for (const auto& [label, id] : items) {
        const D2D1_RECT_F seg = RectF(x, rc.top + pad, x + w, rc.bottom - pad);
        const bool sel = id == selId;
        const float h = Hov(id);
        if (sel) rt_->FillRoundedRectangle(RoundedRect(seg, 7, 7), B(C(0xFFFFFF, 0.15f)));
        else if (h > 0) rt_->FillRoundedRectangle(RoundedRect(seg, 7, 7), B(C(0xFFFFFF, 0.06f * h)));
        Txt(label, seg, fSmallB_.Get(), C(sel ? kText : kText2), DWRITE_TEXT_ALIGNMENT_CENTER);
        AddHot(seg, id);
        x += w;
    }
}

// 映像の上に載せる半透明のチップ。戻り値は次に置ける x（alignRight のときは左端）。
float App::DrawChip(float x, float y, const wchar_t* icon, D2D1_COLOR_F iconCol, bool spinner, const std::wstring& bold,
                    const std::wstring& text, int hotId, bool alignRight) {
    const float h = 28, pad = 11;
    const bool lead = icon || spinner;
    const float bw = TextW(bold, fSmallB_.Get()), tw = TextW(text, fSmall_.Get());
    const float w = pad + (lead ? 20 : 0) + bw + (bw > 0 && tw > 0 ? 7 : 0) + tw + pad;
    const float left = alignRight ? x - w : x;
    const D2D1_RECT_F rc = RectF(left, y, left + w, y + h);
    const float hv = hotId ? Hov(hotId) : 0.f;
    rt_->FillRoundedRectangle(RoundedRect(rc, h / 2, h / 2), B(C(0x0A0B10, 0.72f + 0.14f * hv)));
    rt_->DrawRoundedRectangle(RoundedRect(Inflate(rc, -0.5f), h / 2, h / 2), B(C(0xFFFFFF, 0.10f + 0.10f * hv)), 1.f);
    float cx = left + pad;
    if (spinner) {
        DrawSpinner(cx + 7, y + h / 2, 6, C(kAccent2));
        cx += 20;
    } else if (icon) {
        Ico(icon, RectF(cx - 3, y, cx + 17, y + h), fIconS_.Get(), iconCol);
        cx += 20;
    }
    if (bw > 0) {
        Txt(bold, RectF(cx, y, cx + bw + 2, y + h), fSmallB_.Get(), C(kText));
        cx += bw + 7;
    }
    if (tw > 0) Txt(text, RectF(cx, y, cx + tw + 2, y + h), fSmall_.Get(), C(0xC9CEDB));
    if (hotId) AddHot(rc, hotId);
    return alignRight ? left - 8 : rc.right + 8;
}

// ---------------------------------------------------------------------------
// 画面全体
// ---------------------------------------------------------------------------

void App::Paint() {
    if (mode_ == Mode::Hidden || !EnsureTarget()) return;
    now_ = NowSec();
    const Layout L = ComputeLayout();
    UpdateView(L);

    rt_->BeginDraw();
    rt_->SetTransform(Matrix3x2F::Identity());
    rt_->Clear(C(kBg));
    hots_.clear();
    hotClipOn_ = false;

    DrawVideo(L);
    DrawTitleBar(L);
    DrawBottomBar(L);
    DrawSettings(L);
    DrawToast(L); // 設定パネルより手前に出す

    if (rt_->EndDraw() == D2DERR_RECREATE_TARGET) DiscardTarget();
}

void App::DrawTitleBar(const Layout& L) {
    const float h = L.title.bottom;
    // ロゴ
    const D2D1_RECT_F logo = RectF(14, (h - 24) / 2, 38, (h + 24) / 2);
    FillAccent(RoundedRect(logo, 7, 7), 1.f);
    Ico(IC_KEYBOARD, logo, fIconS_.Get(), C(0xFFFFFF));

    float x = 48;
    const std::wstring title = L"CameraKeyboard";
    const float tw = TextW(title, fTitle_.Get());
    Txt(title, RectF(x, 0, x + tw + 4, h), fTitle_.Get(), C(kText));
    x += tw + 16;

    // 右側のボタン
    const D2D1_RECT_F closeRc = RectF(L.W - 46, 8, L.W - 10, h - 8);
    const D2D1_RECT_F setRc = RectF(L.W - 86, 8, L.W - 50, h - 8);
    {
        const float hv = Hov(H_CLOSE);
        if (hv > 0) rt_->FillRoundedRectangle(RoundedRect(closeRc, 8, 8), B(C(kRed, 0.9f * hv)));
        Ico(IC_CLOSE, closeRc, fIconXS_.Get(), C(hv > 0.5f ? 0xFFFFFF : kText2));
        AddHot(closeRc, H_CLOSE);
    }
    {
        const float hv = Hov(H_SETTINGS);
        if (settingsOpen_) rt_->FillRoundedRectangle(RoundedRect(setRc, 8, 8), B(C(kAccent1, 0.28f)));
        else if (hv > 0) rt_->FillRoundedRectangle(RoundedRect(setRc, 8, 8), B(C(0xFFFFFF, 0.08f * hv)));
        Ico(IC_SETTINGS, setRc, fIcon_.Get(), C(settingsOpen_ ? kText : kText2));
        AddHot(setRc, H_SETTINGS);
    }

    // 使用中のカメラ（クリックで設定を開く）
    std::wstring cam = CurrentCameraName();
    if (!camInfo_.empty() && mode_ != Mode::Error) cam += L"  ·  " + camInfo_;
    const float avail = setRc.left - 12 - x - 54;
    const float cw = std::min(TextW(cam, fSmall_.Get()), avail);
    if (cw > 40) {
        const D2D1_RECT_F pill = RectF(x, (h - 26) / 2, x + cw + 54, (h + 26) / 2);
        const float hv = Hov(H_CAMPILL);
        rt_->FillRoundedRectangle(RoundedRect(pill, 13, 13), B(C(0xFFFFFF, 0.05f + 0.05f * hv)));
        Ico(IC_VIDEO, RectF(pill.left + 6, pill.top, pill.left + 30, pill.bottom), fIconS_.Get(), C(kText2));
        Txt(cam, RectF(pill.left + 31, pill.top, pill.left + 33 + cw, pill.bottom), fSmall_.Get(), C(kText2));
        Ico(IC_CHEVRON, RectF(pill.right - 24, pill.top, pill.right - 6, pill.bottom), fIconXS_.Get(), C(kText3));
        AddHot(pill, H_CAMPILL);
    }
}

void App::DrawVideo(const Layout& L) {
    const D2D1_RECT_F v = L.video;
    const D2D1_ROUNDED_RECT rr = RoundedRect(v, 12, 12);
    rt_->FillRoundedRectangle(rr, B(C(kVideoBg)));

    // 再開中は、カメラが立ち上がるまで止めていた映像を暗くして出しておく
    const bool resuming = mode_ == Mode::Starting && shown_;
    const bool blurred = BlurOn() && blurBmp_;
    const bool hasVideo = shown_ && (blurred || videoBmp_) && (mode_ == Mode::Live || mode_ == Mode::Paused || resuming);
    if (hasVideo) {
        ComPtr<ID2D1RoundedRectangleGeometry> clip;
        d2d_->CreateRoundedRectangleGeometry(rr, &clip);
        rt_->PushLayer(LayerParameters(InfiniteRect(), clip.Get()), nullptr);
        const D2D1_RECT_F dest = ImgRectToScr(RectF(0, 0, (float)shown_->w, (float)shown_->h));
        if (blurred) {
            // 全体はぼかして出し、止めたあとは認識した文字の行のまわりだけ鮮明な映像を重ねる。
            // 顔や背景は、止めたあともぼけたままになる。
            rt_->DrawBitmap(blurBmp_.Get(), dest, 1.f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            if (mode_ == Mode::Paused && videoBmp_) {
                auto reveal = [&](const D2D1_RECT_F& imageRect) {
                    rt_->PushAxisAlignedClip(ImgRectToScr(imageRect), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
                    rt_->DrawBitmap(videoBmp_.Get(), dest, 1.f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                    rt_->PopAxisAlignedClip();
                };
                for (const auto& line : lines_) {
                    const float size = std::min(line.rc.right - line.rc.left, line.rc.bottom - line.rc.top); // 文字の大きさ
                    const float px = std::max(12.f, size), py = std::max(8.f, size * 0.7f);
                    reveal(RectF(line.rc.left - px, line.rc.top - py, line.rc.right + px, line.rc.bottom + py));
                }
                // 認証コードは、すぐ上にあるアカウント名が読めないとどれを選べばよいか分からない。
                // アカウント名は字が小さく、文字として認識されないことが多いので、コードの上と右も見せる。
                // 右端は、コードと左端のそろった行（読めたアカウント名）があればそこまで。1 つも読めていなければ
                // コードの幅の 2.4 倍にする（広げすぎるとスマホの外の背景まで見えてしまう）。
                for (const auto& c : chunks_) {
                    if (!c.totp) continue;
                    const float w = c.rc.right - c.rc.left, h = c.rc.bottom - c.rc.top;
                    float right = 0;
                    for (const auto& line : lines_)
                        if (std::fabs(line.rc.left - c.rc.left) < h) right = std::max(right, line.rc.right);
                    right = right > c.rc.right + h ? std::min(right + h * 0.5f, c.rc.left + w * 3.6f) : c.rc.left + w * 2.4f;
                    reveal(RectF(c.rc.left - h, c.rc.top - h * 1.6f, right, c.rc.bottom + h * 0.8f));
                }
            }
        } else {
            rt_->DrawBitmap(videoBmp_.Get(), dest, 1.f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
        if (mode_ == Mode::Live) DrawLiveOverlay(v);
        else if (mode_ == Mode::Paused) DrawPausedOverlay(v);
        else rt_->FillRectangle(v, B(C(0x000000, 0.5f)));
        rt_->PopLayer();
        if (resuming) {
            const float cx = (v.left + v.right) / 2, cy = (v.top + v.bottom) / 2;
            DrawSpinner(cx, cy - 16, 13, C(kAccent2));
            Txt(L"カメラを起動しています…", RectF(v.left, cy + 12, v.right, cy + 40), fBody_.Get(), C(kText), DWRITE_TEXT_ALIGNMENT_CENTER);
        } else {
            DrawVideoChips(v);
        }
    } else {
        DrawPlaceholder(v);
    }
    rt_->DrawRoundedRectangle(RoundedRect(Inflate(v, -0.5f), 12, 12), B(C(0xFFFFFF, 0.08f)), 1.f);
}

void App::DrawLiveOverlay(const D2D1_RECT_F& v) {
    // いま見つけているテキストをうっすら示す
    const float age = (float)(now_ - tentativeAt_);
    if (age < 0.9f) {
        const float a = 0.55f * (1.f - age / 0.9f);
        for (const auto& rc : tentative_) {
            rt_->DrawRoundedRectangle(RoundedRect(Inflate(ImgRectToScr(rc), 3), 4, 4), B(C(kAccent2, a)), 1.2f);
        }
    }
    // スキャンライン
    const float t = (float)std::fmod(now_ * 0.42, 1.0);
    const float y = v.top + (v.bottom - v.top) * t;
    for (int i = 0; i < 14; ++i) {
        const float a = 0.085f * (1.f - i / 14.f);
        rt_->FillRectangle(RectF(v.left, y - (i + 1) * 5.f, v.right, y - i * 5.f), B(C(kAccent2, a)));
    }
    accent_->SetStartPoint(Point2F(v.left, y));
    accent_->SetEndPoint(Point2F(v.right, y));
    accent_->SetOpacity(0.9f);
    rt_->FillRectangle(RectF(v.left, y - 1, v.right, y + 1), accent_.Get());
}

void App::DrawPausedOverlay(const D2D1_RECT_F& v) {
    const float appear = EaseOut((float)(now_ - pauseAt_) / 0.25f);
    const Span* target = !bandActive_ && !typing_ ? ClickTarget() : nullptr; // クリックすると入力される枠

    auto drawSpan = [&](const Span& s) {
        const D2D1_RECT_F rc = Inflate(ImgRectToScr(s.rc), 3);
        if (rc.right < v.left || rc.left > v.right || rc.bottom < v.top || rc.top > v.bottom) return;
        const D2D1_ROUNDED_RECT rr = RoundedRect(rc, 5, 5);
        const uint32_t tint = s.totp ? kGreen : kAccent2;
        if (&s == target) {
            rt_->DrawRoundedRectangle(RoundedRect(Inflate(rc, 2.5f), 7, 7), B(C(tint, 0.30f)), 3.f); // 外側のグロー
            rt_->FillRoundedRectangle(rr, B(C(tint, 0.28f)));
            rt_->DrawRoundedRectangle(rr, B(C(0xFFFFFF, 0.95f)), 1.5f);
        } else if (s.totp) {
            rt_->FillRoundedRectangle(rr, B(C(kGreen, 0.20f * appear)));
            rt_->DrawRoundedRectangle(rr, B(C(kGreen, 0.95f * appear)), 1.8f);
        } else {
            rt_->FillRoundedRectangle(rr, B(C(kAccent1, 0.13f * appear)));
            rt_->DrawRoundedRectangle(rr, B(C(0xA78BFA, 0.75f * appear)), 1.2f);
        }
    };
    if (settings_.unit == 1) {
        for (const auto& s : lines_) drawSpan(s);
        for (const auto& s : chunks_)
            if (s.totp) drawSpan(s);
    } else {
        for (const auto& s : chunks_) drawSpan(s);
    }

    // 範囲選択中の文字
    if (bandActive_) {
        for (size_t i = 0; i < words_.size() && i < sel_.size(); ++i) {
            if (!sel_[i]) continue;
            const D2D1_RECT_F rc = Inflate(ImgRectToScr(words_[i].rc), 2);
            rt_->FillRoundedRectangle(RoundedRect(rc, 4, 4), B(C(kAccent2, 0.42f)));
            rt_->DrawRoundedRectangle(RoundedRect(rc, 4, 4), B(C(0xFFFFFF, 0.9f)), 1.2f);
        }
        const D2D1_RECT_F band = RectF(std::min(bandStart_.x, bandCur_.x), std::min(bandStart_.y, bandCur_.y),
                                       std::max(bandStart_.x, bandCur_.x), std::max(bandStart_.y, bandCur_.y));
        rt_->FillRoundedRectangle(RoundedRect(band, 6, 6), B(C(0xFFFFFF, 0.07f)));
        accent_->SetStartPoint(Point2F(band.left, band.top));
        accent_->SetEndPoint(Point2F(band.right, band.bottom));
        accent_->SetOpacity(1.f);
        rt_->DrawRoundedRectangle(RoundedRect(band, 6, 6), accent_.Get(), 1.8f);
    }

    // 入力した文字を緑で光らせる
    const float typedAge = (float)(now_ - typedAt_);
    if (typedAge < 1.1f || typing_) {
        const float a = typing_ ? 0.5f : 0.5f * (1.f - typedAge / 1.1f);
        for (size_t i = 0; i < words_.size() && i < typedSel_.size(); ++i) {
            if (!typedSel_[i]) continue;
            const D2D1_RECT_F rc = Inflate(ImgRectToScr(words_[i].rc), 2);
            rt_->FillRoundedRectangle(RoundedRect(rc, 4, 4), B(C(kGreen, a)));
        }
    }

    // 一時停止した瞬間のフラッシュ
    const float flash = 1.f - (float)(now_ - pauseAt_) / 0.22f;
    if (flash > 0) rt_->FillRectangle(v, B(C(0xFFFFFF, 0.22f * flash)));
}

void App::DrawVideoChips(const D2D1_RECT_F& v) {
    const float x = v.left + 12, y = v.top + 12;
    // ぼかしているのは意図どおりだと分かるように示す（ピントが合っていないと勘違いされないように）
    float right = v.right - 12;
    // 一時的に外しているときは、戻せることが分かるように目立たせる
    if (settings_.blurVideo) {
        right = blurPeek_ ? DrawChip(right, y, nullptr, C(kText2), false, L"ぼかし解除中", L"クリックで戻す", H_BLUR, true)
                          : DrawChip(right, y, nullptr, C(kText2), false, L"ぼかし表示", L"クリックで解除", H_BLUR, true);
    }
    // 向き: 回しているときは角度を出す。押すと 90 度ずつ回す（自動で合わないとき用）
    {
        const int rot = camera_.Rotation();
        right = DrawChip(right, y, IC_ROTATE, C(rot ? kAccent2 : kText2), false, rot ? std::to_wstring(rot) + L"°" : L"", L"回転",
                         H_ROTATE, true);
    }
    if (mode_ == Mode::Live) {
        const float pulse = 0.55f + 0.45f * (float)std::sin(now_ * 5.0);
        const wchar_t* sub = TotpOn() ? (totpRepeat_ ? L"入力済みのコードです" : L"認証コードを探しています")
                                      : settings_.autoPause ? L"テキストを探しています" : L"クリックで一時停止";
        DrawChip(x, y, L" ", C(kRed), false, TotpOn() ? L"LIVE · TOTP" : L"LIVE", sub, H_NONE, false);
        rt_->FillEllipse(Ellipse(Point2F(x + 18, y + 14), 4.2f, 4.2f), B(C(kRed, pulse)));
    } else if (mode_ == Mode::Paused) {
        if (ocrPending_) {
            DrawChip(x, y, nullptr, C(kText), true, L"認識中", L"", H_NONE, false);
        } else if (typing_) {
            DrawChip(x, y, IC_KEYBOARD, C(kAccent2), false, L"入力中", L"", H_NONE, false);
        } else if (words_.empty()) {
            DrawChip(x, y, IC_PAUSE, C(kAmber), false, L"一時停止中", L"テキストなし", H_NONE, false);
        } else {
            const size_t n = settings_.unit == 1 ? lines_.size() : chunks_.size();
            DrawChip(x, y, IC_PAUSE, C(kAmber), false, L"一時停止中", std::to_wstring(n) + L" 件のテキスト", H_NONE, false);
        }
        if (zoom_ > 1.01f) {
            wchar_t b[32];
            swprintf_s(b, L"×%.1f", zoom_);
            DrawChip(right, y, IC_ZOOM, C(kText2), false, b, L"リセット", H_ZOOMRESET, true);
        }
    }
}

void App::DrawPlaceholder(const D2D1_RECT_F& v) {
    const float cx = (v.left + v.right) / 2, cy = (v.top + v.bottom) / 2;
    if (mode_ == Mode::Error) {
        Ico(IC_VIDEO, RectF(cx - 40, cy - 92, cx + 40, cy - 32), fIconL_.Get(), C(kText3));
        Txt(errorMsg_, RectF(v.left + 24, cy - 26, v.right - 24, cy + 2), fBig_.Get(), C(kText), DWRITE_TEXT_ALIGNMENT_CENTER);
        if (fSmall_) {
            // 補足は長いので折り返す
            fSmall_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
            fSmall_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
            Txt(errorSub_, RectF(v.left + 40, cy + 8, v.right - 40, cy + 48), fSmall_.Get(), C(kText2), DWRITE_TEXT_ALIGNMENT_CENTER);
            fSmall_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            fSmall_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        const D2D1_RECT_F btn = RectF(cx - 60, cy + 58, cx + 60, cy + 92);
        FillAccent(RoundedRect(btn, 10, 10), 0.88f + 0.12f * Hov(H_RETRY));
        Ico(IC_REFRESH, RectF(btn.left + 20, btn.top, btn.left + 42, btn.bottom), fIconS_.Get(), C(0xFFFFFF));
        Txt(L"再試行", RectF(btn.left + 46, btn.top, btn.right - 8, btn.bottom), fBodyB_.Get(), C(0xFFFFFF));
        AddHot(btn, H_RETRY);
    } else {
        DrawSpinner(cx, cy - 16, 13, C(kAccent2));
        Txt(L"カメラを起動しています…", RectF(v.left, cy + 12, v.right, cy + 40), fBody_.Get(), C(kText2), DWRITE_TEXT_ALIGNMENT_CENTER);
    }
}

void App::DrawBottomBar(const Layout& L) {
    const D2D1_RECT_F b = L.bar;
    const float cy = (b.top + b.bottom) / 2;

    // メインボタン（一時停止 / 再開）
    const D2D1_RECT_F mb = RectF(L.W - 14 - 118, cy - 17, L.W - 14, cy + 17);
    {
        const bool enabled = mode_ == Mode::Live || mode_ == Mode::Paused;
        const bool paused = mode_ == Mode::Paused;
        const float hv = Hov(H_MAIN);
        if (paused) {
            FillAccent(RoundedRect(mb, 10, 10), 0.86f + 0.14f * hv);
        } else {
            rt_->FillRoundedRectangle(RoundedRect(mb, 10, 10), B(C(0xFFFFFF, 0.07f + 0.05f * hv)));
            rt_->DrawRoundedRectangle(RoundedRect(Inflate(mb, -0.5f), 10, 10), B(C(0xFFFFFF, 0.09f)), 1.f);
        }
        const std::wstring label = paused ? L"再開" : L"一時停止";
        const float lw = TextW(label, fBodyB_.Get());
        const float start = (mb.left + mb.right) / 2 - (lw + 22) / 2;
        const D2D1_COLOR_F col = paused ? C(0xFFFFFF) : C(enabled ? kText : kText3);
        Ico(paused ? IC_PLAY : IC_PAUSE, RectF(start - 2, mb.top, start + 18, mb.bottom), fIconS_.Get(), col);
        Txt(label, RectF(start + 22, mb.top, start + 26 + lw, mb.bottom), fBodyB_.Get(), col);
        if (enabled) AddHot(mb, H_MAIN);
    }

    // クリックで入力する単位
    const D2D1_RECT_F seg = RectF(mb.left - 12 - 112, cy - 16, mb.left - 12, cy + 16);
    DrawSegmented(seg, {{L"単語", H_UNIT_CHUNK}, {L"行", H_UNIT_LINE}}, settings_.unit == 1 ? H_UNIT_LINE : H_UNIT_CHUNK);

    // TOTP 自動モードの切り替え
    const D2D1_RECT_F tp = RectF(seg.left - 10 - 78, cy - 16, seg.left - 10, cy + 16);
    {
        const bool on = TotpOn();
        const float hv = Hov(H_TOTP);
        if (on) {
            rt_->FillRoundedRectangle(RoundedRect(tp, 9, 9), B(C(kGreen, 0.20f + 0.08f * hv)));
            rt_->DrawRoundedRectangle(RoundedRect(Inflate(tp, -0.5f), 9, 9), B(C(kGreen, 0.9f)), 1.f);
        } else {
            rt_->FillRoundedRectangle(RoundedRect(tp, 9, 9), B(C(0xFFFFFF, 0.06f + 0.05f * hv)));
        }
        Ico(IC_LOCK, RectF(tp.left + 7, tp.top, tp.left + 29, tp.bottom), fIconS_.Get(), C(on ? kGreen : kText2));
        Txt(L"TOTP", RectF(tp.left + 31, tp.top, tp.right - 6, tp.bottom), fSmallB_.Get(), C(on ? kText : kText2));
        AddHot(tp, H_TOTP);
    }

    // 入力先（いまフォーカスを持っているウィンドウ）
    float x = 14;
    {
        const std::wstring label = L"入力先";
        const float lw = TextW(label, fSmall_.Get());
        const float maxTitle = std::max(60.f, std::min(210.f, (tp.left - 14) * 0.34f));
        const float tw = std::min(TextW(targetTitle_, fSmallB_.Get()), maxTitle);
        const D2D1_RECT_F chip = RectF(x, cy - 16, x + 34 + lw + 8 + tw + 14, cy + 16);
        rt_->FillRoundedRectangle(RoundedRect(chip, 9, 9), B(C(targetBlocked_ ? kAmber : 0xFFFFFF, targetBlocked_ ? 0.12f : 0.05f)));
        Ico(targetBlocked_ ? IC_WARNING : IC_KEYBOARD, RectF(chip.left + 6, chip.top, chip.left + 32, chip.bottom), fIconS_.Get(),
            C(targetBlocked_ ? kAmber : kAccent2));
        Txt(label, RectF(chip.left + 34, chip.top, chip.left + 36 + lw, chip.bottom), fSmall_.Get(), C(kText3));
        Txt(targetTitle_, RectF(chip.left + 34 + lw + 8, chip.top, chip.right - 10, chip.bottom), fSmallB_.Get(),
            C(targetBlocked_ ? kAmber : kText));
        x = chip.right + 14;
    }

    // これから入力する文字列のプレビュー / 操作ヒント
    if (tp.left - 14 - x > 50) {
        bool hint = false;
        std::wstring p = targetBlocked_ && mode_ == Mode::Paused && hoverChunk_ < 0 && hoverLine_ < 0 && !bandActive_
                             ? (hint = true, std::wstring(L"管理者権限のウィンドウには入力できません"))
                             : PreviewText(hint);
        Txt(p, RectF(x, b.top, tp.left - 14, b.bottom), hint ? fSmall_.Get() : fBodyB_.Get(), C(hint ? kText3 : kText));
    }
}

void App::DrawToast(const Layout& L) {
    const float age = (float)(now_ - toastAt_);
    const float dur = 2.6f;
    if (age < 0 || age > dur || toast_.empty()) return;
    const float a = std::min(Clamp01(age / 0.16f), Clamp01((dur - age) / 0.3f));
    const float rise = (1.f - EaseOut(age / 0.22f)) * 8.f;
    const float tw = std::min(TextW(toast_, fBody_.Get()), L.W - 120);
    const float w = tw + 56, h = 38;
    const float cx = L.W / 2, y = L.video.bottom - 16 - h + rise;
    const D2D1_RECT_F rc = RectF(cx - w / 2, y, cx + w / 2, y + h);
    const uint32_t col = toastKind_ == 1 ? kGreen : toastKind_ == 2 ? kAmber : kAccent2;
    rt_->FillRoundedRectangle(RoundedRect(rc, 11, 11), B(C(0x1B1E2A, 0.97f * a)));
    rt_->DrawRoundedRectangle(RoundedRect(Inflate(rc, -0.5f), 11, 11), B(C(col, 0.55f * a)), 1.f);
    Ico(toastKind_ == 1 ? IC_CHECK : toastKind_ == 2 ? IC_WARNING : IC_INFO, RectF(rc.left + 10, rc.top, rc.left + 38, rc.bottom),
        fIconS_.Get(), C(col, a));
    Txt(toast_, RectF(rc.left + 40, rc.top, rc.right - 12, rc.bottom), fBody_.Get(), C(kText, a));
}

void App::DrawSettings(const Layout& L) {
    if (settingsT_ <= 0.001f) return;
    const float e = EaseOut(settingsT_);
    const D2D1_RECT_F area = RectF(0, L.title.bottom, L.W, L.H);
    rt_->FillRectangle(area, B(C(0x000000, 0.5f * e)));
    AddHot(area, H_SCRIM);

    const float pw = std::min(356.f, L.W - 60.f);
    const float px = L.W - pw * e;
    const D2D1_RECT_F panel = RectF(px, area.top, px + pw, area.bottom);
    panelRc_ = panel;
    rt_->FillRectangle(panel, B(C(kPanel)));
    rt_->DrawLine(Point2F(px + 0.5f, panel.top), Point2F(px + 0.5f, panel.bottom), B(C(0xFFFFFF, 0.09f)));
    AddHot(panel, H_PANEL);

    rt_->PushAxisAlignedClip(panel, D2D1_ANTIALIAS_MODE_ALIASED);
    hotClip_ = panel;
    hotClipOn_ = true;
    settingsViewH_ = panel.bottom - panel.top;
    settingsScroll_ = std::clamp(settingsScroll_, 0.f, std::max(0.f, settingsContentH_ - settingsViewH_));

    const float x0 = px + 20, x1 = px + pw - 20;
    float y = panel.top + 16 - settingsScroll_;

    auto header = [&](const std::wstring& s) {
        Txt(s, RectF(x0, y, x1, y + 20), fSmallB_.Get(), C(kText3));
        y += 26;
    };
    auto radio = [&](const wchar_t* glyph, const std::wstring& label, bool sel, int id) {
        const D2D1_RECT_F r = RectF(x0 - 8, y, x1 + 8, y + 34);
        const float hv = Hov(id);
        if (sel) rt_->FillRoundedRectangle(RoundedRect(r, 8, 8), B(C(kAccent1, 0.18f)));
        else if (hv > 0) rt_->FillRoundedRectangle(RoundedRect(r, 8, 8), B(C(0xFFFFFF, 0.05f * hv)));
        Ico(glyph, RectF(r.left + 8, r.top, r.left + 32, r.bottom), fIconS_.Get(), C(sel ? kText : kText2));
        Txt(label, RectF(r.left + 38, r.top, r.right - 34, r.bottom), fBody_.Get(), C(sel ? kText : kText2));
        if (sel) Ico(IC_CHECK, RectF(r.right - 32, r.top, r.right - 8, r.bottom), fIconS_.Get(), C(kAccent2));
        AddHot(r, id);
        y += 36;
    };
    auto toggle = [&](const std::wstring& label, const std::wstring& sub, bool on, int id) {
        const float rowH = sub.empty() ? 38.f : 52.f;
        const D2D1_RECT_F r = RectF(x0 - 8, y, x1 + 8, y + rowH);
        const float hv = Hov(id);
        if (hv > 0) rt_->FillRoundedRectangle(RoundedRect(r, 8, 8), B(C(0xFFFFFF, 0.04f * hv)));
        if (sub.empty()) {
            Txt(label, RectF(r.left + 8, r.top, r.right - 58, r.bottom), fBody_.Get(), C(kText));
        } else {
            Txt(label, RectF(r.left + 8, r.top + 6, r.right - 58, r.top + 28), fBody_.Get(), C(kText));
            Txt(sub, RectF(r.left + 8, r.top + 27, r.right - 58, r.top + 46), fSmall_.Get(), C(kText3));
        }
        const float t = Tog(id, on);
        const float cy = (r.top + r.bottom) / 2;
        const D2D1_RECT_F track = RectF(r.right - 8 - 40, cy - 11, r.right - 8, cy + 11);
        rt_->FillRoundedRectangle(RoundedRect(track, 11, 11), B(C(0xFFFFFF, 0.14f)));
        if (t > 0) FillAccent(RoundedRect(track, 11, 11), t);
        rt_->FillEllipse(Ellipse(Point2F(track.left + 11 + 18 * EaseOut(t), cy), 7.5f, 7.5f), B(C(0xFFFFFF)));
        AddHot(r, id);
        y += rowH + 2;
    };
    auto segRow = [&](const std::wstring& label, const std::vector<std::pair<std::wstring, int>>& items, int selId, float segW) {
        Txt(label, RectF(x0, y, x1 - segW - 8, y + 34), fBody_.Get(), C(kText));
        DrawSegmented(RectF(x1 - segW, y + 1, x1, y + 33), items, selId);
        y += 42;
    };

    // --- カメラ ---
    {
        header(L"カメラ");
        const D2D1_RECT_F rb = RectF(x1 - 20, y - 30, x1 + 6, y - 4);
        const float hv = Hov(H_REFRESH);
        if (hv > 0) rt_->FillRoundedRectangle(RoundedRect(rb, 7, 7), B(C(0xFFFFFF, 0.08f * hv)));
        Ico(IC_REFRESH, rb, fIconS_.Get(), C(kText2));
        AddHot(rb, H_REFRESH);
        if (cams_.empty()) {
            Txt(L"カメラが見つかりません", RectF(x0, y, x1, y + 30), fBody_.Get(), C(kText2));
            y += 34;
        }
        for (int i = 0; i < (int)cams_.size(); ++i) radio(IC_VIDEO, cams_[i].name, cmd_.image.empty() && i == curCam_, H_CAM_BASE + i);
    }
    y += 14;

    // --- 認識言語 ---
    header(L"認識する言語");
    radio(IC_GLOBE, L"自動（Windows の言語設定）", settings_.ocrLang.empty(), H_LANG_BASE);
    for (int i = 0; i < (int)langs_.size(); ++i) radio(IC_CHARS, langs_[i].name, settings_.ocrLang == langs_[i].tag, H_LANG_BASE + 1 + i);
    if (langs_.empty()) {
        Txt(L"OCR の言語パックがインストールされていません", RectF(x0, y, x1, y + 24), fSmall_.Get(), C(kAmber));
        y += 28;
    }
    y += 14;

    // --- 動作 ---
    header(L"動作");
    toggle(L"映像をぼかす", L"認識した文字のまわりだけ、はっきり表示します", settings_.blurVideo, H_TOG_BLUR);
    toggle(L"横向きの文字を自動で回転", L"スマホや書類を横向きにかざしても読み取ります", settings_.autoRotate, H_TOG_ROTATE);
    toggle(L"テキストを認識したら自動で一時停止", L"", settings_.autoPause, H_TOG_AUTOPAUSE);
    toggle(L"TOTP 自動モード", L"認証コード「123 456」を見つけたら 123456 を自動で入力", TotpOn(), H_TOG_TOTP);
    toggle(L"入力が終わったら自動で閉じる", L"", settings_.autoClose, H_TOG_AUTOCLOSE);
    toggle(L"閉じてもトレイに常駐する", L"オフにすると、閉じたあとホットキーで呼び出せません", settings_.stayInTray, H_TOG_TRAY);
    toggle(L"Windows の起動時に常駐を開始", L"", autoStart_, H_TOG_AUTOSTART);
    y += 14;

    // --- 入力 ---
    header(L"入力");
    segRow(L"行の区切り", {{L"Enter", H_NL_ENTER}, {L"スペース", H_NL_SPACE}, {L"つなげる", H_NL_NONE}}, H_NL_ENTER + settings_.newlineMode, 204);
    segRow(L"入力方式", {{L"Unicode", H_IM_UNICODE}, {L"キーストローク", H_IM_KEYS}}, settings_.keystrokeMode ? H_IM_KEYS : H_IM_UNICODE, 204);
    Txt(settings_.keystrokeMode ? L"実キーと同じ信号で送ります（RDP・仮想マシン向け）。IME はオフに"
                                : L"文字をそのまま送ります。IME の状態に影響されません",
        RectF(x0, y - 6, x1, y + 14), fSmall_.Get(), C(kText3));
    y += 30;

    // --- ホットキー ---
    header(L"表示 / 非表示のホットキー");
    {
        const D2D1_RECT_F r = RectF(x0, y, x1, y + 38);
        const float hv = Hov(H_HOTKEY);
        rt_->FillRoundedRectangle(RoundedRect(r, 9, 9), B(C(0xFFFFFF, 0.06f + 0.04f * hv)));
        if (recHotkey_) {
            accent_->SetStartPoint(Point2F(r.left, r.top));
            accent_->SetEndPoint(Point2F(r.right, r.bottom));
            accent_->SetOpacity(0.6f + 0.4f * (float)std::sin(now_ * 6.0) * 0.5f + 0.2f);
            rt_->DrawRoundedRectangle(RoundedRect(Inflate(r, -0.75f), 9, 9), accent_.Get(), 1.5f);
            Txt(L"キーを押してください（Esc で取消）", r, fBody_.Get(), C(kText), DWRITE_TEXT_ALIGNMENT_CENTER);
        } else {
            Txt(HotkeyText(settings_.hotkeyMods, settings_.hotkeyVk), r, fBodyB_.Get(), C(hotkeyOk_ ? kText : kAmber),
                DWRITE_TEXT_ALIGNMENT_CENTER);
        }
        AddHot(r, H_HOTKEY);
        y += 44;
        Txt(hotkeyOk_ || recHotkey_ ? L"クリックして変更できます" : L"他のアプリが使用中です。クリックして変更してください",
            RectF(x0, y, x1, y + 18), fSmall_.Get(), C(hotkeyOk_ || recHotkey_ ? kText3 : kAmber));
        y += 26;
    }

    y += 6;
    Txt(L"CameraKeyboard 1.0", RectF(x0, y, x1, y + 18), fSmall_.Get(), C(kText3));
    y += 30;

    settingsContentH_ = y + settingsScroll_ - panel.top;
    hotClipOn_ = false;
    rt_->PopAxisAlignedClip();

    // スクロールバー
    if (settingsContentH_ > settingsViewH_ + 1) {
        const float ratio = settingsViewH_ / settingsContentH_;
        const float th = std::max(28.f, settingsViewH_ * ratio);
        const float ty = panel.top + (settingsViewH_ - th) * (settingsScroll_ / (settingsContentH_ - settingsViewH_));
        rt_->FillRoundedRectangle(RoundedRect(RectF(panel.right - 6, ty + 3, panel.right - 3, ty + th - 3), 1.5f, 1.5f), B(C(0xFFFFFF, 0.18f)));
    }
}
