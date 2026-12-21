#ifndef ZIRAN_IMAGE_FOLDERS_REPLY_H
#define ZIRAN_IMAGE_FOLDERS_REPLY_H

#include "photo.h"
#include "../json/host.h"

/* Replies are raw JSON data. A value with no RFC 8259 form is a defect in
 * this provider: fail with its name instead of dropping it. */
static ZxValue image_folders_wire(ZxRuntime *r, ZxValue data) {
  ZiranJsonHostResult written = ziran_json_host_write(r, data);
  if (written.error) {
    zx_error("image-folders JSON data: %s", written.error);
  }
  return written.value;
}

static inline ZxValue zx_folder_image_ready(ZxRuntime *runtime,
                                            const ZxFolderPhoto *photo) {
  ZxValue keys[] = {zx_utf8(runtime, "state"), zx_utf8(runtime, "mime"),
                    zx_utf8(runtime, "width"), zx_utf8(runtime, "height")};
  ZxValue values[] = {zx_utf8(runtime, "ready"), zx_utf8(runtime, photo->mime),
                      zx_number(photo->width), zx_number(photo->height)};
  return image_folders_wire(runtime, zx_object(runtime, keys, values, 4));
}
#endif
