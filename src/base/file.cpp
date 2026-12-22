#include "base/file.h"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>

namespace gt3r {

std::unique_ptr<File> File::open(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return nullptr;
    struct stat st;
    if (fstat(fileno(f), &st) != 0 || !S_ISREG(st.st_mode)) {
        std::fclose(f);
        return nullptr;
    }
    return std::unique_ptr<File>(new File(f, path, u64(st.st_size)));
}

File::File(std::FILE* f, std::string path, u64 size) : f_(f), path_(std::move(path)), size_(size) {}

File::~File() {
    if (f_) std::fclose(f_);
}

void File::read_at(u64 offset, void* out, size_t len) {
    if (offset > size_ || size_ - offset < len) throw FormatError("read past end of " + path_);
    std::lock_guard lock(mutex_);
    if (fseeko(f_, off_t(offset), SEEK_SET) != 0) throw FormatError("seek failed in " + path_);
    if (std::fread(out, 1, len, f_) != len) throw FormatError("short read in " + path_);
}

std::optional<Bytes> read_host_file(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return std::nullopt;
    // Straight into the vector, its size from fstat (and grown when the file is longer than that).
    struct stat st {};
    Bytes b(fstat(fileno(f), &st) == 0 && st.st_size > 0 ? size_t(st.st_size) : 0);
    size_t got = b.empty() ? 0 : std::fread(b.data(), 1, b.size(), f);
    // (more than fstat said only when a byte is left: the vector grown only then, its capacity doubling)
    for (int c; got == b.size() && (c = std::fgetc(f)) != EOF;) {
        b.push_back(u8(c)), ++got;
        b.resize(b.size() + 65536);
        const size_t n = std::fread(b.data() + got, 1, b.size() - got, f);
        got += n;
        if (n == 0) break;
    }
    b.resize(got);
    const bool ok = !std::ferror(f);
    std::fclose(f);
    if (!ok) return std::nullopt;
    return b;
}

bool write_host_file(const std::string& path, ByteSpan data) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    bool ok = data.empty() || std::fwrite(data.data(), 1, data.size(), f) == data.size();
    ok = std::fclose(f) == 0 && ok;
    return ok;
}

std::FILE* host_open_write(const std::string& path) { return std::fopen(path.c_str(), "wb"); }
std::FILE* host_open_read_write(const std::string& path) { return std::fopen(path.c_str(), "w+b"); }

bool host_path_exists(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}

bool host_is_directory(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

std::optional<s64> host_file_mtime(const std::string& path) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return std::nullopt;
    return s64(st.st_mtime);
}

std::vector<HostDirEntry> host_dir_entries(const std::string& dir) {
    std::vector<HostDirEntry> out;
    if (!host_is_directory(dir)) return out; // (asked to open one that is not there, dc-tool-ip crashes, and /pc with it)
    DIR* d = opendir(dir.c_str());
    if (!d) return out;
    std::string base = dir;
    if (!base.empty() && base.back() != '/') base += '/';
    while (const dirent* de = readdir(d)) {
        const std::string name = de->d_name;
        if (name == "." || name == "..") continue;
        struct stat st;
        if (stat((base + name).c_str(), &st) != 0) continue; // gone since, or a dangling link
        HostDirEntry e;
        e.name = name;
        e.dir = S_ISDIR(st.st_mode);
        e.mtime = s64(st.st_mtime);
        e.size = u64(st.st_size);
        out.push_back(std::move(e));
    }
    closedir(d);
    std::sort(out.begin(), out.end(), [](const HostDirEntry& a, const HostDirEntry& b) { return a.name < b.name; });
    return out;
}

bool host_make_dir(const std::string& dir) {
    if (dir.empty() || host_is_directory(dir)) return !dir.empty();
    const size_t slash = dir.find_last_of('/', dir.size() - 2);
    if (slash != std::string::npos && slash > 0 && !host_make_dir(dir.substr(0, slash))) return false;
    return mkdir(dir.c_str(), 0755) == 0 || (errno == EEXIST && host_is_directory(dir));
}

bool host_remove(const std::string& path) {
    return host_is_directory(path) ? rmdir(path.c_str()) == 0 : unlink(path.c_str()) == 0;
}

bool host_rename(const std::string& from, const std::string& to) { return std::rename(from.c_str(), to.c_str()) == 0; }

bool host_copy_file(const std::string& from, const std::string& to) {
    std::optional<Bytes> b = read_host_file(from);
    return b && write_host_file(to, *b);
}

} // namespace gt3r
