#include "native_preview.hpp"

#include <QElapsedTimer>
#include <QSaveFile>
#include <QScopeGuard>
#include <QTextStream>
#include <QThread>

#ifdef Q_OS_WIN
#include <QWinEventNotifier>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_3.h>
#include <wrl/client.h>

#include "nvdec_api.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <deque>
#include <mutex>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

qint64 qpc()
{
    LARGE_INTEGER value{};
    QueryPerformanceCounter(&value);
    return value.QuadPart;
}

qint64 qpcFrequency()
{
    LARGE_INTEGER value{};
    QueryPerformanceFrequency(&value);
    return value.QuadPart;
}

void check(HRESULT code, const char* operation)
{
    if (FAILED(code)) throw QStringLiteral("%1 (HRESULT 0x%2)").arg(QString::fromLatin1(operation))
        .arg(static_cast<unsigned>(code), 8, 16, QLatin1Char('0'));
}

void cudaCheck(int code, const char* operation)
{
    if (code) throw QStringLiteral("%1 (CUDA %2)").arg(QString::fromLatin1(operation)).arg(code);
}

class DriverLibrary {
public:
    explicit DriverLibrary(const wchar_t* name) : module_(LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
    {
        if (!module_) throw QStringLiteral("无法加载 %1（Win32 %2）。").arg(QString::fromWCharArray(name)).arg(GetLastError());
    }
    ~DriverLibrary() { FreeLibrary(module_); }
    DriverLibrary(const DriverLibrary&) = delete;
    DriverLibrary& operator=(const DriverLibrary&) = delete;

    template<class... Args> auto function(const char* name) const -> int (WINAPI *)(Args...)
    {
        const auto address = GetProcAddress(module_, name);
        if (!address) throw QStringLiteral("NVIDIA 驱动缺少 %1。").arg(QString::fromLatin1(name));
        static_assert(sizeof(address) == sizeof(int (WINAPI *)(Args...)));
        int (WINAPI *typed)(Args...);
        std::memcpy(&typed, &address, sizeof(typed));
        return typed;
    }

private:
    HMODULE module_;
};

struct CudaApi {
    DriverLibrary driver{L"nvcuda.dll"};
    DriverLibrary video{L"nvcuvid.dll"};
    decltype(driver.function<unsigned>("")) init = driver.function<unsigned>("cuInit");
    decltype(driver.function<int*, IDXGIAdapter*>("")) adapter = driver.function<int*, IDXGIAdapter*>("cuD3D11GetDevice");
    decltype(driver.function<nvdec::Context*, int>("")) retain = driver.function<nvdec::Context*, int>("cuDevicePrimaryCtxRetain");
    decltype(driver.function<int>("")) release = driver.function<int>("cuDevicePrimaryCtxRelease_v2");
    decltype(driver.function<nvdec::Context>("")) push = driver.function<nvdec::Context>("cuCtxPushCurrent_v2");
    decltype(driver.function<nvdec::Context*>("")) pop = driver.function<nvdec::Context*>("cuCtxPopCurrent_v2");
    decltype(driver.function<nvdec::GraphicsResource*, ID3D11Resource*, unsigned>("")) registerTexture =
        driver.function<nvdec::GraphicsResource*, ID3D11Resource*, unsigned>("cuGraphicsD3D11RegisterResource");
    decltype(driver.function<nvdec::GraphicsResource>("")) unregister = driver.function<nvdec::GraphicsResource>("cuGraphicsUnregisterResource");
    decltype(driver.function<unsigned, nvdec::GraphicsResource*, void*>("")) map =
        driver.function<unsigned, nvdec::GraphicsResource*, void*>("cuGraphicsMapResources");
    decltype(map) unmap = driver.function<unsigned, nvdec::GraphicsResource*, void*>("cuGraphicsUnmapResources");
    decltype(driver.function<nvdec::Array*, nvdec::GraphicsResource, unsigned, unsigned>("")) plane =
        driver.function<nvdec::Array*, nvdec::GraphicsResource, unsigned, unsigned>("cuGraphicsSubResourceGetMappedArray");
    decltype(driver.function<const nvdec::Copy2D*>("")) copy = driver.function<const nvdec::Copy2D*>("cuMemcpy2D_v2");
    decltype(driver.function<void*>("")) sync = driver.function<void*>("cuStreamSynchronize");

