#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include "catalog/images.h"
#include "core/log.h"

#define STBI_MAX_DIMENSIONS 8192
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace SkinImages {
namespace {

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

constexpr int kMaxPreviewDim = 1024;
constexpr size_t kMaxImageInputBytes = 64ULL * 1024 * 1024;
constexpr uint64_t kMaxPreviewPixels = 4096ULL * 4096;
constexpr uint8_t kVtexFormatRgba8888 = 4;

std::string PathUtf8(const fs::path& p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

struct Reader {
    const std::vector<char>& b;
    template <class T>
    T get(size_t at) const {
        if (at > b.size() || sizeof(T) > b.size() - at) {
            throw std::runtime_error("Invalid portrait");
        }
        T x{};
        std::memcpy(&x, b.data() + at, sizeof(x));
        return x;
    }
};

template <class T>
void AppendPod(std::vector<char>& out, const T& value) {
    const auto* p = reinterpret_cast<const char*>(&value);
    out.insert(out.end(), p, p + sizeof(T));
}

std::vector<unsigned char> LZ4(const unsigned char* in, size_t size, size_t expected) {
    std::vector<unsigned char> out;
    out.reserve(expected);
    size_t at = 0;
    const auto length = [&](size_t n) {
        if (n == 15) {
            unsigned c = 0;
            do {
                if (at >= size) {
                    throw std::runtime_error("Truncated portrait mip");
                }
                c = in[at++];
                n += c;
            } while (c == 255);
        }
        return n;
    };
    while (at < size) {
        const auto token = in[at++];
        const auto literals = length(token >> 4);
        if (literals > size - at || literals > expected - out.size()) {
            throw std::runtime_error("Invalid portrait mip");
        }
        out.insert(out.end(), in + at, in + at + literals);
        at += literals;
        if (at == size) {
            break;
        }
        if (size - at < 2) {
            throw std::runtime_error("Invalid portrait mip");
        }
        const auto offset = in[at] | (unsigned(in[at + 1]) << 8);
        at += 2;
        if (!offset || offset > out.size()) {
            throw std::runtime_error("Invalid portrait mip");
        }
        const auto count = length(token & 15) + 4;
        if (count > expected - out.size()) {
            throw std::runtime_error("Invalid portrait mip");
        }
        for (size_t i = 0; i < count; ++i) {
            out.push_back(out[out.size() - offset]);
        }
    }
    if (out.size() != expected) {
        throw std::runtime_error("Incomplete portrait mip");
    }
    return out;
}

void BC3(const unsigned char* data, unsigned w, unsigned h, std::vector<unsigned char>& out) {
    out.resize(size_t(w) * h * 4);
    for (unsigned by = 0; by < (h + 3) / 4; ++by) {
        for (unsigned bx = 0; bx < (w + 3) / 4; ++bx) {
            const auto* p = data + (by * ((w + 3) / 4) + bx) * 16;
            unsigned alpha[8] = {p[0], p[1]};
            if (alpha[0] > alpha[1]) {
                for (unsigned i = 2; i < 8; ++i) {
                    alpha[i] = ((8 - i) * alpha[0] + (i - 1) * alpha[1]) / 7;
                }
            } else {
                for (unsigned i = 2; i < 6; ++i) {
                    alpha[i] = ((6 - i) * alpha[0] + (i - 1) * alpha[1]) / 5;
                }
                alpha[6] = 0;
                alpha[7] = 255;
            }
            uint64_t a = 0;
            for (unsigned i = 0; i < 6; ++i) {
                a |= uint64_t(p[2 + i]) << (i * 8);
            }
            uint16_t c[2]{};
            std::memcpy(c, p + 8, 4);
            unsigned rgb[4][3]{};
            for (unsigned i = 0; i < 2; ++i) {
                rgb[i][0] = ((c[i] >> 11) & 31) * 255 / 31;
                rgb[i][1] = ((c[i] >> 5) & 63) * 255 / 63;
                rgb[i][2] = (c[i] & 31) * 255 / 31;
            }
            for (unsigned j = 0; j < 3; ++j) {
                rgb[2][j] = (2 * rgb[0][j] + rgb[1][j]) / 3;
                rgb[3][j] = (rgb[0][j] + 2 * rgb[1][j]) / 3;
            }
            uint32_t indices = 0;
            std::memcpy(&indices, p + 12, 4);
            for (unsigned i = 0; i < 16; ++i) {
                const auto x = bx * 4 + i % 4;
                const auto y = by * 4 + i / 4;
                if (x >= w || y >= h) {
                    continue;
                }
                auto* d = out.data() + (size_t(y) * w + x) * 4;
                const auto color = (indices >> (i * 2)) & 3;
                for (unsigned j = 0; j < 3; ++j) {
                    d[j] = static_cast<uint8_t>(rgb[color][j]);
                }
                d[3] = static_cast<uint8_t>(alpha[(a >> (i * 3)) & 7]);
            }
        }
    }
}

std::vector<uint8_t> DownscaleRgba(const unsigned char* src, int srcW, int srcH, int dstW, int dstH) {
    std::vector<uint8_t> dst(size_t(dstW) * dstH * 4);
    const double scaleX = static_cast<double>(srcW) / dstW;
    const double scaleY = static_cast<double>(srcH) / dstH;
    for (int y = 0; y < dstH; ++y) {
        const double sy = (y + 0.5) * scaleY - 0.5;
        const int y0 = std::clamp(static_cast<int>(std::floor(sy)), 0, srcH - 1);
        const int y1 = std::min(y0 + 1, srcH - 1);
        const double fy = std::clamp(sy - y0, 0.0, 1.0);
        for (int x = 0; x < dstW; ++x) {
            const double sx = (x + 0.5) * scaleX - 0.5;
            const int x0 = std::clamp(static_cast<int>(std::floor(sx)), 0, srcW - 1);
            const int x1 = std::min(x0 + 1, srcW - 1);
            const double fx = std::clamp(sx - x0, 0.0, 1.0);

            const unsigned char* p00 = src + (size_t(y0) * srcW + x0) * 4;
            const unsigned char* p10 = src + (size_t(y0) * srcW + x1) * 4;
            const unsigned char* p01 = src + (size_t(y1) * srcW + x0) * 4;
            const unsigned char* p11 = src + (size_t(y1) * srcW + x1) * 4;
            uint8_t* out = dst.data() + (size_t(y) * dstW + x) * 4;
            for (int c = 0; c < 4; ++c) {
                const double top = p00[c] * (1.0 - fx) + p10[c] * fx;
                const double bot = p01[c] * (1.0 - fx) + p11[c] * fx;
                const double val = top * (1.0 - fy) + bot * fy;
                out[c] = static_cast<uint8_t>(std::clamp(std::lround(val), 0L, 255L));
            }
        }
    }
    return dst;
}

} // namespace

bool ExportPNG(const std::vector<char>& bytes, const fs::path& output) {
    if (fs::exists(output)) {
        return true;
    }
    const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool ok = false;
    try {
        Reader r{bytes};
        if (r.get<uint16_t>(4) != 12) {
            throw std::runtime_error("Unsupported portrait resource");
        }
        const auto table = 8 + r.get<uint32_t>(8);
        const auto count = r.get<uint32_t>(12);
        if (count > 256) {
            throw std::runtime_error("Invalid portrait");
        }
        size_t data = 0;
        size_t length = 0;
        for (unsigned i = 0; i < count; ++i) {
            const auto entry = table + i * 12;
            if (r.get<uint32_t>(entry) == 0x41544144) {
                data = entry + 4 + r.get<uint32_t>(entry + 4);
                length = r.get<uint32_t>(entry + 8);
            }
        }
        if (!data || length < 40 || r.get<uint16_t>(data) != 1) {
            throw std::runtime_error("Unsupported portrait header");
        }
        unsigned w = r.get<uint16_t>(data + 20);
        unsigned h = r.get<uint16_t>(data + 22);
        const auto format = r.get<uint8_t>(data + 26);
        const auto mips = r.get<uint8_t>(data + 27);
        if (!w || !h || w > 4096 || h > 4096 || r.get<uint16_t>(data + 24) != 1 ||
            !mips || mips > 16 || (r.get<uint16_t>(data + 2) & 0x30)) {
            throw std::runtime_error("Unsupported portrait dimensions");
        }

        ComPtr<IWICImagingFactory> factory;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) {
            throw std::runtime_error("Portrait decoder unavailable");
        }

        std::vector<unsigned char> pixels;
        const auto stream = data + length;
        if (stream >= bytes.size()) {
            throw std::runtime_error("Missing portrait pixels");
        }
        if (format == 15 || format == 16 || format == 17 || format == 18) {
            ComPtr<IWICStream> input;
            factory->CreateStream(&input);
            if (!input || FAILED(input->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<char*>(bytes.data() + stream)), DWORD(bytes.size() - stream)))) {
                throw std::runtime_error("Invalid portrait image");
            }
            ComPtr<IWICBitmapDecoder> decoder;
            if (FAILED(factory->CreateDecoderFromStream(input.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder))) {
                throw std::runtime_error("Invalid portrait image");
            }
            ComPtr<IWICBitmapFrameDecode> frame;
            decoder->GetFrame(0, &frame);
            if (!frame || FAILED(frame->GetSize(&w, &h)) || !w || !h || w > 4096 || h > 4096) {
                throw std::runtime_error("Invalid portrait image");
            }
            ComPtr<IWICFormatConverter> converter;
            factory->CreateFormatConverter(&converter);
            if (!converter || FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) {
                throw std::runtime_error("Invalid portrait image");
            }
            pixels.resize(size_t(w) * h * 4);
            if (FAILED(converter->CopyPixels(nullptr, w * 4, UINT(pixels.size()), pixels.data()))) {
                throw std::runtime_error("Invalid portrait image");
            }
        } else {
            if (format != 4 && format != 28 && format != 2) {
                throw std::runtime_error("Unsupported portrait format");
            }
            std::vector<uint32_t> stored;
            unsigned compression = 0;
            const auto extraCount = r.get<uint32_t>(data + 36);
            const auto extra = data + 32 + r.get<uint32_t>(data + 32);
            if (extraCount > 256) {
                throw std::runtime_error("Invalid portrait mip table");
            }
            for (unsigned i = 0; i < extraCount; ++i) {
                const auto entry = extra + i * 12;
                if (r.get<uint32_t>(entry) != 4) {
                    continue;
                }
                const auto pos = entry + 4 + r.get<uint32_t>(entry + 4);
                compression = r.get<uint32_t>(pos);
                const auto n = r.get<uint32_t>(pos + 8);
                const auto at = pos + 4 + r.get<uint32_t>(pos + 4);
                if (n != mips || compression > 1) {
                    throw std::runtime_error("Unsupported portrait compression");
                }
                for (unsigned j = 0; j < n; ++j) {
                    stored.push_back(r.get<uint32_t>(at + j * 4));
                }
            }
            const auto mipBytes = [&](unsigned level) {
                const auto mw = std::max(1u, w >> level);
                const auto mh = std::max(1u, h >> level);
                return (format == 2) ? size_t((mw + 3) / 4) * ((mh + 3) / 4) * 16 : size_t(mw) * mh * 4;
            };
            size_t at = stream;
            for (unsigned level = mips - 1; level > 0; --level) {
                at += stored.empty() ? mipBytes(level) : stored[level];
            }
            const auto expected = mipBytes(0);
            const auto n = stored.empty() ? expected : stored[0];
            if (at > bytes.size() || n > bytes.size() - at) {
                throw std::runtime_error("Truncated portrait pixels");
            }
            std::vector<unsigned char> raw;
            if (compression && n < expected) {
                raw = LZ4(reinterpret_cast<const unsigned char*>(bytes.data() + at), n, expected);
            } else {
                if (n < expected) {
                    throw std::runtime_error("Truncated portrait pixels");
                }
                raw.assign(bytes.begin() + at, bytes.begin() + at + expected);
            }
            if (format == 2) {
                BC3(raw.data(), w, h, pixels);
            } else {
                pixels = std::move(raw);
                if (format == 28) {
                    for (size_t i = 0; i < pixels.size(); i += 4) {
                        std::swap(pixels[i], pixels[i + 2]);
                    }
                }
            }
        }

        if (!output.parent_path().empty()) {
            fs::create_directories(output.parent_path());
        }
        auto temporary = output;
        temporary += L".tmp";
        ComPtr<IWICStream> streamOut;
        factory->CreateStream(&streamOut);
        if (!streamOut || FAILED(streamOut->InitializeFromFilename(temporary.c_str(), GENERIC_WRITE))) {
            throw std::runtime_error("Cannot save portrait");
        }
        ComPtr<IWICBitmapEncoder> encoder;
        factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
        if (!encoder || FAILED(encoder->Initialize(streamOut.Get(), WICBitmapEncoderNoCache))) {
            throw std::runtime_error("Cannot save portrait");
        }
        ComPtr<IWICBitmapFrameEncode> frame;
        encoder->CreateNewFrame(&frame, nullptr);
        if (!frame || FAILED(frame->Initialize(nullptr)) || FAILED(frame->SetSize(w, h))) {
            throw std::runtime_error("Cannot save portrait");
        }
        // The Windows PNG encoder accepts BGRA; the decoded pixels above are RGBA.
        for (size_t i = 0; i < pixels.size(); i += 4) {
            std::swap(pixels[i], pixels[i + 2]);
        }
        auto pixelFormat = GUID_WICPixelFormat32bppBGRA;
        if (FAILED(frame->SetPixelFormat(&pixelFormat)) ||
            pixelFormat != GUID_WICPixelFormat32bppBGRA ||
            FAILED(frame->WritePixels(h, w * 4, UINT(pixels.size()), pixels.data())) ||
            FAILED(frame->Commit()) ||
            FAILED(encoder->Commit())) {
            throw std::runtime_error("Cannot save portrait");
        }
        frame.Reset();
        encoder.Reset();
        streamOut.Reset();
        fs::rename(temporary, output);
        ok = true;
    } catch (const std::exception& e) {
        Log::Warn("[images] Portrait export unavailable: %s (%s)\n", PathUtf8(output.filename()).c_str(), e.what());
    }
    if (SUCCEEDED(com)) {
        CoUninitialize();
    }
    return ok;
}

