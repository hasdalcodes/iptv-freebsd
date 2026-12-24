// Text helpers: safe file names, sizes, UTF-8 case folding and search.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace iptv {

// Keeps letters and digits of any script (Arabic, Latin, ...) and " ._-[]";
// everything else becomes '_'. Never returns "", "." or "..", and limits the
// result to 180 bytes so "<name>.<ext>.part" fits in NAME_MAX.
std::string sanitize_filename(std::string_view name);

// "1.5 MB", "2.31 GB"; "?" for a negative (unknown) size.
std::string fmt_size(int64_t bytes);
std::string fmt_speed(double bytes_per_second);

std::string trim(std::string_view s);
// Unicode-aware lower case (C.UTF-8 rules).
std::string to_lower(std::string_view s);
// Case-insensitive substring test; an empty needle always matches.
bool contains_ci(std::string_view haystack, std::string_view needle);

// Display width in terminal columns of a UTF-8 string.
int display_width(std::string_view s);

} // namespace iptv
