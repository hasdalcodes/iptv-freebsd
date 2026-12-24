#include "text.h"

#include <cstdio>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <locale.h>
#include <wchar.h>
#include <wctype.h>
#include <xlocale.h>

namespace iptv {

namespace {

locale_t
utf8_locale()
{
	static locale_t loc = newlocale(LC_CTYPE_MASK, "C.UTF-8", nullptr);
	return loc;
}

// Decodes one UTF-8 sequence at s[i]. Returns its length (>= 1) and sets cp,
// or 0 for an invalid sequence.
size_t
decode_utf8(std::string_view s, size_t i, char32_t &cp)
{
	unsigned char c = static_cast<unsigned char>(s[i]);
	size_t len;
	char32_t v;
	if (c < 0x80) {
		cp = c;
		return 1;
	} else if ((c & 0xE0) == 0xC0) {
		len = 2;
		v = c & 0x1F;
	} else if ((c & 0xF0) == 0xE0) {
		len = 3;
		v = c & 0x0F;
	} else if ((c & 0xF8) == 0xF0) {
		len = 4;
		v = c & 0x07;
	} else {
		return 0;
	}
	if (i + len > s.size())
		return 0;
	for (size_t k = 1; k < len; k++) {
		unsigned char cc = static_cast<unsigned char>(s[i + k]);
		if ((cc & 0xC0) != 0x80)
			return 0;
		v = (v << 6) | (cc & 0x3F);
	}
	static const char32_t min_for_len[] = { 0, 0, 0x80, 0x800, 0x10000 };
	if (v < min_for_len[len] || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF))
		return 0;
	cp = v;
	return len;
}

void
append_utf8(std::string &out, char32_t cp)
{
	if (cp < 0x80) {
		out += static_cast<char>(cp);
	} else if (cp < 0x800) {
		out += static_cast<char>(0xC0 | (cp >> 6));
		out += static_cast<char>(0x80 | (cp & 0x3F));
	} else if (cp < 0x10000) {
		out += static_cast<char>(0xE0 | (cp >> 12));
		out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
		out += static_cast<char>(0x80 | (cp & 0x3F));
	} else {
		out += static_cast<char>(0xF0 | (cp >> 18));
		out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
		out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
		out += static_cast<char>(0x80 | (cp & 0x3F));
	}
}

bool
is_alnum(char32_t cp)
{
	if (cp < 0x80)
		return (cp >= '0' && cp <= '9') || (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z');
	locale_t loc = utf8_locale();
	if (loc == nullptr)
		return false;
	return iswalnum_l(static_cast<wint_t>(cp), loc) != 0;
}

} // namespace

std::string
sanitize_filename(std::string_view name)
{
	std::string out;
	out.reserve(name.size());
	for (size_t i = 0; i < name.size();) {
		char32_t cp = 0;
		size_t len = decode_utf8(name, i, cp);
		if (len == 0) {
			out += '_';
			i++;
			continue;
		}
		if (is_alnum(cp) || (cp < 0x80 && strchr(" ._-[]", static_cast<char>(cp)) && cp != 0))
			out.append(name.substr(i, len));
		else
			out += '_';
		i += len;
	}
	std::string t = trim(out);
	// Stay well below NAME_MAX (255 bytes) once ".ext.part" is appended,
	// cutting at a character boundary.
	const size_t max_bytes = 180;
	if (t.size() > max_bytes) {
		size_t cut = max_bytes;
		while (cut > 0 && (static_cast<unsigned char>(t[cut]) & 0xC0) == 0x80)
			cut--;
		t = trim(t.substr(0, cut));
	}
	if (t.empty() || t.find_first_not_of('.') == std::string::npos)
		return "Untitled";
	return t;
}

std::string
fmt_size(int64_t n)
{
	if (n < 0)
		return "?";
	const double mb = 1024.0 * 1024.0;
	char buf[32];
	if (static_cast<double>(n) >= 1024.0 * mb)
		snprintf(buf, sizeof(buf), "%.2f GB", static_cast<double>(n) / (1024.0 * mb));
	else
		snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(n) / mb);
	return buf;
}

std::string
fmt_speed(double bps)
{
	char buf[32];
	snprintf(buf, sizeof(buf), "%.2f MB/s", bps / (1024.0 * 1024.0));
	return buf;
}

std::string
trim(std::string_view s)
{
	size_t b = 0, e = s.size();
	while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\n' || s[b] == '\r'))
		b++;
	while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\n' || s[e - 1] == '\r'))
		e--;
	return std::string(s.substr(b, e - b));
}

std::string
to_lower(std::string_view s)
{
	std::string out;
	out.reserve(s.size());
	locale_t loc = utf8_locale();
	for (size_t i = 0; i < s.size();) {
		char32_t cp = 0;
		size_t len = decode_utf8(s, i, cp);
		if (len == 0) {
			out += s[i];
			i++;
			continue;
		}
		if (cp < 0x80)
			out += static_cast<char>(cp >= 'A' && cp <= 'Z' ? cp + 32 : cp);
		else if (loc)
			append_utf8(out, static_cast<char32_t>(towlower_l(static_cast<wint_t>(cp), loc)));
		else
			out.append(s.substr(i, len));
		i += len;
	}
	return out;
}

bool
contains_ci(std::string_view haystack, std::string_view needle)
{
	if (needle.empty())
		return true;
	return to_lower(haystack).find(to_lower(needle)) != std::string::npos;
}

int
display_width(std::string_view s)
{
	locale_t loc = utf8_locale();
	int w = 0;
	for (size_t i = 0; i < s.size();) {
		char32_t cp = 0;
		size_t len = decode_utf8(s, i, cp);
		if (len == 0) {
			w++;
			i++;
			continue;
		}
		int cw = loc ? wcwidth_l(static_cast<wchar_t>(cp), loc) : 1;
		w += cw < 0 ? 1 : cw;
		i += len;
	}
	return w;
}

} // namespace iptv
