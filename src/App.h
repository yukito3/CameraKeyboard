#pragma once
#include "Camera.h"
#include "Common.h"
#include "Ocr.h"
#include "Settings.h"
#include "Typer.h"

#include <d2d1.h>
#include <dwrite.h>
#include <unordered_map>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

struct CmdLine {
    bool tray = false; // ウィンドウを出さずにトレイで待機
    bool once = false; // 1 回入力したら終了
    bool totp = false; // TOTP 自動モードで開く
    std::wstring image, camera, log;
};

enum class Mode { Hidden, Starting, Live, Paused, Error };

// クリックできる領域の ID
enum HotId : int {
    H_NONE = 0,
    H_CLOSE,
    H_SETTINGS,
    H_CAMPILL,
    H_MAIN,
    H_UNIT_CHUNK,
    H_UNIT_LINE,
    H_TOTP,
    H_RETRY,
    H_ZOOMRESET,
    H_BLUR,
    H_SCRIM,
    H_PANEL,
    H_REFRESH,
    H_TOG_AUTOPAUSE,
    H_TOG_AUTOCLOSE,
    H_TOG_TRAY,
    H_TOG_AUTOSTART,
    H_TOG_TOTP,
    H_TOG_TOTP_ENTER,
    H_TOG_BLUR,
    H_TOG_ROTATE,
    H_TOG_ZOOM,
    H_ROTATE,
    H_NL_ENTER,
    H_NL_SPACE,
    H_NL_NONE,
    H_IM_UNICODE,
    H_IM_KEYS,
    H_HOTKEY,
    H_CAM_BASE = 1000,
    H_LANG_BASE = 2000,
};

struct Hot {
    D2D1_RECT_F rc;
    int id;
};

// OCR の 1 単語（日本語ではほぼ 1 文字）
struct WordBox {
    int line = 0;
    D2D1_RECT_F rc{};
    std::wstring text;
    bool spaceBefore = false; // 前の単語との間に空白を入れるか
    float gap = 0;            // 前の単語との間隔（文字の大きさに対する比）
};

// 連続する単語のまとまり（行、またはクリック単位の「単語」）
struct Span {
    int first = 0, count = 0, line = 0;
    D2D1_RECT_F rc{};
    bool totp = false; // 「123 456」形式の認証コード（TOTP モードのときだけ立つ）
    std::wstring code; // totp のとき、空白を除いた 6 桁
};

// 認識結果をクリックしやすい単位にまとめたもの
struct TextModel {
    std::vector<WordBox> words;
    std::vector<Span> lines, chunks;
};

// 直前の認識結果との照合用（どの文字がどこに読めたか）
struct WordSig {
    std::wstring text;
    float cx = 0, cy = 0, h = 0;
};

struct Layout {
    float W = 0, H = 0;
    D2D1_RECT_F title{}, video{}, bar{};
};

inline bool PtIn(const D2D1_RECT_F& r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }

class App {
public:
    bool Init(HINSTANCE hi, const CmdLine& cmd);
    int Run();
    void Shutdown();

