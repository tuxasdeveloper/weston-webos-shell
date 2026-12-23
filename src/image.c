/* SPDX-License-Identifier: Apache-2.0 */
/* Image files. */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jpeglib.h>
#include <png.h>

#include "capture.h"

#define JPEG_QUALITY 75

static void
put(uint8_t *to, uint32_t value, int bytes)
{
	while (bytes--) {
		*to++ = value;
		value >>= 8;
	}
}

/* 24 bits per pixel, from the bottom up. */
static bool
write_bmp(FILE *file, struct webos_image *image)
{
	size_t stride = ((size_t)image->width * 3 + 3) & ~(size_t)3;
	uint8_t header[54] = { 'B', 'M' };
	uint8_t *row = calloc(1, stride);
	int x, y;

	if (!row)
		return false;
	put(header + 2, sizeof header + stride * image->height, 4);
	put(header + 10, sizeof header, 4);
	put(header + 14, 40, 4);
	put(header + 18, image->width, 4);
	put(header + 22, image->height, 4);
	put(header + 26, 1, 2);
	put(header + 28, 24, 2);
	put(header + 34, stride * image->height, 4);
	put(header + 38, 2835, 4); /* 72 dpi */
	put(header + 42, 2835, 4);
	fwrite(header, sizeof header, 1, file);
	for (y = image->height - 1; y >= 0; y--) {
		const uint8_t *from =
			image->pixels + (size_t)y * image->width * 4;

		for (x = 0; x < image->width; x++) {
			row[x * 3] = from[x * 4 + 2];
			row[x * 3 + 1] = from[x * 4 + 1];
			row[x * 3 + 2] = from[x * 4];
		}
		fwrite(row, stride, 1, file);
	}
	free(row);
	return true;
}

static bool
write_png(FILE *file, struct webos_image *image)
{
	png_image png = {
		.version = PNG_IMAGE_VERSION,
		.width = image->width,
		.height = image->height,
		.format = PNG_FORMAT_RGBA,
		.flags = PNG_IMAGE_FLAG_FAST,
	};
	size_t size = (size_t)image->width * image->height * 4, i;

	/* PNG is not premultiplied. */
	for (i = 0; i < size; i += 4) {
		uint8_t *pixel = image->pixels + i;
		int alpha = pixel[3], c;

		for (c = 0; alpha && alpha < 255 && c < 3; c++) {
			int value = (pixel[c] * 255 + alpha / 2) / alpha;

			pixel[c] = value > 255 ? 255 : value;
		}
	}
	return png_image_write_to_stdio(&png, file, 0, image->pixels, 0, NULL);
}

struct jpeg_error {
	struct jpeg_error_mgr base;
	jmp_buf jump;
};

static void
handle_jpeg_error(j_common_ptr info)
{
	struct jpeg_error *error = (struct jpeg_error *)info->err;

	longjmp(error->jump, 1);
}

static bool
write_jpeg(FILE *file, struct webos_image *image)
{
	struct jpeg_compress_struct jpeg;
	struct jpeg_error error;

	jpeg.err = jpeg_std_error(&error.base);
	error.base.error_exit = handle_jpeg_error;
	if (setjmp(error.jump)) {
		jpeg_destroy_compress(&jpeg);
		return false;
	}
	jpeg_create_compress(&jpeg);
	jpeg_stdio_dest(&jpeg, file);
	jpeg.image_width = image->width;
	jpeg.image_height = image->height;
	jpeg.input_components = 4;
	jpeg.in_color_space = JCS_EXT_RGBX;
	jpeg_set_defaults(&jpeg);
	jpeg_set_quality(&jpeg, JPEG_QUALITY, TRUE);
	jpeg_start_compress(&jpeg, TRUE);
	while (jpeg.next_scanline < jpeg.image_height) {
		JSAMPROW row = image->pixels +
			       (size_t)jpeg.next_scanline * image->width * 4;

		jpeg_write_scanlines(&jpeg, &row, 1);
	}
	jpeg_finish_compress(&jpeg);
	jpeg_destroy_compress(&jpeg);
	return true;
}

/* The format is BMP, JPG or PNG. Changes the pixels. */
int
webos_image_save(struct webos_image *image, const char *path,
		 const char *format)
{
	FILE *file = fopen(path, "we");
	bool ok;

	if (!file)
		return -1;
	if (!strcmp(format, "PNG"))
		ok = write_png(file, image);
	else if (!strcmp(format, "JPG"))
		ok = write_jpeg(file, image);
	else
		ok = write_bmp(file, image);
	ok = !ferror(file) && ok;
	ok = fclose(file) == 0 && ok;
	return ok ? 0 : -1;
}
