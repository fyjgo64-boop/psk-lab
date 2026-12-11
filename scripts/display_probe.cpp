#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi1_6.h>
#include <DirectXPackedVector.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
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
              << "OutputRotation=" << output.Rotation << '\n'
              << "DesktopOrientation=" << mode.dmDisplayOrientation << '\n'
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
                  << "TargetRotation=" << target.rotation << '\n'
                  << "TargetRefreshNumerator=" << target.refreshRate.Numerator << '\n'
                  << "TargetRefreshDenominator=" << target.refreshRate.Denominator << '\n';
        if (target.modeInfoIdx < modes && modeInfo[target.modeInfoIdx].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_TARGET) {
            const auto pixels = modeInfo[target.modeInfoIdx].targetMode.targetVideoSignalInfo.activeSize;
            std::cout << "SignalWidth=" << pixels.cx << '\n' << "SignalHeight=" << pixels.cy << '\n';
        }
        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO advanced{};
        advanced.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO, sizeof(advanced), target.adapterId, target.id};
        if (DisplayConfigGetDeviceInfo(&advanced.header) == ERROR_SUCCESS) {
            std::cout << "AdvancedColorSupported=" << advanced.advancedColorSupported << '\n'
                      << "AdvancedColorEnabled=" << advanced.advancedColorEnabled << '\n';
        }
        break;
    }
}

struct DisplayOutput {
    DXGI_OUTPUT_DESC description;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput> output;
};

void reportOutputColor(IDXGIOutput* output)
{
    ComPtr<IDXGIOutput6> source;
    DXGI_OUTPUT_DESC1 description{};
    if (SUCCEEDED(output->QueryInterface(IID_PPV_ARGS(&source))) && SUCCEEDED(source->GetDesc1(&description))) {
        std::cout << "OutputColorSpace=" << description.ColorSpace << '\n'
                  << "OutputBitsPerColor=" << description.BitsPerColor << '\n';
    }
}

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

DWM_TIMING_INFO compositionTiming()
{
    DWM_TIMING_INFO timing{};
    timing.cbSize = sizeof(timing);
    if (FAILED(DwmGetCompositionTimingInfo(nullptr, &timing))) return {};
    return timing;
}

void reportCompositionRate(const DWM_TIMING_INFO& timing)
{
    if (timing.rateRefresh.uiDenominator) {
        std::cout << "DwmRefreshNumerator=" << timing.rateRefresh.uiNumerator << '\n'
                  << "DwmRefreshDenominator=" << timing.rateRefresh.uiDenominator << '\n';
    }
}

LONGLONG reportQpcFrequency()
{
    LARGE_INTEGER frequency{};
    if (!QueryPerformanceFrequency(&frequency)) throw std::runtime_error("Could not read the QPC frequency.");
    std::cout << "QpcFrequency=" << frequency.QuadPart << '\n';
    return frequency.QuadPart;
}

int recordRefresh(const std::filesystem::path& output, int duration)
{
    const auto display = primaryDisplay();
    reportDisplay(display.description);
    reportOutputColor(display.output.Get());
    const auto frequency = reportQpcFrequency();
    std::ofstream out(output);
    if (!out) throw std::runtime_error("Could not open the display CSV.");
    out << "vblank_qpc\n";
    reportCompositionRate(compositionTiming());
    const auto start = ticks();
    const auto end = start + duration * frequency;
    unsigned samples = 0;
    auto at = start;
    while (at < end) {
        check(display.output->WaitForVBlank(), "WaitForVBlank");
        at = ticks();
        out << at << '\n';
        if (++samples > 2000 && at - start < frequency) {
            throw std::runtime_error("WaitForVBlank returned without waiting for refresh.");
        }
    }
    if (!out.flush()) throw std::runtime_error("Could not finish the display CSV.");
    std::cout << "VBlankSamples=" << samples << '\n';
    return 0;
}

