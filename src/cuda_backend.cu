#include "cuda_backend.hpp"
#include "noise.hpp"

#include <cuda_runtime.h>
#include <cufft.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace psk::gpu {
namespace {

constexpr int tileSize = 262144;
constexpr int threads = 256;
thread_local std::size_t allocated = 0;
thread_local std::size_t highWater = 0;

void allocate(std::size_t bytes)
{
    allocated += bytes;
    highWater = std::max(highWater, allocated);
}

void check(cudaError_t error, const char* operation)
{
    if (error != cudaSuccess) {
        throw std::runtime_error(std::string(operation) + ": " + cudaGetErrorString(error));
    }
}

void checkFft(cufftResult error, const char* operation)
{
    if (error != CUFFT_SUCCESS) {
        throw std::runtime_error(std::string(operation) + ": cuFFT error " + std::to_string(error));
    }
}

template<class T> class Buffer {
public:
    explicit Buffer(std::size_t count) : bytes_(count * sizeof(T))
    {
        check(cudaMalloc(reinterpret_cast<void**>(&data_), bytes_), "cudaMalloc");
        allocate(bytes_);
    }
    ~Buffer()
    {
        cudaFree(data_);
        allocated -= bytes_;
    }
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;
    T* data() const { return data_; }
    void upload(const void* data, std::size_t count) const
    {
        check(cudaMemcpy(data_, data, count * sizeof(T), cudaMemcpyHostToDevice), "upload");
    }
    void download(void* data, std::size_t count) const
    {
        check(cudaMemcpy(data, data_, count * sizeof(T), cudaMemcpyDeviceToHost), "download");
    }

private:
    T* data_ = nullptr;
    std::size_t bytes_;
};

class Plan {
public:
    explicit Plan(int size)
    {
        checkFft(cufftPlan1d(&handle, size, CUFFT_Z2Z, 1), "cufftPlan1d");
        if (cufftGetSize(handle, &workspace_) == CUFFT_SUCCESS) {
            allocate(workspace_);
        } else {
            workspace_ = 0;
        }
    }
    ~Plan()
    {
        cufftDestroy(handle);
        allocated -= workspace_;
    }
    Plan(const Plan&) = delete;
    Plan& operator=(const Plan&) = delete;
    cufftHandle handle{};

private:
    std::size_t workspace_ = 0;
};

class PinnedSamples {
public:
    explicit PinnedSamples(std::size_t count)
    {
        check(cudaMallocHost(reinterpret_cast<void**>(&data), count * sizeof(double2)), "cudaMallocHost");
    }
    ~PinnedSamples() { cudaFreeHost(data); }
    PinnedSamples(const PinnedSamples&) = delete;
    PinnedSamples& operator=(const PinnedSamples&) = delete;
    double2* data = nullptr;
};

class FirSlot {
public:
    FirSlot(int inputLength, int outputLength)
        : input(inputLength), output(outputLength), hostInput(inputLength), hostOutput(outputLength)
    {
        check(cudaStreamCreateWithFlags(&stream, cudaStreamNonBlocking), "cudaStreamCreate");
    }
    ~FirSlot()
    {
        cudaStreamSynchronize(stream);
        cudaStreamDestroy(stream);
    }
    FirSlot(const FirSlot&) = delete;
    FirSlot& operator=(const FirSlot&) = delete;

    void collect(Signal& signal)
    {
        if (resultLength == 0) return;
        check(cudaStreamSynchronize(stream), "wait for CUDA FIR tile");
        std::memcpy(static_cast<void*>(signal.data() + resultStart), hostOutput.data, resultLength * sizeof(double2));
        resultLength = 0;
    }