    static App* self;

private:
    // ---- App.cpp ----
    static LRESULT CALLBACK MainProc(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK TrayProc(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK KeyboardHook(int, WPARAM, LPARAM);
    static void CALLBACK WinEventProc(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);
    LRESULT OnMain(HWND, UINT, WPARAM, LPARAM);
    LRESULT OnTray(HWND, UINT, WPARAM, LPARAM);

    void Show();
    void Hide();
    void Quit();
    void CloseAction();
    void Toggle();
    void PlaceWindow();
    void SaveWindowRect();

    void StartCamera(bool resuming = false);
    void OnFrame(WPARAM session);
    void OnCameraEvent(WPARAM session, CameraEvent* ev);
    void OnOcrDone(OcrDone* done);
    void OnTyped(size_t count);
    void PauseOn(const FramePtr& frame, const OcrResult* result);
    void Resume();
    void RequestOcrForFrozen();
    bool UpdateSteadiness(const OcrResult& r, double t);
    void SetRotation(int rot);
    void RotateBy90();
    void HandleTotpLive(const OcrDone& d, double t);
    bool TotpOn() const { return settings_.totpMode || sessionTotp_; }
    void SetTotp(bool on);
    const Span* ClickTarget() const;
    std::wstring TypeTextOf(const Span& s) const;
    void TypeSpan(const Span& s);

    void BuildTextModel(const OcrResult& r);
    void ResetText();
    std::vector<D2D1_RECT_F> RevealRects(bool forZoom = false) const;
    bool IsStrayLine(size_t i) const;
    void ZoomToText();
    std::wstring SpanText(const Span& s) const;
    std::wstring SelectionText() const;
    void TypeText(const std::wstring& text, std::vector<char> mask);

    void Tick();
    bool PollForeground();
    void Invalidate();
    void Toast(const std::wstring& text, int kind);
    bool ToggleState(int id) const;

    void OnMouseMove(float x, float y);
    void OnLButtonDown(float x, float y);
    void OnLButtonUp(float x, float y);
    void OnRButtonDown(float x, float y);
    void OnRButtonUp(float x, float y);
    void OnWheel(float x, float y, int delta);
    void OnClick(int id);
    HCURSOR PickCursor();
    int HitHot(float x, float y) const;
    int EdgeAt(float x, float y) const;
    void UpdateTextHover();
    void UpdateBandSelection();

    void AddTrayIcon();
    void RemoveTrayIcon();
    void PromoteTrayIconSoon();
    void ShowTrayMenu(int x, int y);
    bool RegisterAppHotkey();
    void InstallKeyboardHook();
    void UninstallKeyboardHook();
    void BeginHotkeyRec();
    void EndHotkeyRec();
    void OnHotkeyRecorded(UINT mods, UINT vk);
    void OpenSettings(bool open);

    Layout ComputeLayout() const;
    void UpdateView(const Layout& L);
    D2D1_POINT_2F ImgToScr(float ix, float iy) const;
    D2D1_POINT_2F ScrToImg(float sx, float sy) const;
    D2D1_RECT_F ImgRectToScr(const D2D1_RECT_F& r) const;
    std::wstring CurrentCameraName() const;
    std::wstring PreviewText(bool& hint) const;

    // ---- Render.cpp ----
    void CreateFormats();
    bool EnsureTarget();
    void DiscardTarget();
    void Paint();
    void DrawTitleBar(const Layout& L);
    void DrawVideo(const Layout& L);
    void DrawLiveOverlay(const D2D1_RECT_F& v);
    void DrawPausedOverlay(const D2D1_RECT_F& v);
    void DrawVideoChips(const D2D1_RECT_F& v);
    void DrawPlaceholder(const D2D1_RECT_F& v);
    void DrawBottomBar(const Layout& L);
    void DrawSettings(const Layout& L);
    void DrawToast(const Layout& L);
    void DrawSegmented(const D2D1_RECT_F& rc, const std::vector<std::pair<std::wstring, int>>& items, int selId);
    void DrawSpinner(float cx, float cy, float r, D2D1_COLOR_F col);
    float DrawChip(float x, float y, const wchar_t* icon, D2D1_COLOR_F iconCol, bool spinner, const std::wstring& bold,
                   const std::wstring& text, int hotId, bool alignRight);
    ID2D1SolidColorBrush* B(D2D1_COLOR_F c);
    void FillAccent(const D2D1_ROUNDED_RECT& rr, float opacity);
    void Txt(const std::wstring& s, const D2D1_RECT_F& rc, IDWriteTextFormat* f, D2D1_COLOR_F col,
             DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING);
    void Ico(const wchar_t* glyph, const D2D1_RECT_F& rc, IDWriteTextFormat* f, D2D1_COLOR_F col);
    float TextW(const std::wstring& s, IDWriteTextFormat* f);
    void AddHot(const D2D1_RECT_F& rc, int id);
    float Hov(int id) const;
    float Tog(int id, bool state);

    // ---- state ----
    HINSTANCE hi_ = nullptr;
    CmdLine cmd_;
    Settings settings_;
    HWND hwnd_ = nullptr, hwndTray_ = nullptr;
    float dpi_ = 96.f;

    ComPtr<ID2D1Factory> d2d_;
    ComPtr<IDWriteFactory> dw_;
    ComPtr<ID2D1HwndRenderTarget> rt_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<ID2D1LinearGradientBrush> accent_;
    ComPtr<ID2D1Bitmap> videoBmp_;
    ComPtr<ID2D1Bitmap> blurBmp_; // ぼかし表示用の小さな画像
    bool probePending_ = false; // 向きの試行中
    double nextProbeAt_ = 0;    // 次に向きを試してよい時刻
    bool autoRotated_ = false;  // 今の回転は自動で決めたもの
    int probeVote_ = -1;        // 直前の試行で勝った向き（2 回続けて同じなら回す）
    double sidewaysSince_ = 0;  // 横向きの文字が見え始めた時刻（0 = 見えていない）
    double probeVoteAt_ = 0;
    double lastGoodReadAt_ = 0; // 回したあと最後に文字が読めた時刻
    bool blurPeek_ = false;       // 映像右上のボタンで一時的にぼかしを外している（ウィンドウを閉じると戻る）
    bool BlurOn() const { return settings_.blurVideo && !blurPeek_; }
    std::vector<float> blurA_, blurB_;
    std::vector<uint8_t> blurPx_;
    ComPtr<IDWriteTextFormat> fTitle_, fBody_, fBodyB_, fSmall_, fSmallB_, fBig_, fIcon_, fIconS_, fIconXS_, fIconL_;

    Camera camera_;
    OcrService ocr_;
    Typer typer_;
    std::vector<CameraInfo> cams_;
    int curCam_ = -1;
    std::vector<OcrLang> langs_;
    std::wstring camInfo_;

    Mode mode_ = Mode::Hidden;
    std::wstring errorMsg_, errorSub_;
    FramePtr shown_, frozen_;
    bool bmpDirty_ = false;
    bool ocrPending_ = false;
    bool ocrErrorShown_ = false;
    double lastOcrSubmit_ = 0, resumeAt_ = 0, pauseAt_ = -10;
    std::vector<D2D1_RECT_F> tentative_; // ライブ中に見つけたテキスト行（画像座標）
    double tentativeAt_ = -10;
    std::vector<WordSig> prevSig_;   // 1 つ前の認識結果
    std::vector<WordSig> pausedSig_; // いま止めている映像の文字
    std::vector<WordSig> ignoreSig_; // 再開後、これと同じ文字では自動停止しない
    bool ignoringSame_ = false;
    double prevSigAt_ = -10;

    // TOTP 自動モード
    bool sessionTotp_ = false;               // --totp で開いたセッション
    OcrResult frozenResult_;                 // 止めている映像の認識結果（モード切り替え時に作り直すため）
    bool haveFrozenResult_ = false;
    std::vector<std::wstring> prevCodes_;    // 1 つ前の認識で見つけたコード
    std::vector<std::wstring> ignoredCodes_; // 再開後、これと同じコードでは自動入力しない
    double prevCodesAt_ = -10;
    bool totpRepeat_ = false;                // 入力済みのコードが映ったまま
    bool typedWasTotp_ = false;
    int lastOcrChars_ = 0;

    std::vector<WordBox> words_;
    std::vector<Span> lines_, chunks_;
    int hoverChunk_ = -1, hoverLine_ = -1;
    std::vector<char> sel_, typedSel_;
    double typedAt_ = -10;
    bool typing_ = false;

    float zoom_ = 1.f, panX_ = 0, panY_ = 0;
    // 文字の範囲への自動ズーム（止めたときに滑らかに寄る）
    bool zoomAnim_ = false;
    double zoomAnimAt_ = 0;
    float zoomFrom_ = 1.f, zoomTo_ = 1.f, panFromX_ = 0, panFromY_ = 0, panToX_ = 0, panToY_ = 0;
    struct {
        float s = 1, cx = 0, cy = 0;
    } view_;
    D2D1_RECT_F videoRc_{};

    enum class Drag { None, Window, Resize, Band, Pan } drag_ = Drag::None;
    POINT dragOff_{}, dragStartPt_{};
    RECT dragStartRc_{};
    int resizeEdges_ = 0;
    D2D1_POINT_2F mouse_{-1, -1}, bandStart_{}, bandCur_{}, panLast_{};
    bool bandActive_ = false, panMoved_ = false, mouseIn_ = false;
    std::vector<Hot> hots_;
    D2D1_RECT_F hotClip_{};
    bool hotClipOn_ = false;
    int hotHover_ = 0, pressed_ = 0;
    std::unordered_map<int, float> hov_, tog_;

    bool settingsOpen_ = false;
    float settingsT_ = 0, settingsScroll_ = 0, settingsContentH_ = 0, settingsViewH_ = 0;
    D2D1_RECT_F panelRc_{};
    bool recHotkey_ = false;
    bool hotkeyDown_ = false;
    int promoteTries_ = 0;
    HHOOK hook_ = nullptr;
    HWINEVENTHOOK fgHook_ = nullptr;
    bool autoStart_ = false;
    bool hotkeyOk_ = true;

    std::wstring toast_;
    int toastKind_ = 0; // 0: 情報, 1: 成功, 2: 警告
    double toastAt_ = -10;

    double now_ = 0, lastTick_ = 0, animUntil_ = 0, lastFgPoll_ = 0;
    HWND lastFg_ = nullptr;
    std::wstring targetTitle_;
    bool targetBlocked_ = false, selfElevated_ = false;
    bool sessionOnce_ = false, exitOnClose_ = false, pendingClose_ = false;
    double closeAt_ = 0;
    bool quitting_ = false;
};

double NowSec();
std::wstring HotkeyText(UINT mods, UINT vk);
