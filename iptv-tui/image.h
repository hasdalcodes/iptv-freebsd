// Poster decoding to RGBA8 (JPEG via libjpeg-turbo, PNG via libpng, WebP via libwebp).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace iptv {

struct Image {
	int width = 0;
	int height = 0;
	std::vector<uint8_t> rgba; // width * height * 4, unassociated alpha
	bool empty() const { return width <= 0 || height <= 0; }
};

// Returns false and sets *err for unsupported or broken images.
bool decode_image(const std::string &data, Image &out, std::string *err);

} // namespace iptv