    decltype(video.function<void**, nvdec::ParserConfig*>("")) createParser = video.function<void**, nvdec::ParserConfig*>("cuvidCreateVideoParser");
    decltype(video.function<void*, nvdec::Packet*>("")) parse = video.function<void*, nvdec::Packet*>("cuvidParseVideoData");
    decltype(video.function<void*>("")) destroyParser = video.function<void*>("cuvidDestroyVideoParser");
    decltype(video.function<void**, nvdec::DecoderConfig*>("")) createDecoder = video.function<void**, nvdec::DecoderConfig*>("cuvidCreateDecoder");
    decltype(destroyParser) destroyDecoder = video.function<void*>("cuvidDestroyDecoder");
    decltype(video.function<void*, nvdec::PictureParameters*>("")) decode = video.function<void*, nvdec::PictureParameters*>("cuvidDecodePicture");
    decltype(video.function<void*, int, nvdec::DeviceAddress*, unsigned*, nvdec::Processing*>("")) mapVideo =
        video.function<void*, int, nvdec::DeviceAddress*, unsigned*, nvdec::Processing*>("cuvidMapVideoFrame64");
    decltype(video.function<void*, nvdec::DeviceAddress>("")) unmapVideo = video.function<void*, nvdec::DeviceAddress>("cuvidUnmapVideoFrame64");
};

constexpr char shaders[] = R"(
cbuffer Video : register(b0) {
    float2 sourceSize, viewSize;
    float yOffset, yGain, cGain, redWeight;
    float blueWeight, cOffset, desktopId, pad1;
};
Texture2D<float> luma : register(t0);
Texture2D<float2> chroma : register(t1);
SamplerState linearClamp : register(s0);

struct Vertex { float4 position : SV_Position; float2 uv : TEXCOORD0; };
Vertex vertexShader(uint id : SV_VertexID) {
    Vertex v;
    v.uv = float2((id << 1) & 2, id & 2);
    v.position = float4(v.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return v;
}

// Integrate each source-pixel footprint with separable area weights. For a
// segment <= one texel the two overlaps fit in one hardware bilinear sample.
float tap(float center, float footprint, uint segments, uint index) {
    if (footprint <= 1) return center;
    float length = footprint / segments;
    float start = center - footprint * 0.5 + index * length;
    float base = floor(start);
    return base + 0.5 + saturate((start + length - base - 1) / length);
}

float4 pixelShader(Vertex input) : SV_Target {
    // Output-only ID for scripts/display_probe.cpp. Never modify the
    // compressed stream or mistake this for a marker in the decoded input.
    if (desktopId > 0 && abs(input.uv.y - 1.0 / 12.0) < 0.0125) {
        int cell = (int)floor(input.uv.x * 80 - 4);
        if (cell >= 0 && cell < 32) {
            uint id = (uint)desktopId;
            uint checkByte = (id * 73u + (id >> 8) * 29u + 199u) & 255u;
            uint word = 0xa6000000u | (id << 8) | checkByte;
            float level = (word >> (31 - cell)) & 1u;
            return float4(level, level, level, 1);
        }
    }
    float2 footprint = sourceSize / viewSize;
    uint2 segments = (uint2)clamp(ceil(footprint), 1, 8);
    float2 center = input.uv * sourceSize;
    float y = 0;
    [loop] for (uint j = 0; j < segments.y; ++j) {
        float vy = tap(center.y, footprint.y, segments.y, j) / sourceSize.y;
        [loop] for (uint i = 0; i < segments.x; ++i) {
            float vx = tap(center.x, footprint.x, segments.x, i) / sourceSize.x;
            y += luma.SampleLevel(linearClamp, float2(vx, vy), 0);
        }
    }
    y = (y / (segments.x * segments.y) - yOffset) * yGain;
    // The encoder's NV12 uses horizontally left-sited chroma. The chroma
    // planes themselves are half size and are linearly reconstructed.
    float2 uv = input.uv + float2(0.5 / sourceSize.x, 0);
    float2 cbcr = (chroma.SampleLevel(linearClamp, uv, 0) - cOffset) * cGain;
    float r = y + 2 * (1 - redWeight) * cbcr.y;
    float b = y + 2 * (1 - blueWeight) * cbcr.x;
    float g = (y - redWeight * r - blueWeight * b) / (1 - redWeight - blueWeight);
    return float4(r, g, b, 1);
}
)";

ComPtr<ID3DBlob> compileShader(const char* entry, const char* profile)
{
    ComPtr<ID3DBlob> result, diagnostic;
    const auto status = D3DCompile(shaders, sizeof(shaders) - 1, nullptr, nullptr, nullptr, entry, profile,
        D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &result, &diagnostic);
    if (FAILED(status) && diagnostic) throw QString::fromUtf8(static_cast<const char*>(diagnostic->GetBufferPointer()));
    check(status, "D3DCompile");
    return result;
}

struct ScaleConstants {
    float sourceWidth, sourceHeight, viewWidth, viewHeight;
    float yOffset, yGain, cGain, redWeight;
    float blueWeight, cOffset, desktopId, reserved;
};

struct FrameTrace {
    qint64 index, marker, pts, decoded, handoff, drawBegin, drawQueued, presentBegin, presentReturn;
    UINT presentCount, statsPresentCount, statsRefreshCount;
    qint64 statsQpc;
    HRESULT presentResult;
    double scaleMs = -1;
    UINT64 scaleBegin = 0, scaleEnd = 0, gpuClockHz = 0;
};

struct GpuTiming {
    ComPtr<ID3D11Query> frequency, begin, end;
    size_t row = 0;
};

} // namespace

struct GpuVideoFrame {
    QSize size;
    ComPtr<ID3D11Texture2D> y, uv;
    ComPtr<ID3D11ShaderResourceView> yView, uvView;
    qint64 decoded = 0, handoff = 0;
    int marker = -1, flash = 0;
    bool fullRange = false;
    unsigned char matrix = 2;
};

struct NativePreview::Impl {
    HWND window;
    QSize offscreen, targetSize, viewSize;
    bool trace;
    bool desktopStamp = false;
    qint64 captureIndex, capturedIndex = -1;
    int capturedMarker = -1;
    QString error, name;
    std::unique_ptr<CudaApi> cuda;
    int cudaDevice = -1;
    // CUDA's D3D11 interop and DXGI presentation share the same driver device.
    std::mutex graphicsAccess;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain1> swap;
    HANDLE frameLatency = nullptr;
    bool presentationSlot = false;
    HANDLE pollTimer = nullptr;
    std::unique_ptr<QWinEventNotifier> notifier;
    bool usedHighResolutionTimer = false;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11Texture2D> target, capture, replayCopy;
    std::vector<FrameTrace> rows;
    std::vector<DXGI_FRAME_STATISTICS> presentStats;
    qint64 pendingStatsPolls = 0, pendingStatsMatches = 0, statsAfterSlot = 0;
    std::deque<GpuTiming> timings;
    std::vector<GpuTiming> freeTimings;
    qint64 submitted = 0, dxgiAccepted = 0, dxgiOccluded = 0, targetChanges = 0;
    qint64 skippedHidden = 0;

    Impl(quintptr hwnd, QSize size, bool trace, qint64 index)
        : window(reinterpret_cast<HWND>(hwnd)), offscreen(size), trace(trace), captureIndex(index)
    {
        try {
            init();
        } catch (const QString& reason) {
            error = reason;
        }
    }

    ~Impl()
    {
        notifier.reset();
        if (pollTimer) CloseHandle(pollTimer);
        if (frameLatency) CloseHandle(frameLatency);
    }

    bool visible() const { return !window || (IsWindowVisible(window) && !IsIconic(GetAncestor(window, GA_ROOT))); }

