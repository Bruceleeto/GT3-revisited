#pragma once

#include "base/reader.h"

#include <cstdio>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace gt3r {

// Random-access read-only file (stdio). Reads are serialized so one handle can be shared
// between the main thread and the audio streaming thread.
class File : public Reader {
public:
    static std::unique_ptr<File> open(const std::string& path);
    ~File() override;

    u64 size() const override { return size_; }
    const std::string& path() const override { return path_; }

    // Reads exactly `len` bytes at `offset` into `out`; throws on short read.
    void read_at(u64 offset, void* out, size_t len) override;
    using Reader::read_at;

private:
    File(std::FILE* f, std::string path, u64 size);
    std::FILE* f_;
    std::string path_;
    u64 size_;
    std::mutex mutex_;
};

// Whole-file helpers for small host files (configs, mod files).
std::optional<Bytes> read_host_file(const std::string& path);
bool write_host_file(const std::string& path, ByteSpan data);
// A host file opened for writing from its start (created, or emptied), for one written in parts
// (the video export's frames). Null when it cannot be; the caller closes it (std::fclose).
std::FILE* host_open_write(const std::string& path);
// Opened to read and write, emptied ("w+b"), for writers that seek and read back.
std::FILE* host_open_read_write(const std::string& path);

// Last modification time of a host file (seconds since 1970), nullopt if missing.
std::optional<s64> host_file_mtime(const std::string& path);
bool host_path_exists(const std::string& path);
bool host_is_directory(const std::string& path);

// Folders and files of the save folder (game/save_folder.h). Failures set errno.
struct HostDirEntry {
    std::string name;
    bool dir = false;
    s64 mtime = 0; // seconds since 1970
    u64 size = 0;
};
// A folder's files and folders (not what is inside those), sorted by name; empty when it
// cannot be read.
std::vector<HostDirEntry> host_dir_entries(const std::string& dir);
// Creates a folder and the missing ones above it; true when it is there.
bool host_make_dir(const std::string& dir);
// Removes a file or an empty folder.
bool host_remove(const std::string& path);
// Renames a file, replacing `to` (in the same folder).
bool host_rename(const std::string& from, const std::string& to);
bool host_copy_file(const std::string& from, const std::string& to);

} // namespace gt3r
