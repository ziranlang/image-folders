#include "photo.h"

const char *zx_folder_photo(const unsigned char *bytes, size_t length,
                            ZxFolderPhoto *photo) {
  return zx_photo_inspect(bytes, length, photo);
}