DXGI_MODE_ROTATION captureRotation(DXGI_MODE_ROTATION duplication, const DXGI_OUTPUT_DESC& output)
{
    if (duplication != DXGI_MODE_ROTATION_UNSPECIFIED) return duplication;
    if (output.Rotation != DXGI_MODE_ROTATION_UNSPECIFIED) return output.Rotation;
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!EnumDisplaySettingsW(output.DeviceName, ENUM_CURRENT_SETTINGS, &mode) || !(mode.dmFields & DM_DISPLAYORIENTATION)
        || mode.dmDisplayOrientation > DMDO_270) return DXGI_MODE_ROTATION_UNSPECIFIED;
    return static_cast<DXGI_MODE_ROTATION>(DXGI_MODE_ROTATION_IDENTITY + mode.dmDisplayOrientation);
}

POINT texturePoint(LONG x, LONG y, LONG width, LONG height, DXGI_MODE_ROTATION rotation)
{
    switch (rotation) {
    case DXGI_MODE_ROTATION_IDENTITY: return {x, y};
    case DXGI_MODE_ROTATION_ROTATE90: return {y, width - 1 - x};
    case DXGI_MODE_ROTATION_ROTATE180: return {width - 1 - x, height - 1 - y};
    case DXGI_MODE_ROTATION_ROTATE270: return {height - 1 - y, x};
    default: return {-1, -1};
    }
}

struct MarkerFormat {
    DXGI_FORMAT dxgi;
    const char* name;
    unsigned bytesPerPixel;
    float minimumContrast = 0;
};

