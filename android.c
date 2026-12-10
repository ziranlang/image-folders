#include "android.h"
#include "photo.h"
#include "reply.h"
#include "zx/heap.h"
#include "zx/json.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define IMAGE_SLOTS 256

typedef struct {
  int id;
  unsigned char *bytes;
  size_t length;
  ZxFolderPhoto info;
  int bad;
} Photo;

typedef struct {
  ZxRuntime *runtime;
  ZxJavaService *java;
  jmethodID take_image;
  int base;
  Photo images[IMAGE_SLOTS];
} Folders;

static ZxValue field(ZxRuntime *runtime, ZxValue object, const char *key) {
  return object.type == ZX_OBJECT ? zx_get(runtime, object, zx_utf8(runtime, key))
                                  : zx_void();
}

static int equals(ZxValue value, const char *expected) {
  if (value.type != ZX_STRING || value.heap->length != strlen(expected)) {
    return 0;
  }
  for (size_t i = 0; i < value.heap->length; i++) {
    if (value.heap->text[i] != (unsigned char)expected[i]) {
      return 0;
    }
  }
  return 1;
}

static ZxValue state(ZxRuntime *runtime, const char *state, const char *key,
                     const char *value) {
  ZxValue keys[] = {zx_utf8(runtime, "state"), zx_utf8(runtime, key)};
  ZxValue values[] = {zx_utf8(runtime, state), zx_utf8(runtime, value)};
  return zx_json_stringify(runtime, zx_object(runtime, keys, values, 2));
}

static int image_id(Folders *folders, ZxValue value) {
  return value.type == ZX_NUMBER && value.number > folders->base &&
                 value.number < folders->base + ZX_IMAGE_SPAN &&
                 value.number == floor(value.number)
             ? (int)value.number
             : 0;
}

static Photo *find(Folders *folders, int id) {
  for (size_t i = 0; i < IMAGE_SLOTS; i++) {
    if (folders->images[i].id == id) {
      return &folders->images[i];
    }
  }
  return NULL;
}

static void clear(Photo *photo) {
  if (photo) {
    free(photo->bytes);
    *photo = (Photo){0};
  }
}

static void clear_all(Folders *folders) {
  for (size_t i = 0; i < IMAGE_SLOTS; i++) {
    clear(&folders->images[i]);
  }
}

static int load(void *opaque, int id, const unsigned char **bytes, size_t *length,
                const char **mime, int *edge) {
  Photo *photo = find(opaque, id);
  if (!photo || photo->bad || !photo->bytes) {
    return 0;
  }
  *bytes = photo->bytes;
  *length = photo->length;
  *mime = photo->info.mime;
  *edge = 0;
  return 1;
}

static void opened(void *opaque, int id, int decoded) {
  Photo *photo = find(opaque, id);
  if (photo && !decoded) {
    photo->bad = 1;
  }
}

static const char *take_photo(Folders *folders, Photo *photo) {
  ZxJavaService *java = folders->java;
  JNIEnv *env = NULL;
  if ((*java->vm)->GetEnv(java->vm, (void **)&env, JNI_VERSION_1_6) != JNI_OK) {
    return "unavailable";
  }
  jbyteArray array =
      (*env)->CallObjectMethod(env, java->object, folders->take_image, (jint)photo->id);
  if ((*env)->ExceptionCheck(env)) {
    (*env)->ExceptionClear(env);
    return "read";
  }
  if (!array) {
    return "read";
  }
  jsize length = (*env)->GetArrayLength(env, array);
  unsigned char *bytes = length > 0 && (unsigned)length <= ZX_FOLDER_IMAGE_BYTES
                             ? malloc((size_t)length)
                             : NULL;
  if (bytes) {
    (*env)->GetByteArrayRegion(env, array, 0, length, (jbyte *)bytes);
  }
  (*env)->DeleteLocalRef(env, array);
  if ((*env)->ExceptionCheck(env)) {
    (*env)->ExceptionClear(env);
    free(bytes);
    return "read";
  }
  if (!bytes) {
    return (unsigned)length > ZX_FOLDER_IMAGE_BYTES ? "size" : "memory";
  }
  ZxFolderPhoto info;
  const char *problem = zx_folder_photo(bytes, (size_t)length, &info);
  if (problem) {
    free(bytes);
    return problem;
  }
  photo->bytes = bytes;
  photo->length = (size_t)length;
  photo->info = info;
  return NULL;
}

static ZxValue call(ZxRuntime *runtime, void *opaque, ZxValue input) {
  Folders *folders = opaque;
  if (input.type != ZX_STRING || input.heap->length > 4096) {
    return state(runtime, "error", "reason", "request");
  }
  ZxValue request = field(runtime, zx_json_parse(runtime, input, 1), "value");
  ZxValue operation = field(runtime, request, "op");
  if (equals(operation, "close")) {
    clear_all(folders);
  }
  int id = image_id(folders, field(runtime, request, "image"));
  if (id && equals(operation, "release")) {
    clear(find(folders, id));
  }
  ZxValue reply = zx_java_call(runtime, folders->java, input);
  if (reply.type != ZX_STRING) {
    return state(runtime, "error", "reason", "unavailable");
  }
  ZxValue result = field(runtime, zx_json_parse(runtime, reply, 1), "value");
  ZxValue current = field(runtime, result, "state");
  if (equals(operation, "image") && equals(current, "pending")) {
    int created = image_id(folders, field(runtime, result, "image"));
    Photo *photo = find(folders, 0);
    if (!created || !photo) {
      return state(runtime, "error", "reason", "capacity");
    }
    photo->id = created;
  } else if (id && equals(operation, "poll") && equals(current, "ready")) {
    Photo *photo = find(folders, id);
    const char *problem = "read";
    if (photo && !photo->bad) {
      problem = photo->bytes ? NULL : take_photo(folders, photo);
    } else if (photo && photo->bad) {
      problem = "format";
    }
    return problem ? state(runtime, "error", "reason", problem)
                   : zx_folder_image_ready(runtime, &photo->info);
  }
  return reply;
}

static void dispose(void *opaque) {
  Folders *folders = opaque;
  clear_all(folders);
  zx_image_provider_close(folders->runtime, folders);
  zx_java_dispose(folders->java);
  free(folders);
}

void zx_image_folders_prepare(ZxRuntime *runtime, void *platform) {
  Folders *folders = calloc(1, sizeof *folders);
  if (!folders) {
    zx_error("cannot allocate image folders service");
  }
  folders->runtime = runtime;
  folders->java = zx_java_window_service(platform, "com/ziran/modules/ImageFolders");
  JNIEnv *env = ((ZxAndroidContext *)platform)->env;
  jclass type = (*env)->GetObjectClass(env, folders->java->object);
  jmethodID range = (*env)->GetMethodID(env, type, "setImageRange", "(II)V");
  folders->take_image = (*env)->GetMethodID(env, type, "takeImage", "(I)[B");
  (*env)->DeleteLocalRef(env, type);
  if (!range || !folders->take_image) {
    zx_error("invalid Android image folders service");
  }
  folders->base = zx_image_provider(runtime, load, opened, folders);
  (*env)->CallVoidMethod(env, folders->java->object, range, folders->base,
                         ZX_IMAGE_SPAN);
  zx_register_service(runtime, "image-folders", call, folders, dispose);
}
