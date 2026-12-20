#ifndef ZIRAN_IMAGE_FOLDERS_PHOTO_H
#define ZIRAN_IMAGE_FOLDERS_PHOTO_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define ZX_FOLDER_IMAGE_BYTES (64u * 1024u * 1024u)
#define ZX_FOLDER_IMAGE_PIXELS 32000000u

typedef struct {
  const char *mime;
  unsigned width;
  unsigned height;
} ZxFolderPhoto;

static inline uint32_t zx_photo_little(const unsigned char *bytes, size_t length) {
  uint32_t number = 0;
  while (length > 0) {
    number = (number << 8) | bytes[--length];
  }
  return number;
}

static inline uint32_t zx_photo_big(const unsigned char *bytes, size_t length) {
  uint32_t number = 0;
  for (size_t i = 0; i < length; i++) {
    number = (number << 8) | bytes[i];
  }
  return number;
}

static inline void zx_photo_jpeg(const unsigned char *bytes, size_t length,
                                 ZxFolderPhoto *photo) {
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
    size_t segment = zx_photo_big(bytes + position, 2);
    if (segment < 2 || segment > length - position) {
      return;
    }
    if (marker >= 192 && marker <= 207 && marker != 196 && marker != 200 &&
        marker != 204 && segment >= 8) {
      *photo = (ZxFolderPhoto){"image/jpeg", zx_photo_big(bytes + position + 5, 2),
                               zx_photo_big(bytes + position + 3, 2)};
      return;
    }
    position += segment;
  }
}

static inline void zx_photo_webp(const unsigned char *bytes, ZxFolderPhoto *photo) {
  if (!memcmp(bytes + 12, "VP8X", 4)) {
    *photo = (ZxFolderPhoto){"image/webp", zx_photo_little(bytes + 24, 3) + 1,
                             zx_photo_little(bytes + 27, 3) + 1};
  } else if (!memcmp(bytes + 12, "VP8L", 4) && bytes[20] == 47) {
    uint32_t size = zx_photo_little(bytes + 21, 4);
    *photo =
        (ZxFolderPhoto){"image/webp", (size & 16383) + 1, ((size >> 14) & 16383) + 1};
  } else if (!memcmp(bytes + 12, "VP8 ", 4) && !memcmp(bytes + 23, "\x9d\x01\x2a", 3)) {
    *photo = (ZxFolderPhoto){"image/webp", zx_photo_little(bytes + 26, 2) & 16383,
                             zx_photo_little(bytes + 28, 2) & 16383};
  }
}

/* Inspect an encoded image without initializing a folder picker or host. */
static inline const char *zx_photo_inspect(const unsigned char *bytes, size_t length,
                                           ZxFolderPhoto *photo) {
  *photo = (ZxFolderPhoto){0};
  if (length > ZX_FOLDER_IMAGE_BYTES) {
    return "size";
  }
  if (length < 30) {
    return "format";
  }
  if (bytes[0] == 255 && bytes[1] == 216) {
    zx_photo_jpeg(bytes, length, photo);
  } else if (!memcmp(bytes, "\x89PNG\r\n\x1a\n", 8) && !memcmp(bytes + 12, "IHDR", 4)) {
    *photo = (ZxFolderPhoto){"image/png", zx_photo_big(bytes + 16, 4),
                             zx_photo_big(bytes + 20, 4)};
  } else if (!memcmp(bytes, "GIF87a", 6) || !memcmp(bytes, "GIF89a", 6)) {
    *photo = (ZxFolderPhoto){"image/gif", zx_photo_little(bytes + 6, 2),
                             zx_photo_little(bytes + 8, 2)};
  } else if (!memcmp(bytes, "RIFF", 4) && !memcmp(bytes + 8, "WEBP", 4)) {
    zx_photo_webp(bytes, photo);
  } else if (!memcmp(bytes, "BM", 2)) {
    uint32_t dib = zx_photo_little(bytes + 14, 4);
    if (dib == 12) {
      *photo = (ZxFolderPhoto){"image/bmp", zx_photo_little(bytes + 18, 2),
                               zx_photo_little(bytes + 20, 2)};
    } else if (dib >= 40) {
      uint32_t height = zx_photo_little(bytes + 22, 4);
      *photo = (ZxFolderPhoto){"image/bmp", zx_photo_little(bytes + 18, 4),
                               height > INT32_MAX ? 0u - height : height};
    }
  }
  if (!photo->width || !photo->height) {
    return "format";
  }
  return photo->width > ZX_FOLDER_IMAGE_PIXELS / photo->height ? "size" : NULL;
}

/* Returns NULL on success, or a stable error identifier. */
const char *zx_folder_photo(const unsigned char *bytes, size_t length,
                            ZxFolderPhoto *photo);

#endif
