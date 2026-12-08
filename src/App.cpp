#include "App.h"
#include "resource.h"

#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

using namespace D2D1;

App* App::self = nullptr;
const wchar_t* const kTrayClass = L"CameraKeyboard.Tray";

namespace {

const wchar_t* const kMainClass = L"CameraKeyboard.Main";
const UINT kTrayUid = 1;
const int kHotkeyId = 1;
const UINT_PTR kTimer = 1;
const UINT_PTR kPromoteTimer = 2;
const UINT_PTR kRehookTimer = 3;
const double kResumeGrace = 1.2; // 再開してから自動一時停止が再び有効になるまでの秒数
const double kSidewaysHold = 2.5; // 横向きの文字が見えてから、向きが決まるのを待つ最長の秒数
const float kMinW = 640, kMinH = 440;
UINT g_taskbarCreated = 0;

enum { CMD_TOGGLE = 1, CMD_SETTINGS, CMD_EXIT };

float Approach(float v, float target, float step) {
    if (v < target) return std::min(target, v + step);
    if (v > target) return std::max(target, v - step);
    return v;
}

bool IsWindows11() {
    using Fn = LONG(WINAPI*)(OSVERSIONINFOW*);
    auto fn = (Fn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    OSVERSIONINFOW v{sizeof(v)};
    return fn && fn(&v) == 0 && v.dwBuildNumber >= 22000;
}

bool IsElevated(HANDLE process) {
    HANDLE token = nullptr;
    bool elevated = false;
    if (OpenProcessToken(process, TOKEN_QUERY, &token)) {
        TOKEN_ELEVATION e{};
        DWORD n = 0;
        if (GetTokenInformation(token, TokenElevation, &e, sizeof(e), &n)) elevated = e.TokenIsElevated != 0;
        CloseHandle(token);
    }
    return elevated;
}

// 管理者権限のウィンドウには、通常権限のプロセスから入力を送れない（UIPI）。
bool IsElevatedPid(DWORD pid) {
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return GetLastError() == ERROR_ACCESS_DENIED;
    bool e = IsElevated(p);
    CloseHandle(p);
    return e;
}

// 前後に空白を入れずに続けて書く文字（かな・漢字・全角記号など）
bool IsCjk(wchar_t c) {
    return (c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xAC00 && c <= 0xD7AF) || (c >= 0xF900 && c <= 0xFAFF) ||
           (c >= 0xFF00 && c <= 0xFFEF) || (c >= 0xD840 && c <= 0xD87F) || (c >= 0xDC00 && c <= 0xDFFF);
}

bool IsCjkLanguage(const std::wstring& tag) {
    return tag.rfind(L"ja", 0) == 0 || tag.rfind(L"zh", 0) == 0 || tag.rfind(L"ko", 0) == 0;
}

bool IsKatakana(wchar_t c) { return c >= 0x30A1 && c <= 0x30FF; }
bool IsKanji(wchar_t c) { return (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0x3400 && c <= 0x4DBF); }

// 日本語 OCR の定番の読み違いを直す。形がそっくりな漢字とカタカナ（工/エ、力/カ、口/ロ …）、
// 長音「ー」とハイフン・漢数字の一。誤って本物の漢字を書き換えないよう、
// カタカナ語の中か先頭にあるときだけ置き換える。t は 1 行ぶんの単語（和文はほぼ 1 文字ずつ）。
void FixKatakanaLookalikes(std::vector<std::wstring>& t) {
    static const wchar_t kFrom[] = L"工力口二八夕卜";
    static const wchar_t kTo[] = L"エカロニハタト";
    const int n = (int)t.size();
    for (int i = 0; i < n; ++i) {
        if (t[i].size() != 1) continue;
        const wchar_t prev = i > 0 ? t[i - 1].back() : 0;
        const wchar_t next = i + 1 < n ? t[i + 1].front() : 0;
        wchar_t& c = t[i][0];
        if (c == L'-') {
            if (IsKatakana(prev) && (!next || IsCjk(next))) c = L'ー'; // 「タイプ-A」のような本物のハイフンは残す
        } else if (c == L'一') {
            if (IsKatakana(prev) && !IsKanji(next)) c = L'ー'; // 「カード一覧」は残す
        } else if (const wchar_t* p = wcschr(kFrom, c)) {
            const bool inside = IsKatakana(prev) && IsKatakana(next);
            const bool initial = !IsCjk(prev) && IsKatakana(next);
            if (inside || initial) c = kTo[p - kFrom];
        }
    }
}

// 全角の閉じ記号の後ろ・開き記号の前は、字面の余白が広いだけで空白ではない
bool IsCjkClosing(wchar_t c) { return c && wcschr(L"、。，．）」』】〕！？：；", c) != nullptr; }
bool IsCjkOpening(wchar_t c) { return c && wcschr(L"（「『【〔", c) != nullptr; }

// 「.」「:」のような細い記号だけの単語は、字面が小さいぶん両側の間隔が広く測られる
bool IsNarrowPunct(const std::wstring& s) {
    for (wchar_t c : s)
        if (!wcschr(L".,:;'`!|-_", c)) return false;
    return !s.empty();
}

// 隣り合う 2 つの単語の間に空白を入れるかどうか。gap は文字の大きさに対する間隔の比。
//
// 日本語などの OCR エンジンは、かな・漢字を 1 文字ずつ、等幅フォントの英数字を数文字ずつに
// 割って返すうえ、行のテキストは全単語の間に空白を入れてくるので、間隔から推定するしかない。
// しきい値は、プロポーショナル / 等幅フォントで描いたサンプルを実測して決めた。
bool NeedSpace(const std::wstring& prev, const std::wstring& cur, float gap, bool cjkEngine) {
    const wchar_t a = prev.back(), b = cur.front();
    const bool aCjk = IsCjk(a), bCjk = IsCjk(b);
    if (!cjkEngine && !aCjk && !bCjk) return true; // 欧文エンジンの単語区切りはそのまま信用する
    if (IsNarrowPunct(prev) || IsNarrowPunct(cur)) gap -= 0.25f;
    if (aCjk || bCjk) {
        if (IsCjkClosing(a) || IsCjkOpening(b)) return false;
        return gap > (aCjk && bCjk ? 0.7f : 0.38f); // 和文同士は全角空白ぶん、和欧の境目は半角空白ぶん
    }
    if (gap < 0.25f) return false;
    if (gap >= 0.42f) return true;
    return prev.size() >= 3 && cur.size() >= 3; // 微妙な間隔: 細切れの断片同士ならつなぐ
}

std::wstring Lower(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
}

std::vector<WordSig> MakeSig(const OcrResult& r) {
    std::vector<WordSig> sig;
    for (const auto& line : r.lines)
        for (const auto& w : line.words) sig.push_back({w.text, w.x + w.w / 2, w.y + w.h / 2, w.h});
    return sig;
}

// 同じ文字がほぼ同じ位置にあるか（手ぶれ程度のずれは許す）
bool SigContains(const std::vector<WordSig>& sig, const WordSig& c) {
    const float tol = c.h * 0.5f;
    for (const auto& p : sig)
        if (std::fabs(p.cx - c.cx) < tol && std::fabs(p.cy - c.cy) < tol && p.text == c.text) return true;
    return false;
}

void Union(D2D1_RECT_F& a, const D2D1_RECT_F& b) {
    a.left = std::min(a.left, b.left);
    a.top = std::min(a.top, b.top);
    a.right = std::max(a.right, b.right);
    a.bottom = std::max(a.bottom, b.bottom);
}

// ---- TOTP（認証アプリの 6 桁コード） ----

// 数字、または数字の読み違いとしてよくある文字なら、対応する数字を返す（どちらでもなければ 0）。
// hard には本物の数字（全角を含む）だったかどうかが入る。
// 認証コードを探しているときは数字のはずなので、形の似た文字は数字に寄せて読む。
wchar_t DigitLike(wchar_t c, bool& hard) {
    hard = true;
    if (c >= L'0' && c <= L'9') return c;
    if (c >= 0xFF10 && c <= 0xFF19) return (wchar_t)(L'0' + (c - 0xFF10));
    hard = false;
    if (!c) return 0;
    if (wcschr(L"oOｏＯ○〇◯", c)) return L'0';
    if (wcschr(L"lIi|\\ｌＩｉ｜＼丨", c)) return L'1';
    if (wcschr(L"ZzＺｚ", c)) return L'2';
    if (wcschr(L"SsＳｓ", c)) return L'5';
    if (wcschr(L"BＢ", c)) return L'8';
    return 0;
}

// s の全文字が数字（または数字の読み違い）なら、数字に直して digits に足す。hardCount には本物の数字の個数を足す。
bool DigitWord(const std::wstring& s, std::wstring& digits, int& hardCount) {
    std::wstring d;
    int hard = 0;
    for (wchar_t c : s) {
        bool h = false;
        const wchar_t v = DigitLike(c, h);
        if (!v) return false;
        d += v;
        hard += h ? 1 : 0;
    }
    if (d.empty()) return false;
    digits += d;
    hardCount += hard;
    return true;
}

// 映像の画素を見て、rc の中の文字列が「かたまり + すき間 + かたまり」になっているか調べる。
//
// OCR は、桁の間の空白が狭いと「035 145」を 1 語の「035145」として返すことがある（実機の Google
// Authenticator で確認。同じ画面でも縮尺が少し違うだけで結果が変わる）。そのときは文字の位置が分からない
// ので、列ごとに文字の画素があるかを数え、中央付近にほかより明らかに広い空白の列があるかで判定する。
bool HasMiddleGap(const Frame& f, const D2D1_RECT_F& rc) {
    const int x0 = std::clamp((int)std::floor(rc.left), 0, f.w), x1 = std::clamp((int)std::ceil(rc.right), 0, f.w);
    const int y0 = std::clamp((int)std::floor(rc.top), 0, f.h), y1 = std::clamp((int)std::ceil(rc.bottom), 0, f.h);
    const int bw = x1 - x0, bh = y1 - y0;
    if (bw < 24 || bh < 8) return false;
    auto luma = [&f](int x, int y) {
        const uint8_t* p = f.px.data() + ((size_t)y * f.w + x) * 4;
        return (p[0] + p[1] * 2 + p[2]) / 4;
    };
    // 文字と背景を分けるしきい値（大津の方法）
    int hist[256] = {};
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) hist[luma(x, y)]++;
    const double total = (double)bw * bh;
    double sumAll = 0;
    for (int i = 0; i < 256; ++i) sumAll += (double)i * hist[i];
    double sumLow = 0, countLow = 0, best = -1;
    int thr = 127;
    for (int t = 0; t < 256; ++t) {
        countLow += hist[t];
        sumLow += (double)t * hist[t];
        const double countHigh = total - countLow;
        if (countLow == 0 || countHigh == 0) continue;
        const double diff = sumLow / countLow - (sumAll - sumLow) / countHigh;
        const double between = countLow * countHigh * diff * diff;
        if (between > best) {
            best = between;
            thr = t;
        }
    }
    double bright = 0;
    for (int i = thr + 1; i < 256; ++i) bright += hist[i];
    const bool inkIsBright = bright < total / 2; // 文字は面積の小さい側（暗い背景に明るい文字、またはその逆）
    // 列ごとに文字の画素を数え、ほぼ空の列が続く区間（すき間）を集める
    const int minInk = std::max(1, bh * 8 / 100);
    std::vector<char> ink(bw, 0);
    for (int x = 0; x < bw; ++x) {
        int n = 0;
        for (int y = y0; y < y1; ++y) n += (luma(x0 + x, y) > thr) == inkIsBright ? 1 : 0;
        ink[x] = n > minInk;
    }
    int first = 0, last = bw - 1;
    while (first < bw && !ink[first]) ++first;
    while (last > first && !ink[last]) --last;
    if (last - first < 16) return false;
    int widest = 0, widestAt = 0, second = 0;
    for (int x = first; x <= last;) {
        if (ink[x]) {
            ++x;
            continue;
        }
        int e = x;
        while (e <= last && !ink[e]) ++e;
        const int len = e - x;
        if (len > widest) {
            second = widest;
            widest = len;
            widestAt = x;
        } else if (len > second) {
            second = len;
        }
        x = e;
    }
    // 3 桁目と 4 桁目の間は全体のほぼ中央に来る（2 桁目の後ろなら 1/3、4 桁目の後ろなら 2/3 あたり）
    const float center = (widestAt + widest / 2.f - first) / (float)(last - first);
    const bool ok = widest >= bh * 0.15f && widest >= second * 1.6f + 1 && center > 0.38f && center < 0.62f;
    Log(L"totp gap check: box=%dx%d widest=%d second=%d center=%.2f -> %d", bw, bh, widest, second, center, ok);
    return ok;
}

// 数字だけが 6 桁並んだ単語の列 [i, j) が「3 桁 + すき間 + 3 桁」になっているか。
bool SplitsThreeThree(const TextModel& m, int i, int j, const Frame* frame) {
    int chars = 0, mid = -1;
    float midGap = 0, otherGap = 0;
    for (int k = i; k < j; ++k) {
        if (k > i) {
            if (chars == 3) {
                mid = k;
                midGap = m.words[k].gap;
            } else {
                otherGap = std::max(otherGap, m.words[k].gap);
            }
        }
        chars += (int)m.words[k].text.size();
    }
    // OCR が 3 桁ずつに分けて返した: その境目がほかの境目より広く空いていること
    if (mid >= 0) return midGap >= 0.2f && midGap > otherGap * 1.4f;
    // 3 桁目の後ろで分かれていない（6 桁を 1 語にまとめられた）: 画素で確かめる
    if (!frame) return false;
    D2D1_RECT_F rc = m.words[i].rc;
    for (int k = i + 1; k < j; ++k) Union(rc, m.words[k].rc);
    return HasMiddleGap(*frame, rc);
}

// 「123 456」形式の認証コードを見つけて、1 つのかたまりにまとめる。
//
// 行の中で、数字だけの単語が続く範囲を取り出し、合計がちょうど 6 桁で 3 桁目の後ろにすき間があるものを
// コードとみなす。範囲は空白をまたいで取るので、「090 123 4567」や「123 456 789」は 6 桁にならず対象外になる。
// 「O」と「0」のような読み違いは数字として扱うが、6 文字のうち 4 文字以上は本物の数字であること
// （「ISO 100」のような「英字 3 文字 + 数字 3 桁」を拾わないため）。
void MergeTotp(TextModel& m, const Frame* frame) {
    struct Run {
        int first, end;
        std::wstring code;
    };
    std::vector<Run> runs;
    for (const Span& line : m.lines) {
        const int lineEnd = line.first + line.count;
        for (int i = line.first; i < lineEnd;) {
            std::wstring code;
            int hard = 0;
            if (!DigitWord(m.words[i].text, code, hard)) {
                ++i;
                continue;
            }
            int j = i + 1;
            while (j < lineEnd && DigitWord(m.words[j].text, code, hard)) ++j;
            // 前後は行の端か空白で区切られていること（「ABC123 456」の一部を拾わない）
            const bool clean = (i == line.first || m.words[i].spaceBefore) && (j == lineEnd || m.words[j].spaceBefore);
            if (clean && code.size() == 6 && hard >= 4 && SplitsThreeThree(m, i, j, frame)) runs.push_back({i, j, code});
            i = j;
        }
    }
    if (runs.empty()) return;

    // コードに含まれる「単語」を 1 つにまとめ直す
    std::vector<Span> out;
    size_t r = 0;
    for (const Span& c : m.chunks) {
        while (r < runs.size() && runs[r].end <= c.first) ++r;
        if (r < runs.size() && c.first >= runs[r].first) {
            if (c.first == runs[r].first) {
                Span s;
                s.first = runs[r].first;
                s.count = runs[r].end - runs[r].first;
                s.line = c.line;
                s.rc = m.words[s.first].rc;
                for (int k = s.first + 1; k < runs[r].end; ++k) Union(s.rc, m.words[k].rc);
                s.totp = true;
                s.code = runs[r].code;
                out.push_back(s);
            }
            continue;
        }
        out.push_back(c);
    }
    m.chunks = std::move(out);
}

// OCR の結果を、行と「単語」（空白で区切られたかたまり）にまとめる。
// frame は認証コードの判定で画素を見るために使う（totp のときだけ）。
TextModel MakeTextModel(const OcrResult& r, bool totp, const Frame* frame) {
    TextModel m;
    const bool cjkEngine = IsCjkLanguage(r.lang);
    for (size_t li = 0; li < r.lines.size(); ++li) {
        const auto& ws = r.lines[li].words;
        if (ws.empty()) continue;
        const int n = (int)ws.size();
        // 縦書きの行は進行方向が上下になる
        bool vertical = false;
        if (n > 1) {
            float dx = std::fabs((ws[n - 1].x + ws[n - 1].w / 2) - (ws[0].x + ws[0].w / 2));
            float dy = std::fabs((ws[n - 1].y + ws[n - 1].h / 2) - (ws[0].y + ws[0].h / 2));
            vertical = dy > dx;
        }
        std::vector<float> sizes;
        for (const auto& w : ws) sizes.push_back(vertical ? w.w : w.h);
        std::nth_element(sizes.begin(), sizes.begin() + sizes.size() / 2, sizes.end());
        const float ref = std::max(1.f, sizes[sizes.size() / 2]); // 文字の大きさの目安

        std::vector<std::wstring> texts;
        for (const auto& w : ws) texts.push_back(w.text);
        if (r.lang.rfind(L"ja", 0) == 0) FixKatakanaLookalikes(texts);

        Span line;
        line.first = (int)m.words.size();
        line.count = n;
        line.line = (int)m.lines.size();
        line.rc = RectF(1e9f, 1e9f, -1e9f, -1e9f);
        Span chunk{};
        for (int i = 0; i < n; ++i) {
            const auto& w = ws[i];
            WordBox wb;
            wb.line = line.line;
            wb.rc = RectF(w.x, w.y, w.x + w.w, w.y + w.h);
            wb.text = texts[i];
            if (i > 0) {
                const auto& p = ws[i - 1];
                const float gap = vertical ? w.y - (p.y + p.h) : w.x - (p.x + p.w);
                wb.gap = gap / ref;
                wb.spaceBefore = NeedSpace(texts[i - 1], texts[i], wb.gap, cjkEngine);
            }
            if (i == 0 || wb.spaceBefore) {
                if (chunk.count) m.chunks.push_back(chunk);
                chunk = Span{(int)m.words.size(), 0, line.line, wb.rc};
            }
            chunk.count++;
            Union(chunk.rc, wb.rc);
            Union(line.rc, wb.rc);
            m.words.push_back(std::move(wb));
        }
        if (chunk.count) m.chunks.push_back(chunk);
        m.lines.push_back(line);
    }
    if (totp) MergeTotp(m, frame);
    return m;
}

// ---- トレイアイコン ----

// Windows 11 は新しいトレイアイコンを「隠れているアイコン」側に入れるので、初めて使うと見つけられない。
// ユーザーがまだ表示 / 非表示を決めていない（IsPromoted が無い）ときに限り、タスクバーへ出す設定にする。
// 一度でもユーザーが隠したら値が残るので、それ以降は触らない。
// 戻り値: 1 = 設定を書いた、0 = 何もしなくてよい、-1 = エクスプローラーがまだ項目を作っていない
int PromoteTrayIcon() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const wchar_t* file = wcsrchr(exe, L'\\');
    const std::wstring tail = Lower(file ? file : exe); // 保存される形式が環境で違うのでファイル名で照合する
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\NotifyIconSettings", 0, KEY_READ, &root) != ERROR_SUCCESS)
        return 0; // Windows 10 など、この仕組みが無い環境
    int result = -1;
    for (DWORD i = 0;; ++i) {
        wchar_t name[128];
        DWORD n = 128;
        if (RegEnumKeyExW(root, i, name, &n, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        HKEY key = nullptr;
        if (RegOpenKeyExW(root, name, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &key) != ERROR_SUCCESS) continue;
        wchar_t path[1024];
        DWORD cb = sizeof(path);
        if (RegGetValueW(key, nullptr, L"ExecutablePath", RRF_RT_REG_SZ, nullptr, path, &cb) == ERROR_SUCCESS) {
            const std::wstring p = Lower(path);
            if (p.size() >= tail.size() && p.compare(p.size() - tail.size(), tail.size(), tail) == 0) {
                result = std::max(result, 0);
                DWORD v = 0, cbv = sizeof(v);
                if (RegGetValueW(key, nullptr, L"IsPromoted", RRF_RT_REG_DWORD, nullptr, &v, &cbv) == ERROR_FILE_NOT_FOUND) {
                    v = 1;
                    if (RegSetValueExW(key, L"IsPromoted", 0, REG_DWORD, (const BYTE*)&v, sizeof(v)) == ERROR_SUCCESS) result = 1;
                }
            }
        }
        RegCloseKey(key);
    }
    RegCloseKey(root);
    return result;
}

} // namespace

double NowSec() {
    static const double freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return (double)f.QuadPart;
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / freq;
}

std::wstring HotkeyText(UINT mods, UINT vk) {
    std::wstring s;
    if (mods & MOD_CONTROL) s += L"Ctrl + ";
    if (mods & MOD_ALT) s += L"Alt + ";
    if (mods & MOD_SHIFT) s += L"Shift + ";
    if (mods & MOD_WIN) s += L"Win + ";
    wchar_t name[64] = {};
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) {
        name[0] = (wchar_t)vk;
    } else if (vk >= VK_F1 && vk <= VK_F24) {
        swprintf_s(name, L"F%u", vk - VK_F1 + 1);
    } else {
        LONG lp = (LONG)(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) << 16);
        switch (vk) {
        case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT:
        case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN:
            lp |= 1 << 24; // 拡張キー
            break;
        }
        if (!GetKeyNameTextW(lp, name, 64)) swprintf_s(name, L"0x%02X", vk);
    }
    return s + name;
}