constexpr std::array markerFormats{
    MarkerFormat{DXGI_FORMAT_B8G8R8A8_UNORM, "B8G8R8A8_UNORM", 4},
    MarkerFormat{DXGI_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8_UNORM", 4},
    MarkerFormat{DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, "B8G8R8A8_UNORM_SRGB", 4},
    MarkerFormat{DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, "R8G8B8A8_UNORM_SRGB", 4},
    MarkerFormat{DXGI_FORMAT_B8G8R8X8_UNORM, "B8G8R8X8_UNORM", 4},
    MarkerFormat{DXGI_FORMAT_B8G8R8X8_UNORM_SRGB, "B8G8R8X8_UNORM_SRGB", 4},
    MarkerFormat{DXGI_FORMAT_R10G10B10A2_UNORM, "R10G10B10A2_UNORM", 4, 0.12f},
    MarkerFormat{DXGI_FORMAT_R16G16B16A16_FLOAT, "R16G16B16A16_FLOAT", 8, 0.10f},
};

const MarkerFormat* markerFormat(DXGI_FORMAT format)
{
    const auto found = std::find_if(markerFormats.begin(), markerFormats.end(),
        [format](const auto& candidate) { return candidate.dxgi == format; });
    return found == markerFormats.end() ? nullptr : &*found;
}

float markerLevel(const unsigned char* pixel, DXGI_FORMAT format)
{
    if (format == DXGI_FORMAT_R10G10B10A2_UNORM) {
        std::uint32_t value;
        std::memcpy(&value, pixel, sizeof(value));
        return ((value & 1023u) + ((value >> 10) & 1023u) + ((value >> 20) & 1023u)) / (3.f * 1023);
    }
    if (format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        std::array<std::uint16_t, 3> rgb;
        std::memcpy(rgb.data(), pixel, sizeof(rgb));
        const auto convert = DirectX::PackedVector::XMConvertHalfToFloat;
        return (convert(rgb[0]) + convert(rgb[1]) + convert(rgb[2])) / 3.f;
    }
    return static_cast<float>((pixel[0] + pixel[1] + pixel[2]) / 3);
}

constexpr std::uint32_t markerPrefix = 0xa6;

unsigned markerCheck(unsigned id) { return (id * 73u + (id >> 8) * 29u + 199u) & 0xff; }

int decodeMarker(const std::array<float, markerCells>& levels, const MarkerFormat& format)
{
    float blackLimit = 64, whiteLimit = 192;
    if (format.minimumContrast > 0) {
        // Windows maps the SDR marker's white into a portion of the HDR range.
        // Its eight known prefix cells supply both reference levels on the same frame.
        float black = 0, white = 0;
        for (int bit = 0; bit < 8; ++bit) {
            const bool bright = markerPrefix & (1u << (7 - bit));
            (bright ? white : black) += levels[bit] / 4;
        }
        const float contrast = white - black;
        if (!std::isfinite(contrast) || contrast < format.minimumContrast) return -1;
        blackLimit = black + contrast / 4;
        whiteLimit = white - contrast / 4;
    }
    std::uint32_t marker = 0;
    for (const float level : levels) {
        if (!std::isfinite(level) || !(level < blackLimit || level > whiteLimit)) return -1;
        marker = (marker << 1) | static_cast<unsigned>(level > whiteLimit);
    }
    const unsigned id = (marker >> 8) & 0xffff;
    return (marker >> 24) == markerPrefix && (marker & 0xff) == markerCheck(id) ? static_cast<int>(id) : -1;
}

struct DesktopSample {
    LONGLONG updated;
    LONGLONG acquireBegin;
    LONGLONG acquired;
    UINT accumulated;
    bool coalesced;
    bool protectedContent;
    LONGLONG copyQueued = 0;
    LONGLONG ready = 0;
    int marker = -1;
    const char* status = "no-window";
};

class DisplayCapture {
public:
    explicit DisplayCapture(const DisplayOutput& display, bool legacyOnly = false) : output_(display.description)
    {
        check(D3D11CreateDevice(display.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                nullptr, 0, D3D11_SDK_VERSION, &device_, nullptr, &context_), "D3D11CreateDevice");
        ComPtr<IDXGIOutput5> modern;
        HRESULT status = E_NOINTERFACE;
        if (!legacyOnly && SUCCEEDED(display.output.As(&modern))) {
            const DXGI_FORMAT formats[]{DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R10G10B10A2_UNORM,
                                         DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM};
            status = modern->DuplicateOutput1(device_.Get(), 0, _countof(formats), formats, &duplication);
        }
        if (status == E_NOINTERFACE || status == E_NOTIMPL || status == DXGI_ERROR_UNSUPPORTED) {
            std::cout << "DuplicationApi=DuplicateOutput\n";
            ComPtr<IDXGIOutput1> legacy;
            check(display.output.As(&legacy), "IDXGIOutput1");
            check(legacy->DuplicateOutput(device_.Get(), &duplication), "DuplicateOutput");
        } else {
            std::cout << "DuplicationApi=DuplicateOutput1\n";
            check(status, "DuplicateOutput1");
        }
        DXGI_OUTDUPL_DESC mode{};
        duplication->GetDesc(&mode);
        rotation_ = captureRotation(mode.Rotation, output_);
        const auto* modeFormat = markerFormat(mode.ModeDesc.Format);
        std::cout << "DuplicationRotation=" << mode.Rotation << '\n' << "SamplingRotation=" << rotation_ << '\n'
                  << "DuplicationFormat=" << mode.ModeDesc.Format << '\n'
                  << "DuplicationFormatName=" << (modeFormat ? modeFormat->name : "other") << '\n'
                  << "DuplicationWidth=" << mode.ModeDesc.Width << '\n'
                  << "DuplicationHeight=" << mode.ModeDesc.Height << '\n';
        if (rotation_ < DXGI_MODE_ROTATION_IDENTITY || rotation_ > DXGI_MODE_ROTATION_ROTATE270)
            throw std::runtime_error("The desktop rotation could not be resolved.");
    }

    std::optional<DesktopSample> queueMarker(IDXGIResource* desktop, const RECT& client, DesktopSample sample)
    {
        const auto& bounds = output_.DesktopCoordinates;
        const LONG clientWidth = client.right - client.left;
        const LONG clientHeight = client.bottom - client.top;
        sample.status = "outside-output";
        if (client.left < bounds.left || client.top < bounds.top || client.right > bounds.right
            || client.bottom > bounds.bottom || clientWidth <= 0 || clientHeight <= 0) return sample;

        // Match the preview's aspect ratio and copy only the marker strip (vertical on quarter turns).
        const auto width = std::min(clientWidth, clientHeight * 16 / 9);
        const auto height = std::min(clientHeight, clientWidth * 9 / 16);
        if (width < 280) return sample;
        if (pending_ == readbacks_.size()) {
            sample.status = "readback-backlog";
            return sample;
        }
        const auto desktopWidth = bounds.right - bounds.left;
        const auto desktopHeight = bounds.bottom - bounds.top;
        const auto x = client.left - bounds.left + (clientWidth - width) / 2 + width / 20;
        const auto y = client.top - bounds.top + (clientHeight - height) / 2 + height / 12;
        std::array<POINT, markerCells> cells;
        for (int i = 0; i < markerCells; ++i)
            cells[i] = texturePoint(x + (2 * i + 1) * width / 160, y, desktopWidth, desktopHeight, rotation_);
        const D3D11_BOX area{static_cast<UINT>(std::min(cells.front().x, cells.back().x)),
            static_cast<UINT>(std::min(cells.front().y, cells.back().y)), 0,
            static_cast<UINT>(std::max(cells.front().x, cells.back().x) + 1),
            static_cast<UINT>(std::max(cells.front().y, cells.back().y) + 1), 1};
        ComPtr<ID3D11Texture2D> frame;
        check(desktop->QueryInterface(IID_PPV_ARGS(&frame)), "Desktop texture");
        D3D11_TEXTURE2D_DESC texture{};
        frame->GetDesc(&texture);
        const auto* format = markerFormat(texture.Format);
        if (!reportedTexture_) {
            reportedTexture_ = true;
            std::cout << "DesktopTextureFormat=" << texture.Format << '\n'
                      << "DesktopTextureFormatName=" << (format ? format->name : "unsupported") << '\n'
                      << "DesktopTextureWidth=" << texture.Width << '\n' << "DesktopTextureHeight=" << texture.Height << '\n';
        }
        const bool swapped = rotation_ == DXGI_MODE_ROTATION_ROTATE90 || rotation_ == DXGI_MODE_ROTATION_ROTATE270;
        if (!format || texture.SampleDesc.Count != 1 || texture.Width != static_cast<UINT>(swapped ? desktopHeight : desktopWidth)
            || texture.Height != static_cast<UINT>(swapped ? desktopWidth : desktopHeight)
            || area.left >= area.right || area.top >= area.bottom || area.right > texture.Width || area.bottom > texture.Height)
            throw std::runtime_error("The acquired desktop texture has an unsupported format or geometry.");

        const auto stripWidth = area.right - area.left;
        const auto stripHeight = area.bottom - area.top;
        auto& slot = readbacks_[(next_ + pending_) % readbacks_.size()];
        D3D11_TEXTURE2D_DESC previous{};
        if (slot.strip) slot.strip->GetDesc(&previous);
        if (stripWidth != previous.Width || stripHeight != previous.Height || texture.Format != previous.Format) {
            const D3D11_TEXTURE2D_DESC staging{stripWidth, stripHeight, 1, 1, texture.Format, {1, 0},
                D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
            check(device_->CreateTexture2D(&staging, nullptr, slot.strip.ReleaseAndGetAddressOf()), "Create marker staging texture");
        }
        for (int i = 0; i < markerCells; ++i) {
            slot.cells[i] = {cells[i].x - static_cast<LONG>(area.left), cells[i].y - static_cast<LONG>(area.top)};
        }
        slot.format = format;
        context_->CopySubresourceRegion(slot.strip.Get(), 0, 0, 0, 0, frame.Get(), 0, &area);
        // Submit the strip copy while the duplication surface is owned. Map the
        // private staging resource later without blocking the next acquisition.
        context_->Flush();
        sample.copyQueued = ticks();
        slot.sample = sample;
        ++pending_;
        return std::nullopt;
    }

    bool hasPending() const { return pending_ > 0; }

    std::optional<DesktopSample> takeMarker(bool expire = false)
    {
        if (!hasPending()) return std::nullopt;
        auto& slot = readbacks_[next_];
        auto sample = slot.sample;
        D3D11_MAPPED_SUBRESOURCE data{};
        if (!expire) {
            const auto status = context_->Map(slot.strip.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &data);
            if (status == DXGI_ERROR_WAS_STILL_DRAWING) return std::nullopt;
            check(status, "Map marker strip");
            const auto* bytes = static_cast<const unsigned char*>(data.pData);
            std::array<float, markerCells> levels;
            for (int i = 0; i < markerCells; ++i) {
                const auto& cell = slot.cells[i];
                levels[i] = markerLevel(bytes + cell.y * data.RowPitch + cell.x * slot.format->bytesPerPixel, slot.format->dxgi);
            }
            context_->Unmap(slot.strip.Get(), 0);
            sample.marker = decodeMarker(levels, *slot.format);
            sample.ready = ticks();
            sample.status = sample.marker >= 0 ? "marker" : "invalid-marker";
        } else {
            sample.status = "readback-timeout";
        }
        next_ = (next_ + 1) % readbacks_.size();
        --pending_;
        return sample;
    }

    ComPtr<IDXGIOutputDuplication> duplication;

private:
    struct Readback {
        ComPtr<ID3D11Texture2D> strip;
        std::array<POINT, markerCells> cells;
        const MarkerFormat* format = nullptr;
        DesktopSample sample{};
    };
    DXGI_OUTPUT_DESC output_;
    DXGI_MODE_ROTATION rotation_{};
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    std::array<Readback, 6> readbacks_;
    std::size_t next_ = 0, pending_ = 0;
    bool reportedTexture_ = false;
};

int describeDesktop(bool legacyOnly)
{
    const auto display = primaryDisplay();
    reportDisplay(display.description);
    reportOutputColor(display.output.Get());
    try {
        const DisplayCapture capture(display, legacyOnly);
        std::cout << "DesktopCaptureStatus=descriptor-only\n";
        return 0;
    } catch (const std::exception& error) {
        std::cout << "DesktopCaptureStatus=inconclusive\n";
        std::cerr << error.what() << '\n';
        return 3;
    }
}

int testMarkers()
{
    const std::array<POINT, 4> expected{POINT{17, 43}, POINT{43, 1262}, POINT{1262, 676}, POINT{676, 17}};
    for (unsigned i = 0; i < expected.size(); ++i) {
        const auto point = texturePoint(17, 43, 1280, 720, static_cast<DXGI_MODE_ROTATION>(DXGI_MODE_ROTATION_IDENTITY + i));
        if (point.x != expected[i].x || point.y != expected[i].y) return 1;
    }
    if (texturePoint(17, 43, 1280, 720, DXGI_MODE_ROTATION_UNSPECIFIED).x >= 0) return 1;
    if (markerFormat(DXGI_FORMAT_NV12)) return 1;

    constexpr std::uint32_t code = 0xa61234a5u;
    for (const auto& format : markerFormats) {
        std::array<float, markerCells> levels;
        for (int i = 0; i < markerCells; ++i) {
            const bool white = code & (1u << (31 - i));
            std::array<unsigned char, 8> pixel{};
            if (format.dxgi == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                const auto level = DirectX::PackedVector::XMConvertFloatToHalf(white ? 1.75f : 0.01f);
                const std::array rgb{level, level, level};
                std::memcpy(pixel.data(), rgb.data(), sizeof(rgb));
            } else if (format.dxgi == DXGI_FORMAT_R10G10B10A2_UNORM) {
                const std::uint32_t level = white ? 530u : 13u;
                const std::uint32_t packed = level | (level << 10) | (level << 20);
                std::memcpy(pixel.data(), &packed, sizeof(packed));
            } else {
                std::fill_n(pixel.begin(), 3, static_cast<unsigned char>(white ? 235 : 12));
            }
            levels[i] = markerLevel(pixel.data(), format.dxgi);
        }
        if (decodeMarker(levels, format) != 0x1234) return 1;
        const auto [dark, bright] = std::minmax_element(levels.begin(), levels.end());
        const float low = *dark, high = *bright;
        levels.back() = low;
        if (decodeMarker(levels, format) != -1) return 1;
        levels.back() = (high + low) / 2;
        if (decodeMarker(levels, format) != -1) return 1;
        levels.fill(0);
        if (decodeMarker(levels, format) != -1) return 1;
    }
    std::cout << "MarkerSelfTest=pass\n";
    return 0;
}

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
    const bool fullscreenTest = !timingOnly && std::any_of(argv + 1, argv + argc, [](const wchar_t* argument) {
        return std::wstring_view(argument) == L"preview-fullscreen";
    });
    const auto display = primaryDisplay();
    reportDisplay(display.description);
    reportOutputColor(display.output.Get());
    std::optional<DisplayCapture> capture;
    std::string captureError;
    if (timingOnly) {
        reportCompositionRate(compositionTiming());
    } else {
        try {
            capture.emplace(display);
        } catch (const std::exception& error) {
            captureError = error.what();
        }
    }
    std::ofstream out(output);
    if (!out) throw std::runtime_error("Could not open the display CSV.");
    out << (timingOnly ? "vblank_qpc,process_elapsed_ms,window_state,preview_foreground\n"
                       : "qpc_ticks,process_elapsed_ms,accumulated_frames,marker_id,acquire_begin_qpc,acquired_qpc,"
                         "copy_queued_qpc,marker_ready_qpc,rects_coalesced,protected_content,sample_status\n")
        << std::fixed << std::setprecision(3);
    const auto frequency = reportQpcFrequency();

    Player child(argc, argv);
    WindowSearch preview{child.process.dwProcessId};
    const auto seconds = [&](LONGLONG at) { return static_cast<double>(at - child.started) / frequency; };
    bool reportedBounds = false;
    unsigned vblankSamples = 0;
    int windowState = 0;
    bool foreground = false;
    LONGLONG nextWindowCheck = 0;
    unsigned validMarkers = 0, invalidMarkers = 0, unavailableMarkers = 0, readbackMisses = 0;
    unsigned acquireTimeouts = 0, pointerOnlyUpdates = 0;
    const auto writeSample = [&](const DesktopSample& sample) {
        if (sample.marker >= 0) ++validMarkers;
        else if (sample.ready) ++invalidMarkers;
        else if (std::string_view(sample.status).find("readback-") == 0) ++readbackMisses;
        else ++unavailableMarkers;
        out << sample.updated << ',' << seconds(sample.updated) * 1000 << ',' << sample.accumulated << ',' << sample.marker << ','
            << sample.acquireBegin << ',' << sample.acquired << ',' << sample.copyQueued << ',' << sample.ready << ','
            << sample.coalesced << ',' << sample.protectedContent << ',' << sample.status << '\n';
    };
    bool frameOwned = false;
    try {
        while (WaitForSingleObject(child.process.hProcess, 0) == WAIT_TIMEOUT && seconds(ticks()) < timeout) {
            if (!preview.window) {
                EnumWindows(findPreview, reinterpret_cast<LPARAM>(&preview));
                if (fullscreenTest && preview.window) {
                    const BOOL raised = SetWindowPos(preview.window, HWND_TOPMOST, 0, 0, 0, 0,
                                                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                    std::cout << "TestWindowTopmost=" << (raised ? "yes" : "unavailable") << '\n';
                }
            }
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
                    nextWindowCheck = at + frequency / 4;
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
            if (!capture) {
                Sleep(10);
                continue;
            }
            while (const auto ready = capture->takeMarker()) writeSample(*ready);
            if (frameOwned) {
                check(capture->duplication->ReleaseFrame(), "ReleaseFrame");
                frameOwned = false;
            }
            DXGI_OUTDUPL_FRAME_INFO info{};
            ComPtr<IDXGIResource> desktop;
            const auto acquireBegin = ticks();
            const auto status = capture->duplication->AcquireNextFrame(capture->hasPending() ? 3 : 20, &info, &desktop);
            const auto acquired = ticks();
            if (status == DXGI_ERROR_WAIT_TIMEOUT) {
                ++acquireTimeouts;
                continue;
            }
            check(status, "AcquireNextFrame");
            frameOwned = true;
            if (!info.LastPresentTime.QuadPart) {
                ++pointerOnlyUpdates;
                continue;
            }
            const DesktopSample sample{info.LastPresentTime.QuadPart, acquireBegin, acquired, info.AccumulatedFrames,
                info.RectsCoalesced != FALSE, info.ProtectedContentMaskedOut != FALSE};
            if (visible) {
                MapWindowPoints(preview.window, HWND_DESKTOP, reinterpret_cast<POINT*>(&client), 2);
                if (const auto skipped = capture->queueMarker(desktop.Get(), client, sample)) writeSample(*skipped);
            } else {
                writeSample(sample);
            }
        }
        if (capture) {
            if (frameOwned) check(capture->duplication->ReleaseFrame(), "ReleaseFrame");
            const auto drainDeadline = ticks() + frequency / 5;
            while (capture->hasPending()) {
                if (const auto ready = capture->takeMarker(ticks() >= drainDeadline)) writeSample(*ready);
                else Sleep(1);
            }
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
    if (!out.flush()) throw std::runtime_error("Could not finish the display CSV.");
    if (!timingOnly) {
        if (captureError.empty() && validMarkers < 2) captureError = "Too few valid desktop markers for a measurement.";
        std::cout << "DesktopValidSamples=" << validMarkers << '\n' << "DesktopInvalidSamples=" << invalidMarkers << '\n'
                  << "DesktopUnavailableSamples=" << unavailableMarkers << '\n'
                  << "DesktopReadbackMisses=" << readbackMisses << '\n'
                  << "DesktopAcquireTimeouts=" << acquireTimeouts << '\n'
                  << "DesktopPointerOnlyUpdates=" << pointerOnlyUpdates << '\n'
                  << "DesktopCaptureStatus=" << (captureError.empty() ? "sampled" : "inconclusive") << '\n';
    }
    if (!captureError.empty()) std::cerr << captureError << '\n';
    if (exit == 0 && !timingOnly && !captureError.empty()) return 3;
    if (!captureError.empty()) return 2;
    if (!reportedBounds) throw std::runtime_error("No visible PSK Lab preview window was observed.");
    return exit == 0 ? 0 : 1;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc == 2 && std::wstring(argv[1]) == L"self-test") return testMarkers();
    const bool refreshOnly = argc == 4 && std::wstring(argv[1]) == L"refresh";
    const bool describeOnly = (argc == 2 || (argc == 3 && std::wstring(argv[2]) == L"legacy"))
        && std::wstring(argv[1]) == L"describe";
    if (!refreshOnly && !describeOnly && argc < 6) {
        std::cerr << "Usage: psklab_display_probe <desktop|timing> <display.csv> <timeout-seconds> <PSKLab.exe> <live arguments>\n"
                  << "       psklab_display_probe refresh <display.csv> <seconds>\n"
                  << "       psklab_display_probe describe [legacy]\n";
        return 2;
    }
    try {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        if (describeOnly) return describeDesktop(argc == 3);
        const std::wstring mode = argv[1];
        const int timeout = std::stoi(argv[3]);
        if (timeout < 1 || timeout > 3600) throw std::runtime_error("Timeout must be between 1 and 3600 seconds.");
        if (refreshOnly) return recordRefresh(argv[2], timeout);
        if (mode != L"desktop" && mode != L"timing") throw std::runtime_error("Select desktop, timing, or refresh mode.");
        return record(mode == L"timing", argv[2], timeout, argc - 4, argv + 4);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 2;
    }
}