    Buffer<double2> input;
    Buffer<double2> output;
    PinnedSamples hostInput;
    PinnedSamples hostOutput;
    cudaStream_t stream{};
    int resultStart = 0;
    int resultLength = 0;
};

int blocks(int length) { return (length + threads - 1) / threads; }

__global__ void firKernel(const double2* signal, const double* taps, double2* output,
                          int count, int start, int inFirst, int inEnd, int tapCount)
{
    const int i = blockDim.x * blockIdx.x + threadIdx.x;
    if (i >= count) {
        return;
    }
    const int n = start + i;
    const int first = max(0, n - inEnd + 1);
    const int end = min(tapCount, n - inFirst + 1);
    double2 sum = {0, 0};
    for (int tap = first; tap < end; ++tap) {
        const auto value = signal[n - tap - inFirst];
        sum.x += taps[tap] * value.x;
        sum.y += taps[tap] * value.y;
    }
    output[i] = sum;
}

__global__ void mixerKernel(double2* data, int count, int start, double radians, double phase,
                            bool downconvert)
{
    const int i = blockDim.x * blockIdx.x + threadIdx.x;
    if (i >= count) {
        return;
    }
    double s, c;
    sincos(radians * (start + i) + phase, &s, &c);
    const auto sample = data[i];
    if (downconvert) {
        data[i] = {2 * sample.x * c, -2 * sample.x * s};
    } else {
        data[i] = {sample.x * c - sample.y * s, 0};
    }
}

__global__ void noiseKernel(double2* data, int count, int start, double deviation,
                            std::uint64_t seed, bool complexNoise)
{
    const int i = blockDim.x * blockIdx.x + threadIdx.x;
    if (i >= count) {
        return;
    }
    double x, y;
    detail::gaussian(seed, start + i, x, y);
    data[i].x += deviation * x;
    if (complexNoise) {
        data[i].y += deviation * y;
    }
}

__global__ void errorsKernel(const std::uint8_t* expected, const std::uint8_t* actual,
                             int count, unsigned* total)
{
    __shared__ unsigned counts[threads];
    const int i = blockDim.x * blockIdx.x + threadIdx.x;
    counts[threadIdx.x] = i < count && actual[i] != expected[i];
    for (unsigned stride = threads / 2; stride > 0; stride /= 2) {
        __syncthreads();
        if (threadIdx.x < stride) {
            counts[threadIdx.x] += counts[threadIdx.x + stride];
        }
    }
    if (threadIdx.x == 0) {
        atomicAdd(total, counts[0]);
    }
}

template<class Operation> void transformChunks(Signal& signal, Operation process)
{
    if (signal.empty()) {
        return;
    }
    const auto size = static_cast<int>(signal.size());
    const int capacity = std::min(size, tileSize);
    Buffer<double2> samples(capacity);
    for (int start = 0; start < size; start += capacity) {
        const int count = std::min(capacity, size - start);
        samples.upload(signal.data() + start, count);
        process(samples.data(), count, start);
        check(cudaGetLastError(), "CUDA waveform kernel");
        samples.download(signal.data() + start, count);
    }
}

static_assert(sizeof(Complex) == sizeof(double2));

} // namespace

std::string device()
{
    int deviceId = 0;
    cudaDeviceProp properties{};
    if (cudaGetDevice(&deviceId) != cudaSuccess || cudaGetDeviceProperties(&properties, deviceId) != cudaSuccess) {
        return {};
    }
    return properties.name;
}

void resetPeak() { highWater = allocated; }
std::size_t peak() { return highWater; }

void transform(Signal& signal, bool inverse)
{
    if (signal.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw std::invalid_argument("cuFFT length exceeds the supported size");
    }
    Buffer<cufftDoubleComplex> data(signal.size());
    data.upload(signal.data(), signal.size());
    const Plan plan(static_cast<int>(signal.size()));
    checkFft(cufftExecZ2Z(plan.handle, data.data(), data.data(), inverse ? CUFFT_INVERSE : CUFFT_FORWARD),
             "cufftExecZ2Z");
    data.download(signal.data(), signal.size());
    if (inverse) {
        for (auto& sample : signal) {
            sample /= static_cast<double>(signal.size());
        }
    }
}

