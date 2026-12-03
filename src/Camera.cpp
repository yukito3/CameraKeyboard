#include "Camera.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wincodec.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

struct Camera::Shared {
    std::mutex m;
    FramePtr latest;
    std::atomic<bool> stop{false};
    std::atomic<bool> posted{false};
    std::atomic<int> rotation{0}; // 取り込んだ映像を時計回りに回す角度
};

namespace {

const DWORD kStream = (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM;

// 使い終わったフレームのバッファを再利用する（毎フレーム数 MB の確保を避ける）。
struct FramePool {
    std::vector<FramePtr> items;
    FramePtr Acquire(int w, int h) {
        for (auto& f : items) {
            if (f.use_count() == 1) { // プールしか参照していない
                if (f->w != w || f->h != h) {
                    f->w = w;
                    f->h = h;
                    f->px.resize((size_t)w * h * 4);
                }
                return f;
            }
        }
        auto f = std::make_shared<Frame>();
        f->w = w;
        f->h = h;
        f->px.resize((size_t)w * h * 4);
        if (items.size() < 6) items.push_back(f);
        return f;
    }
};

void Publish(Camera::Shared& sh, FramePtr f, HWND notify, uint32_t session) {
    {
        std::lock_guard<std::mutex> lock(sh.m);
        sh.latest = std::move(f);
    }
    if (!sh.posted.exchange(true)) PostMessageW(notify, WM_APP_FRAME, session, 0);
}

void PostEvent(HWND notify, uint32_t session, bool ok, HRESULT hr, int w = 0, int h = 0, float fps = 0) {
    auto* ev = new CameraEvent{ok, hr, w, h, fps};
    if (!PostMessageW(notify, WM_APP_CAMERA, session, (LPARAM)ev)) delete ev;
}

struct Format {
    int w = 0, h = 0;
    LONG stride = 0;
    float fps = 0;
};

HRESULT ReadOutputFormat(IMFSourceReader* reader, Format& f) {
    ComPtr<IMFMediaType> type;
    HRESULT hr = reader->GetCurrentMediaType(kStream, &type);
    if (FAILED(hr)) return hr;
    UINT32 w = 0, h = 0;
    hr = MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h);
    if (FAILED(hr)) return hr;
    f.w = (int)w;
    f.h = (int)h;
    f.stride = (LONG)MFGetAttributeUINT32(type.Get(), MF_MT_DEFAULT_STRIDE, w * 4);
    return S_OK;
}

// 解像度は OCR の精度に直結するので、15fps 以上出る中で最大（ただしフル HD まで）を選ぶ。
HRESULT ChooseNativeType(IMFSourceReader* reader, ComPtr<IMFMediaType>& chosen, float& chosenFps) {
    struct Score {
        int fits, fpsOk;
        long long area;
        float fps;
        bool operator<(const Score& o) const {
            if (fits != o.fits) return fits < o.fits;
            if (fpsOk != o.fpsOk) return fpsOk < o.fpsOk;
            if (area != o.area) return area < o.area;
            return fps < o.fps;
        }
    };
    bool have = false;
    Score best{};
    for (int pass = 0; pass < 2 && !have; ++pass) {
        for (DWORD i = 0;; ++i) {
            ComPtr<IMFMediaType> type;
            HRESULT hr = reader->GetNativeMediaType(kStream, i, &type);
            if (FAILED(hr)) break;
            GUID sub{};
            type->GetGUID(MF_MT_SUBTYPE, &sub);
            // 1 周目は H.264 / HEVC を避ける（デコードが重く遅延も大きい）
            if (pass == 0 && (sub == MFVideoFormat_H264 || sub == MFVideoFormat_HEVC || sub == MFVideoFormat_H265)) continue;
            UINT32 w = 0, h = 0, num = 0, den = 0;
            if (FAILED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h)) || !w || !h) continue;
            MFGetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, &num, &den);
            float fps = den ? (float)num / den : 0.f;
            long long area = (long long)w * h;
            bool fits = w <= 1920 && h <= 1200;
            Score s{fits ? 1 : 0, fps >= 14.5f ? 1 : 0, fits ? area : -area, fps};
            if (!have || best < s) {
                have = true;
                best = s;
                chosen = type;
                chosenFps = fps;
            }
        }
    }
    return have ? S_OK : MF_E_INVALIDMEDIATYPE;
}

