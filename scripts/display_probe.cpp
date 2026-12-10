#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using Microsoft::WRL::ComPtr;

constexpr int markerCells = 32;

LONGLONG ticks()
{
    LARGE_INTEGER value{};
    QueryPerformanceCounter(&value);
    return value.QuadPart;
}

void check(HRESULT result, const char* operation)
{
    if (SUCCEEDED(result)) return;
    std::ostringstream message;
    message << operation << " failed (0x" << std::hex << static_cast<unsigned long>(result) << ')';
    throw std::runtime_error(message.str());
}

void reportDisplay(const DXGI_OUTPUT_DESC& output)
{
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!EnumDisplaySettingsW(output.DeviceName, ENUM_CURRENT_SETTINGS, &mode)) {
        throw std::runtime_error("Could not read the current Windows display mode.");
    }
    std::cout << "DisplayWidth=" << mode.dmPelsWidth << '\n'
              << "DisplayHeight=" << mode.dmPelsHeight << '\n'
              << "DisplayHz=" << mode.dmDisplayFrequency << '\n'
              << "RemoteSession=" << GetSystemMetrics(SM_REMOTESESSION) << '\n';

    UINT32 paths = 0, modes = 0;
    LONG status = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes);
    if (status != ERROR_SUCCESS) {
        std::cout << "DisplayConfigError=" << status << '\n';
        return;
    }
    std::vector<DISPLAYCONFIG_PATH_INFO> pathInfo(paths);
    std::vector<DISPLAYCONFIG_MODE_INFO> modeInfo(modes);
    status = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, pathInfo.data(), &modes, modeInfo.data(), nullptr);
    if (status != ERROR_SUCCESS) {
        std::cout << "DisplayConfigError=" << status << '\n';
        return;
    }
    for (UINT32 i = 0; i < paths; ++i) {
        const auto& path = pathInfo[i];
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source), path.sourceInfo.adapterId, path.sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS || std::wstring(source.viewGdiDeviceName) != output.DeviceName) continue;
        const auto& target = path.targetInfo;
        std::cout << "OutputTechnology=" << static_cast<UINT32>(target.outputTechnology) << '\n'
                  << "TargetRefreshNumerator=" << target.refreshRate.Numerator << '\n'
                  << "TargetRefreshDenominator=" << target.refreshRate.Denominator << '\n';
        break;
    }
}

struct DisplayOutput {
    DXGI_OUTPUT_DESC description;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput> output;
};

DisplayOutput primaryDisplay()
{
    ComPtr<IDXGIFactory1> factory;
    check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");
    const auto monitor = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    for (UINT a = 0; ; ++a) {
        ComPtr<IDXGIAdapter1> adapter;
        const auto status = factory->EnumAdapters1(a, &adapter);
        if (status == DXGI_ERROR_NOT_FOUND) break;
        check(status, "EnumAdapters1");
        for (UINT o = 0; ; ++o) {
            ComPtr<IDXGIOutput> candidate;
            const auto found = adapter->EnumOutputs(o, &candidate);
            if (found == DXGI_ERROR_NOT_FOUND) break;
            check(found, "EnumOutputs");
            DXGI_OUTPUT_DESC description{};
            check(candidate->GetDesc(&description), "IDXGIOutput::GetDesc");
            if (description.AttachedToDesktop && description.Monitor == monitor) return {description, adapter, candidate};
        }
    }
    throw std::runtime_error("No attached DXGI output for the primary display.");
}

struct DisplayCapture {
    DXGI_OUTPUT_DESC output;
    ComPtr<IDXGIOutputDuplication> duplication;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Texture2D> scanline;