namespace {

struct DecodedImage {
    int width = 0;
    int height = 0;
    std::unique_ptr<unsigned char, decltype(&stbi_image_free)> pixels{nullptr, &stbi_image_free};
};

bool DecodeImage(const fs::path& imageFile, DecodedImage& image) {
    std::error_code ec;
    const uint64_t fileSize = fs::file_size(imageFile, ec);
    if (ec || fileSize == 0 || fileSize > kMaxImageInputBytes) {
        Log::Warn("[images] Preview image unreadable: %s\n", PathUtf8(imageFile.filename()).c_str());
        return false;
    }

    std::vector<unsigned char> encoded(static_cast<size_t>(fileSize));
    {
        std::ifstream in(imageFile, std::ios::binary);
        if (!in.read(reinterpret_cast<char*>(encoded.data()), static_cast<std::streamsize>(fileSize))) {
            Log::Warn("[images] Failed reading preview image: %s\n", PathUtf8(imageFile.filename()).c_str());
            return false;
        }
    }

    int& srcW = image.width;
    int& srcH = image.height;
    int comp = 0;
    // Bound the source before allocating its pixel buffer. A small compressed
    // file can be much larger than the final 1024-pixel preview.
    if (!stbi_info_from_memory(encoded.data(), static_cast<int>(encoded.size()), &srcW, &srcH, &comp) ||
        srcW <= 0 || srcH <= 0 || srcW > STBI_MAX_DIMENSIONS || srcH > STBI_MAX_DIMENSIONS ||
        uint64_t(srcW) * srcH > kMaxPreviewPixels) {
        Log::Warn("[images] Invalid preview image dimensions: %s\n", PathUtf8(imageFile.filename()).c_str());
        return false;
    }
    image.pixels.reset(stbi_load_from_memory(encoded.data(), static_cast<int>(encoded.size()), &srcW, &srcH, &comp, 4));
    if (!image.pixels || srcW <= 0 || srcH <= 0) {
        Log::Warn("[images] Failed decoding preview image: %s\n", PathUtf8(imageFile.filename()).c_str());
        return false;
    }
    return true;
}

bool WriteRgbaVtex(const fs::path& outputVtexC, const uint8_t* rgba, int dstW, int dstH, int rowStride) {
    // Source 2 v12 compiled .vtex_c layout:
    //   [0..15]  Resource header (metadataSize=68, headerVersion=12, resourceVersion=1, tableRel=8, blockCount=1)
    //   [16..27] DATA block directory entry ("DATA", dataRel=8 => pos=28, length=40)
    //   [28..67] VTex DATA header (version=1, flags=0, reflectivity=1.0, width, height, depth=1, format=4 RGBA8888, mips=1)
    //   [68..]   Streaming raw RGBA8888 pixel payload
    constexpr uint32_t kHeaderSize = 16;
    constexpr uint32_t kTableSize = 12;
    constexpr uint32_t kVtexHeaderSize = 40;
    constexpr uint32_t kMetadataSize = kHeaderSize + kTableSize + kVtexHeaderSize;

    std::vector<char> vtex;
    const size_t rowBytes = size_t(dstW) * 4;
    vtex.reserve(kMetadataSize + rowBytes * dstH);

    AppendPod<uint32_t>(vtex, kMetadataSize);
    AppendPod<uint16_t>(vtex, 12);
    AppendPod<uint16_t>(vtex, 1);
    AppendPod<uint32_t>(vtex, 8);
    AppendPod<uint32_t>(vtex, 1);

    vtex.insert(vtex.end(), {'D', 'A', 'T', 'A'});
    AppendPod<uint32_t>(vtex, 8);
    AppendPod<uint32_t>(vtex, kVtexHeaderSize);

    AppendPod<uint16_t>(vtex, 1);                          // version
    AppendPod<uint16_t>(vtex, 0);                          // flags
    const float reflectivity[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    vtex.insert(vtex.end(), reinterpret_cast<const char*>(reflectivity), reinterpret_cast<const char*>(reflectivity) + sizeof(reflectivity));
    AppendPod<uint16_t>(vtex, static_cast<uint16_t>(dstW));
    AppendPod<uint16_t>(vtex, static_cast<uint16_t>(dstH));
    AppendPod<uint16_t>(vtex, 1);                          // depth
    AppendPod<uint8_t>(vtex, kVtexFormatRgba8888);         // format = 4 (RGBA8888)
    AppendPod<uint8_t>(vtex, 1);                           // numMipLevels
    AppendPod<uint32_t>(vtex, 0);                          // picmip0Res
    AppendPod<uint32_t>(vtex, 0);                          // extraDataOffset
    AppendPod<uint32_t>(vtex, 0);                          // extraDataCount

    for (int y = 0; y < dstH; ++y) {
        const auto* row = reinterpret_cast<const char*>(rgba + y * rowStride);
        vtex.insert(vtex.end(), row, row + rowBytes);
    }

    // Keep an intact cache across launches, and repair individual stale or damaged tiles.
    std::error_code ec;
    if (fs::file_size(outputVtexC, ec) == vtex.size() && !ec) {
        std::ifstream existing(outputVtexC, std::ios::binary);
        std::vector<char> previous(vtex.size());
        if (existing.read(previous.data(), static_cast<std::streamsize>(previous.size())) && previous == vtex) {
            return true;
        }
    }

    if (!outputVtexC.parent_path().empty()) {
        fs::create_directories(outputVtexC.parent_path(), ec);
        if (ec) {
            Log::Warn("[images] Cannot create preview output dir: %s\n", PathUtf8(outputVtexC.parent_path()).c_str());
            return false;
        }
    }

    fs::path temporary = outputVtexC;
    temporary += L".tmp";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        out.write(vtex.data(), static_cast<std::streamsize>(vtex.size()));
        out.close();
        if (!out) {
            fs::remove(temporary, ec);
            Log::Warn("[images] Failed writing preview vtex: %s\n", PathUtf8(outputVtexC.filename()).c_str());
            return false;
        }
    }
    fs::rename(temporary, outputVtexC, ec);
    if (ec) {
        fs::remove(temporary, ec);
        Log::Warn("[images] Failed finalizing preview vtex: %s\n", PathUtf8(outputVtexC.filename()).c_str());
        return false;
    }
    return true;
}

} // namespace

