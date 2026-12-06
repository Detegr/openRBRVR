#include "HandTexture.hpp"
#include "Util.hpp"
#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <fstream>

struct DdsHeader {
    char magic[4];
    uint32_t size;
    uint32_t flags;
    uint32_t height;
    uint32_t width;
    uint32_t pitch_or_linear_size;
    uint32_t depth;
    uint32_t mip_count;
    uint32_t reserved[11];
    uint32_t format_size;
    uint32_t format_flags;
    char fourcc[4];
    uint32_t format_rgb[5];
    uint32_t caps;
    uint32_t caps2;
    uint32_t reserved_caps[3];

    bool is_valid() const
    {
        constexpr uint32_t fourcc_flag = 0x4;
        return std::memcmp(magic, "DDS ", 4) == 0
            && size == 124
            && format_size == 32
            && (format_flags & fourcc_flag)
            && std::memcmp(fourcc, "DXT1", 4) == 0
            && width > 0 && height > 0 && depth <= 1
            && caps2 == 0;
    }
};
static_assert(sizeof(DdsHeader) == 128);
static_assert(std::endian::native == std::endian::little);

static uint32_t block_count(uint32_t pixels)
{
    return (pixels - 1) / 4 + 1;
}

static HRESULT upload_hand_texture(IDirect3DTexture9* texture, std::ifstream& file, uint32_t width, uint32_t height, uint32_t mip_count)
{
    for (uint32_t level = 0; level < mip_count; ++level) {
        const auto row_bytes = static_cast<uint64_t>(block_count(width)) * 8;
        const auto rows = block_count(height);

        D3DLOCKED_RECT lock { };
        if (const auto result = texture->LockRect(level, &lock, nullptr, 0); result != D3D_OK) {
            return result;
        }

        if (!lock.pBits || lock.Pitch <= 0 || static_cast<uint64_t>(lock.Pitch) < row_bytes) {
            texture->UnlockRect(level);
            return D3DERR_INVALIDCALL;
        }

        auto* dest = static_cast<char*>(lock.pBits);
        for (uint32_t row = 0; row < rows; ++row) {
            if (!file.read(dest + row * lock.Pitch, static_cast<std::streamsize>(row_bytes))) {
                texture->UnlockRect(level);
                return E_FAIL;
            }
        }

        if (const auto result = texture->UnlockRect(level); result != D3D_OK) {
            return result;
        }

        width = std::max(1u, width / 2);
        height = std::max(1u, height / 2);
    }

    return D3D_OK;
}

IDirect3DTexture9* load_hand_texture(IDirect3DDevice9* dev, const std::string& tex)
{
    const auto path = std::format("Plugins/openRBRVR/hand_textures/{}", tex);
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        dbg(std::format("Could not open hand texture {}", path));
        return nullptr;
    }

    DdsHeader header;
    if (!file.read(reinterpret_cast<char*>(&header), sizeof(header)) || !header.is_valid()) {
        dbg(std::format("Invalid hand texture {}. Expected a 2D DXT1 DDS file.", path));
        return nullptr;
    }

    const auto mip_count = std::max(1u, header.mip_count);
    if (mip_count > static_cast<uint32_t>(std::bit_width(std::max(header.width, header.height)))) {
        dbg(std::format("Invalid mip count in hand texture {}", path));
        return nullptr;
    }

    uint64_t expected_size = sizeof(header);
    for (uint32_t level = 0; level < mip_count; ++level) {
        const auto width = std::max(1u, header.width >> level);
        const auto height = std::max(1u, header.height >> level);
        expected_size += uint64_t { block_count(width) } * block_count(height) * 8;
    }

    file.seekg(0, std::ios::end);
    const std::streamoff file_size = file.tellg();
    if (file_size < 0 ||
        static_cast<uint64_t>(file_size) < expected_size ||
        !file.seekg(sizeof(header), std::ios::beg))
    {
        dbg(std::format("Could not read the full mip chain from hand texture {}", path));
        return nullptr;
    }

    IDirect3DTexture9* texture = nullptr;
    auto result = dev->CreateTexture(header.width, header.height, mip_count, 0, D3DFMT_DXT1, D3DPOOL_MANAGED, &texture, nullptr);

    if (result == D3D_OK) {
        result = upload_hand_texture(texture, file, header.width, header.height, mip_count);
    }

    if (result != D3D_OK) {
        if (texture) {
            texture->Release();
        }
        dbg(std::format("Could not create or upload hand texture {} (0x{:08x})", path, static_cast<uint32_t>(result)));
        return nullptr;
    }

    return texture;
}
