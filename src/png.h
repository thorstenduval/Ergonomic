#ifndef ERGO_PNG_H
#define ERGO_PNG_H
#include <stdint.h>
/* Write an RGB (3 bytes/pixel) image as PNG. Returns 0 on success. */
int png_write_rgb(const char *path, const uint8_t *rgb, int w, int h);
#endif
