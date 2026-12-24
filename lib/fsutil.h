// File system helpers shared by the daemon, the TUI and the tests.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <sys/types.h>

namespace iptv {

bool read_file(const std::string &path, std::string &out, std::string *err = nullptr);

// Writes via a temp file in the same directory, fsync, chmod and rename, so a
// crash never leaves a half-written file. Creates the directory if needed.
bool write_file_atomic(const std::string &path, std::string_view data, mode_t mode,
    std::string *err = nullptr);

// Size in bytes, or -1 if the file does not exist or can't be read.
int64_t file_size(const std::string &path);
bool file_exists(const std::string &path);
bool is_dir(const std::string &path);

// Removes a file; a missing file counts as success.
bool remove_file(const std::string &path, std::string *err = nullptr);

// mkdir -p with `mode` for the directories it creates.
bool make_dirs(const std::string &path, mode_t mode, std::string *err = nullptr);

std::string dir_name(const std::string &path);
std::string base_name(const std::string &path);
std::string path_join(const std::string &a, const std::string &b);

} // namespace iptv