// ---------------------------------------------------------------------------
// 起動・終了
// ---------------------------------------------------------------------------

bool App::Init(HINSTANCE hi, const CmdLine& cmd) {
    self = this;
    hi_ = hi;
    cmd_ = cmd;
    settings_.Load();
    sessionOnce_ = exitOnClose_ = cmd.once;
    sessionTotp_ = cmd.totp;
    autoStart_ = Settings::GetAutoStart();
    selfElevated_ = IsElevated(GetCurrentProcess());

    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_.GetAddressOf()))) return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(dw_.GetAddressOf()))))
        return false;
    CreateFormats();

    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW tc{sizeof(tc)};
    tc.lpfnWndProc = TrayProc;
    tc.hInstance = hi;
    tc.lpszClassName = kTrayClass;
    WNDCLASSEXW mc{sizeof(mc)};
    mc.lpfnWndProc = MainProc;
    mc.hInstance = hi;
    mc.lpszClassName = kMainClass;
    mc.hIcon = LoadIconW(hi, MAKEINTRESOURCEW(IDI_APP));
    if (!IsWindows11()) mc.style = CS_DROPSHADOW; // Windows 11 は DWM が角丸と影を付けてくれる
    if (!RegisterClassExW(&tc) || !RegisterClassExW(&mc)) return false;

    // トレイ・ホットキー・メニュー用の非表示ウィンドウ
    hwndTray_ = CreateWindowExW(0, kTrayClass, L"CameraKeyboard", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, hi, nullptr);
    // 本体。WS_EX_NOACTIVATE によりクリックしてもフォーカスを奪わないので、
    // 入力先アプリのキャレットがそのまま残る。
    hwnd_ = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kMainClass, L"CameraKeyboard",
                            WS_POPUP | WS_CLIPCHILDREN, 0, 0, 200, 200, nullptr, nullptr, hi, nullptr);
    if (!hwnd_ || !hwndTray_) return false;

    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
    COLORREF border = RGB(0x2C, 0x31, 0x40);
    DwmSetWindowAttribute(hwnd_, DWMWA_BORDER_COLOR, &border, sizeof(border));

    AddTrayIcon();
    PromoteTrayIconSoon();
    RegisterAppHotkey();
    InstallKeyboardHook();
    fgHook_ = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, WinEventProc, 0, 0,
                              WINEVENT_OUTOFCONTEXT);
    langs_ = OcrService::Languages();
    ocr_.SetLanguage(settings_.ocrLang);
    ocr_.Start(hwnd_);

    if (!cmd.tray) Show();
    return true;
}

