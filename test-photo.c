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
  /* A phone's photo of 200 megapixels, the same in rounds, and a damaged size. */
  unsigned char photo[32] = {255, 216, 255, 192, 0, 11,  8,   47, 208, 63,
                             192, 3,   1,   17,  0, 255, 218, 0,  3,   3};
  check(photo, sizeof photo, "image/jpeg", 16320, 12240);
  photo[19] = 1;
  check(photo, sizeof photo, "size", 0, 0);
  photo[3] = 194;
  check(photo, sizeof photo, "size", 0, 0);
  photo[7] = photo[9] = 28;
  check(photo, sizeof photo, "image/jpeg", 7360, 7376);
  photo[3] = 192;
  photo[19] = 3;
  photo[7] = photo[9] = 255;
  check(photo, sizeof photo, "size", 0, 0);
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
