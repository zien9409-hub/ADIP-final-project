#include <windows.h>
#include <shellapi.h>
#include <winhttp.h>

#include <array>
#include <chrono>
#include <cwchar>
#include <filesystem>
#include <memory>
#include <string>

namespace {

namespace fs = std::filesystem;
using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
using HttpHandle = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;

constexpr std::array<INTERNET_PORT, 4> ports = {8080, 8081, 8082, 8083};

int ShowError(const wchar_t* message)
{
    MessageBoxW(nullptr, message, L"多焦影像融合", MB_OK | MB_ICONERROR);
    return 1;
}

fs::path ProjectFolder()
{
    // 從啟動器本身的位置找專案，檔案總管的目前工作資料夾可以不同。
    std::wstring filename(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, filename.data(), static_cast<DWORD>(filename.size()));
    if (length == 0 || length >= filename.size()) {
        return {};
    }
    filename.resize(length);
    return fs::path(filename).parent_path();
}

bool FusionServiceReady(HINTERNET session, INTERNET_PORT port)
{
    const HttpHandle connection(WinHttpConnect(session, L"127.0.0.1", port, 0), WinHttpCloseHandle);
    if (!connection) {
        return false;
    }
    const HttpHandle request(WinHttpOpenRequest(connection.get(), L"GET", L"/api/health", nullptr,
                                              WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0),
                             WinHttpCloseHandle);
    if (!request) {
        return false;
    }
    DWORD disabled = WINHTTP_DISABLE_REDIRECTS;
    if (!WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)) ||
        !WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) {
        return false;
    }
    // 用服務自己的回應辨識融合網頁，其他程式也可能使用同一個連接埠。
    wchar_t marker[16]{};
    DWORD size = sizeof(marker);
    return WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_CUSTOM, L"X-ADIP-Web",
                               marker, &size, WINHTTP_NO_HEADER_INDEX) &&
           std::wcscmp(marker, L"fusion") == 0;
}

int OpenBrowser(INTERNET_PORT port)
{
    const auto url = L"http://127.0.0.1:" + std::to_wstring(port) + L"/";
    const HINSTANCE opened = ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(opened) <= 32) {
        const auto message = L"無法開啟預設瀏覽器。請在瀏覽器開啟以下網址。\n" + url;
        return ShowError(message.c_str());
    }
    return 0;
}

int Launch()
{
    const auto project = ProjectFolder();
    if (project.empty() || !fs::is_regular_file(project / L"web" / L"server.js")) {
        return ShowError(L"請將 Open-Fusion-Web.exe 放在專案根目錄，再雙擊開啟。");
    }
    if (!fs::is_regular_file(project / L"build" / L"adip-finals.exe")) {
        return ShowError(L"找不到 build/adip-finals.exe。請先編譯影像融合程式。");
    }

    const HttpHandle session(WinHttpOpen(L"ADIP Fusion Launcher", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0),
                             WinHttpCloseHandle);
    if (!session || !WinHttpSetTimeouts(session.get(), 400, 400, 400, 400)) {
        return ShowError(L"無法檢查本機影像融合服務。");
    }
    for (const auto port : ports) {
        if (FusionServiceReady(session.get(), port)) {
            return OpenBrowser(port);
        }
    }

    for (const auto port : ports) {
        auto command = L"node.exe web\\server.js --port " + std::to_wstring(port);
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        // Node 在背景執行，網頁就緒後才開瀏覽器。
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                            nullptr, project.c_str(), &startup, &process)) {
            if (GetLastError() == ERROR_FILE_NOT_FOUND) {
                return ShowError(L"找不到 Node.js。請確認 Windows 可以從 PATH 執行 node.exe。");
            }
            return ShowError(L"Windows 無法啟動本機影像融合服務。");
        }
        const Handle server(process.hProcess, CloseHandle);
        CloseHandle(process.hThread);

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        while (WaitForSingleObject(server.get(), 100) == WAIT_TIMEOUT) {
            if (FusionServiceReady(session.get(), port)) {
                return OpenBrowser(port);
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                TerminateProcess(server.get(), 1);
                break;
            }
        }
    }
    return ShowError(L"本機服務無法啟動。請確認 Node.js 可執行，以及連接埠 8080 到 8083 至少有一個可用。");
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    // 連續雙擊時，讓第二份啟動器等第一份檢查完服務。
    const Handle lock(CreateMutexW(nullptr, FALSE, L"Local\\ADIP-Fusion-Web-Launcher"), CloseHandle);
    if (!lock) {
        return ShowError(L"無法初始化影像融合啟動器。");
    }
    const DWORD wait = WaitForSingleObject(lock.get(), 40000);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
        return ShowError(L"正在啟動本機影像融合服務，請稍後再試。");
    }
    int result;
    try {
        result = Launch();
    } catch (const fs::filesystem_error&) {
        result = ShowError(L"無法讀取專案資料夾。請確認執行檔位於可存取的專案根目錄。");
    }
    ReleaseMutex(lock.get());
    return result;
}