    void init()
    {
        cuda = std::make_unique<CudaApi>();
        cudaCheck(cuda->init(0), "cuInit");
        ComPtr<IDXGIFactory2> factory;
        check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");
        ComPtr<IDXGIAdapter1> adapter;
        for (UINT i = 0; factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()) == S_OK; ++i) {
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(adapter->GetDesc1(&desc)) && desc.VendorId == 0x10de
                && cuda->adapter(&cudaDevice, adapter.Get()) == 0) {
                name = QString::fromWCharArray(desc.Description);
                break;
            }
        }
        if (!adapter || name.isEmpty()) throw QStringLiteral("未找到支持 CUDA 与 D3D11 互操作的 NVIDIA 适配器。");
        check(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context), "D3D11CreateDevice");
        const auto vertex = compileShader("vertexShader", "vs_5_0");
        const auto pixel = compileShader("pixelShader", "ps_5_0");
        check(device->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(), nullptr, &vs), "CreateVertexShader");
        check(device->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), nullptr, &ps), "CreatePixelShader");
        D3D11_SAMPLER_DESC sample{};
        sample.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sample.AddressU = sample.AddressV = sample.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        check(device->CreateSamplerState(&sample, &sampler), "CreateSamplerState");
        const D3D11_BUFFER_DESC buffer{sizeof(ScaleConstants), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        check(device->CreateBuffer(&buffer, nullptr, &constants), "CreateBuffer (scale constants)");
        if (window) {
            DXGI_SWAP_CHAIN_DESC1 swapDesc{};
            swapDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            swapDesc.SampleDesc.Count = 1;
            swapDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            swapDesc.BufferCount = 3;
            swapDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            swapDesc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
            check(factory->CreateSwapChainForHwnd(device.Get(), window, &swapDesc, nullptr, nullptr, &swap), "CreateSwapChainForHwnd");
            // Qt fullscreen is a borderless window on the existing desktop mode.
            check(factory->MakeWindowAssociation(GetAncestor(window, GA_ROOT), DXGI_MWA_NO_ALT_ENTER), "MakeWindowAssociation");
            ComPtr<IDXGISwapChain2> clocked;
            check(swap.As(&clocked), "IDXGISwapChain2");
            check(clocked->SetMaximumFrameLatency(1), "SetMaximumFrameLatency");
            frameLatency = clocked->GetFrameLatencyWaitableObject();
            if (!frameLatency) throw QStringLiteral("无法读取 DXGI 交换链的帧等待对象。");
        }
    }

    bool prepareTarget()
    {
        QSize size = offscreen;
        if (window) {
            RECT rect{};
            if (!GetClientRect(window, &rect)) throw QStringLiteral("无法读取预览视口的 drawable 尺寸。");
            size = QSize(rect.right - rect.left, rect.bottom - rect.top);
        }
        if (size.isEmpty()) return false;
        if (size == targetSize && rtv) return true;
        context->OMSetRenderTargets(0, nullptr, nullptr);
        target.Reset();
        replayCopy.Reset();
        rtv.Reset();
        if (swap) {
            check(swap->ResizeBuffers(0, size.width(), size.height(), DXGI_FORMAT_UNKNOWN,
                DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT), "ResizeBuffers");
            check(swap->GetBuffer(0, IID_PPV_ARGS(&target)), "GetBuffer");
        } else {
            const D3D11_TEXTURE2D_DESC desc{static_cast<UINT>(size.width()), static_cast<UINT>(size.height()), 1, 1,
                DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
            check(device->CreateTexture2D(&desc, nullptr, &target), "CreateTexture2D (offscreen target)");
        }
        check(device->CreateRenderTargetView(target.Get(), nullptr, &rtv), "CreateRenderTargetView");
        targetSize = size;
        ++targetChanges;
        return true;
    }

    GpuTiming beginTiming()
    {
        GpuTiming timing;
        if (!trace || timings.size() >= 128) return timing;
        if (freeTimings.empty()) {
            const D3D11_QUERY_DESC stamp{D3D11_QUERY_TIMESTAMP, 0};
            const D3D11_QUERY_DESC clock{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
            check(device->CreateQuery(&stamp, &timing.begin), "CreateQuery (begin)");
            check(device->CreateQuery(&stamp, &timing.end), "CreateQuery (end)");
            check(device->CreateQuery(&clock, &timing.frequency), "CreateQuery (clock)");
        } else {
            timing = std::move(freeTimings.back());
            freeTimings.pop_back();
        }
        timing.row = rows.size();
        context->Begin(timing.frequency.Get());
        context->End(timing.begin.Get());
        return timing;
    }

    void pollTimings()
    {
        while (!timings.empty()) {
            auto& timing = timings.front();
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT frequency{};
            UINT64 begin = 0, end = 0;
            constexpr auto flags = D3D11_ASYNC_GETDATA_DONOTFLUSH;
            if (context->GetData(timing.frequency.Get(), &frequency, sizeof(frequency), flags) != S_OK
                || context->GetData(timing.begin.Get(), &begin, sizeof(begin), flags) != S_OK
                || context->GetData(timing.end.Get(), &end, sizeof(end), flags) != S_OK) break;
            if (!frequency.Disjoint && frequency.Frequency && end >= begin) {
                auto& row = rows[timing.row];
                row.scaleMs = (end - begin) * 1000.0 / frequency.Frequency;
                row.scaleBegin = begin;
                row.scaleEnd = end;
                row.gpuClockHz = frequency.Frequency;
            }
            freeTimings.push_back(std::move(timing));
            timings.pop_front();
        }
    }

    void drainTimings()
    {
        if (timings.empty()) return;
        context->Flush();
        QElapsedTimer wait;
        wait.start();
        while (wait.elapsed() < 400 && !timings.empty()) {
            pollTimings();
            if (!timings.empty()) QThread::msleep(1);
        }
    }

    HRESULT copyTarget(ComPtr<ID3D11Texture2D>& copy)
    {
        D3D11_TEXTURE2D_DESC desc{};
        target->GetDesc(&desc);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = desc.MiscFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (!copy) {
            const auto hr = device->CreateTexture2D(&desc, nullptr, &copy);
            if (FAILED(hr)) return hr;
        }
        context->CopyResource(copy.Get(), target.Get());
        return S_OK;
    }

    QImage readTarget(ID3D11Texture2D* copy)
    {
        if (!copy) return {};
        D3D11_TEXTURE2D_DESC desc{};
        copy->GetDesc(&desc);
        D3D11_MAPPED_SUBRESOURCE data{};
        if (FAILED(context->Map(copy, 0, D3D11_MAP_READ, 0, &data))) return {};
        auto image = QImage(static_cast<const uchar*>(data.pData), desc.Width, desc.Height, data.RowPitch,
                            QImage::Format_RGB32).copy();
        context->Unmap(copy, 0);
        return image;
    }

    void queueSnapshot(qint64 index, int marker)
    {
        capture.Reset();
        check(copyTarget(capture), "CreateTexture2D (snapshot)");
        capturedIndex = index;
        capturedMarker = marker;
    }

    DXGI_FRAME_STATISTICS observePresent()
    {
        DXGI_FRAME_STATISTICS stats{};
        if (trace && swap && swap->GetFrameStatistics(&stats) == S_OK && stats.PresentCount) {
            if (presentStats.empty() || stats.PresentCount != presentStats.back().PresentCount)
                presentStats.push_back(stats);
            return stats;
        }
        return {};
    }

    void pollPendingPresent()
    {
        // A free latency slot only grants permission to submit. DWM may
        // publish the previous ID later, before the next video PTS is due.
        // Sample on the existing playback clock without waiting on NVDEC.
        const std::unique_lock<std::mutex> lock(graphicsAccess, std::try_to_lock);
        if (!lock || rows.empty()) return;
        const auto id = rows.back().presentCount;
        if (!id || (!presentStats.empty() && presentStats.back().PresentCount == id)) return;
        ++pendingStatsPolls;
        if (observePresent().PresentCount == id) {
            ++pendingStatsMatches;
            if (presentationSlot) ++statsAfterSlot;
        }
    }

    bool draw(const GpuVideoFrame& frame, qint64 index, qint64 pts, QImage* sample)
    {
        if (!visible()) {
            ++skippedHidden;
            return false;
        }
        if (!prepareTarget()) return false;
        pollTimings();
        viewSize = frame.size.scaled(targetSize, Qt::KeepAspectRatio);
        if (viewSize.isEmpty()) return false;
        const float kr = frame.matrix == 9 ? 0.2627f : frame.matrix == 5 || frame.matrix == 6 ? 0.299f : 0.2126f;
        const float kb = frame.matrix == 9 ? 0.0593f : frame.matrix == 5 || frame.matrix == 6 ? 0.114f : 0.0722f;
        const ScaleConstants scale{float(frame.size.width()), float(frame.size.height()), float(viewSize.width()), float(viewSize.height()),
            frame.fullRange ? 0.f : 16.f / 255, frame.fullRange ? 1.f : 255.f / 219, frame.fullRange ? 1.f : 255.f / 224,
            kr, kb, 128.f / 255, desktopStamp ? float(index + 1) : 0.f, 0.f};
        const D3D11_VIEWPORT viewport{float((targetSize.width() - viewSize.width()) / 2),
            float((targetSize.height() - viewSize.height()) / 2), scale.viewWidth, scale.viewHeight, 0.f, 1.f};
        constexpr float black[]{0, 0, 0, 1};
        FrameTrace row{};
        row.index = index;
        row.marker = frame.marker;
        row.pts = pts;
        row.decoded = frame.decoded;
        row.handoff = frame.handoff;
        row.drawBegin = qpc();
        context->UpdateSubresource(constants.Get(), 0, nullptr, &scale, 0, 0);
        context->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
        context->ClearRenderTargetView(rtv.Get(), black);
        context->RSSetViewports(1, &viewport);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(vs.Get(), nullptr, 0);
        context->PSSetShader(ps.Get(), nullptr, 0);
        context->PSSetSamplers(0, 1, sampler.GetAddressOf());
        context->PSSetConstantBuffers(0, 1, constants.GetAddressOf());
        ID3D11ShaderResourceView* planes[]{frame.yView.Get(), frame.uvView.Get()};
        context->PSSetShaderResources(0, 2, planes);
        auto timing = beginTiming();
        context->Draw(3, 0);
        if (timing.end) {
            context->End(timing.end.Get());
            context->End(timing.frequency.Get());
            timings.push_back(std::move(timing));
        }
        ID3D11ShaderResourceView* unbound[2]{};
        context->PSSetShaderResources(0, 2, unbound);
        context->OMSetRenderTargets(0, nullptr, nullptr);
        row.drawQueued = qpc();
        if (index == captureIndex) queueSnapshot(index, frame.marker);
        // Copy before flip-discard. Never reuse or overwrite the acceptance snapshot.
        const bool copied = sample && SUCCEEDED(copyTarget(replayCopy));
        if (swap) {
            row.presentBegin = qpc();
            row.presentResult = swap->Present(1, 0);
            presentationSlot = false;
            row.presentReturn = qpc();
            check(row.presentResult, "IDXGISwapChain::Present");
            if (row.presentResult == S_OK) {
                ++dxgiAccepted;
                swap->GetLastPresentCount(&row.presentCount);
            } else if (row.presentResult == DXGI_STATUS_OCCLUDED) {
                ++dxgiOccluded;
            }
            const auto stats = observePresent();
            row.statsPresentCount = stats.PresentCount;
            row.statsRefreshCount = stats.PresentRefreshCount;
            row.statsQpc = stats.SyncQPCTime.QuadPart;
        } else {
            context->Flush();
        }
        if (copied && (!swap || row.presentResult == S_OK)) *sample = readTarget(replayCopy.Get());
        ++submitted;
        if (trace) rows.push_back(row);
        return true;
    }
};

NativePreview::NativePreview(quintptr window, QSize offscreenSize, bool trace, qint64 captureIndex)
    : impl_(std::make_unique<Impl>(window, offscreenSize, trace, captureIndex)) {}
NativePreview::~NativePreview() = default;
bool NativePreview::ready() const { return impl_->error.isEmpty(); }
bool NativePreview::startPolling(QObject* receiver, std::function<void()> poll)
{
    if (!ready() || impl_->pollTimer) return false;
    const auto timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, SYNCHRONIZE | TIMER_MODIFY_STATE);
    if (!timer) return false;
    // Windows can coalesce widget timer wakeups even when a distinct 120 fps
    // texture has already arrived. A 2 ms tick services the media clock and
    // the DXGI latency handle independently of the desktop timer interval.
    LARGE_INTEGER due{};
    due.QuadPart = -20000;
    if (!SetWaitableTimerEx(timer, &due, 2, nullptr, nullptr, nullptr, 0)) {
        CloseHandle(timer);
        return false;
    }
    impl_->pollTimer = timer;
    impl_->notifier = std::make_unique<QWinEventNotifier>(timer);
    QObject::connect(impl_->notifier.get(), &QWinEventNotifier::activated, receiver, [poll = std::move(poll)] { poll(); });
    impl_->usedHighResolutionTimer = true;
    return true;
}