    explicit DisplayCapture(const DisplayOutput& display) : output(display.description)
    {
        ComPtr<ID3D11Device> device;
        check(D3D11CreateDevice(display.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                D3D11_SDK_VERSION, &device, nullptr, &context), "D3D11CreateDevice");
        ComPtr<IDXGIOutput1> source;
        check(display.output.As(&source), "IDXGIOutput1");
        check(source->DuplicateOutput(device.Get(), &duplication), "DuplicateOutput");
        DXGI_OUTDUPL_DESC mode{};
        duplication->GetDesc(&mode);
        if (mode.Rotation != DXGI_MODE_ROTATION_IDENTITY || mode.ModeDesc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) {
            throw std::runtime_error("The primary display must use landscape orientation and BGRA desktop duplication.");
        }
        const D3D11_TEXTURE2D_DESC tex{mode.ModeDesc.Width, 1, 1, 1, mode.ModeDesc.Format,
                                      {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
        check(device->CreateTexture2D(&tex, nullptr, &scanline), "CreateTexture2D");
    }

    int readMarker(IDXGIResource* desktop, const RECT& client) const
    {
        const auto& bounds = output.DesktopCoordinates;
        const auto width = client.right - client.left;
        const auto height = client.bottom - client.top;
        if (client.left < bounds.left || client.top < bounds.top || client.right > bounds.right
            || client.bottom > bounds.bottom || width < 280 || height <= 0) return -2;

        // The colored cells are encoded in the source video. Read only their center scanline.
        const auto x = static_cast<UINT>(client.left - bounds.left + width / 20);
        const auto y = static_cast<UINT>(client.top - bounds.top + height / 12);
        const D3D11_BOX area{x, y, 0, x + static_cast<UINT>(width * 2 / 5), y + 1, 1};
        ComPtr<ID3D11Texture2D> frame;
        check(desktop->QueryInterface(IID_PPV_ARGS(&frame)), "Desktop texture");
        context->CopySubresourceRegion(scanline.Get(), 0, 0, 0, 0, frame.Get(), 0, &area);
        D3D11_MAPPED_SUBRESOURCE data{};
        check(context->Map(scanline.Get(), 0, D3D11_MAP_READ, 0, &data), "Map marker scanline");
        const auto* bytes = static_cast<const unsigned char*>(data.pData);
        std::uint32_t marker = 0;
        bool validLevels = true;
        for (int i = 0; i < markerCells; ++i) {
            const auto* sample = bytes + 4 * ((2 * i + 1) * width / 160);
            const int brightness = (sample[0] + sample[1] + sample[2]) / 3;
            validLevels &= brightness < 64 || brightness > 192;
            marker = (marker << 1) | static_cast<unsigned>(brightness > 192);
        }
        context->Unmap(scanline.Get(), 0);
        const int id = (marker >> 8) & 0xffff;
        if (!validLevels || (marker >> 24) != 0xa6 || (marker & 0xff) != ((id * 73u + (id >> 8) * 29u + 199u) & 0xff)) return -1;
        return id;
    }
};

struct WindowSearch {
    DWORD pid;
    HWND window = nullptr;
};

BOOL CALLBACK findPreview(HWND window, LPARAM arg)
{
    auto& search = *reinterpret_cast<WindowSearch*>(arg);
    DWORD owner = 0;
    GetWindowThreadProcessId(window, &owner);
    if (owner != search.pid || !IsWindowVisible(window) || GetWindow(window, GW_OWNER)) return TRUE;
    search.window = window;
    return FALSE;
}

std::wstring quote(const std::wstring& value)
{
    std::wstring quoted = L"\"";
    std::size_t slashes = 0;
    for (const wchar_t ch : value) {
        if (ch == L'\\') {
            ++slashes;
            continue;
        }
        quoted.append(ch == L'"' ? 2 * slashes + 1 : slashes, L'\\');
        quoted += ch;
        slashes = 0;
    }
    quoted.append(2 * slashes, L'\\');
    return quoted + L'"';
}

struct Player {
    PROCESS_INFORMATION process{};
    LONGLONG started;

    Player(int argc, wchar_t** argv) : started(0)
    {
        std::wstring command;
        for (int i = 0; i < argc; ++i) {
            if (i) command += L' ';
            command += quote(argv[i]);
        }
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        started = ticks();
        if (!CreateProcessW(argv[0], command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
            check(HRESULT_FROM_WIN32(GetLastError()), "CreateProcessW");
        }
        CloseHandle(process.hThread);
    }

    ~Player()
    {
        CloseHandle(process.hProcess);
    }
};

int record(bool timingOnly, const std::filesystem::path& output, int timeout, int argc, wchar_t** argv)
{
    const auto display = primaryDisplay();
    reportDisplay(display.description);
    std::optional<DisplayCapture> capture;
    if (timingOnly) {
        DWM_TIMING_INFO timing{};
        timing.cbSize = sizeof(timing);
        if (SUCCEEDED(DwmGetCompositionTimingInfo(nullptr, &timing))) {
            std::cout << "DwmRefreshNumerator=" << timing.rateRefresh.uiNumerator << '\n'
                      << "DwmRefreshDenominator=" << timing.rateRefresh.uiDenominator << '\n';
        }
    } else {
        capture.emplace(display);
    }
    std::ofstream out(output);
    if (!out) throw std::runtime_error("Could not open the display CSV.");
    out << (timingOnly ? "vblank_qpc,process_elapsed_ms,window_state,preview_foreground\n"
                       : "qpc_ticks,process_elapsed_ms,accumulated_frames,marker_id\n") << std::fixed << std::setprecision(3);
    LARGE_INTEGER frequency{};
    QueryPerformanceFrequency(&frequency);
    std::cout << "QpcFrequency=" << frequency.QuadPart << '\n';

    Player child(argc, argv);
    WindowSearch preview{child.process.dwProcessId};
    const auto seconds = [&](LONGLONG at) { return static_cast<double>(at - child.started) / frequency.QuadPart; };
    bool reportedBounds = false;
    unsigned vblankSamples = 0;
    int windowState = 0;
    bool foreground = false;
    LONGLONG nextWindowCheck = 0;
    std::string captureError;
    try {
        while (WaitForSingleObject(child.process.hProcess, 0) == WAIT_TIMEOUT && seconds(ticks()) < timeout) {
            if (!preview.window) EnumWindows(findPreview, reinterpret_cast<LPARAM>(&preview));
            RECT client{};
            const bool visible = preview.window && IsWindowVisible(preview.window) && GetClientRect(preview.window, &client);
            if (visible && !reportedBounds) {
                std::cout << "ClientWidth=" << client.right - client.left << '\n'
                          << "ClientHeight=" << client.bottom - client.top << '\n';
                reportedBounds = true;
            }
            if (timingOnly) {
                check(display.output->WaitForVBlank(), "WaitForVBlank");
                const auto at = ticks();
                const auto elapsed = seconds(at);
                if (at >= nextWindowCheck) {
                    nextWindowCheck = at + frequency.QuadPart / 4;
                    windowState = 0;
                    foreground = false;
                    if (visible) {
                        DWORD cloaked = 0;
                        DwmGetWindowAttribute(preview.window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
                        windowState = 1;
                        if (IsIconic(preview.window)) windowState = 2;
                        else if (cloaked) windowState = 3;
                        foreground = GetForegroundWindow() == preview.window;
                    }
                }
                out << at << ',' << elapsed * 1000 << ',' << windowState << ',' << foreground << '\n';
                // Bound the sample rate on drivers that return early.
                if (++vblankSamples > 2000 && elapsed < 1.0) throw std::runtime_error("WaitForVBlank returned without waiting for refresh.");
                continue;
            }
            DXGI_OUTDUPL_FRAME_INFO info{};
            ComPtr<IDXGIResource> desktop;
            const auto status = capture->duplication->AcquireNextFrame(50, &info, &desktop);
            if (status == DXGI_ERROR_WAIT_TIMEOUT) continue;
            check(status, "AcquireNextFrame");
            if (visible && info.LastPresentTime.QuadPart) {
                MapWindowPoints(preview.window, HWND_DESKTOP, reinterpret_cast<POINT*>(&client), 2);
                out << info.LastPresentTime.QuadPart << ',' << seconds(info.LastPresentTime.QuadPart) * 1000 << ','
                    << info.AccumulatedFrames << ',' << capture->readMarker(desktop.Get(), client) << '\n';
            }
            check(capture->duplication->ReleaseFrame(), "ReleaseFrame");
        }
    } catch (const std::exception& error) {
        captureError = error.what();
        capture.reset();
    }

    const auto remainingMs = static_cast<DWORD>(std::max(0.0, (timeout - seconds(ticks())) * 1000));
    const auto wait = WaitForSingleObject(child.process.hProcess, remainingMs);
    if (wait == WAIT_TIMEOUT) {
        TerminateProcess(child.process.hProcess, 124);
        WaitForSingleObject(child.process.hProcess, 5000);
    }
    DWORD exit = 0;
    if (!GetExitCodeProcess(child.process.hProcess, &exit)) check(HRESULT_FROM_WIN32(GetLastError()), "GetExitCodeProcess");
    std::cout << "ChildExit=" << exit << '\n' << "ProcessWallMs=" << seconds(ticks()) * 1000 << '\n';
    if (wait == WAIT_FAILED) throw std::runtime_error("Could not wait for PSK Lab.");
    if (!captureError.empty()) throw std::runtime_error(captureError);
    if (!reportedBounds) throw std::runtime_error("No visible PSK Lab preview window was observed.");
    if (!out.flush()) throw std::runtime_error("Could not finish the display CSV.");
    return exit == 0 ? 0 : 1;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc < 6) {
        std::cerr << "Usage: psklab_display_probe <desktop|timing> <display.csv> <timeout-seconds> <PSKLab.exe> <live arguments>\n";
        return 2;
    }
    try {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        const std::wstring mode = argv[1];
        if (mode != L"desktop" && mode != L"timing") throw std::runtime_error("Select desktop or timing mode.");
        const int timeout = std::stoi(argv[3]);
        if (timeout < 1 || timeout > 3600) throw std::runtime_error("Timeout must be between 1 and 3600 seconds.");
        return record(mode == L"timing", argv[2], timeout, argc - 4, argv + 4);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 2;
    }
}
