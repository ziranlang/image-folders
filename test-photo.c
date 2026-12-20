#include "photo.h"
#include <assert.h>
#include <string.h>

static void check(const unsigned char *bytes, size_t length, const char *expected,
                  unsigned width, unsigned height) {
  ZxFolderPhoto core, picker;
  const char *a = zx_photo_inspect(bytes, length, &core);
  const char *b = zx_folder_photo(bytes, length, &picker);
  if (width) {
    assert(!a && !b);
    assert(!strcmp(core.mime, expected) && !strcmp(picker.mime, expected));
  } else {
    assert(a && b && !strcmp(a, expected) && !strcmp(b, expected));
  }
  assert(core.width == picker.width && core.height == picker.height);
  if (width) {
    assert(core.width == width && core.height == height);
  }
}

int main(void) {
  unsigned char png[32] = "\x89PNG\r\n\x1a\n\0\0\0\rIHDR";
  png[19] = 13;
  png[23] = 17;
  check(png, sizeof png, "image/png", 13, 17);
  check(png, 12, "format", 0, 0);
  check(png, ZX_FOLDER_IMAGE_BYTES + 1, "size", 0, 0);
  png[16] = 1;
  check(png, sizeof png, "size", 0, 0);
  unsigned char jpeg[32] = {255, 216, 255, 192, 0, 8, 8, 0, 19, 0, 21};
  check(jpeg, sizeof jpeg, "image/jpeg", 21, 19);
  unsigned char gif[32] = "GIF89a\x05\0\x04";
  check(gif, sizeof gif, "image/gif", 5, 4);
  unsigned char webp[32] = "RIFF....WEBPVP8X";
  check(webp, sizeof webp, "image/webp", 1, 1);
  unsigned char bmp[32] = "BM";
  bmp[14] = 40;
  bmp[18] = 31;
  bmp[22] = 12;
  check(bmp, sizeof bmp, "image/bmp", 31, 12);
  return 0;
}