int App::Run() {
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return (int)msg.wParam;
}

void App::Shutdown() {
    camera_.Stop();
    ocr_.Stop();
    if (fgHook_) UnhookWinEvent(fgHook_);
    fgHook_ = nullptr;
    UninstallKeyboardHook();
    RemoveTrayIcon();
}

void App::Quit() {
    if (quitting_) return;
    quitting_ = true;
    Hide();
    KillTimer(hwndTray_, kRehookTimer);
    if (fgHook_) UnhookWinEvent(fgHook_);
    fgHook_ = nullptr;
    UninstallKeyboardHook();
    UnregisterHotKey(hwndTray_, kHotkeyId);
    RemoveTrayIcon();
    PostQuitMessage(0);
}

void App::CloseAction() {
    if (settings_.stayInTray && !exitOnClose_) Hide();
    else Quit();
}

void App::Toggle() {
    if (mode_ == Mode::Hidden) Show();
    else Hide();
}

void App::Show() {
    if (mode_ != Mode::Hidden) {
        SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return;
    }
    PlaceWindow();
    mode_ = Mode::Starting;
    lastTick_ = now_ = NowSec();
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE); // アクティブにしない: 入力中のウィンドウからフォーカスを動かさない
    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SetTimer(hwnd_, kTimer, 16, nullptr);
    lastFg_ = nullptr;
    PollForeground();
    StartCamera();
    if (!hotkeyOk_) Toast(L"ホットキー " + HotkeyText(settings_.hotkeyMods, settings_.hotkeyVk) + L" は他のアプリが使用中です", 2);
}

void App::Hide() {
    if (mode_ == Mode::Hidden) return;
    EndHotkeyRec();
    SaveWindowRect();
    settings_.Save();
    KillTimer(hwnd_, kTimer);
    drag_ = Drag::None;
    pressed_ = 0;
    if (GetCapture() == hwnd_) ReleaseCapture();
    camera_.Stop(); // カメラを解放する（LED も消える）
    mode_ = Mode::Hidden;
    ShowWindow(hwnd_, SW_HIDE);
    shown_.reset();
    frozen_.reset();
    videoBmp_.Reset();
    blurBmp_.Reset();
    blurPeek_ = false; // 一時的な解除は、閉じたら元に戻す
    camera_.SetRotation(0); // 向きも次に開いたときは元から
    autoRotated_ = false;
    nextProbeAt_ = 0;
    ResetText();
    tentative_.clear();
    settingsOpen_ = false;
    settingsT_ = 0;
    pendingClose_ = false;
    ocrPending_ = false;
    toastAt_ = -10;
    sessionOnce_ = exitOnClose_;
    sessionTotp_ = cmd_.totp;
}

