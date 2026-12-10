#include "photo.h"

#include <stdint.h>
#include <string.h>

static uint32_t little(const unsigned char *bytes, size_t length) {
  uint32_t number = 0;
  while (length > 0) {
    number = (number << 8) | bytes[--length];
  }
  return number;
}

static uint32_t big(const unsigned char *bytes, size_t length) {
  uint32_t number = 0;
  for (size_t i = 0; i < length; i++) {
    number = (number << 8) | bytes[i];
  }
  return number;
}

static void jpeg(const unsigned char *bytes, size_t length, ZxFolderPhoto *photo) {
  size_t position = 2;
  while (position + 4 <= length && bytes[position] == 255) {
    unsigned marker = bytes[position + 1];
    if (marker == 255) {
      position++;
      continue;
    }
    if (marker == 217 || marker == 218 || marker == 0) {
      return;
    }
    position += 2;
    if (marker == 216 || marker == 1 || (marker >= 208 && marker <= 215)) {
      continue;
    }
    size_t segment = big(bytes + position, 2);
    if (segment < 2 || segment > length - position) {
      return;
    }
    if (marker >= 192 && marker <= 207 && marker != 196 && marker != 200 &&
        marker != 204 && segment >= 8) {
      *photo = (ZxFolderPhoto){"image/jpeg", big(bytes + position + 5, 2),
                               big(bytes + position + 3, 2)};
      return;
    }
    position += segment;
  }
}

static void webp(const unsigned char *bytes, ZxFolderPhoto *photo) {
  if (!memcmp(bytes + 12, "VP8X", 4)) {
    *photo = (ZxFolderPhoto){"image/webp", little(bytes + 24, 3) + 1,
                             little(bytes + 27, 3) + 1};
  } else if (!memcmp(bytes + 12, "VP8L", 4) && bytes[20] == 47) {
    uint32_t size = little(bytes + 21, 4);
    *photo =
        (ZxFolderPhoto){"image/webp", (size & 16383) + 1, ((size >> 14) & 16383) + 1};
  } else if (!memcmp(bytes + 12, "VP8 ", 4) && !memcmp(bytes + 23, "\x9d\x01\x2a", 3)) {
    *photo = (ZxFolderPhoto){"image/webp", little(bytes + 26, 2) & 16383,
                             little(bytes + 28, 2) & 16383};
  }
}

const char *zx_folder_photo(const unsigned char *bytes, size_t length,
                            ZxFolderPhoto *photo) {
  *photo = (ZxFolderPhoto){0};
  if (length > ZX_FOLDER_IMAGE_BYTES) {
    return "size";
  }
  if (length < 30) {
    return "format";
  }
  if (bytes[0] == 255 && bytes[1] == 216) {
    jpeg(bytes, length, photo);
  } else if (!memcmp(bytes, "\x89PNG\r\n\x1a\n", 8) && !memcmp(bytes + 12, "IHDR", 4)) {
    *photo = (ZxFolderPhoto){"image/png", big(bytes + 16, 4), big(bytes + 20, 4)};
  } else if (!memcmp(bytes, "GIF87a", 6) || !memcmp(bytes, "GIF89a", 6)) {
    *photo = (ZxFolderPhoto){"image/gif", little(bytes + 6, 2), little(bytes + 8, 2)};
  } else if (!memcmp(bytes, "RIFF", 4) && !memcmp(bytes + 8, "WEBP", 4)) {
    webp(bytes, photo);
  } else if (!memcmp(bytes, "BM", 2)) {
    uint32_t dib = little(bytes + 14, 4);
    if (dib == 12) {
      *photo =
          (ZxFolderPhoto){"image/bmp", little(bytes + 18, 2), little(bytes + 20, 2)};
    } else if (dib >= 40) {
      uint32_t height = little(bytes + 22, 4);
      *photo = (ZxFolderPhoto){"image/bmp", little(bytes + 18, 4),
                               height > INT32_MAX ? 0u - height : height};
    }
  }
  if (!photo->width || !photo->height) {
    return "format";
  }
  return photo->width > ZX_FOLDER_IMAGE_PIXELS / photo->height ? "size" : NULL;
}