bool WritePreviewVtex(const fs::path& imageFile, const fs::path& outputVtexC) {
    DecodedImage image;
    if (!DecodeImage(imageFile, image)) {
        return false;
    }
    const int srcW = image.width;
    const int srcH = image.height;
    const int longest = std::max(srcW, srcH);
    if (longest <= kMaxPreviewDim) {
        return WriteRgbaVtex(outputVtexC, image.pixels.get(), srcW, srcH, srcW * 4);
    }
    const int dstW = std::max(1, (srcW * kMaxPreviewDim + longest / 2) / longest);
    const int dstH = std::max(1, (srcH * kMaxPreviewDim + longest / 2) / longest);
    const auto rgba = DownscaleRgba(image.pixels.get(), srcW, srcH, dstW, dstH);
    return WriteRgbaVtex(outputVtexC, rgba.data(), dstW, dstH, dstW * 4);
}

bool PrepareMenuAtlas(const fs::path& atlasFile, const fs::path& outputDir) {
    // Match easychanger::Menu::Tile's UVs. Four pixels of padding surround each tile.
    constexpr int columns = 8;
    constexpr int rows = 7;
    constexpr int cell = 128;
    constexpr int padding = 4;
    constexpr int side = cell - 2 * padding;
    constexpr int tileCount = 42 + 12; // Portraits followed by monochrome icons.

    DecodedImage atlas;
    if (outputDir.empty() || !DecodeImage(atlasFile, atlas)) {
        return false;
    }
    if (atlas.width != columns * cell || atlas.height != rows * cell) {
        Log::Warn("[images] Unexpected easychanger atlas dimensions: %d x %d\n", atlas.width, atlas.height);
        return false;
    }
    for (int i = 0; i < tileCount; ++i) {
        const int x = (i % columns) * cell + padding;
        const int y = (i / columns) * cell + padding;
        const auto* pixels = atlas.pixels.get() + (y * atlas.width + x) * 4;
        const auto target = outputDir / ("tile_" + std::to_string(i) + ".vtex_c");
        if (!WriteRgbaVtex(target, pixels, side, side, atlas.width * 4)) {
            return false;
        }
    }
    return true;
}

} // namespace SkinImages