void App::PlaceWindow() {
    RECT r{settings_.winX, settings_.winY, settings_.winX + settings_.winW, settings_.winY + settings_.winH};
    if (settings_.winW >= 300 && settings_.winH >= 200 && MonitorFromRect(&r, MONITOR_DEFAULTTONULL)) {
        SetWindowPos(hwnd_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
    } else {
        // 初回はカーソルのあるモニターの右下へ
        POINT pt;
        GetCursorPos(&pt);
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi);
        SetWindowPos(hwnd_, nullptr, mi.rcWork.left, mi.rcWork.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        const float s = GetDpiForWindow(hwnd_) / 96.f;
        const int margin = (int)std::lround(28 * s);
        int w = std::min((int)std::lround(800 * s), (int)(mi.rcWork.right - mi.rcWork.left) - margin * 2);
        int h = std::min((int)std::lround(590 * s), (int)(mi.rcWork.bottom - mi.rcWork.top) - margin * 2);
        SetWindowPos(hwnd_, nullptr, mi.rcWork.right - w - margin, mi.rcWork.bottom - h - margin, w, h,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    }
    dpi_ = (float)GetDpiForWindow(hwnd_);
    if (rt_) rt_->SetDpi(dpi_, dpi_);
}

void App::SaveWindowRect() {
    RECT r;
    if (!GetWindowRect(hwnd_, &r)) return;
    settings_.winX = r.left;
    settings_.winY = r.top;
    settings_.winW = r.right - r.left;
    settings_.winH = r.bottom - r.top;
}

// ---------------------------------------------------------------------------
// カメラ → OCR → 一時停止
// ---------------------------------------------------------------------------

// resuming = 一時停止からの再開。止めていた映像を出したまま開き直し、
// 「さっきと同じ文字では止めない / 入力しない」ための記録も残す。
void App::StartCamera(bool resuming) {
    camera_.Stop();
    frozen_.reset();
    ResetText();
    tentative_.clear();
    ocrPending_ = false;
    prevSig_.clear();
    pausedSig_.clear();
    prevCodes_.clear();
    ignoringSame_ = totpRepeat_ = false;
    lastOcrChars_ = 0;
    if (!resuming) {
        shown_.reset();
        ignoreSig_.clear();
        ignoredCodes_.clear();
        camInfo_.clear();
    }
    errorMsg_.clear();
    errorSub_.clear();
    mode_ = Mode::Starting;
    Invalidate();

    if (!cmd_.image.empty()) {
        camera_.StartImage(cmd_.image, hwnd_);
        return;
    }
    cams_ = Camera::Enumerate();
    if (cams_.empty()) {
        curCam_ = -1;
        shown_.reset();
        mode_ = Mode::Error;
        errorMsg_ = L"カメラが見つかりません";
        errorSub_ = L"カメラを接続してから「再試行」を押してください";
        return;
    }
    int idx = -1;
    if (!cmd_.camera.empty()) {
        const std::wstring want = Lower(cmd_.camera);
        for (size_t i = 0; i < cams_.size() && idx < 0; ++i)
            if (Lower(cams_[i].name).find(want) != std::wstring::npos) idx = (int)i;
    }
    for (size_t i = 0; i < cams_.size() && idx < 0; ++i)
        if (cams_[i].id == settings_.cameraId) idx = (int)i;
    for (size_t i = 0; i < cams_.size() && idx < 0; ++i)
        if (cams_[i].name == settings_.cameraName) idx = (int)i;
    if (idx < 0) idx = 0;
    curCam_ = idx;
    camera_.Start(cams_[idx].id, hwnd_);
}

void App::OnCameraEvent(WPARAM session, CameraEvent* ev) {
    std::unique_ptr<CameraEvent> e(ev);
    if (session != camera_.Session() || mode_ == Mode::Hidden) return;
    if (e->ok) {
        wchar_t b[64];
        swprintf_s(b, L"%d×%d", e->w, e->h);
        camInfo_ = b;
        return;
    }
    if (mode_ == Mode::Paused) return; // 一時停止中はカメラを止めている。再開時に開き直すのでここでは何もしない
    mode_ = Mode::Error;
    shown_.reset();
    ResetText();
    if (e->hr == E_ACCESSDENIED) {
        errorMsg_ = L"カメラへのアクセスが許可されていません";
        errorSub_ = L"Windows の設定 > プライバシーとセキュリティ > カメラ で、デスクトップ アプリのアクセスを許可してください";
    } else if (!cmd_.image.empty()) {
        errorMsg_ = L"画像を読み込めませんでした";
        errorSub_ = cmd_.image;
    } else {
        wchar_t b[160];
        swprintf_s(b, L"ほかのアプリが使用中か、接続が切れた可能性があります (0x%08X)", (unsigned)e->hr);
        errorMsg_ = L"カメラを開けませんでした";
        errorSub_ = b;
    }
    Invalidate();
}

void App::OnFrame(WPARAM session) {
    camera_.AckFrame();
    if (session != camera_.Session()) return;
    if (mode_ != Mode::Starting && mode_ != Mode::Live) return;
    FramePtr f = camera_.Latest();
    if (!f) return;
    const double t = NowSec();
    if (mode_ == Mode::Starting) {
        mode_ = Mode::Live;
        resumeAt_ = t - kResumeGrace + 0.5; // 露出が落ち着くまで少し待つ
    }
    shown_ = f;
    bmpDirty_ = true;
    // 何も写っていない間は控えめに、文字が見えたらこまめに認識する（安定したかをすぐ確かめるため）
    if (!ocr_.Busy() && t - lastOcrSubmit_ > (lastOcrChars_ >= 2 ? 0.2 : 0.5) && ocr_.Submit(f)) lastOcrSubmit_ = t;
    Invalidate();
}

void App::OnOcrDone(OcrDone* done) {
    std::unique_ptr<OcrDone> d(done);
    const double t = NowSec();
    if (!d->result.ok && !d->result.error.empty() && !ocrErrorShown_ && mode_ != Mode::Hidden) {
        ocrErrorShown_ = true;
        Toast(d->result.error, 2);
    }
    if (d->probeRot >= 0) probePending_ = false;
    if (mode_ == Mode::Live) {
        if (d->frame->session != camera_.Session() || !d->result.ok) return;
        // 向きの試行の結果: 回したほうがよく読めたなら、以降のフレームを回して取り込む
        if (d->probeRot > 0 && d->frame->rotation != camera_.Rotation()) {
            // 1 回だけの勝ちでは回さない（手ぶれした 1 フレームで逆さまに決まるのを防ぐ）。すぐにもう一度試す。
            if (probeVote_ != d->frame->rotation || t - probeVoteAt_ > 4) {
                probeVote_ = d->frame->rotation;
                probeVoteAt_ = t;
                nextProbeAt_ = t;
                Log(L"rotate: candidate %d", d->frame->rotation);
                return;
            }
            SetRotation(d->frame->rotation);
            autoRotated_ = true;
            lastGoodReadAt_ = t;
            Toast(L"横向きの文字を見つけたので、映像を回しました", 0);
            Log(L"rotate: auto -> %d", d->frame->rotation);
        } else if (d->probeRot == 0) {
            probeVote_ = -1;
            // 今の向きのままがよかった（縦書きなど）か、決めきれなかった。
            // 横向きの文字が見え始めたばかりなら、ピントが合うまですぐ試し直す。それ以降は少し間を空ける。
            nextProbeAt_ = t + (sidewaysSince_ > 0 && t - sidewaysSince_ < kSidewaysHold ? 0.3 : 2.5);
        }
        if (d->frame->rotation != camera_.Rotation()) return; // 回す前の向きで認識した古い結果
        // 自動で回したあと文字がほとんど読めない = 向きを取り違えたか、かざし方が変わった。回転なしに戻す。
        if (autoRotated_) {
            if (d->result.charCount >= 3) {
                lastGoodReadAt_ = t;
            } else if (t - lastGoodReadAt_ > 2.0) {
                Log(L"rotate: reverted (nothing readable)");
                SetRotation(0);
                return;
            }
        }
        tentative_.clear();
        for (const auto& line : d->result.lines) {
            D2D1_RECT_F rc = RectF(1e9f, 1e9f, -1e9f, -1e9f);
            for (const auto& w : line.words) Union(rc, RectF(w.x, w.y, w.x + w.w, w.y + w.h));
            tentative_.push_back(rc);
        }
        tentativeAt_ = t;
        lastOcrChars_ = d->result.charCount;
        // 文字が縦に並んで読めた = 横向きにかざされているかもしれない。向きを変えて読み比べる。
        const int side = SidewaysChars(d->result);
        const bool sideways = settings_.autoRotate && side >= 3 && side * 2 >= d->result.charCount;
        if (!sideways) sidewaysSince_ = 0;
        else if (sidewaysSince_ == 0) sidewaysSince_ = t;
        if (sideways && d->probeRot < 0 && !probePending_ && t >= nextProbeAt_ && ocr_.SubmitProbe(d->frame)) {
            probePending_ = true;
            nextProbeAt_ = t + 1.5;
            lastOcrSubmit_ = t;
            return;
        }
        // 横向きの文字が見え始めてしばらくは、向きが決まるのを待つ（横倒しのまま止めたり、認証コードを入力したりしない）。
        // Windows の OCR は横倒しの文字もある程度読めるので、待たないと回す前に止まってしまう。
        // 決めきれないまま時間が過ぎたら、横向きのままでも止める（縦書きの文書など）。
        if (sideways && (probePending_ || probeVote_ >= 0 || t - sidewaysSince_ < kSidewaysHold)) return;
        if (TotpOn()) { // TOTP モード中は、ふつうの文字では止めずに認証コードだけを待つ
            HandleTotpLive(*d, t);
            return;
        }
        // 文字が安定して読めたフレームで止める（狙いを定めている途中やブレた映像では止めない）
        const bool steady = UpdateSteadiness(d->result, t);
        const bool armed = settings_.autoPause && t - resumeAt_ > kResumeGrace && !typer_.Busy() && drag_ == Drag::None;
        if (armed && steady) PauseOn(d->frame, &d->result);
    } else if (mode_ == Mode::Paused) {
        if (d->frame == frozen_) {
            ocrPending_ = false;
            pausedSig_ = MakeSig(d->result);
            BuildTextModel(d->result);
            if (!zoomAnim_ && zoom_ <= 1.f) ZoomToText(); // 手動で止めたあと、自分で拡大していなければ
            pauseAt_ = t;
            UpdateTextHover();
            Invalidate();
        } else if (ocrPending_) {
            ocr_.Submit(frozen_); // 手動で止めた直後は、別フレームの認識が終わるのを待ってから依頼する
        }
    }
}

// 自動一時停止の判定。2 回続けて「同じ文字が同じ位置に」読めたら、ピントが合って止まっているとみなす。
//
// 画面全体の動きではなく文字そのものを見るのは、書類やスマホを手で持ってカメラにかざす使い方だと
// 手や体が映り込んで常にどこかが動いているため（全体の動きで判定すると永遠に止まらない）。
//
// 再開した直後に同じ文字でまた止まると先へ進めないので、直前に止めたときの文字（ignoreSig_）は数えない。
// 背景のポスターなどに反応して止まったあと、再開して別の書類をかざす、という流れを想定している。
bool App::UpdateSteadiness(const OcrResult& r, double t) {
    std::vector<WordSig> cur = MakeSig(r);
    const bool havePrev = t - prevSigAt_ < 1.5;
    int total = 0, steady = 0, fresh = 0;
    for (const auto& c : cur) {
        const int n = (int)c.text.size();
        total += n;
        if (!havePrev || !SigContains(prevSig_, c)) continue;
        steady += n;
        if (!SigContains(ignoreSig_, c)) fresh += n;
    }
    prevSig_ = std::move(cur);
    prevSigAt_ = t;
    const bool isSteady = total >= 2 && steady * 10 >= total * 6; // 6 割以上が前回と一致
    const bool hasFresh = fresh >= std::max(2, total * 15 / 100);
    ignoringSame_ = isSteady && !hasFresh;
    return isSteady && hasFresh;
}

void App::SetRotation(int rot) {
    camera_.SetRotation(rot);
    probeVote_ = -1;
    sidewaysSince_ = 0;
    autoRotated_ = false; // 自動で回したときは呼び出し側が立て直す（手動で回したものは勝手に戻さない）
    prevSig_.clear(); // 向きが変わると位置で照合できない
    prevCodes_.clear();
    tentative_.clear();
    Invalidate();
}

// 映像右上の「回転」ボタン。止めている映像も回して読み直す。
void App::RotateBy90() {
    SetRotation(camera_.Rotation() + 90);
    if (mode_ == Mode::Paused && frozen_) {
        frozen_ = RotatedCopy(*frozen_, 90);
        shown_ = frozen_;
        bmpDirty_ = true;
        zoom_ = 1.f, zoomAnim_ = false;
        ResetText();
        pausedSig_.clear();
        RequestOcrForFrozen();
    }
}

void App::PauseOn(const FramePtr& frame, const OcrResult* result) {
    if (!frame) return;
    mode_ = Mode::Paused;
    frozen_ = frame;
    shown_ = frame;
    bmpDirty_ = true;
    zoom_ = 1.f, zoomAnim_ = false;
    pauseAt_ = NowSec();
    tentative_.clear();
    pausedSig_.clear();
    if (result) {
        ocrPending_ = false;
        pausedSig_ = MakeSig(*result);
        BuildTextModel(*result);
        ZoomToText();
    } else {
        ResetText();
        RequestOcrForFrozen();
    }
    // 止めている間はカメラを使わないので解放する（LED も消える）。終了を待つと画面が一瞬固まるので待たない。
    camera_.RequestStop();
    UpdateTextHover();
    Invalidate();
}

void App::RequestOcrForFrozen() {
    ocrPending_ = true;
    ocr_.Submit(frozen_); // 処理中なら OnOcrDone で再依頼する
}

void App::Resume() {
    if (mode_ != Mode::Paused) return;
    // いま映っていた文字や認証コードは、再開後に同じものが見えても止めない / 自動入力しない
    ignoredCodes_.clear();
    for (const auto& c : chunks_)
        if (c.totp) ignoredCodes_.push_back(c.code);
    std::sort(ignoredCodes_.begin(), ignoredCodes_.end());
    ignoreSig_ = std::move(pausedSig_);
    zoom_ = 1.f, zoomAnim_ = false;
    resumeAt_ = NowSec();
    // 向きは回転なしに戻す。次にかざすものは向きが違うかもしれないし、横向きならまた自動で回る。
    // （ignoreSig_ は回した向きの座標なので、同じ向きにまた回ったときに同じ文字での再停止を防げる）
    if (camera_.Rotation() != 0) SetRotation(0);
    StartCamera(true); // 一時停止中はカメラを止めているので開き直す
}

// ---------------------------------------------------------------------------
// 認識結果 → クリック単位
// ---------------------------------------------------------------------------

void App::ResetText() {
    haveFrozenResult_ = false;
    words_.clear();
    lines_.clear();
    chunks_.clear();
    sel_.clear();
    typedSel_.clear();
    hoverChunk_ = hoverLine_ = -1;
    bandActive_ = false;
}

void App::BuildTextModel(const OcrResult& r) {
    TextModel m = MakeTextModel(r, TotpOn(), frozen_.get());
    if (&r != &frozenResult_) frozenResult_ = r; // TOTP モードを切り替えたときに作り直せるよう取っておく
    ResetText();
    haveFrozenResult_ = true;
    words_ = std::move(m.words);
    lines_ = std::move(m.lines);
    chunks_ = std::move(m.chunks);
    Log(L"text model: %d lines, %d chunks, %d words (lang=%s)", (int)lines_.size(), (int)chunks_.size(), (int)words_.size(),
        r.lang.c_str());
    for (const auto& c : chunks_) {
        Log(L"  chunk line=%d rc=(%.0f,%.0f,%.0f,%.0f) %s\"%s\"", c.line, c.rc.left, c.rc.top, c.rc.right, c.rc.bottom,
            c.totp ? L"[totp] " : L"", SpanText(c).c_str());
    }
}

// クリックしたときに入力される対象。認証コードは「行」単位のときでもコードだけを入力する。
const Span* App::ClickTarget() const {
    if (mode_ != Mode::Paused) return nullptr;
    if (hoverChunk_ >= 0 && hoverChunk_ < (int)chunks_.size()) {
        const Span& c = chunks_[hoverChunk_];
        if (c.totp || settings_.unit == 0) return &c;
    }
    if (settings_.unit == 1 && hoverLine_ >= 0 && hoverLine_ < (int)lines_.size()) return &lines_[hoverLine_];
    return nullptr;
}

// 拡大する範囲から外す、ぽつんと離れた 1〜2 文字の行（背景の模様などを文字と読んだゴミ）。
// ほかに文字の行がないときは外さない。
bool App::IsStrayLine(size_t i) const {
    const Span& l = lines_[i];
    if (lines_.size() < 2 || SpanText(l).size() > 2) return false;
    const float h = std::max(l.rc.bottom - l.rc.top, 1.f);
    float nearest = 1e9f;
    for (size_t j = 0; j < lines_.size(); ++j) {
        if (j == i) continue;
        const auto& o = lines_[j].rc;
        const float dx = std::max({0.f, o.left - l.rc.right, l.rc.left - o.right});
        const float dy = std::max({0.f, o.top - l.rc.bottom, l.rc.top - o.bottom});
        const float oh = o.bottom - o.top;
        nearest = std::min(nearest, std::sqrt(dx * dx + dy * dy) / std::max(h, oh));
    }
    return nearest > 3.f; // 文字の高さの 3 倍より離れている
}

// 止めた映像で鮮明に見せる範囲（画像座標）。読み取った文字の行と、認証コードのまわり。
std::vector<D2D1_RECT_F> App::RevealRects(bool forZoom) const {
    std::vector<D2D1_RECT_F> out;
    // 拡大する範囲を決めるときは、認証コードがあればコードとアカウント名だけを見る（スマホの外の小さなゴミを無視する）
    const bool totpOnly = forZoom && std::any_of(chunks_.begin(), chunks_.end(), [](const Span& c) { return c.totp; });
    for (size_t i = 0; i < lines_.size() && !totpOnly; ++i) {
        const auto& line = lines_[i];
        if (forZoom && IsStrayLine(i)) continue;
        const float size = std::min(line.rc.right - line.rc.left, line.rc.bottom - line.rc.top); // 文字の大きさ
        const float px = std::max(12.f, size), py = std::max(8.f, size * 0.7f);
        out.push_back(RectF(line.rc.left - px, line.rc.top - py, line.rc.right + px, line.rc.bottom + py));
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
        out.push_back(RectF(c.rc.left - h, c.rc.top - h * 1.6f, right, c.rc.bottom + h * 0.8f));
    }
    return out;
}

// 読み取った文字がまとまっている範囲が映像いっぱいに見えるよう、滑らかに拡大する。
// 文字が映像の一部にしか映っていないとき、クリックしやすく、読み違いも確かめやすくなる。
void App::ZoomToText() {
    if (!settings_.autoZoom || mode_ != Mode::Paused || !shown_ || shown_->w <= 0 || shown_->h <= 0) return;
    const auto rects = RevealRects(true);
    if (rects.empty()) return;
    const float iw = (float)shown_->w, ih = (float)shown_->h;
    D2D1_RECT_F b = rects[0];
    for (const auto& r : rects) {
        b.left = std::min(b.left, r.left);
        b.top = std::min(b.top, r.top);
        b.right = std::max(b.right, r.right);
        b.bottom = std::max(b.bottom, r.bottom);
    }
    b.left = std::max(0.f, b.left);
    b.top = std::max(0.f, b.top);
    b.right = std::min(iw, b.right);
    b.bottom = std::min(ih, b.bottom);
    if (b.right - b.left < 1 || b.bottom - b.top < 1) return;

    const Layout L = ComputeLayout();
    const float aw = L.video.right - L.video.left, ah = L.video.bottom - L.video.top;
    if (aw <= 0 || ah <= 0) return;
    const float fit = std::min(aw / iw, ah / ih); // 拡大なしの倍率
    // 周りに 1 割ほど余白を残す。小さな文字を大きくしすぎると画素が粗く見えるので 4 倍まで
    const float want = std::min(aw / (b.right - b.left), ah / (b.bottom - b.top)) * 0.88f / fit;
    const float z = std::clamp(want, 1.f, 4.f);
    if (z < 1.15f) return; // ほとんど変わらないなら拡大しない

    zoomFrom_ = zoom_;
    panFromX_ = panX_;
    panFromY_ = panY_;
    zoomTo_ = z;
    // UpdateView と同じ範囲にパンを収めておく（アニメーションの途中で跳ねないように）
    const float s = fit * z, hw = aw / (2 * s), hh = ah / (2 * s);
    const float cx = (b.left + b.right) / 2, cy = (b.top + b.bottom) / 2;
    panToX_ = iw / 2 <= hw ? iw / 2 : std::clamp(cx, hw, iw - hw);
    panToY_ = ih / 2 <= hh ? ih / 2 : std::clamp(cy, hh, ih - hh);
    zoomAnim_ = true;
    zoomAnimAt_ = NowSec();
    Invalidate();
}

std::wstring App::TypeTextOf(const Span& s) const {
    if (!s.totp) return SpanText(s);
    return settings_.totpEnter ? s.code + L"\n" : s.code;
}

void App::TypeSpan(const Span& s) {
    std::vector<char> mask(words_.size(), 0);
    for (int i = s.first; i < s.first + s.count; ++i) mask[i] = 1;
    typedWasTotp_ = s.totp;
    TypeText(TypeTextOf(s), std::move(mask));
}

void App::SetTotp(bool on) {
    settings_.totpMode = on;
    if (!on) sessionTotp_ = false;
    settings_.Save();
    prevCodes_.clear();
    ignoredCodes_.clear();
    prevSig_.clear();
    totpRepeat_ = ignoringSame_ = false;
    if (mode_ == Mode::Paused && haveFrozenResult_) { // 止めている映像にもコードの枠を付け外しする
        BuildTextModel(frozenResult_);
        UpdateTextHover();
    }
    Toast(on ? L"TOTP 自動モード: 認証コードを見つけたら自動で入力します" : L"TOTP 自動モードをオフにしました", 0);
}

// TOTP 自動モードのライブ中の処理。認証アプリの「123 456」が 2 回続けて同じ値で読めたら、
// クリックを待たずに 123456 を入力する（1 回だけの読みでは入力しない: 誤読や切り替わりの瞬間を避ける）。
// コードが複数映っているときは、どれを入れるか決められないので止めて選んでもらう。
void App::HandleTotpLive(const OcrDone& d, double t) {
    const TextModel m = MakeTextModel(d.result, true, d.frame.get());
    std::vector<std::wstring> codes;
    for (const auto& c : m.chunks)
        if (c.totp) codes.push_back(c.code);
    std::sort(codes.begin(), codes.end());
    const bool steady = !codes.empty() && codes == prevCodes_ && t - prevCodesAt_ < 1.5;
    prevCodes_ = codes;
    prevCodesAt_ = t;
    ignoringSame_ = false;
    // 再開したあとも同じコードが映っているだけなら、二重に入力しない
    totpRepeat_ = !codes.empty() && codes == ignoredCodes_;
    if (!steady || totpRepeat_ || t - resumeAt_ <= kResumeGrace || typer_.Busy() || drag_ != Drag::None) return;

    PauseOn(d.frame, &d.result);
    if (codes.size() > 1) {
        Toast(L"コードが複数あります。入力するコードをクリックしてください", 0);
        return;
    }
    for (const auto& c : chunks_) {
        if (c.totp) {
            TypeSpan(c);
            break;
        }
    }
}

std::wstring App::SpanText(const Span& s) const {
    std::wstring out;
    for (int i = s.first; i < s.first + s.count; ++i) {
        if (i > s.first && words_[i].spaceBefore) out += L' ';
        out += words_[i].text;
    }
    return out;
}

std::wstring App::SelectionText() const {
    const wchar_t* newline = settings_.newlineMode == 0 ? L"\n" : settings_.newlineMode == 1 ? L" " : L"";
    std::wstring out;
    int lastLine = -1, lastIdx = -2;
    for (int i = 0; i < (int)words_.size() && i < (int)sel_.size(); ++i) {
        if (!sel_[i]) continue;
        const auto& w = words_[i];
        if (lastLine >= 0) {
            if (w.line != lastLine) out += newline;
            else if (i != lastIdx + 1 || w.spaceBefore) out += L' ';
        }
        out += w.text;
        lastLine = w.line;
        lastIdx = i;
    }
    return out;
}

void App::TypeText(const std::wstring& text, std::vector<char> mask) {
    if (text.empty() || typer_.Busy()) return;
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    if (!fg || pid == GetCurrentProcessId()) {
        Toast(L"入力先のウィンドウをクリックして選んでください", 2);
        return;
    }
    if (!selfElevated_ && IsElevatedPid(pid)) { // 送っても黙って捨てられるので、入力したことにしない
        Toast(L"管理者権限のウィンドウには入力できません", 2);
        return;
    }
    Log(L"type: %d chars -> hwnd=%p", (int)text.size(), fg);
    typedSel_ = std::move(mask);
    typedAt_ = NowSec();
    typing_ = true;
    if (!typer_.Start(text, settings_.keystrokeMode, hwnd_)) typing_ = false;
    Invalidate();
}

void App::OnTyped(size_t count) {
    typing_ = false;
    if (mode_ == Mode::Hidden) return;
    Toast(typedWasTotp_ ? L"認証コードを入力しました" : L"入力しました · " + std::to_wstring(count) + L" 文字", 1);
    typedWasTotp_ = false;
    if (settings_.autoClose || sessionOnce_) {
        pendingClose_ = true;
        closeAt_ = NowSec() + 0.55; // 完了表示を一瞬見せてから閉じる
    }
    Invalidate();
}

// ---------------------------------------------------------------------------
// タイマー・状態
// ---------------------------------------------------------------------------

void App::Invalidate() {
    if (mode_ != Mode::Hidden) InvalidateRect(hwnd_, nullptr, FALSE);
}

void App::Toast(const std::wstring& text, int kind) {
    toast_ = text;
    toastKind_ = kind;
    toastAt_ = NowSec();
    Invalidate();
}

bool App::ToggleState(int id) const {
    switch (id) {
    case H_TOG_AUTOPAUSE: return settings_.autoPause;
    case H_TOG_AUTOCLOSE: return settings_.autoClose;
    case H_TOG_TRAY: return settings_.stayInTray;
    case H_TOG_AUTOSTART: return autoStart_;
    case H_TOG_TOTP: return TotpOn();
    case H_TOG_TOTP_ENTER: return settings_.totpEnter;
    case H_TOG_BLUR: return settings_.blurVideo;
    case H_TOG_ROTATE: return settings_.autoRotate;
    case H_TOG_ZOOM: return settings_.autoZoom;
    }
    return false;
}

bool App::PollForeground() {
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    if (fg && pid == GetCurrentProcessId()) return false; // 自分のトレイメニューなど。直前の表示を保つ。
    std::wstring title;
    bool blocked = targetBlocked_;
    if (!fg) {
        title = L"（なし）";
        blocked = false;
    } else {
        wchar_t buf[256];
        title = GetWindowTextW(fg, buf, 256) > 0 ? buf : L"（無題のウィンドウ）";
        if (fg != lastFg_) blocked = !selfElevated_ && IsElevatedPid(pid);
    }
    lastFg_ = fg;
    if (title == targetTitle_ && blocked == targetBlocked_) return false;
    targetTitle_ = title;
    targetBlocked_ = blocked;
    return true;
}

void App::Tick() {
    if (mode_ == Mode::Hidden) return;
    const double t = NowSec();
    const float dt = (float)std::min(0.1, t - lastTick_);
    lastTick_ = now_ = t;
    bool anim = t < animUntil_;

    if (hotHover_) hov_.try_emplace(hotHover_, 0.f);
    for (auto it = hov_.begin(); it != hov_.end();) {
        const float target = it->first == hotHover_ ? 1.f : 0.f;
        const float nv = Approach(it->second, target, dt / 0.10f);
        if (nv != it->second) anim = true;
        it->second = nv;
        if (nv <= 0.f && target == 0.f) it = hov_.erase(it);
        else ++it;
    }
    for (auto& [id, v] : tog_) {
        const float nv = Approach(v, ToggleState(id) ? 1.f : 0.f, dt / 0.14f);
        if (nv != v) anim = true;
        v = nv;
    }
    {
        const float nv = Approach(settingsT_, settingsOpen_ ? 1.f : 0.f, dt / 0.22f);
        if (nv != settingsT_) anim = true;
        settingsT_ = nv;
    }
    if (zoomAnim_) {
        if (mode_ != Mode::Paused) {
            zoomAnim_ = false;
        } else {
            // 倍率は比で補間すると、寄っていく速さが一定に見える
            const float p = (float)std::clamp((t - zoomAnimAt_) / 0.35, 0.0, 1.0);
            const float e = 1 - (1 - p) * (1 - p) * (1 - p);
            zoom_ = zoomFrom_ * std::pow(zoomTo_ / zoomFrom_, e);
            panX_ = panFromX_ + (panToX_ - panFromX_) * e;
            panY_ = panFromY_ + (panToY_ - panFromY_) * e;
            if (p >= 1) zoomAnim_ = false;
            UpdateView(ComputeLayout());
            UpdateTextHover();
            anim = true;
        }
    }
    if (mode_ == Mode::Starting || mode_ == Mode::Live || ocrPending_ || typing_ || recHotkey_) anim = true;
    if (t - toastAt_ < 3.0 || t - pauseAt_ < 0.6 || t - typedAt_ < 1.2) anim = true;

    if (t - lastFgPoll_ > 0.25) {
        lastFgPoll_ = t;
        if (PollForeground()) anim = true;
    }
    if (pendingClose_ && t >= closeAt_) {
        pendingClose_ = false;
        CloseAction();
        return;
    }
    if (anim) Invalidate();
}

// ---------------------------------------------------------------------------
// 座標変換
// ---------------------------------------------------------------------------

Layout App::ComputeLayout() const {
    RECT rc;
    GetClientRect(hwnd_, &rc);
    const float s = dpi_ / 96.f;
    Layout L;
    L.W = rc.right / s;
    L.H = rc.bottom / s;
    L.title = RectF(0, 0, L.W, 46);
    L.bar = RectF(0, L.H - 60, L.W, L.H);
    L.video = RectF(12, 46, L.W - 12, L.H - 60);
    return L;
}

void App::UpdateView(const Layout& L) {
    videoRc_ = L.video;
    const float aw = L.video.right - L.video.left, ah = L.video.bottom - L.video.top;
    view_.cx = (L.video.left + L.video.right) / 2;
    view_.cy = (L.video.top + L.video.bottom) / 2;
    if (!shown_ || shown_->w <= 0 || shown_->h <= 0 || aw <= 0 || ah <= 0) {
        view_.s = 1;
        return;
    }
    const float iw = (float)shown_->w, ih = (float)shown_->h;
    if (mode_ != Mode::Paused) zoom_ = 1.f, zoomAnim_ = false;
    view_.s = std::min(aw / iw, ah / ih) * zoom_;
    // 拡大中は映像の外側が見えない範囲にパンを制限する
    const float hw = aw / (2 * view_.s), hh = ah / (2 * view_.s);
    panX_ = iw / 2 <= hw ? iw / 2 : std::clamp(panX_, hw, iw - hw);
    panY_ = ih / 2 <= hh ? ih / 2 : std::clamp(panY_, hh, ih - hh);
}

D2D1_POINT_2F App::ImgToScr(float ix, float iy) const {
    return Point2F(view_.cx + (ix - panX_) * view_.s, view_.cy + (iy - panY_) * view_.s);
}
D2D1_POINT_2F App::ScrToImg(float sx, float sy) const {
    return Point2F(panX_ + (sx - view_.cx) / view_.s, panY_ + (sy - view_.cy) / view_.s);
}
D2D1_RECT_F App::ImgRectToScr(const D2D1_RECT_F& r) const {
    const auto a = ImgToScr(r.left, r.top), b = ImgToScr(r.right, r.bottom);
    return RectF(a.x, a.y, b.x, b.y);
}

std::wstring App::CurrentCameraName() const {
    if (!cmd_.image.empty()) {
        const size_t p = cmd_.image.find_last_of(L"\\/");
        return L"画像: " + (p == std::wstring::npos ? cmd_.image : cmd_.image.substr(p + 1));
    }
    if (curCam_ >= 0 && curCam_ < (int)cams_.size()) return cams_[curCam_].name;
    return L"カメラ未選択";
}

std::wstring App::PreviewText(bool& hint) const {
    hint = false;
    std::wstring t;
    if (bandActive_) t = SelectionText();
    else if (const Span* s = ClickTarget()) t = TypeTextOf(*s);
    if (!t.empty()) {
        std::wstring out;
        for (wchar_t c : t) {
            if (c == L'\n') out += L" ⏎ ";
            else out += c;
        }
        return out;
    }
    hint = true;
    switch (mode_) {
    case Mode::Live:
        if (TotpOn()) return totpRepeat_ ? L"同じコードは再入力しません（クリックで停止）" : L"認証アプリのコード（123 456）を映すと自動で入力します";
        if (settings_.autoPause && ignoringSame_) return L"同じテキストでは再停止しません（クリックで停止）";
        return settings_.autoPause ? L"カメラをテキストに向けると自動で一時停止します" : L"映像をクリックすると一時停止します";
    case Mode::Paused:
        if (bandActive_) return L"入力したいテキストを囲んでください";
        if (ocrPending_) return L"テキストを認識しています…";
        if (words_.empty()) return L"テキストが見つかりません（右クリックで再開）";
        return L"テキストをクリック、またはドラッグで範囲選択";
    default:
        return L"";
    }
}

// ---------------------------------------------------------------------------
// マウス操作
// ---------------------------------------------------------------------------

int App::HitHot(float x, float y) const {
    for (auto it = hots_.rbegin(); it != hots_.rend(); ++it)
        if (PtIn(it->rc, x, y)) return it->id;
    return H_NONE;
}

int App::EdgeAt(float x, float y) const {
    const Layout L = ComputeLayout();
    if (x < 0 || y < 0 || x > L.W || y > L.H) return 0;
    const float e = 5, c = 14;
    int m = 0;
    if (x < e) m |= 1;
    if (x > L.W - e) m |= 2;
    if (y < e) m |= 4;
    if (y > L.H - e) m |= 8;
    if (m && (x < c || x > L.W - c) && (y < c || y > L.H - c)) { // 角はつかみやすく広めに
        m = (x < c ? 1 : 2) | (y < c ? 4 : 8);
    }
    return m;
}

HCURSOR App::PickCursor() {
    LPCWSTR id = IDC_ARROW;
    const int e = drag_ == Drag::Resize ? resizeEdges_ : (drag_ == Drag::None && !pressed_ ? EdgeAt(mouse_.x, mouse_.y) : 0);
    const bool overText = ClickTarget() != nullptr;
    if (e) {
        const bool l = e & 1, r = e & 2, t = e & 4, b = e & 8;
        if ((l && t) || (r && b)) id = IDC_SIZENWSE;
        else if ((r && t) || (l && b)) id = IDC_SIZENESW;
        else if (l || r) id = IDC_SIZEWE;
        else id = IDC_SIZENS;
    } else if (hotHover_ != H_NONE && hotHover_ != H_SCRIM && hotHover_ != H_PANEL) {
        id = IDC_HAND;
    } else if (overText) {
        id = IDC_HAND;
    }
    return LoadCursorW(nullptr, id);
}

void App::UpdateTextHover() {
    int hc = -1, hl = -1;
    if (mode_ == Mode::Paused && settingsT_ <= 0.f && hotHover_ == H_NONE && drag_ == Drag::None && !typing_ &&
        PtIn(videoRc_, mouse_.x, mouse_.y)) {
        const auto ip = ScrToImg(mouse_.x, mouse_.y);
        const float pad = 3.f / view_.s; // 小さい文字でも当てやすいよう少し広げる
        float best = 1e30f;
        for (int i = 0; i < (int)chunks_.size(); ++i) {
            const auto& rc = chunks_[i].rc;
            if (ip.x >= rc.left - pad && ip.x < rc.right + pad && ip.y >= rc.top - pad && ip.y < rc.bottom + pad) {
                const float area = (rc.right - rc.left) * (rc.bottom - rc.top);
                if (area < best) {
                    best = area;
                    hc = i;
                }
            }
        }
        if (hc >= 0) hl = chunks_[hc].line;
        else if (settings_.unit == 1) {
            for (int i = 0; i < (int)lines_.size() && hl < 0; ++i) {
                const auto& rc = lines_[i].rc;
                if (ip.x >= rc.left - pad && ip.x < rc.right + pad && ip.y >= rc.top - pad && ip.y < rc.bottom + pad) hl = i;
            }
        }
    }
    if (hc != hoverChunk_ || hl != hoverLine_) {
        hoverChunk_ = hc;
        hoverLine_ = hl;
        Invalidate();
    }
}

void App::UpdateBandSelection() {
    const auto a = ScrToImg(bandStart_.x, bandStart_.y), b = ScrToImg(bandCur_.x, bandCur_.y);
    const D2D1_RECT_F r = RectF(std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y));
    sel_.assign(words_.size(), 0);
    for (size_t i = 0; i < words_.size(); ++i) {
        const auto& w = words_[i].rc;
        const float ix = std::max(0.f, std::min(r.right, w.right) - std::max(r.left, w.left));
        const float iy = std::max(0.f, std::min(r.bottom, w.bottom) - std::max(r.top, w.top));
        const float area = (w.right - w.left) * (w.bottom - w.top);
        const float cx = (w.left + w.right) / 2, cy = (w.top + w.bottom) / 2;
        const bool centerIn = cx >= r.left && cx <= r.right && cy >= r.top && cy <= r.bottom;
        if (centerIn || (area > 0 && ix * iy / area >= 0.4f)) sel_[i] = 1;
    }
}

void App::OnMouseMove(float x, float y) {
    mouse_ = Point2F(x, y);
    switch (drag_) {
    case Drag::Window: {
        // WS_EX_NOACTIVATE のウィンドウは標準のドラッグ移動だと追従しないので自前で動かす
        POINT p;
        GetCursorPos(&p);
        SetWindowPos(hwnd_, nullptr, p.x - dragOff_.x, p.y - dragOff_.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        return;
    }
    case Drag::Resize: {
        POINT p;
        GetCursorPos(&p);
        const int dx = p.x - dragStartPt_.x, dy = p.y - dragStartPt_.y;
        RECT r = dragStartRc_;
        if (resizeEdges_ & 1) r.left += dx;
        if (resizeEdges_ & 2) r.right += dx;
        if (resizeEdges_ & 4) r.top += dy;
        if (resizeEdges_ & 8) r.bottom += dy;
        const int minW = (int)std::lround(kMinW * dpi_ / 96.f), minH = (int)std::lround(kMinH * dpi_ / 96.f);
        if (r.right - r.left < minW) {
            if (resizeEdges_ & 1) r.left = r.right - minW;
            else r.right = r.left + minW;
        }
        if (r.bottom - r.top < minH) {
            if (resizeEdges_ & 4) r.top = r.bottom - minH;
            else r.bottom = r.top + minH;
        }
        SetWindowPos(hwnd_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
        return;
    }
    case Drag::Band:
        bandCur_ = mouse_;
        if (!bandActive_ && (std::fabs(x - bandStart_.x) > 4 || std::fabs(y - bandStart_.y) > 4)) bandActive_ = true;
        if (bandActive_) UpdateBandSelection();
        Invalidate();
        return;
    case Drag::Pan:
        if (!panMoved_ && (std::fabs(x - bandStart_.x) > 4 || std::fabs(y - bandStart_.y) > 4)) panMoved_ = true;
        if (panMoved_ && zoom_ > 1.f) {
            zoomAnim_ = false;
            panX_ -= (x - panLast_.x) / view_.s;
            panY_ -= (y - panLast_.y) / view_.s;
            UpdateView(ComputeLayout());
            Invalidate();
        }
        panLast_ = mouse_;
        return;
    default:
        break;
    }
    const int id = HitHot(x, y);
    if (id != hotHover_) {
        hotHover_ = id;
        Invalidate();
    }
    UpdateTextHover();
}

void App::OnLButtonDown(float x, float y) {
    mouse_ = Point2F(x, y);
    if (drag_ != Drag::None || pressed_) return;
    const Layout L = ComputeLayout();
    if (const int edges = EdgeAt(x, y)) {
        drag_ = Drag::Resize;
        resizeEdges_ = edges;
        GetCursorPos(&dragStartPt_);
        GetWindowRect(hwnd_, &dragStartRc_);
        SetCapture(hwnd_);
        return;
    }
    const int id = HitHot(x, y);
    // 設定を開いているとき、パネルの外側（タイトルバーの余白も含む）を押したら閉じる
    if (settingsOpen_ && (id == H_SCRIM || id == H_NONE)) {
        OpenSettings(false);
        if (id == H_SCRIM) return;
    } else if (id != H_NONE) {
        pressed_ = id;
        SetCapture(hwnd_);
        Invalidate();
        return;
    }
    if (PtIn(L.video, x, y)) {
        if (mode_ == Mode::Paused) {
            if (typing_) return;
            drag_ = Drag::Band;
            bandStart_ = bandCur_ = mouse_;
            bandActive_ = false;
            sel_.clear();
            SetCapture(hwnd_);
            return;
        }
        if (mode_ == Mode::Live) {
            PauseOn(shown_, nullptr); // 映像をクリック = 手動で一時停止
            return;
        }
    }
    drag_ = Drag::Window;
    POINT p;
    RECT r;
    GetCursorPos(&p);
    GetWindowRect(hwnd_, &r);
    dragOff_ = {p.x - r.left, p.y - r.top};
    SetCapture(hwnd_);
}

void App::OnLButtonUp(float x, float y) {
    mouse_ = Point2F(x, y);
    const Drag d = drag_;
    const int pressed = pressed_;
    drag_ = Drag::None;
    pressed_ = 0;
    if (GetCapture() == hwnd_) ReleaseCapture();

    if (pressed) {
        if (HitHot(x, y) == pressed) OnClick(pressed);
        Invalidate();
        return;
    }
    if (d == Drag::Band) {
        if (bandActive_) {
            bandActive_ = false;
            const std::wstring text = SelectionText();
            std::vector<char> mask = std::move(sel_);
            sel_.clear();
            typedWasTotp_ = false;
            TypeText(text, std::move(mask));
        } else {
            UpdateTextHover();
            if (const Span* s = ClickTarget()) TypeSpan(*s);
        }
        Invalidate();
    } else if (d == Drag::Window || d == Drag::Resize) {
        SaveWindowRect();
    }
}

void App::OnRButtonDown(float x, float y) {
    mouse_ = Point2F(x, y);
    if (drag_ != Drag::None || pressed_) return;
    if (mode_ == Mode::Paused && settingsT_ <= 0.f && PtIn(videoRc_, x, y)) {
        drag_ = Drag::Pan;
        bandStart_ = panLast_ = mouse_;
        panMoved_ = false;
        SetCapture(hwnd_);
    }
}

void App::OnRButtonUp(float, float) {
    if (drag_ != Drag::Pan) return;
    drag_ = Drag::None;
    if (GetCapture() == hwnd_) ReleaseCapture();
    if (!panMoved_) Resume(); // 右クリック = 再開、右ドラッグ = 拡大中のパン
}

void App::OnWheel(float x, float y, int delta) {
    if (settingsT_ > 0.f) {
        if (PtIn(panelRc_, x, y)) {
            const float maxScroll = std::max(0.f, settingsContentH_ - settingsViewH_);
            settingsScroll_ = std::clamp(settingsScroll_ - delta / 120.f * 48.f, 0.f, maxScroll);
            Invalidate();
        }
        return;
    }
    if (mode_ != Mode::Paused || !PtIn(videoRc_, x, y) || !shown_) return;
    zoomAnim_ = false;
    const auto before = ScrToImg(x, y);
    const float z = std::clamp(zoom_ * std::pow(1.25f, delta / 120.f), 1.f, 8.f);
    if (z == zoom_) return;
    view_.s = view_.s / zoom_ * z;
    zoom_ = z;
    // カーソル位置の画素が動かないように拡大する
    panX_ = before.x - (x - view_.cx) / view_.s;
    panY_ = before.y - (y - view_.cy) / view_.s;
    UpdateView(ComputeLayout());
    UpdateTextHover();
    Invalidate();
}

void App::OpenSettings(bool open) {
    if (open == settingsOpen_) return;
    settingsOpen_ = open;
    if (open) {
        if (cmd_.image.empty()) {
            const std::wstring cur = curCam_ >= 0 && curCam_ < (int)cams_.size() ? cams_[curCam_].id : L"";
            cams_ = Camera::Enumerate();
            curCam_ = -1;
            for (size_t i = 0; i < cams_.size(); ++i)
                if (cams_[i].id == cur) curCam_ = (int)i;
        } else if (cams_.empty()) {
            cams_ = Camera::Enumerate();
        }
        langs_ = OcrService::Languages();
        autoStart_ = Settings::GetAutoStart();
        hoverChunk_ = hoverLine_ = -1;
    } else {
        EndHotkeyRec();
    }
    Invalidate();
}

void App::OnClick(int id) {
    switch (id) {
    case H_CLOSE:
        CloseAction();
        return;
    case H_SETTINGS:
    case H_CAMPILL:
        OpenSettings(!settingsOpen_);
        return;
    case H_SCRIM:
        OpenSettings(false);
        return;
    case H_PANEL:
        return;
    case H_MAIN:
        if (mode_ == Mode::Live) PauseOn(shown_, nullptr);
        else if (mode_ == Mode::Paused) Resume();
        return;
    case H_UNIT_CHUNK:
    case H_UNIT_LINE:
        settings_.unit = id == H_UNIT_LINE ? 1 : 0;
        hoverChunk_ = hoverLine_ = -1;
        break;
    case H_TOTP:
    case H_TOG_TOTP:
        SetTotp(!TotpOn());
        return;
    case H_TOG_TOTP_ENTER:
        settings_.totpEnter = !settings_.totpEnter;
        break;
    case H_BLUR: // 映像右上のボタン: この表示の間だけ切り替える（設定は変えない。閉じると元に戻る）
        blurPeek_ = !blurPeek_;
        bmpDirty_ = true; // 表示用の画像を作り直す
        Invalidate();
        return;
    case H_TOG_BLUR:
        settings_.blurVideo = !settings_.blurVideo;
        blurPeek_ = false;
        bmpDirty_ = true;
        break;
    case H_TOG_ROTATE:
        settings_.autoRotate = !settings_.autoRotate;
        nextProbeAt_ = 0;
        break;
    case H_TOG_ZOOM:
        settings_.autoZoom = !settings_.autoZoom;
        break;
    case H_ROTATE:
        RotateBy90();
        return;
    case H_RETRY:
        StartCamera();
        return;
    case H_ZOOMRESET:
        zoom_ = 1.f, zoomAnim_ = false;
        Invalidate();
        return;
    case H_REFRESH:
        settingsOpen_ = false;
        OpenSettings(true);
        return;
    case H_TOG_AUTOPAUSE:
        settings_.autoPause = !settings_.autoPause;
        break;
    case H_TOG_AUTOCLOSE:
        settings_.autoClose = !settings_.autoClose;
        break;
    case H_TOG_TRAY:
        settings_.stayInTray = !settings_.stayInTray;
        break;
    case H_TOG_AUTOSTART:
        Settings::SetAutoStart(!autoStart_);
        autoStart_ = Settings::GetAutoStart();
        Invalidate();
        return;
    case H_NL_ENTER:
    case H_NL_SPACE:
    case H_NL_NONE:
        settings_.newlineMode = id - H_NL_ENTER;
        break;
    case H_IM_UNICODE:
    case H_IM_KEYS:
        settings_.keystrokeMode = id == H_IM_KEYS;
        break;
    case H_HOTKEY:
        if (recHotkey_) EndHotkeyRec();
        else BeginHotkeyRec();
        return;
    default:
        if (id >= H_LANG_BASE) {
            const int i = id - H_LANG_BASE;
            if (i == 0) settings_.ocrLang.clear();
            else if (i - 1 < (int)langs_.size()) settings_.ocrLang = langs_[i - 1].tag;
            ocr_.SetLanguage(settings_.ocrLang);
            ocrErrorShown_ = false;
            if (mode_ == Mode::Paused) { // 止めている映像を新しい言語で読み直す
                ResetText();
                RequestOcrForFrozen();
            }
        } else if (id >= H_CAM_BASE) {
            const int i = id - H_CAM_BASE;
            if (i >= (int)cams_.size()) return;
            settings_.cameraId = cams_[i].id;
            settings_.cameraName = cams_[i].name;
            cmd_.camera.clear();
            cmd_.image.clear();
            settings_.Save();
            StartCamera();
            return;
        } else {
            return;
        }
    }
    settings_.Save();
    Invalidate();
}

// ---------------------------------------------------------------------------
// トレイ・ホットキー
// ---------------------------------------------------------------------------

void App::AddTrayIcon() {
    NOTIFYICONDATAW nid{sizeof(nid)};
    nid.hWnd = hwndTray_;
    nid.uID = kTrayUid;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    nid.uCallbackMessage = WM_APP_TRAY;
    nid.hIcon = (HICON)LoadImageW(hi_, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                  GetSystemMetrics(SM_CYSMICON), LR_SHARED);
    const std::wstring tip = L"CameraKeyboard（" + HotkeyText(settings_.hotkeyMods, settings_.hotkeyVk) + L" で表示）";
    wcsncpy_s(nid.szTip, tip.c_str(), _TRUNCATE);
    if (!Shell_NotifyIconW(NIM_ADD, &nid)) Shell_NotifyIconW(NIM_MODIFY, &nid);
    nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &nid);
}

void App::PromoteTrayIconSoon() {
    promoteTries_ = 0;
    SetTimer(hwndTray_, kPromoteTimer, 500, nullptr);
}

void App::RemoveTrayIcon() {
    NOTIFYICONDATAW nid{sizeof(nid)};
    nid.hWnd = hwndTray_;
    nid.uID = kTrayUid;
    Shell_NotifyIconW(NIM_DELETE, &nid);
}

void App::ShowTrayMenu(int x, int y) {
    HMENU menu = CreatePopupMenu();
    const std::wstring toggle =
        std::wstring(mode_ == Mode::Hidden ? L"表示" : L"非表示") + L"\t" + HotkeyText(settings_.hotkeyMods, settings_.hotkeyVk);
    AppendMenuW(menu, MF_STRING, CMD_TOGGLE, toggle.c_str());
    AppendMenuW(menu, MF_STRING, CMD_SETTINGS, L"設定...");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, CMD_EXIT, L"終了");
    // メニューを正しく閉じるには前面化が必要。閉じたら元のウィンドウへフォーカスを返す。
    HWND prev = GetForegroundWindow();
    SetForegroundWindow(hwndTray_);
    const int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, x, y, 0, hwndTray_, nullptr);
    DestroyMenu(menu);
    if (prev && IsWindow(prev)) SetForegroundWindow(prev);
    switch (cmd) {
    case CMD_TOGGLE:
        Toggle();
        break;
    case CMD_SETTINGS:
        Show();
        OpenSettings(true);
        break;
    case CMD_EXIT:
        Quit();
        break;
    }
}

