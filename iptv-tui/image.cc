#include "image.h"

#include <csetjmp>
#include <cstdio>
#include <cstring>

#include <jpeglib.h>
#include <png.h>
#include <webp/decode.h>

namespace iptv {

namespace {

constexpr int kMaxSide = 8192; // refuse absurd dimensions before allocating

struct JpegError {
	struct jpeg_error_mgr mgr;
	jmp_buf jump;
	char message[JMSG_LENGTH_MAX];
};

void
jpeg_error_exit(j_common_ptr cinfo)
{
	JpegError *e = reinterpret_cast<JpegError *>(cinfo->err);
	(*cinfo->err->format_message)(cinfo, e->message);
	longjmp(e->jump, 1);
}

void
jpeg_quiet(j_common_ptr, int)
{
}

// No C++ objects with destructors live across setjmp/longjmp in here.
bool
decode_jpeg(const std::string &data, Image &out, std::string *err)
{
	struct jpeg_decompress_struct cinfo;
	JpegError jerr;
	cinfo.err = jpeg_std_error(&jerr.mgr);
	jerr.mgr.error_exit = jpeg_error_exit;
	jerr.mgr.emit_message = jpeg_quiet;
	jerr.message[0] = '\0';
	unsigned char *pixels = nullptr;
	if (setjmp(jerr.jump)) {
		jpeg_destroy_decompress(&cinfo);
		free(pixels);
		if (err)
			*err = std::string("JPEG: ") + jerr.message;
		return false;
	}
	jpeg_create_decompress(&cinfo);
	jpeg_mem_src(&cinfo, reinterpret_cast<const unsigned char *>(data.data()), static_cast<unsigned long>(data.size()));
	jpeg_read_header(&cinfo, TRUE);
	cinfo.out_color_space = JCS_EXT_RGBA;
	// Posters are shown in a few hundred pixels at most: let libjpeg scale
	// very large images down while decoding.
	unsigned int big = cinfo.image_width > cinfo.image_height ? cinfo.image_width : cinfo.image_height;
	cinfo.scale_num = 1;
	cinfo.scale_denom = big > 3200 ? 4 : big > 1600 ? 2 : 1;
	jpeg_start_decompress(&cinfo);
	int w = static_cast<int>(cinfo.output_width), h = static_cast<int>(cinfo.output_height);
	if (w <= 0 || h <= 0 || w > kMaxSide || h > kMaxSide || cinfo.output_components != 4) {
		jpeg_destroy_decompress(&cinfo);
		if (err)
			*err = "JPEG: unsupported size or format";
		return false;
	}
	size_t stride = static_cast<size_t>(w) * 4;
	pixels = static_cast<unsigned char *>(malloc(stride * static_cast<size_t>(h)));
	if (pixels == nullptr) {
		jpeg_destroy_decompress(&cinfo);
		if (err)
			*err = "out of memory";
		return false;
	}
	while (cinfo.output_scanline < cinfo.output_height) {
		JSAMPROW row = pixels + stride * cinfo.output_scanline;
		jpeg_read_scanlines(&cinfo, &row, 1);
	}
	jpeg_finish_decompress(&cinfo);
	jpeg_destroy_decompress(&cinfo);
	out.width = w;
	out.height = h;
	out.rgba.assign(pixels, pixels + stride * static_cast<size_t>(h));
	free(pixels);
	return true;
}

bool
decode_png(const std::string &data, Image &out, std::string *err)
{
	png_image img;
	memset(&img, 0, sizeof(img));
	img.version = PNG_IMAGE_VERSION;
	if (!png_image_begin_read_from_memory(&img, data.data(), data.size())) {
		if (err)
			*err = std::string("PNG: ") + img.message;
		return false;
	}
	if (img.width == 0 || img.height == 0 || img.width > kMaxSide || img.height > kMaxSide) {
		png_image_free(&img);
		if (err)
			*err = "PNG: unsupported size";
		return false;
	}
	img.format = PNG_FORMAT_RGBA;
	out.width = static_cast<int>(img.width);
	out.height = static_cast<int>(img.height);
	out.rgba.assign(PNG_IMAGE_SIZE(img), 0);
	if (!png_image_finish_read(&img, nullptr, out.rgba.data(), 0, nullptr)) {
		if (err)
			*err = std::string("PNG: ") + img.message;
		png_image_free(&img);
		out = Image();
		return false;
	}
	return true;
}

bool
decode_webp(const std::string &data, Image &out, std::string *err)
{
	int w = 0, h = 0;
	const uint8_t *in = reinterpret_cast<const uint8_t *>(data.data());
	if (!WebPGetInfo(in, data.size(), &w, &h) || w <= 0 || h <= 0 || w > kMaxSide || h > kMaxSide) {
		if (err)
			*err = "WebP: unsupported image";
		return false;
	}
	out.width = w;
	out.height = h;
	out.rgba.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 0);
	if (!WebPDecodeRGBAInto(in, data.size(), out.rgba.data(), out.rgba.size(), w * 4)) {
		out = Image();
		if (err)
			*err = "WebP: decode failed";
		return false;
	}
	return true;
}

} // namespace

bool
decode_image(const std::string &data, Image &out, std::string *err)
{
	out = Image();
	auto starts = [&](const char *m, size_t n, size_t at = 0) {
		return data.size() >= at + n && memcmp(data.data() + at, m, n) == 0;
	};
	if (starts("\xFF\xD8\xFF", 3))
		return decode_jpeg(data, out, err);
	if (starts("\x89PNG\r\n\x1A\n", 8))
		return decode_png(data, out, err);
	if (starts("RIFF", 4) && starts("WEBP", 4, 8))
		return decode_webp(data, out, err);
	if (err)
		*err = starts("GIF8", 4) ? "GIF posters are not supported" : "Unknown image format";
	return false;
}

} // namespace iptv
