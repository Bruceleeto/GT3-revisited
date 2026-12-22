#include "formats/dc/dc_images.h"

#include <cctype>
#include <cstdio>
#include <cstring>

namespace gt3r::dc_images {

std::vector<u16> to_argb4444(const std::vector<u32>& rgba) {
    std::vector<u16> out(rgba.size());
    for (size_t i = 0; i < rgba.size(); ++i) {
        const u32 p = rgba[i];
        auto q = [](u32 c) { return (c * 15 + 127) / 255; };
        out[i] = u16(q(p >> 24) << 12 | q(p & 0xff) << 8 | q((p >> 8) & 0xff) << 4 | q((p >> 16) & 0xff));
    }
    return out;
}

Bytes write(const std::vector<Image>& images) {
    Bytes out{'D', 'C', 'I', '2'};
    auto put32 = [&](u32 v) {
        for (int k = 0; k < 4; ++k) out.push_back(u8(v >> (8 * k)));
    };
    put32(u32(images.size()));
    for (size_t i = 0; i < images.size(); ++i) {
        const Image& im = images[i];
        const bool ok = im.data && !im.data->empty();
        put32(ok ? (im.width | im.height << 16) : 0);
        size_t same = i;
        for (size_t k = 0; ok && k < i && same == i; ++k)
            if (images[k].data == im.data && images[k].kind == im.kind) same = k;
        if (same != i) {
            put32(kSame), put32(4), put32(u32(same));
            continue;
        }
        put32(im.kind);
        put32(ok ? u32(im.data->size()) : 0);
        if (ok) out.insert(out.end(), im.data->begin(), im.data->end());
        while (out.size() % 4) out.push_back(0);
    }
    return out;
}

std::optional<std::vector<Image>> read_file(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return std::nullopt;
    auto u32_at = [&](u32& v) {
        u8 b[4];
        if (std::fread(b, 1, 4, f) != 4) return false;
        v = u32(b[0]) | u32(b[1]) << 8 | u32(b[2]) << 16 | u32(b[3]) << 24;
        return true;
    };
    u32 magic = 0, count = 0;
    std::optional<std::vector<Image>> out;
    if (u32_at(magic) && std::memcmp(&magic, "DCI2", 4) == 0 && u32_at(count) && count <= 0x10000) {
        out.emplace(count);
        for (Image& im : *out) {
            u32 wh, kind, bytes;
            if (!u32_at(wh) || !u32_at(kind) || !u32_at(bytes)) {
                out.reset();
                break;
            }
            im.width = wh & 0xffff, im.height = wh >> 16;
            if (kind == kSame) {
                u32 k;
                if (!u32_at(k) || k >= out->size() || &(*out)[k] >= &im) {
                    out.reset();
                    break;
                }
                im.kind = (*out)[k].kind, im.data = (*out)[k].data;
                continue;
            }
            im.kind = Kind(kind);
            auto data = std::make_shared<Bytes>(bytes);
            if (bytes && std::fread(data->data(), 1, bytes, f) != bytes) {
                out.reset();
                break;
            }
            if (bytes) im.data = std::move(data);
            if (const u32 pad = (4 - bytes % 4) % 4) std::fseek(f, long(pad), SEEK_CUR);
        }
    }
    std::fclose(f);
    return out;
}

std::string path_for(const std::string& root, const std::string& vfs_path) {
    std::string p = vfs_path;
    for (char& c : p) c = char(std::tolower(static_cast<unsigned char>(c)));
    return root + p + ".dci";
}

} // namespace gt3r::dc_images