bool App::RegisterAppHotkey() {
    UnregisterHotKey(hwndTray_, kHotkeyId);
    hotkeyOk_ = RegisterHotKey(hwndTray_, kHotkeyId, settings_.hotkeyMods | MOD_NOREPEAT, settings_.hotkeyVk) != 0;
    hotkeyDown_ = false;
    Log(L"hotkey: %s registered=%d", HotkeyText(settings_.hotkeyMods, settings_.hotkeyVk).c_str(), hotkeyOk_);
    return hotkeyOk_;
}

// mstsc.exe 等のリモートデスクトップは前面時に独自の WH_KEYBOARD_LL を張り、
// RegisterHotKey より先にキーを奪う。前面ウィンドウ切り替え時にフックを張り直すことで
// 本アプリのフックを常にチェーンの先頭に保ち、ホットキーを先に拾う。
void App::InstallKeyboardHook() {
    if (quitting_) return;
    if (hook_) UnhookWindowsHookEx(hook_);
    hook_ = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardHook, hi_, 0);
    hotkeyDown_ = false;
}

void App::UninstallKeyboardHook() {
    if (hook_) UnhookWindowsHookEx(hook_);
    hook_ = nullptr;
    hotkeyDown_ = false;
}

void CALLBACK App::WinEventProc(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) {
    if (!self || self->quitting_) return;
    self->InstallKeyboardHook();
    // mstsc.exe 等がフォアグラウンド化直後に子ウィンドウのフォーカスでフックを張る場合があるため少し遅らせて再度先頭へ
    SetTimer(self->hwndTray_, kRehookTimer, 150, nullptr);
}

