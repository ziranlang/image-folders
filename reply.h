#ifndef ZIRAN_IMAGE_FOLDERS_REPLY_H
#define ZIRAN_IMAGE_FOLDERS_REPLY_H

#include "photo.h"
#include "zx/json.h"

static inline ZxValue zx_folder_image_ready(ZxRuntime *runtime,
                                            const ZxFolderPhoto *photo) {
  ZxValue keys[] = {zx_utf8(runtime, "state"), zx_utf8(runtime, "mime"),
                    zx_utf8(runtime, "width"), zx_utf8(runtime, "height")};
  ZxValue values[] = {zx_utf8(runtime, "ready"), zx_utf8(runtime, photo->mime),
                      zx_number(photo->width), zx_number(photo->height)};
  return zx_json_stringify(runtime, zx_object(runtime, keys, values, 4));
}
#endif
