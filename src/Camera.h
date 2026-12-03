#pragma once
#include "Common.h"

struct CameraInfo {
    std::wstring name;
    std::wstring id; // デバイスのシンボリックリンク
};

struct CameraEvent {
    bool ok = false;
    HRESULT hr = S_OK;
    int w = 0, h = 0;
    float fps = 0;
};

// Media Foundation でカメラを開き、専用スレッドでフレームを取り込む。
class Camera {
public:
    static void GlobalInit();
    static void GlobalShutdown();
    static std::vector<CameraInfo> Enumerate();

    ~Camera() { Stop(); }
    void Start(const std::wstring& deviceId, HWND notify);
    void StartImage(const std::wstring& path, HWND notify); // 静止画をカメラ代わりにする（動作確認用）
    void Stop();        // 取り込みスレッドの終了を待つ
    void RequestStop(); // 待たずに止める（デバイスはスレッドが自分で解放する）。UI を固めたくないとき用
    FramePtr Latest();
    void AckFrame(); // WM_APP_FRAME を処理したら呼ぶ（通知の多重投稿を防ぐ）
    uint32_t Session() const { return session_; }
    void SetRotation(int rot); // 取り込む映像を時計回りに回す（0 / 90 / 180 / 270）
    int Rotation() const { return rotation_; }

    struct Shared;

private:
    void Launch(const std::wstring& arg, HWND notify, bool image);

    std::shared_ptr<Shared> shared_;
    std::thread thread_;
    uint32_t session_ = 0;
    int rotation_ = 0;
};
