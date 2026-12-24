// IPC framing between iptv-tui and iptvd over a Unix stream socket.
//
// Each message is: uint32 header length (big endian), uint32 payload length
// (big endian), the header as compact JSON, then the raw payload bytes
// (used for poster images, empty otherwise).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "json.h"

namespace iptv::proto {

constexpr uint32_t kMaxHeader = 256u << 20;  // a full live catalog can be large
constexpr uint32_t kMaxPayload = 32u << 20;
constexpr const char *kDefaultSocket = "/var/run/iptvd/iptvd.sock";

bool send(int fd, const Json &header, std::string_view payload = {});
// Returns false on EOF or error; *err says which (empty on a clean EOF).
bool recv(int fd, Json &header, std::string &payload, std::string *err = nullptr);

bool write_all(int fd, const void *buf, size_t len);
// Returns false on error or EOF before `len` bytes; *eof is set on a clean EOF at offset 0.
bool read_all(int fd, void *buf, size_t len, bool *eof = nullptr);

// Connects to a Unix socket. Returns -1 and sets *err on failure.
int connect_unix(const std::string &path, std::string *err = nullptr);

} // namespace iptv::proto
