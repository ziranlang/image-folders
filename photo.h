#ifndef ZIRAN_IMAGE_FOLDERS_PHOTO_H
#define ZIRAN_IMAGE_FOLDERS_PHOTO_H

#include <stddef.h>

#define ZX_FOLDER_IMAGE_BYTES (64u * 1024u * 1024u)
#define ZX_FOLDER_IMAGE_PIXELS 32000000u

typedef struct {
  const char *mime;
  unsigned width;
  unsigned height;
} ZxFolderPhoto;

/* Returns NULL on success, or a stable error identifier. */
const char *zx_folder_photo(const unsigned char *bytes, size_t length,
                            ZxFolderPhoto *photo);

#endif