HRESULT OpenDevice(const std::wstring& id, ComPtr<IMFMediaSource>& source, ComPtr<IMFSourceReader>& reader, Format& fmt) {
    ComPtr<IMFAttributes> attr;
    HRESULT hr = MFCreateAttributes(&attr, 2);
    if (FAILED(hr)) return hr;
    attr->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    attr->SetString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, id.c_str());
    hr = MFCreateDeviceSource(attr.Get(), &source);
    if (FAILED(hr)) return hr;

    ComPtr<IMFAttributes> ra;
    hr = MFCreateAttributes(&ra, 2);
    if (FAILED(hr)) return hr;
    // MJPG / YUY2 / NV12 などを RGB32 へ変換してもらう
    ra->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
    hr = MFCreateSourceReaderFromMediaSource(source.Get(), ra.Get(), &reader);
    if (FAILED(hr)) return hr;

    reader->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    reader->SetStreamSelection(kStream, TRUE);

    ComPtr<IMFMediaType> native;
    float fps = 0;
    if (SUCCEEDED(ChooseNativeType(reader.Get(), native, fps))) {
        reader->SetCurrentMediaType(kStream, nullptr, native.Get());
    }

    ComPtr<IMFMediaType> out;
    hr = MFCreateMediaType(&out);
    if (FAILED(hr)) return hr;
    out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    hr = reader->SetCurrentMediaType(kStream, nullptr, out.Get());
    if (FAILED(hr)) return hr;

    hr = ReadOutputFormat(reader.Get(), fmt);
    fmt.fps = fps;
    return hr;
}

bool CopySample(IMFSample* sample, const Format& fmt, Frame& f, bool& logged) {
    const int rowBytes = fmt.w * 4;
    ComPtr<IMFMediaBuffer> buf;
    DWORD count = 0;
    sample->GetBufferCount(&count);
    HRESULT hr = count == 1 ? sample->GetBufferByIndex(0, &buf) : sample->ConvertToContiguousBuffer(&buf);
    if (FAILED(hr)) return false;

    // IMF2DBuffer は先頭行へのポインタと符号付きピッチを返すので、上下の向きを気にせずコピーできる
    ComPtr<IMF2DBuffer> buf2d;
    if (SUCCEEDED(buf.As(&buf2d))) {
        BYTE* scan0 = nullptr;
        LONG pitch = 0;
        if (SUCCEEDED(buf2d->Lock2D(&scan0, &pitch))) {
            if (!logged) Log(L"camera: 2D buffer, pitch=%ld", pitch);
            logged = true;
            for (int y = 0; y < fmt.h; ++y) memcpy(f.px.data() + (size_t)y * rowBytes, scan0 + (ptrdiff_t)y * pitch, rowBytes);
            buf2d->Unlock2D();
            return true;
        }
    }

    BYTE* p = nullptr;
    DWORD maxLen = 0, len = 0;
    if (FAILED(buf->Lock(&p, &maxLen, &len))) return false;
    const LONG stride = fmt.stride ? fmt.stride : rowBytes;
    const size_t absStride = (size_t)std::abs(stride);
    bool ok = absStride >= (size_t)rowBytes && (size_t)len >= absStride * fmt.h;
    if (ok) {
        if (!logged) Log(L"camera: 1D buffer, stride=%ld", stride);
        logged = true;
        for (int y = 0; y < fmt.h; ++y) {
            const BYTE* src = stride > 0 ? p + absStride * y : p + absStride * (fmt.h - 1 - y);
            memcpy(f.px.data() + (size_t)y * rowBytes, src, rowBytes);
        }
    }
    buf->Unlock();
    return ok;
}