void NativePreview::stopPolling()
{
    if (!impl_->pollTimer) return;
    impl_->notifier->setEnabled(false);
    CancelWaitableTimer(impl_->pollTimer);
}

bool NativePreview::canSubmit()
{
    if (!ready() || !impl_->frameLatency) return true;
    if (impl_->trace) impl_->pollPendingPresent();
    if (impl_->presentationSlot || !impl_->visible()) return true;
    const auto status = WaitForSingleObject(impl_->frameLatency, 0);
    if (status == WAIT_TIMEOUT) return false;
    if (status == WAIT_OBJECT_0) impl_->presentationSlot = true;
    else impl_->error = QStringLiteral("DXGI 交换链帧等待失败（Win32 %1）。").arg(GetLastError());
    return true;
}
QString NativePreview::error() const { return impl_->error; }
void NativePreview::enableDesktopStamp() { impl_->desktopStamp = true; }
QSize NativePreview::frameSize(const GpuVideoFrame& frame) { return frame.size; }
int NativePreview::markerLightness(const GpuVideoFrame& frame) { return frame.flash; }

bool NativePreview::submit(const GpuVideoFrame& frame, qint64 index, qint64 ptsMs, QImage* sample)
{
    if (!ready()) return false;
    const std::lock_guard<std::mutex> lock(impl_->graphicsAccess);
    try {
        return impl_->draw(frame, index, ptsMs, sample);
    } catch (const QString& reason) {
        impl_->error = reason;
        return false;
    }
}