// 本体ウィンドウはフォーカスを持てないので、ホットキーの変更時だけ
// 低レベルキーボードフックで変更用のキー入力を拾う。
void App::BeginHotkeyRec() {
    if (recHotkey_) return;
    UnregisterHotKey(hwndTray_, kHotkeyId);
    if (!hook_) InstallKeyboardHook();
    recHotkey_ = hook_ != nullptr;
    if (!recHotkey_) RegisterAppHotkey();
    Invalidate();
}

void App::EndHotkeyRec() {
    if (!recHotkey_) return;
    recHotkey_ = false;
    RegisterAppHotkey();
    Invalidate();
}

void App::OnHotkeyRecorded(UINT mods, UINT vk) {
    if (!recHotkey_) return;
    if (vk == VK_ESCAPE && mods == 0) {
        EndHotkeyRec();
        return;
    }
    if (mods == 0 && !(vk >= VK_F1 && vk <= VK_F24)) {
        Toast(L"Ctrl / Alt / Shift / Win と組み合わせてください", 2);
        return;
    }
    const UINT oldMods = settings_.hotkeyMods, oldVk = settings_.hotkeyVk;
    settings_.hotkeyMods = mods;
    settings_.hotkeyVk = vk;
    EndHotkeyRec(); // 新しい組み合わせで登録を試みる
    if (!hotkeyOk_) {
        settings_.hotkeyMods = oldMods;
        settings_.hotkeyVk = oldVk;
        RegisterAppHotkey();
        Toast(HotkeyText(mods, vk) + L" は他のアプリが使用中です", 2);
    } else {
        settings_.Save();
        AddTrayIcon(); // ツールチップの表記を更新
        Toast(L"ホットキーを " + HotkeyText(mods, vk) + L" に変更しました", 1);
    }
}