void CaptureThread(std::shared_ptr<Camera::Shared> sh, std::wstring deviceId, HWND notify, uint32_t session) {
    HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
        ComPtr<IMFMediaSource> source;
        ComPtr<IMFSourceReader> reader;
        Format fmt;
        HRESULT hr = OpenDevice(deviceId, source, reader, fmt);
        if (FAILED(hr) || fmt.w <= 0 || fmt.h <= 0) {
            Log(L"camera: open failed hr=0x%08X", (unsigned)hr);
            if (!sh->stop) PostEvent(notify, session, false, FAILED(hr) ? hr : E_FAIL);
        } else {
            Log(L"camera: opened %dx%d %.1ffps stride=%ld", fmt.w, fmt.h, fmt.fps, fmt.stride);
            PostEvent(notify, session, true, S_OK, fmt.w, fmt.h, fmt.fps);
            FramePool pool;
            Frame raw; // 回すときの作業用
            uint64_t seq = 0;
            bool logged = false;
            int empty = 0;
            while (!sh->stop) {
                DWORD flags = 0;
                LONGLONG ts = 0;
                ComPtr<IMFSample> sample;
                hr = reader->ReadSample(kStream, 0, nullptr, &flags, &ts, &sample);
                if (sh->stop) break;
                if (FAILED(hr) || (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM))) {
                    Log(L"camera: read failed hr=0x%08X flags=0x%X", (unsigned)hr, flags);
                    PostEvent(notify, session, false, FAILED(hr) ? hr : MF_E_END_OF_STREAM);
                    break;
                }
                if (flags & (MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED | MF_SOURCE_READERF_NATIVEMEDIATYPECHANGED)) {
                    ReadOutputFormat(reader.Get(), fmt);
                }
                if (!sample) {
                    if (++empty > 600) { // ストリームは生きているのにフレームが来ない
                        PostEvent(notify, session, false, MF_E_HW_MFT_FAILED_START_STREAMING);
                        break;
                    }
                    continue;
                }
                empty = 0;
                // 横向きにかざされた文字を読めるよう、必要なら取り込むときに回しておく
                // （表示・文字認識・クリック位置がすべて回した画像の上でそろう）
                const int rot = sh->rotation.load();
                FramePtr f;
                if (rot == 0) {
                    f = pool.Acquire(fmt.w, fmt.h);
                    if (!CopySample(sample.Get(), fmt, *f, logged)) continue;
                } else {
                    raw.w = fmt.w;
                    raw.h = fmt.h;
                    raw.px.resize((size_t)fmt.w * fmt.h * 4);
                    if (!CopySample(sample.Get(), fmt, raw, logged)) continue;
                    f = (rot % 180) ? pool.Acquire(fmt.h, fmt.w) : pool.Acquire(fmt.w, fmt.h);
                    RotateBgrx(raw.px.data(), fmt.w, fmt.h, rot, f->px.data());
                }
                f->seq = ++seq;
                f->session = session;
                f->rotation = rot;
                if ((seq % 60) == 1) Log(L"camera: frame %llu", (unsigned long long)seq);
                Publish(*sh, std::move(f), notify, session);
            }
        }
        if (source) source->Shutdown(); // デバイスをすぐ解放する（カメラの LED も消える）
        Log(L"camera: stopped");
    }
    if (SUCCEEDED(hrCo)) CoUninitialize();
}