QJsonObject NativePreview::report()
{
    const std::lock_guard<std::mutex> lock(impl_->graphicsAccess);
    impl_->drainTimings();
    impl_->observePresent();
    return {{"backend", impl_->window ? "d3d11-dxgi-flip-discard" : "d3d11-offscreen"},
        {"adapter", impl_->name}, {"target_width", impl_->targetSize.width()}, {"target_height", impl_->targetSize.height()},
        {"video_viewport_width", impl_->viewSize.width()}, {"video_viewport_height", impl_->viewSize.height()},
        {"target_format", "B8G8R8A8_UNORM"}, {"target_changes", impl_->targetChanges},
        {"scale", "D3D11 pixel shader area-weighted luma / bilinear chroma"},
        {"desktop_stamp", impl_->desktopStamp},
        {"playback_wake_clock", impl_->usedHighResolutionTimer ? "windows-high-resolution-waitable-timer" : "qt-precise-timer"},
        {"application_submitted_frames", impl_->submitted}, {"dxgi_accepted_calls", impl_->dxgiAccepted},
        {"dxgi_occluded_calls", impl_->dxgiOccluded}, {"frames_skipped_while_hidden", impl_->skippedHidden},
        {"dxgi_pending_polls", impl_->pendingStatsPolls}, {"dxgi_pending_matches", impl_->pendingStatsMatches},
        {"dxgi_matches_after_slot_ready", impl_->statsAfterSlot},
        {"dxgi_statistics_observations", static_cast<qint64>(impl_->presentStats.size())}, {"qpc_frequency", qpcFrequency()},
        {"snapshot_video_index", impl_->capturedIndex}, {"snapshot_marker_id", impl_->capturedMarker}, {"error", error()}};
}

QImage NativePreview::snapshot()
{
    const std::lock_guard<std::mutex> lock(impl_->graphicsAccess);
    return impl_->readTarget(impl_->capture.Get());
}

bool NativePreview::writeTrace(const QString& filename)
{
    const std::lock_guard<std::mutex> lock(impl_->graphicsAccess);
    impl_->drainTimings();
    QSaveFile file(filename);
    if (!file.open(QIODevice::WriteOnly)) return false;
    QTextStream out(&file);
    out << "video_index,marker_id,video_pts_ms,nvdec_mapped_qpc,gpu_handoff_qpc,draw_begin_qpc,draw_queued_qpc,"
           "present_call_qpc,present_return_qpc,present_count,dxgi_status,dxgi_stats_present_count,"
           "dxgi_stats_refresh_count,dxgi_stats_sync_qpc,gpu_scale_ms,gpu_scale_begin_ticks,gpu_scale_end_ticks,gpu_clock_hz\n";
    for (const auto& row : impl_->rows) out << row.index << ',' << row.marker << ',' << row.pts << ','
        << row.decoded << ',' << row.handoff << ',' << row.drawBegin << ',' << row.drawQueued << ','
        << row.presentBegin << ',' << row.presentReturn << ',' << row.presentCount << ',' << row.presentResult << ','
        << row.statsPresentCount << ',' << row.statsRefreshCount << ',' << row.statsQpc << ',' << row.scaleMs << ','
        << row.scaleBegin << ',' << row.scaleEnd << ',' << row.gpuClockHz << '\n';
    out.flush();
    if (out.status() != QTextStream::Ok || !file.commit()) return false;
    if (!impl_->swap) return true;
    impl_->observePresent();
    QSaveFile display(filename + QStringLiteral(".dxgi.csv"));
    if (!display.open(QIODevice::WriteOnly)) return false;
    QTextStream dxgi(&display);
    dxgi << "present_count,present_refresh_count,sync_refresh_count,sync_qpc\n";
    for (const auto& stat : impl_->presentStats) dxgi << stat.PresentCount << ',' << stat.PresentRefreshCount << ','
        << stat.SyncRefreshCount << ',' << stat.SyncQPCTime.QuadPart << '\n';
    dxgi.flush();
    return dxgi.status() == QTextStream::Ok && display.commit();
}

struct NativeVideoDecoder::Impl {
    struct Slot {
        std::shared_ptr<GpuVideoFrame> frame;
        std::array<nvdec::GraphicsResource, 2> textures{};
    };
    struct DecodeTrace {
        qint64 pts, decoded, handoff;
        int marker;
    };

    NativePreview::Impl& preview;
    CudaApi& cuda;
    const nvdec::Codec codec;
    const bool flash, markers, trace;
    Picture picture;
    QString error;
    QSize coded, mapped;
    unsigned pitch = 0;
    unsigned char matrix = 2, primaries = 2, transfer = 2;
    bool fullRange = false, pushed = false, configured = false, firstPacket = true;
    QByteArray parameterSets, annexB;
    int nalLengthBytes = 0;
    nvdec::Context context = nullptr;
    void* parser = nullptr;
    void* decoder = nullptr;
    std::vector<Slot> textureSlots;
    std::vector<DecodeTrace> rows;
    qint64 copies = 0, diagnosticBytes = 0, invalidMarkers = 0;

