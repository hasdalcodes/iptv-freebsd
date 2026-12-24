// Small C++ value wrapper over libucl objects, used for Xtream API responses,
// IPC messages, the queue file and the config file.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct ucl_object_s;
typedef struct ucl_object_s ucl_object_t;

namespace iptv {

class Json {
public:
	Json() = default;
	Json(const Json &other);
	Json(Json &&other) noexcept;
	Json &operator=(const Json &other);
	Json &operator=(Json &&other) noexcept;
	~Json();

	// Takes ownership of one reference.
	static Json adopt(ucl_object_t *obj);
	// Adds a reference; the caller keeps its own.
	static Json borrow(const ucl_object_t *obj);

	// Parses JSON (or UCL, a superset). Macros, includes and file variables
	// are disabled, so untrusted input can't read files. Returns an invalid
	// Json and sets *err on failure.
	static Json parse(std::string_view text, std::string *err = nullptr);
	static Json parse_file(const std::string &path, std::string *err = nullptr);

	static Json object();
	static Json array();
	static Json str(std::string_view s);
	static Json num(int64_t n);
	static Json real(double d);
	static Json boolean(bool b);
	static Json null();

	bool valid() const { return obj_ != nullptr; }
	explicit operator bool() const { return valid(); }
	bool is_object() const;
	bool is_array() const;
	bool is_string() const;
	bool is_int() const;
	bool is_float() const;
	bool is_number() const { return is_int() || is_float(); }
	bool is_bool() const;
	bool is_null() const;

	// Lookups never fail: a missing key or wrong type gives an invalid Json.
	Json operator[](std::string_view key) const;
	Json at(size_t index) const;
	bool has(std::string_view key) const { return (*this)[key].valid(); }
	size_t size() const;
	// Array elements, or object values in insertion order.
	std::vector<Json> items() const;
	// Object key/value pairs in insertion order.
	std::vector<std::pair<std::string, Json>> entries() const;

	// The string value; numbers and booleans are formatted. `def` otherwise.
	std::string as_string(std::string_view def = "") const;
	// Integers, floats (truncated) and numeric strings. `def` otherwise.
	int64_t as_int(int64_t def = 0) const;
	double as_double(double def = 0) const;
	// Booleans, numbers (non-zero) and "true"/"yes"/"on"/"1" strings.
	bool as_bool(bool def = false) const;

	// Mutators: only for objects/arrays this code created.
	Json &set(std::string_view key, Json value);
	Json &set(std::string_view key, std::string_view value) { return set(key, str(value)); }
	Json &set(std::string_view key, const char *value) { return set(key, str(value)); }
	Json &set(std::string_view key, const std::string &value) { return set(key, str(value)); }
	Json &set(std::string_view key, int64_t value) { return set(key, num(value)); }
	Json &set(std::string_view key, int value) { return set(key, num(value)); }
	Json &set(std::string_view key, bool value) { return set(key, boolean(value)); }
	Json &push(Json value);

	std::string dump(bool pretty = false) const;
	std::string dump_ucl() const;

	const ucl_object_t *raw() const { return obj_; }

private:
	ucl_object_t *obj_ = nullptr;
};

} // namespace iptv