LRESULT CALLBACK App::KeyboardHook(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && self) {
        const auto* k = (const KBDLLHOOKSTRUCT*)lp;
        const bool down = (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN);
        const bool up = (wp == WM_KEYUP || wp == WM_SYSKEYUP);
        auto currentMods = [k]() -> UINT {
            UINT mods = 0;
            if (GetAsyncKeyState(VK_CONTROL) & 0x8000) mods |= MOD_CONTROL;
            if ((GetAsyncKeyState(VK_MENU) & 0x8000) || (k->flags & LLKHF_ALTDOWN)) mods |= MOD_ALT;
            if (GetAsyncKeyState(VK_SHIFT) & 0x8000) mods |= MOD_SHIFT;
            if ((GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) & 0x8000) mods |= MOD_WIN;
            return mods;
        };
        if (self->recHotkey_) {
            switch (k->vkCode) {
            case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
            case VK_MENU: case VK_LMENU: case VK_RMENU:
            case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT:
            case VK_LWIN: case VK_RWIN:
                break; // 修飾キーは素通し
            default:
                if (down) PostMessageW(self->hwnd_, WM_APP_HOTKEYREC, currentMods(), k->vkCode);
                return 1; // 記録中のキーは入力先アプリへ渡さない
            }
        } else if (self->hotkeyOk_ && !(k->flags & LLKHF_INJECTED) && k->vkCode == self->settings_.hotkeyVk) {
            if (down && currentMods() == self->settings_.hotkeyMods) {
                if (!self->hotkeyDown_) {
                    self->hotkeyDown_ = true;
                    PostMessageW(self->hwndTray_, WM_APP_HOTKEY, 0, 0);
                }
                return 1; // mstsc.exe 等と RegisterHotKey への二重発火を防ぐ
            }
            if (up && self->hotkeyDown_) {
                self->hotkeyDown_ = false;
                return 1;
            }
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

// ---------------------------------------------------------------------------
// ウィンドウ プロシージャ
// ---------------------------------------------------------------------------

LRESULT CALLBACK App::MainProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (self && self->hwnd_ == h) return self->OnMain(h, m, w, l);
    return DefWindowProcW(h, m, w, l);
}

LRESULT CALLBACK App::TrayProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (self && self->hwndTray_ == h) return self->OnTray(h, m, w, l);
    return DefWindowProcW(h, m, w, l);
}