    Impl(NativePreview::Impl& renderer, VideoCodec kind, bool flash, bool markers, bool trace, Picture receive)
        : preview(renderer), cuda(*renderer.cuda), codec(kind == VideoCodec::hevc ? nvdec::Codec::hevc : nvdec::Codec::av1),
          flash(flash), markers(markers), trace(trace), picture(std::move(receive))
    {
        protect([&] {
            cudaCheck(cuda.retain(&context, preview.cudaDevice), "cuDevicePrimaryCtxRetain");
            cudaCheck(cuda.push(context), "cuCtxPushCurrent");
            pushed = true;
            nvdec::ParserConfig config{};
            config.codec = codec;
            config.decodeSurfaces = 1;
            config.clockHz = 1000;
            config.displayDelay = 2;
            config.user = this;
            config.sequence = onSequence;
            config.decode = onDecode;
            config.display = onDisplay;
            cudaCheck(cuda.createParser(&parser, &config), "cuvidCreateVideoParser");
            return 1;
        });
    }

    ~Impl()
    {
        if (parser) cuda.destroyParser(parser);
        if (decoder) cuda.destroyDecoder(decoder);
        {
            const std::lock_guard<std::mutex> lock(preview.graphicsAccess);
            for (auto& slot : textureSlots) unregister(slot);
        }
        if (pushed) {
            nvdec::Context previous = nullptr;
            cuda.pop(&previous);
        }
        if (context) cuda.release(preview.cudaDevice);
    }

    template<class Operation> int protect(Operation operation)
    {
        if (!error.isEmpty()) return 0;
        try {
            return operation();
        } catch (const QString& reason) {
            error = reason;
        } catch (const std::exception& reason) {
            error = QString::fromUtf8(reason.what());
        }
        return 0;
    }

    int sequence(const nvdec::Format& format)
    {
        const QSize codedSize(format.codedWidth, format.codedHeight);
        const QSize visible(format.visible.right - format.visible.left, format.visible.bottom - format.visible.top);
        if (!format.progressive || format.chroma != 1 || format.lumaDepthMinus8 || format.chromaDepthMinus8
            || visible.isEmpty() || visible.width() % 2 || visible.height() % 2 || visible.width() > 3840 || visible.height() > 2160)
            throw QStringLiteral("全分辨率预览要求接收端为项目编码器生成的逐行 8 位 4:2:0 视频。");
        matrix = format.matrix;
        primaries = format.primaries;
        transfer = format.transfer;
        fullRange = (format.signalFlags & 8) != 0;
        if (decoder && coded == codedSize && mapped == visible) return 1;
        if (decoder) {
            cudaCheck(cuda.destroyDecoder(decoder), "cuvidDestroyDecoder");
            decoder = nullptr;
        }
        nvdec::DecoderConfig config{};
        config.width = format.codedWidth;
        config.height = format.codedHeight;
        config.decodeSurfaces = format.minSurfaces + 2;
        config.codec = format.codec;
        config.chroma = format.chroma;
        config.creationFlags = 4;
        config.visible = {short(format.visible.left), short(format.visible.top), short(format.visible.right), short(format.visible.bottom)};
        config.mappedWidth = visible.width();
        config.mappedHeight = visible.height();
        config.outputSurfaces = 2;
        cudaCheck(cuda.createDecoder(&decoder, &config), "cuvidCreateDecoder (unscaled NV12)");
        coded = codedSize;
        mapped = visible;
        return config.decodeSurfaces;
    }

    static int WINAPI onSequence(void* user, nvdec::Format* format)
    {
        auto& self = *static_cast<Impl*>(user);
        return self.protect([&] { return self.sequence(*format); });
    }

    static int WINAPI onDecode(void* user, nvdec::PictureParameters* params)
    {
        auto& self = *static_cast<Impl*>(user);
        return self.protect([&] {
            cudaCheck(self.cuda.decode(self.decoder, params), "cuvidDecodePicture");
            return 1;
        });
    }

    static int WINAPI onDisplay(void* user, nvdec::DisplayPicture* info)
    {
        auto& self = *static_cast<Impl*>(user);
        return self.protect([&] { return self.copyPicture(*info); });
    }

    void unregister(Slot& slot)
    {
        for (auto& plane : slot.textures) {
            if (plane) cuda.unregister(plane);
            plane = nullptr;
        }
    }

    void plane(UINT width, UINT height, DXGI_FORMAT format, ComPtr<ID3D11Texture2D>& texture,
               ComPtr<ID3D11ShaderResourceView>& view, nvdec::GraphicsResource& resource)
    {
        const D3D11_TEXTURE2D_DESC desc{width, height, 1, 1, format, {1, 0}, D3D11_USAGE_DEFAULT,
            D3D11_BIND_SHADER_RESOURCE, 0, 0};
        check(preview.device->CreateTexture2D(&desc, nullptr, &texture), "CreateTexture2D (NV12 plane)");
        check(preview.device->CreateShaderResourceView(texture.Get(), nullptr, &view), "CreateShaderResourceView (NV12 plane)");
        cudaCheck(cuda.registerTexture(&resource, texture.Get(), 0), "cuGraphicsD3D11RegisterResource");
    }

    Slot& availableSlot()
    {
        auto free = std::find_if(textureSlots.begin(), textureSlots.end(), [](const Slot& entry) { return entry.frame.use_count() == 1; });
        if (free != textureSlots.end() && free->frame->size == mapped) return *free;
        if (free == textureSlots.end()) {
            // The playback queue holds at most 120 pictures, in addition to the
            // two frames currently crossing between the decoder and renderer.
            if (textureSlots.size() >= 122) throw QStringLiteral("全分辨率 GPU 预览队列已满。");
            textureSlots.emplace_back();
            free = std::prev(textureSlots.end());
        }
        unregister(*free);
        free->frame = std::make_shared<GpuVideoFrame>();
        auto& frame = *free->frame;
        frame.size = mapped;
        plane(mapped.width(), mapped.height(), DXGI_FORMAT_R8_UNORM, frame.y, frame.yView, free->textures[0]);
        plane(mapped.width() / 2, mapped.height() / 2, DXGI_FORMAT_R8G8_UNORM, frame.uv, frame.uvView, free->textures[1]);
        return *free;
    }

