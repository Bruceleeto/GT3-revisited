#include "disc/volume.h"

#include "base/gzip.h"
#include "disc/core_image.h"
#include "base/log.h"
#include "disc/iso9660.h"

#include <set>
#include <utility>

namespace gt3r {

Volume::Volume(Reader& file, u64 base_offset, u64 length, std::string name) : file_(&file), name_(std::move(name)) {
    parts_.push_back({base_offset, length});
    read_toc(0);
    LOG_INFO("%s: %zu files", name_.c_str(), entries_.size());
}

void Volume::add_part(u64 base_offset, u64 length) {
    if (parts_.size() >= 255) throw FormatError(name_ + ": too many volumes");
    parts_.push_back({base_offset, length});
    const size_t before = entries_.size();
    read_toc(u8(parts_.size() - 1));
    LOG_INFO("%s: %zu more files from volume %zu", name_.c_str(), entries_.size() - before, parts_.size() - 1);
}

Volume::Volume(std::string folder) : folder_(std::move(folder)), name_(folder_) {}

std::unique_ptr<Volume> Volume::open_folder(const std::string& dir) {
    std::unique_ptr<Volume> v(new Volume(dir + "/vol/"));
    const std::optional<Bytes> index = read_host_file(dir + "/vol/index.txt");
    if (!index) throw FormatError("cannot read " + dir + "/vol/index.txt (make assets)");
    const std::string text(index->begin(), index->end());
    std::string key, serial;
    size_t at = 0;
    for (size_t end; (end = text.find('\n', at)) != std::string::npos; at = end + 1) {
        const std::string line = text.substr(at, end - at);
        if (line.rfind("gt3r-pc ", 0) == 0) { // gt3r-pc <serial> <key>
            const size_t sp = line.find(' ', 8);
            serial = line.substr(8, sp - 8);
            key = sp == std::string::npos ? "" : line.substr(sp + 1);
            continue;
        }
        const size_t sp = line.find(' ');
        if (sp == std::string::npos) continue;
        Entry e;
        e.size = u32(std::strtoul(line.c_str(), nullptr, 10));
        e.stored_size = e.size;
        e.path = line.substr(sp + 1);
        v->index_[e.path] = v->entries_.size();
        v->entries_.push_back(std::move(e));
    }
    const std::string core = dir + "/root/CORE.GT3";
    v->set_program_reader([core] {
        std::optional<Bytes> b = read_host_file(core);
        if (!b) throw FormatError("cannot read " + core);
        return *b;
    });
    Region region = Region::America;
    ProgramFiles files;
    if (std::optional<Bytes> program = v->read_program()) {
        const CoreImage image = CoreImage::decode(*program);
        region = region_of_program(image.program).value_or(region_of_serial(serial).value_or(Region::America));
        files = files_of_program(image.program);
    }
    v->set_region_data(RegionData::of_program(region, files));
    v->set_identity(key, serial);
    LOG_INFO("%s: %zu files (%s, key %s)", v->name_.c_str(), v->entries_.size(), serial.c_str(), key.c_str());
    return v;
}

std::string Volume::folder_index(const std::vector<std::string>& prefixes) const {
    std::string out = "gt3r-pc " + serial_ + " " + disc_key() + "\n";
    for (const Entry& e : entries_)
        for (const std::string& p : prefixes)
            if (e.path.compare(0, p.size(), p) == 0) {
                out += std::to_string(e.size) + " " + e.path + "\n";
                break;
            }
    return out;
}

void Volume::read_toc(u8 part) {
    const Part& p = parts_[part];
    Bytes hdr = file_->read_at(p.base, 0x14);
    if (rd32(hdr, 0) != kMagic) throw FormatError(name_ + ": bad magic");
    u32 toc_size = rd32(hdr, 0x08);
    if (toc_size < 0x14 || toc_size > p.length) throw FormatError(name_ + ": bad toc size");
    Bytes toc = file_->read_at(p.base, toc_size);
    const size_t first = entries_.size();
    walk(toc, 0x14, "", 0, part);
    // A path the set already has stays the earlier volume's.
    std::vector<Entry> kept(entries_.begin(), entries_.begin() + ptrdiff_t(first));
    for (size_t i = first; i < entries_.size(); ++i)
        if (!index_.count(entries_[i].path)) index_[entries_[i].path] = kept.size(), kept.push_back(std::move(entries_[i]));
    entries_ = std::move(kept);
}

std::string Volume::node_name(ByteSpan toc, u32 offset) {
    std::string s;
    for (u32 i = offset; i < toc.size() && toc[i] != 0xFF; ++i) s.push_back(static_cast<char>(~toc[i]));
    return s;
}

void Volume::walk(ByteSpan toc, u32 node, const std::string& prefix, int depth, u8 part) {
    if (depth > 32) throw FormatError(name_ + ": directory tree too deep");
    u32 count = rd32(toc, node + 4);
    for (u32 i = 1; i < count; ++i) { // child 0 is the parent link
        u32 child = rd32(toc, node + 8 + i * 4);
        u32 word = rd32(toc, child);
        u32 flags = word >> 24;
        std::string name = prefix + node_name(toc, word & 0xFFFFFF);
        if (flags & 1) {
            walk(toc, child, name + "/", depth + 1, part);
            continue;
        }
        Entry e;
        e.path = std::move(name);
        e.sector = rd32(toc, child + 4);
        e.size = rd32(toc, child + 8);
        e.compressed = (flags & 2) != 0;
        e.stored_size = e.compressed ? rd32(toc, child + 12) : e.size;
        e.part = part;
        if (u64(e.sector) * kSectorSize + e.stored_size > parts_[part].length)
            throw FormatError(name_ + ": entry out of range: " + e.path);
        entries_.push_back(std::move(e));
    }
}

const Volume::Entry* Volume::find(const std::string& path) const {
    auto it = index_.find(path);
    return it == index_.end() ? nullptr : &entries_[it->second];
}

std::vector<std::string> Volume::list_dir(const std::string& dir) const {
    std::string prefix = dir.empty() || dir.back() == '/' ? dir : dir + "/";
    std::set<std::string> dirs;
    std::vector<std::string> files;
    for (auto it = index_.lower_bound(prefix); it != index_.end(); ++it) {
        const std::string& p = it->first;
        if (p.compare(0, prefix.size(), prefix) != 0) break;
        std::string rest = p.substr(prefix.size());
        if (auto slash = rest.find('/'); slash != std::string::npos)
            dirs.insert(rest.substr(0, slash + 1));
        else
            files.push_back(rest);
    }
    std::vector<std::string> out(dirs.begin(), dirs.end());
    out.insert(out.end(), files.begin(), files.end());
    return out;
}

Bytes Volume::read_raw(const Entry& e) const {
    if (!file_) {
        std::optional<Bytes> b = read_host_file(folder_ + e.path);
        if (!b) throw FormatError("cannot read " + folder_ + e.path);
        return std::move(*b);
    }
    return file_->read_at(parts_[e.part].base + u64(e.sector) * kSectorSize, e.stored_size);
}

Bytes Volume::read(const Entry& e) const {
    Bytes raw = read_raw(e);
    if (e.compressed) return inflate_gzip(raw, e.size);
    return raw; // (moved: a ?: with raw on one side copied every file)
}

void Volume::read_range(const Entry& e, u64 offset, void* out, size_t len) const {
    if (e.compressed) throw FormatError("range read of compressed entry: " + e.path);
    if (offset > e.size || e.size - offset < len) throw FormatError("range read out of bounds: " + e.path);
    if (!file_) {
        std::unique_ptr<File> f = File::open(folder_ + e.path);
        if (!f) throw FormatError("cannot read " + folder_ + e.path);
        f->read_at(offset, out, len);
        return;
    }
    file_->read_at(parts_[e.part].base + u64(e.sector) * kSectorSize + offset, out, len);
}

std::optional<Bytes> Volume::read_program() const {
    if (!program_reader_) return std::nullopt;
    try {
        return program_reader_();
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

} // namespace gt3r