LRESULT App::OnTray(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_HOTKEY:
        if (w == kHotkeyId) Toggle();
        return 0;
    case WM_APP_HOTKEY:
        Toggle();
        return 0;
    case WM_APP_SHOW:
        if (w & 1) sessionOnce_ = true;
        if (w & 2) sessionTotp_ = true;
        Show();
        Invalidate();
        return 0;
    case WM_TIMER:
        if (w == kPromoteTimer) {
            // エクスプローラーが設定の項目を作るまで少し掛かるので、何度か試す
            const int r = PromoteTrayIcon();
            if (r >= 0 || ++promoteTries_ >= 10) KillTimer(h, kPromoteTimer);
            if (r == 1) { // 入れ直すと新しい設定で表示される
                RemoveTrayIcon();
                AddTrayIcon();
            }
        } else if (w == kRehookTimer) {
            KillTimer(h, kRehookTimer);
            InstallKeyboardHook();
        }
        return 0;
    case WM_APP_TRAY:
        switch (LOWORD(l)) {
        case NIN_SELECT:
        case NIN_KEYSELECT:
            Toggle();
            break;
        case WM_CONTEXTMENU:
            ShowTrayMenu(GET_X_LPARAM(w), GET_Y_LPARAM(w));
            break;
        }
        return 0;
    case WM_ENDSESSION:
        if (w) {
            SaveWindowRect();
            settings_.Save();
        }
        return 0;
    }
    if (m == g_taskbarCreated && g_taskbarCreated) { // エクスプローラーが再起動した
        AddTrayIcon();
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

LRESULT App::OnMain(HWND h, UINT m, WPARAM w, LPARAM l) {
    const float s = dpi_ / 96.f;
    switch (m) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        Paint();
        ValidateRect(h, nullptr);
        return 0;
    case WM_SIZE:
        if (rt_) rt_->Resize(SizeU(std::max<UINT>(1, LOWORD(l)), std::max<UINT>(1, HIWORD(l))));
        Invalidate();
        return 0;
    case WM_DPICHANGED: {
        dpi_ = (float)HIWORD(w);
        if (rt_) rt_->SetDpi(dpi_, dpi_);
        const RECT* r = (const RECT*)l;
        // 自前でドラッグ中は位置を動かさない（カーソルから外れてしまう）
        const UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | (drag_ == Drag::Window || drag_ == Drag::Resize ? SWP_NOMOVE : 0);
        if (drag_ != Drag::Resize) SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, flags);
        Invalidate();
        return 0;
    }
    case WM_TIMER:
        if (w == kTimer) Tick();
        return 0;
    case WM_MOUSEMOVE:
        if (!mouseIn_) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, h, 0};
            TrackMouseEvent(&tme);
            mouseIn_ = true;
        }
        OnMouseMove(GET_X_LPARAM(l) / s, GET_Y_LPARAM(l) / s);
        return 0;
    case WM_MOUSELEAVE:
        mouseIn_ = false;
        if (drag_ == Drag::None) {
            mouse_ = Point2F(-1, -1);
            hotHover_ = H_NONE;
            hoverChunk_ = hoverLine_ = -1;
            Invalidate();
        }
        return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        OnLButtonDown(GET_X_LPARAM(l) / s, GET_Y_LPARAM(l) / s);
        return 0;
    case WM_LBUTTONUP:
        OnLButtonUp(GET_X_LPARAM(l) / s, GET_Y_LPARAM(l) / s);
        return 0;
    case WM_RBUTTONDOWN:
        OnRButtonDown(GET_X_LPARAM(l) / s, GET_Y_LPARAM(l) / s);
        return 0;
    case WM_RBUTTONUP:
        OnRButtonUp(GET_X_LPARAM(l) / s, GET_Y_LPARAM(l) / s);
        return 0;
    case WM_MOUSEWHEEL: {
        POINT p{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        ScreenToClient(h, &p);
        OnWheel(p.x / s, p.y / s, GET_WHEEL_DELTA_WPARAM(w));
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT) {
            SetCursor(PickCursor());
            return TRUE;
        }
        break;
    case WM_CAPTURECHANGED:
        if ((HWND)l != h && (drag_ != Drag::None || pressed_)) {
            drag_ = Drag::None;
            pressed_ = 0;
            bandActive_ = false;
            sel_.clear();
            Invalidate();
        }
        return 0;
    case WM_APP_FRAME:
        OnFrame(w);
        return 0;
    case WM_APP_CAMERA:
        OnCameraEvent(w, (CameraEvent*)l);
        return 0;
    case WM_APP_OCR:
        OnOcrDone((OcrDone*)l);
        return 0;
    case WM_APP_TYPED:
        OnTyped((size_t)w);
        return 0;
    case WM_APP_HOTKEYREC:
        OnHotkeyRecorded((UINT)w, (UINT)l);
        return 0;
    case WM_CLOSE:
        CloseAction();
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