Signal convolve(const Signal& signal, const std::vector<double>& taps)
{
    const auto inputSize = static_cast<int>(signal.size());
    const auto tapCount = static_cast<int>(taps.size());
    const int outputSize = inputSize + tapCount - 1;
    const int tile = std::min(tileSize, outputSize);
    Signal output(outputSize);
    const int inputCapacity = std::min(inputSize, tile + tapCount - 1);
    Buffer<double> coefficients(taps.size());
    coefficients.upload(taps.data(), taps.size());
    if (outputSize <= tile) {
        Buffer<double2> input(inputCapacity);
        Buffer<double2> result(tile);
        input.upload(signal.data(), inputSize);
        firKernel<<<blocks(tile), threads>>>(input.data(), coefficients.data(), result.data(),
                                            tile, 0, 0, inputSize, tapCount);
        check(cudaGetLastError(), "CUDA FIR kernel");
        result.download(output.data(), tile);
        return output;
    }

    // The next halo upload can overlap the current tile's convolution and download.
    std::array<FirSlot, 2> slots{FirSlot(inputCapacity, tile), FirSlot(inputCapacity, tile)};
    int index = 0;
    for (int start = 0; start < outputSize; start += tile, ++index) {
        auto& slot = slots[index % slots.size()];
        slot.collect(output);
        const int count = std::min(tile, outputSize - start);
        const int first = std::max(0, start - tapCount + 1);
        const int end = std::min(inputSize, start + count);
        const auto uploadSize = (end - first) * sizeof(double2);
        std::memcpy(slot.hostInput.data, signal.data() + first, uploadSize);
        check(cudaMemcpyAsync(slot.input.data(), slot.hostInput.data, uploadSize, cudaMemcpyHostToDevice, slot.stream),
              "upload CUDA FIR tile");
        firKernel<<<blocks(count), threads, 0, slot.stream>>>(slot.input.data(), coefficients.data(), slot.output.data(),
                                                             count, start, first, end, tapCount);
        check(cudaGetLastError(), "CUDA FIR kernel");
        check(cudaMemcpyAsync(slot.hostOutput.data, slot.output.data(), count * sizeof(double2), cudaMemcpyDeviceToHost,
                              slot.stream), "download CUDA FIR tile");
        slot.resultStart = start;
        slot.resultLength = count;
    }
    for (auto& slot : slots) slot.collect(output);
    return output;
}

void mix(Signal& signal, double radians, double phase, bool downconvert)
{
    transformChunks(signal, [&](double2* data, int count, int start) {
        mixerKernel<<<blocks(count), threads>>>(data, count, start, radians, phase, downconvert);
    });
}

void noise(Signal& signal, double deviation, std::uint64_t seed, bool complexNoise)
{
    transformChunks(signal, [&](double2* data, int count, int start) {
        noiseKernel<<<blocks(count), threads>>>(data, count, start, deviation, seed, complexNoise);
    });
}

std::size_t errors(const Bits& expected, const Bits& actual)
{
    if (expected.empty()) {
        return 0;
    }
    const auto size = static_cast<int>(expected.size());
    const int tile = std::min(tileSize, size);
    Buffer<std::uint8_t> tx(tile);
    Buffer<std::uint8_t> rx(tile);
    Buffer<unsigned> count(1);
    unsigned total = 0;
    count.upload(&total, 1);
    for (int start = 0; start < size; start += tile) {
        const int length = std::min(tile, size - start);
        tx.upload(expected.data() + start, length);
        rx.upload(actual.data() + start, length);
        errorsKernel<<<blocks(length), threads>>>(tx.data(), rx.data(), length, count.data());
        check(cudaGetLastError(), "CUDA BER kernel");
    }
    count.download(&total, 1);
    return total;
}

} // namespace psk::gpu