    void readLuma(nvdec::DeviceAddress address, std::size_t x, std::size_t y, unsigned char* out, std::size_t bytes)
    {
        nvdec::Copy2D copy{};
        copy.srcType = nvdec::Memory::device;
        copy.srcDevice = address;
        copy.srcPitch = pitch;
        copy.srcX = x;
        copy.srcY = y;
        copy.dstType = nvdec::Memory::host;
        copy.dstHost = out;
        copy.dstPitch = copy.widthBytes = bytes;
        copy.height = 1;
        cudaCheck(cuda.copy(&copy), "cuMemcpy2D (marker diagnostic)");
        diagnosticBytes += bytes;
    }

    void sampleMarkers(nvdec::DeviceAddress source, GpuVideoFrame& frame)
    {
        if (flash) {
            unsigned char value = 0;
            readLuma(source, 49 * mapped.width() / 960, 41 * mapped.height() / 540, &value, 1);
            frame.flash = fullRange ? value : std::clamp((int(value) - 16) * 255 / 219, 0, 255);
        }
        if (!markers) return;
        const auto first = mapped.width() / 20;
        std::array<unsigned char, 1536> strip{};
        readLuma(source, first, mapped.height() / 12, strip.data(), mapped.width() * 2 / 5);
        unsigned code = 0;
        for (int cell = 0; cell < 32; ++cell) {
            code = (code << 1) | (strip[(2 * cell + 1) * mapped.width() / 160] > 128);
        }
        const auto id = (code >> 8) & 0xffff;
        const auto checksum = (id * 73 + (id >> 8) * 29 + 199) & 255;
        if ((code >> 24) == 0xa6 && (code & 255) == checksum) frame.marker = static_cast<int>(id);
        else ++invalidMarkers;
    }

    int copyPicture(const nvdec::DisplayPicture& info)
    {
        nvdec::Processing processing{};
        processing.progressive = info.progressive;
        processing.topFieldFirst = info.topFieldFirst;
        nvdec::DeviceAddress source = 0;
        cudaCheck(cuda.mapVideo(decoder, info.index, &source, &pitch, &processing), "cuvidMapVideoFrame64");
        const auto releaseSource = qScopeGuard([&] { if (source) cuda.unmapVideo(decoder, source); });
        const auto decoded = qpc();
        std::unique_lock<std::mutex> lock(preview.graphicsAccess);
        auto& slot = availableSlot();
        auto& frame = *slot.frame;
        frame.decoded = decoded;
        frame.marker = -1;
        frame.matrix = matrix;
        frame.fullRange = fullRange;
        sampleMarkers(source, frame);

        cudaCheck(cuda.map(2, slot.textures.data(), nullptr), "cuGraphicsMapResources");
        bool mappedTextures = true;
        const auto releaseTextures = qScopeGuard([&] { if (mappedTextures) cuda.unmap(2, slot.textures.data(), nullptr); });
        nvdec::Copy2D copy{};
        copy.srcType = nvdec::Memory::device;
        copy.srcDevice = source;
        copy.srcPitch = pitch;
        copy.dstType = nvdec::Memory::array;
        copy.widthBytes = mapped.width();
        for (size_t i = 0; i < slot.textures.size(); ++i) {
            copy.srcY = i ? mapped.height() : 0;
            copy.height = i ? mapped.height() / 2 : mapped.height();
            cudaCheck(cuda.plane(&copy.dstArray, slot.textures[i], 0, 0), "cuGraphicsSubResourceGetMappedArray");
            cudaCheck(cuda.copy(&copy), "cuMemcpy2D (NVDEC to D3D11)");
        }
        cudaCheck(cuda.unmap(2, slot.textures.data(), nullptr), "cuGraphicsUnmapResources");
        mappedTextures = false;
        cudaCheck(cuda.sync(nullptr), "cuStreamSynchronize (NVDEC handoff)");
        cudaCheck(cuda.unmapVideo(decoder, source), "cuvidUnmapVideoFrame64");
        source = 0;
        frame.handoff = qpc();
        if (trace) rows.push_back({info.timestamp, frame.decoded, frame.handoff, frame.marker});
        ++copies;
        lock.unlock();
        picture(info.timestamp, slot.frame);
        return 1;
    }

    [[noreturn]] static void invalidHeader() { throw QStringLiteral("恢复码流的 HEVC 配置记录无效。"); }

    void configureHevc(QByteArrayView data)
    {
        if (data.size() < 23 || data[0] != 1) invalidHeader();
        nalLengthBytes = (static_cast<unsigned char>(data[21]) & 3) + 1;
        const auto arrays = static_cast<unsigned char>(data[22]);
        data = data.sliced(23);
        for (int i = 0; i < arrays; ++i) {
            if (data.size() < 3) invalidHeader();
            const auto count = (static_cast<unsigned char>(data[1]) << 8) | static_cast<unsigned char>(data[2]);
            data = data.sliced(3);
            for (int j = 0; j < count; ++j) {
                if (data.size() < 2) invalidHeader();
                const auto size = (static_cast<unsigned char>(data[0]) << 8) | static_cast<unsigned char>(data[1]);
                data = data.sliced(2);
                if (size == 0 || size > data.size()) invalidHeader();
                parameterSets.append(QByteArrayView("\0\0\0\1", 4)).append(data.first(size));
                data = data.sliced(size);
            }
        }
        if (parameterSets.isEmpty()) invalidHeader();
    }

    int submit(qint64 pts, QByteArrayView data)
    {
        if (!configured || data.isEmpty()) throw QStringLiteral("恢复码流缺少视频轨道或画面。");
        annexB.clear();
        if (firstPacket) {
            annexB.append(parameterSets);
            firstPacket = false;
        }
        if (codec == nvdec::Codec::hevc) {
            annexB.reserve(annexB.size() + data.size() + 64);
            while (!data.isEmpty()) {
                if (data.size() < nalLengthBytes) throw QStringLiteral("恢复的 HEVC NAL 长度无效。");
                unsigned size = 0;
                for (int i = 0; i < nalLengthBytes; ++i) size = (size << 8) | static_cast<unsigned char>(data[i]);
                data = data.sliced(nalLengthBytes);
                if (!size || size > data.size()) throw QStringLiteral("恢复的 HEVC NAL 数据截断。");
                annexB.append(QByteArrayView("\0\0\0\1", 4)).append(data.first(size));
                data = data.sliced(size);
            }
            data = annexB;
        } else if (!annexB.isEmpty()) {
            annexB.append(data);
            data = annexB;
        }
        nvdec::Packet packet{nvdec::hasTimestamp | nvdec::endOfPicture, static_cast<unsigned>(data.size()),
            reinterpret_cast<const unsigned char*>(data.data()), pts};
        cudaCheck(cuda.parse(parser, &packet), "cuvidParseVideoData");
        return 1;
    }
};

