#include "App.h"

#include <roapi.h>
#include <shellapi.h>

namespace {

CmdLine ParseCommandLine() {
    CmdLine c;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return c;
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        const bool hasValue = i + 1 < argc;
        if (a == L"--tray") c.tray = true;
        else if (a == L"--once") c.once = true;
        else if (a == L"--totp") c.totp = true;
        else if (a == L"--camera" && hasValue) c.camera = argv[++i];
        else if (a == L"--image" && hasValue) c.image = argv[++i];
        else if (a == L"--log" && hasValue) c.log = argv[++i];
    }
    LocalFree(argv);
    return c;
}

} // namespace

int APIENTRY wWinMain(_In_ HINSTANCE hInstance, _In_opt_ HINSTANCE, _In_ LPWSTR, _In_ int) {
    const CmdLine cmd = ParseCommandLine();
    if (!cmd.log.empty()) LogInit(cmd.log);

    // 多重起動したら、常駐中のインスタンスにウィンドウを出してもらって終了する。
    // （Windows のショートカットに割り当てたキーからの起動もこの経路で動く）
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\CameraKeyboard.SingleInstance");
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (!cmd.tray) {
            if (HWND h = FindWindowW(kTrayClass, nullptr)) PostMessageW(h, WM_APP_SHOW, (cmd.once ? 1 : 0) | (cmd.totp ? 2 : 0), 0);
        }
        CloseHandle(mutex);
        return 0;
    }

    const HRESULT hrRo = RoInitialize(RO_INIT_SINGLETHREADED);
    Camera::GlobalInit();
    int rc = 1;
    {
        App app;
        if (app.Init(hInstance, cmd)) rc = app.Run();
        app.Shutdown();
    }
    Camera::GlobalShutdown();
    if (SUCCEEDED(hrRo)) RoUninitialize();
    if (mutex) CloseHandle(mutex);
    return rc;
}
