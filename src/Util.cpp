#include "Common.h"

#include <cstdarg>
#include <cstdio>

namespace {
std::mutex g_logMutex;
std::wstring g_logPath;
}

void LogInit(const std::wstring& path) {
    g_logPath = path;
    DeleteFileW(path.c_str());
}

bool LogEnabled() { return !g_logPath.empty(); }

// --log <file> を付けて起動したときだけ書く。認識したテキスト（パスワードかもしれない）を含むので、
// 既定ではどこにも出力しない。
void Log(const wchar_t* fmt, ...) {
    if (g_logPath.empty()) return;
    wchar_t buf[1024];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, _TRUNCATE, fmt, ap);
    va_end(ap);
    std::lock_guard<std::mutex> lock(g_logMutex);
    FILE* f = nullptr;
    if (_wfopen_s(&f, g_logPath.c_str(), L"a, ccs=UTF-8") == 0 && f) {
        fwprintf(f, L"%s\n", buf);
        fclose(f);
    }
}

void RotateBgrx(const uint8_t* src, int w, int h, int rot, uint8_t* dst) {
    const uint32_t* s = reinterpret_cast<const uint32_t*>(src);
    uint32_t* d = reinterpret_cast<uint32_t*>(dst);
    rot = ((rot % 360) + 360) % 360;
    if (rot == 0) {
        memcpy(dst, src, (size_t)w * h * 4);
        return;
    }
    for (int y = 0; y < h; ++y) {
        const uint32_t* row = s + (size_t)y * w;
        if (rot == 90) {
            for (int x = 0; x < w; ++x) d[(size_t)x * h + (h - 1 - y)] = row[x];
        } else if (rot == 180) {
            uint32_t* out = d + (size_t)(h - 1 - y) * w + (w - 1);
            for (int x = 0; x < w; ++x) *(out - x) = row[x];
        } else { // 270
            for (int x = 0; x < w; ++x) d[(size_t)(w - 1 - x) * h + y] = row[x];
        }
    }
}

FramePtr RotatedCopy(const Frame& f, int rot) {
    auto r = std::make_shared<Frame>();
    const bool swap = (rot % 180) != 0;
    r->w = swap ? f.h : f.w;
    r->h = swap ? f.w : f.h;
    r->px.resize(f.px.size());
    r->seq = f.seq;
    r->session = f.session;
    r->rotation = (f.rotation + rot) % 360;
    RotateBgrx(f.px.data(), f.w, f.h, rot, r->px.data());
    return r;
}
