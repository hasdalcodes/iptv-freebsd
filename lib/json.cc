#include "json.h"

#include <ucl.h>

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "fsutil.h"

namespace iptv {

Json::Json(const Json &other) : obj_(other.obj_ ? ucl_object_ref(other.obj_) : nullptr) {}

Json::Json(Json &&other) noexcept : obj_(other.obj_) { other.obj_ = nullptr; }

Json &
Json::operator=(const Json &other)
{
	if (this != &other) {
		ucl_object_t *n = other.obj_ ? ucl_object_ref(other.obj_) : nullptr;
		if (obj_)
			ucl_object_unref(obj_);
		obj_ = n;
	}
	return *this;
}

Json &
Json::operator=(Json &&other) noexcept
{
	if (this != &other) {
		if (obj_)
			ucl_object_unref(obj_);
		obj_ = other.obj_;
		other.obj_ = nullptr;
	}
	return *this;
}

Json::~Json()
{
	if (obj_)
		ucl_object_unref(obj_);
}

Json
Json::adopt(ucl_object_t *obj)
{
	Json j;
	j.obj_ = obj;
	return j;
}

Json
Json::borrow(const ucl_object_t *obj)
{
	Json j;
	if (obj)
		j.obj_ = ucl_object_ref(obj);
	return j;
}

Json
Json::parse(std::string_view text, std::string *err)
{
	struct ucl_parser *p = ucl_parser_new(UCL_PARSER_SAFE_FLAGS);
	if (p == nullptr) {
		if (err)
			*err = "out of memory";
		return Json();
	}
	Json out;
	// An empty chunk is rejected by some libucl versions; treat it as an error too.
	if (text.empty()) {
		if (err)
			*err = "empty document";
	} else if (!ucl_parser_add_chunk(p, reinterpret_cast<const unsigned char *>(text.data()), text.size())) {
		if (err) {
			const char *e = ucl_parser_get_error(p);
			*err = e ? e : "parse error";
		}
	} else {
		out = adopt(ucl_parser_get_object(p));
		if (!out.valid() && err)
			*err = "empty document";
	}
	ucl_parser_free(p);
	return out;
}

Json
Json::parse_file(const std::string &path, std::string *err)
{
	std::string data;
	if (!read_file(path, data, err))
		return Json();
	return parse(data, err);
}

Json Json::object() { return adopt(ucl_object_typed_new(UCL_OBJECT)); }
Json Json::array() { return adopt(ucl_object_typed_new(UCL_ARRAY)); }
Json Json::str(std::string_view s) { return adopt(ucl_object_fromstring_common(s.data(), s.size(), UCL_STRING_RAW)); }
Json Json::num(int64_t n) { return adopt(ucl_object_fromint(n)); }
Json Json::real(double d) { return adopt(ucl_object_fromdouble(d)); }
Json Json::boolean(bool b) { return adopt(ucl_object_frombool(b)); }
Json Json::null() { return adopt(ucl_object_typed_new(UCL_NULL)); }

bool Json::is_object() const { return obj_ && ucl_object_type(obj_) == UCL_OBJECT; }
bool Json::is_array() const { return obj_ && ucl_object_type(obj_) == UCL_ARRAY; }
bool Json::is_string() const { return obj_ && ucl_object_type(obj_) == UCL_STRING; }
bool Json::is_int() const { return obj_ && ucl_object_type(obj_) == UCL_INT; }
bool Json::is_float() const { return obj_ && ucl_object_type(obj_) == UCL_FLOAT; }
bool Json::is_bool() const { return obj_ && ucl_object_type(obj_) == UCL_BOOLEAN; }
bool Json::is_null() const { return obj_ && ucl_object_type(obj_) == UCL_NULL; }

Json
Json::operator[](std::string_view key) const
{
	if (!is_object())
		return Json();
	return borrow(ucl_object_lookup_len(obj_, key.data(), key.size()));
}

Json
Json::at(size_t index) const
{
	if (!is_array() || index > UINT32_MAX)
		return Json();
	return borrow(ucl_array_find_index(obj_, static_cast<unsigned int>(index)));
}

size_t
Json::size() const
{
	if (!is_array() && !is_object())
		return 0;
	return obj_->len;
}

std::vector<Json>
Json::items() const
{
	std::vector<Json> out;
	if (!is_array() && !is_object())
		return out;
	out.reserve(obj_->len);
	ucl_object_iter_t it = nullptr;
	const ucl_object_t *cur;
	while ((cur = ucl_object_iterate(obj_, &it, true)) != nullptr)
		out.push_back(borrow(cur));
	return out;
}

std::vector<std::pair<std::string, Json>>
Json::entries() const
{
	std::vector<std::pair<std::string, Json>> out;
	if (!is_object())
		return out;
	out.reserve(obj_->len);
	ucl_object_iter_t it = nullptr;
	const ucl_object_t *cur;
	while ((cur = ucl_object_iterate(obj_, &it, true)) != nullptr) {
		size_t klen = 0;
		const char *k = ucl_object_keyl(cur, &klen);
		out.emplace_back(std::string(k ? k : "", k ? klen : 0), borrow(cur));
	}
	return out;
}

static std::string
format_double(double d)
{
	char buf[64];
	snprintf(buf, sizeof(buf), "%g", d);
	return buf;
}

std::string
Json::as_string(std::string_view def) const
{
	if (!obj_)
		return std::string(def);
	switch (ucl_object_type(obj_)) {
	case UCL_STRING: {
		size_t len = 0;
		const char *s = ucl_object_tolstring(obj_, &len);
		return std::string(s ? s : "", s ? len : 0);
	}
	case UCL_INT:
		return std::to_string(ucl_object_toint(obj_));
	case UCL_FLOAT:
		return format_double(ucl_object_todouble(obj_));
	case UCL_BOOLEAN:
		return ucl_object_toboolean(obj_) ? "true" : "false";
	default:
		return std::string(def);
	}
}

int64_t
Json::as_int(int64_t def) const
{
	if (!obj_)
		return def;
	switch (ucl_object_type(obj_)) {
	case UCL_INT:
		return ucl_object_toint(obj_);
	case UCL_FLOAT: {
		double d = ucl_object_todouble(obj_);
		if (std::isfinite(d) && d > -9.2e18 && d < 9.2e18)
			return static_cast<int64_t>(d);
		return def;
	}
	case UCL_BOOLEAN:
		return ucl_object_toboolean(obj_) ? 1 : 0;
	case UCL_STRING: {
		std::string s = as_string();
		const char *p = s.c_str();
		while (*p == ' ' || *p == '\t')
			p++;
		if (*p == '\0')
			return def;
		char *end = nullptr;
		errno = 0;
		long long v = strtoll(p, &end, 10);
		if (errno != 0 || end == p)
			return def;
		while (*end == ' ' || *end == '\t')
			end++;
		return *end == '\0' ? v : def;
	}
	default:
		return def;
	}
}

double
Json::as_double(double def) const
{
	if (!obj_)
		return def;
	switch (ucl_object_type(obj_)) {
	case UCL_INT:
	case UCL_FLOAT:
		return ucl_object_todouble(obj_);
	case UCL_STRING: {
		std::string s = as_string();
		char *end = nullptr;
		double d = strtod(s.c_str(), &end);
		return (end != s.c_str() && *end == '\0') ? d : def;
	}
	default:
		return def;
	}
}

bool
Json::as_bool(bool def) const
{
	if (!obj_)
		return def;
	switch (ucl_object_type(obj_)) {
	case UCL_BOOLEAN:
		return ucl_object_toboolean(obj_);
	case UCL_INT:
		return ucl_object_toint(obj_) != 0;
	case UCL_FLOAT:
		return ucl_object_todouble(obj_) != 0;
	case UCL_STRING: {
		std::string s = as_string();
		for (auto &c : s)
			c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
		if (s == "true" || s == "yes" || s == "on" || s == "1")
			return true;
		if (s == "false" || s == "no" || s == "off" || s == "0")
			return false;
		return def;
	}
	default:
		return def;
	}
}

Json &
Json::set(std::string_view key, Json value)
{
	if (!is_object())
		return *this;
	ucl_object_t *v = value.obj_ ? ucl_object_ref(value.obj_) : ucl_object_typed_new(UCL_NULL);
	ucl_object_replace_key(obj_, v, key.data(), key.size(), true);
	return *this;
}

Json &
Json::push(Json value)
{
	if (!is_array())
		return *this;
	ucl_object_t *v = value.obj_ ? ucl_object_ref(value.obj_) : ucl_object_typed_new(UCL_NULL);
	ucl_array_append(obj_, v);
	return *this;
}

static std::string
emit(const ucl_object_t *obj, enum ucl_emitter type)
{
	if (obj == nullptr)
		return "null";
	size_t len = 0;
	unsigned char *buf = ucl_object_emit_len(obj, type, &len);
	if (buf == nullptr)
		return "null";
	std::string s(reinterpret_cast<char *>(buf), len);
	free(buf);
	return s;
}

std::string Json::dump(bool pretty) const { return emit(obj_, pretty ? UCL_EMIT_JSON : UCL_EMIT_JSON_COMPACT); }
std::string Json::dump_ucl() const { return emit(obj_, UCL_EMIT_CONFIG); }

} // namespace iptv