NativeVideoDecoder::NativeVideoDecoder(NativePreview& preview, VideoCodec codec, bool flash, bool markers, bool trace, Picture picture)
    : impl_(std::make_unique<Impl>(*preview.impl_, codec, flash, markers, trace, std::move(picture))) {}
NativeVideoDecoder::~NativeVideoDecoder() = default;
bool NativeVideoDecoder::ready() const { return impl_->error.isEmpty(); }
QString NativeVideoDecoder::error() const { return impl_->error; }

bool NativeVideoDecoder::configuration(QByteArrayView id, QByteArrayView data)
{
    return impl_->protect([&] {
        if (impl_->configured) throw QStringLiteral("恢复的视频包含多个配置记录。");
        if (impl_->codec == nvdec::Codec::hevc && id == QByteArrayView("V_MPEGH/ISO/HEVC")) {
            impl_->configureHevc(data);
        } else if (impl_->codec == nvdec::Codec::av1 && id == QByteArrayView("V_AV1")
                   && data.size() >= 4 && static_cast<unsigned char>(data.front()) == 0x81) {
            impl_->parameterSets = data.sliced(4).toByteArray();
        } else {
            throw QStringLiteral("恢复文件的视频轨道与选定的编码格式不一致。");
        }
        impl_->configured = true;
        return 1;
    });
}

bool NativeVideoDecoder::packet(qint64 ptsMs, QByteArrayView bytes)
{
    return impl_->protect([&] { return impl_->submit(ptsMs, bytes); });
}

bool NativeVideoDecoder::finish()
{
    return impl_->protect([&] {
        nvdec::Packet end{nvdec::endOfStream, 0, nullptr, 0};
        cudaCheck(impl_->cuda.parse(impl_->parser, &end), "cuvidParseVideoData (EOF)");
        return 1;
    });
}

bool NativeVideoDecoder::writeTrace(const QString& filename) const
{
    QSaveFile file(filename);
    if (!file.open(QIODevice::WriteOnly)) return false;
    QTextStream out(&file);
    out << "video_index,marker_id,video_pts_ms,nvdec_mapped_qpc,gpu_handoff_qpc\n";
    qint64 index = 0;
    for (const auto& row : impl_->rows) out << index++ << ',' << row.marker << ',' << row.pts << ',' << row.decoded << ',' << row.handoff << '\n';
    out.flush();
    return out.status() == QTextStream::Ok && file.commit();
}

QJsonObject NativeVideoDecoder::report() const
{
    const auto& d = *impl_;
    return {{"decoder", "NVIDIA NVDEC / cuvidMapVideoFrame64"}, {"codec", d.codec == nvdec::Codec::hevc ? "hevc" : "av1"},
        {"coded_width", d.coded.width()}, {"coded_height", d.coded.height()},
        {"native_width", d.mapped.width()}, {"native_height", d.mapped.height()}, {"native_pitch_bytes", static_cast<qint64>(d.pitch)},
        {"native_format", "NV12"}, {"texture_luma_format", "R8_UNORM"}, {"texture_chroma_format", "R8G8_UNORM"},
        {"texture_luma_width", d.mapped.width()}, {"texture_luma_height", d.mapped.height()},
        {"texture_chroma_width", d.mapped.width() / 2}, {"texture_chroma_height", d.mapped.height() / 2},
        {"matrix_coefficients", d.matrix}, {"color_primaries", d.primaries}, {"transfer_characteristics", d.transfer},
        {"full_range", d.fullRange}, {"gpu_full_resolution_handoffs", d.copies}, {"gpu_plane_copies_per_frame", 2},
        {"max_allocated_texture_pairs", static_cast<qint64>(d.textureSlots.size())}, {"full_frame_host_copies", 0},
        {"diagnostic_marker_readback_bytes", d.diagnosticBytes}, {"invalid_native_markers", d.invalidMarkers}, {"error", error()}};
}

#else

struct NativePreview::Impl {};
struct NativeVideoDecoder::Impl {};
NativePreview::NativePreview(quintptr, QSize, bool, qint64) {}
NativePreview::~NativePreview() = default;
bool NativePreview::ready() const { return false; }
void NativePreview::enableDesktopStamp() {}
bool NativePreview::canSubmit() { return true; }
bool NativePreview::startPolling(QObject*, std::function<void()>) { return false; }
void NativePreview::stopPolling() {}
QString NativePreview::error() const { return QStringLiteral("全分辨率预览需要 Windows D3D11 与 NVIDIA NVDEC。"); }
bool NativePreview::submit(const GpuVideoFrame&, qint64, qint64, QImage*) { return false; }
QJsonObject NativePreview::report() { return {}; }
QImage NativePreview::snapshot() { return {}; }
bool NativePreview::writeTrace(const QString&) { return false; }
QSize NativePreview::frameSize(const GpuVideoFrame&) { return {}; }
int NativePreview::markerLightness(const GpuVideoFrame&) { return 0; }
NativeVideoDecoder::NativeVideoDecoder(NativePreview&, VideoCodec, bool, bool, bool, Picture) {}
NativeVideoDecoder::~NativeVideoDecoder() = default;
bool NativeVideoDecoder::ready() const { return false; }
QString NativeVideoDecoder::error() const { return QStringLiteral("NVDEC 不可用。"); }
bool NativeVideoDecoder::configuration(QByteArrayView, QByteArrayView) { return false; }
bool NativeVideoDecoder::packet(qint64, QByteArrayView) { return false; }
bool NativeVideoDecoder::finish() { return false; }
bool NativeVideoDecoder::writeTrace(const QString&) const { return false; }
QJsonObject NativeVideoDecoder::report() const { return {}; }

#endif