void ImageThread(std::shared_ptr<Camera::Shared> sh, std::wstring path, HWND notify, uint32_t session) {
    HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    FramePtr frame;
    HRESULT hr = S_OK;
    {
        ComPtr<IWICImagingFactory> wic;
        ComPtr<IWICBitmapDecoder> dec;
        ComPtr<IWICBitmapFrameDecode> src;
        ComPtr<IWICFormatConverter> conv;
        hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
        if (SUCCEEDED(hr)) hr = wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec);
        if (SUCCEEDED(hr)) hr = dec->GetFrame(0, &src);
        if (SUCCEEDED(hr)) hr = wic->CreateFormatConverter(&conv);
        if (SUCCEEDED(hr)) hr = conv->Initialize(src.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom);
        UINT w = 0, h = 0;
        if (SUCCEEDED(hr)) hr = conv->GetSize(&w, &h);
        if (SUCCEEDED(hr) && w && h) {
            frame = std::make_shared<Frame>();
            frame->w = (int)w;
            frame->h = (int)h;
            frame->px.resize((size_t)w * h * 4);
            frame->session = session;
            frame->seq = 1;
            hr = conv->CopyPixels(nullptr, w * 4, (UINT)frame->px.size(), frame->px.data());
        }
    }
    if (FAILED(hr) || !frame) {
        PostEvent(notify, session, false, FAILED(hr) ? hr : E_FAIL);
    } else {
        PostEvent(notify, session, true, S_OK, frame->w, frame->h, 15.f);
        FramePtr shown = frame;
        int shownRot = 0;
        while (!sh->stop) {
            const int rot = sh->rotation.load();
            if (rot != shownRot) {
                shown = rot ? RotatedCopy(*frame, rot) : frame;
                shownRot = rot;
            }
            Publish(*sh, shown, notify, session);
            Sleep(66);
        }
    }
    if (SUCCEEDED(hrCo)) CoUninitialize();
}

} // namespace

void Camera::GlobalInit() { MFStartup(MF_VERSION, MFSTARTUP_LITE); }
void Camera::GlobalShutdown() { MFShutdown(); }

std::vector<CameraInfo> Camera::Enumerate() {
    std::vector<CameraInfo> out;
    ComPtr<IMFAttributes> attr;
    if (FAILED(MFCreateAttributes(&attr, 1))) return out;
    attr->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    IMFActivate** devs = nullptr;
    UINT32 n = 0;
    if (FAILED(MFEnumDeviceSources(attr.Get(), &devs, &n))) return out;
    for (UINT32 i = 0; i < n; ++i) {
        CameraInfo ci;
        WCHAR* s = nullptr;
        UINT32 len = 0;
        if (SUCCEEDED(devs[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &s, &len))) {
            ci.name = s;
            CoTaskMemFree(s);
        }
        s = nullptr;
        if (SUCCEEDED(devs[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, &s, &len))) {
            ci.id = s;
            CoTaskMemFree(s);
        }
        devs[i]->Release();
        if (!ci.id.empty()) out.push_back(std::move(ci));
    }
    CoTaskMemFree(devs);
    return out;
}

void Camera::Launch(const std::wstring& arg, HWND notify, bool image) {
    Stop();
    ++session_;
    shared_ = std::make_shared<Shared>();
    shared_->rotation = rotation_;
    thread_ = std::thread(image ? ImageThread : CaptureThread, shared_, arg, notify, session_);
}

void Camera::Start(const std::wstring& deviceId, HWND notify) { Launch(deviceId, notify, false); }
void Camera::StartImage(const std::wstring& path, HWND notify) { Launch(path, notify, true); }

void Camera::Stop() {
    if (!shared_) return;
    shared_->stop = true;
    if (thread_.joinable()) {
        // ReadSample はフレームが来るまで戻らない。固まったデバイスで UI を道連れにしない。
        if (WaitForSingleObject((HANDLE)thread_.native_handle(), 2500) == WAIT_OBJECT_0) thread_.join();
        else thread_.detach();
    }
    shared_.reset();
}

void Camera::SetRotation(int rot) {
    rotation_ = ((rot % 360) + 360) % 360;
    if (shared_) shared_->rotation = rotation_;
}

void Camera::RequestStop() {
    if (shared_) shared_->stop = true;
}

FramePtr Camera::Latest() {
    if (!shared_) return nullptr;
    std::lock_guard<std::mutex> lock(shared_->m);
    return shared_->latest;
}

void Camera::AckFrame() {
    if (shared_) shared_->posted = false;
}
