#include <winrt/Windows.Data.Pdf.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.Streams.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cwchar>
#include <fcntl.h>
#include <io.h>
#include <vector>

int wmain(int argc, wchar_t** argv)
{
    if (argc != 3) return 2;
    wchar_t* end = nullptr;
    const long index = std::wcstol(argv[2], &end, 10);
    if (end == argv[2] || *end || index < 0) return 2;
    try {
        struct Apartment {
            Apartment() { winrt::init_apartment(winrt::apartment_type::multi_threaded); }
            ~Apartment() { winrt::uninit_apartment(); }
        } apartment;
        using namespace winrt::Windows;
        const auto file = Storage::StorageFile::GetFileFromPathAsync(argv[1]).get();
        const auto document = Data::Pdf::PdfDocument::LoadFromFileAsync(file).get();
        const auto count = document.PageCount();
        if (static_cast<std::uint32_t>(index) >= count) return 2;
        const auto page = document.GetPage(index);
        const auto size = page.Size();
        if (size.Width <= 0 || size.Height <= 0) return 2;
        const auto scale = 2000.0 / std::max(size.Width, size.Height);
        const Data::Pdf::PdfPageRenderOptions options;
        options.DestinationWidth(std::max(1L, std::lround(size.Width * scale)));
        options.DestinationHeight(std::max(1L, std::lround(size.Height * scale)));
        const Storage::Streams::InMemoryRandomAccessStream stream;
        page.RenderToStreamAsync(stream, options).get();
        const auto sizeBytes = stream.Size();
        if (sizeBytes == 0 || sizeBytes > 20 * 1024 * 1024) return 3;
        const auto length = static_cast<std::uint32_t>(sizeBytes);
        const Storage::Streams::DataReader reader(stream.GetInputStreamAt(0));
        if (reader.LoadAsync(length).get() != length) return 3;
        std::vector<std::uint8_t> image(length);
        reader.ReadBytes(image);
        reader.Close();
        stream.Close();
        page.Close();
        if (_setmode(_fileno(stdout), _O_BINARY) == -1) return 3;
        // The first line carries the page count. The remaining bytes are the rendered image.
        if (std::fprintf(stdout, "%u\n", count) < 0 || std::fwrite(image.data(), 1, image.size(), stdout) != image.size())
            return 3;
        return std::fflush(stdout) == 0 ? 0 : 3;
    } catch (const winrt::hresult_error& error) {
        std::fprintf(stderr, "Windows PDF API 0x%08lx\n", static_cast<unsigned long>(error.code().value));
        return 1;
    }
}
