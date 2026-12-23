#define _GNU_SOURCE
#include "photo.h"
#include "reply.h"
#include "services.h"
#include "zx/heap.h"
#include "../json/host.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <gtk/gtk.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <webp/decode.h>

#define ENTRIES 512
#define LEVELS 64
#define PATH_BYTES 1024
#define COVER 4
#define IMAGE_SLOTS 256
#define PREVIEW_EDGE 320

typedef struct {
  char name[256];
  gboolean folder;
} Entry;

typedef struct {
  Entry entries[ENTRIES];
  size_t count;
  gboolean limited;
} Listing;

typedef struct {
  int id, file, edge;
  gatomicrefcount ref;
  GMutex mutex;
  gboolean done;
  unsigned char *bytes;
  size_t length;
  ZxFolderPhoto info;
  const char *problem;
} Photo;

typedef struct {
  ZxRuntime *runtime;
  int root, base, next;
  GtkWidget *picker;
  const char *choice;
  char *selected, *title;
  char levels[LEVELS][256];
  size_t depth;
  Listing current;
  GThreadPool *workers;
  Photo *images[IMAGE_SLOTS];
} Folders;

static ZxValue field(ZxRuntime *runtime, ZxValue value, const char *name) {
  return value.type == ZX_OBJECT ? zx_get(runtime, value, zx_utf8(runtime, name))
                                 : zx_void();
}

static ZxValue state(ZxRuntime *runtime, const char *state, const char *name,
                     ZxValue value) {
  ZxValue keys[] = {zx_utf8(runtime, "state"), zx_utf8(runtime, name)};
  ZxValue values[] = {zx_utf8(runtime, state), value};
  return image_folders_wire(runtime, zx_object(runtime, keys, values, 2));
}

static ZxValue error(ZxRuntime *runtime, const char *name) {
  return state(runtime, "error", "reason", zx_utf8(runtime, name));
}

static int index_value(ZxValue value, int limit) {
  return value.type == ZX_NUMBER && value.number >= 0 && value.number < limit &&
                 value.number == floor(value.number)
             ? (int)value.number
             : -1;
}

static gboolean image_name(const char *name) {
  const char *ext = strrchr(name, '.');
  return ext &&
         (g_ascii_strcasecmp(ext, ".jpg") == 0 ||
          g_ascii_strcasecmp(ext, ".jpeg") == 0 ||
          g_ascii_strcasecmp(ext, ".png") == 0 ||
          g_ascii_strcasecmp(ext, ".webp") == 0 ||
          g_ascii_strcasecmp(ext, ".bmp") == 0 || g_ascii_strcasecmp(ext, ".gif") == 0);
}

static gboolean before(const Entry *left, const Entry *right) {
  return left->folder == right->folder ? strcmp(left->name, right->name) < 0
                                       : left->folder;
}

static void add(Listing *listing, const Entry *entry, size_t limit) {
  size_t at = listing->count;
  if (at == limit) {
    listing->limited = TRUE;
    if (!before(entry, &listing->entries[--at])) {
      return;
    }
  } else {
    listing->count++;
  }
  size_t low = 0, high = at;
  while (low < high) {
    size_t middle = (low + high) / 2;
    if (before(entry, &listing->entries[middle])) {
      high = middle;
    } else {
      low = middle + 1;
    }
  }
  memmove(&listing->entries[low + 1], &listing->entries[low],
          (at - low) * sizeof *entry);
  listing->entries[low] = *entry;
}

static int child_directory(int parent, const char *name) {
  return openat(parent, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY);
}

/* Only passes through the folders on the way: they may be closed to reading. */
static int absolute_directory(char *path) {
  int fd = open("/", O_PATH | O_CLOEXEC | O_DIRECTORY);
  char *next = path + 1;
  while (fd >= 0 && *next) {
    char *slash = strchr(next, '/');
    if (slash) {
      *slash = 0;
    }
    int child = openat(fd, next, O_PATH | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY);
    close(fd);
    fd = child;
    if (!slash) {
      break;
    }
    *slash = '/';
    next = slash + 1;
  }
  return fd;
}

// Reopen every descendant from the selected root. Replaced symlinks are never
// followed, even if the folder changed after it was listed.
static int directory(Folders *folders, size_t depth) {
  if (folders->root < 0) {
    return -1;
  }
  int fd = child_directory(folders->root, ".");
  for (size_t i = 0; fd >= 0 && i < depth; i++) {
    int child = child_directory(fd, folders->levels[i]);
    close(fd);
    fd = child;
  }
  return fd;
}

static gboolean scan(int fd, Listing *listing, gboolean images_only) {
  *listing = (Listing){0};
  if (fd < 0) {
    return FALSE;
  }
  DIR *stream = fdopendir(fd);
  if (!stream) {
    close(fd);
    return FALSE;
  }
  gboolean ok;
  for (;;) {
    errno = 0;
    const struct dirent *item = readdir(stream);
    if (!item) {
      ok = errno == 0;
      break;
    }
    const char *name = item->d_name;
    if (!*name || *name == '.' || strlen(name) >= sizeof listing->entries[0].name ||
        !g_utf8_validate(name, -1, NULL)) {
      continue;
    }
    struct stat info;
    if (fstatat(fd, name, &info, AT_SYMLINK_NOFOLLOW) != 0) {
      continue;
    }
    Entry entry = {.folder = S_ISDIR(info.st_mode)};
    if (entry.folder ? images_only : !S_ISREG(info.st_mode) || !image_name(name)) {
      continue;
    }
    g_strlcpy(entry.name, name, sizeof entry.name);
    add(listing, &entry, images_only ? COVER : ENTRIES);
  }
  closedir(stream);
  return ok;
}

static ZxValue listing_value(ZxRuntime *runtime, Folders *folders) {
  ZxValue value = zx_array(runtime, NULL, 0);
  for (size_t i = 0; i < folders->current.count; i++) {
    Entry *entry = &folders->current.entries[i];
    ZxValue keys[] = {zx_utf8(runtime, "name"), zx_utf8(runtime, "folder")};
    ZxValue values[] = {zx_utf8(runtime, entry->name), zx_boolean(entry->folder)};
    zx_set(runtime, value, zx_number((double)i), zx_object(runtime, keys, values, 2));
  }
  GString *label = g_string_new(folders->title);
  for (size_t i = 0; i < folders->depth; i++) {
    g_string_append(label, " / ");
    g_string_append(label, folders->levels[i]);
  }
  ZxValue keys[] = {zx_utf8(runtime, "state"), zx_utf8(runtime, "title"),
                    zx_utf8(runtime, "depth"), zx_utf8(runtime, "limited"),
                    zx_utf8(runtime, "entries")};
  ZxValue values[] = {zx_utf8(runtime, "ready"), zx_utf8(runtime, label->str),
                      zx_number((double)folders->depth),
                      zx_boolean(folders->current.limited), value};
  g_string_free(label, TRUE);
  return image_folders_wire(runtime, zx_object(runtime, keys, values, 5));
}

static gboolean restore(Folders *folders, const char *path) {
  if (path[0] != '/' || strlen(path) >= PATH_BYTES ||
      !g_utf8_validate(path, -1, NULL)) {
    return FALSE;
  }
  char *canonical = realpath(path, NULL);
  if (!canonical || strcmp(path, canonical) != 0) {
    free(canonical);
    return FALSE;
  }
  int fd = absolute_directory(canonical);
  free(canonical);
  Listing *updated = g_new(Listing, 1);
  if (fd < 0 || !scan(child_directory(fd, "."), updated, FALSE)) {
    if (fd >= 0) {
      close(fd);
    }
    g_free(updated);
    return FALSE;
  }
  if (folders->root >= 0) {
    close(folders->root);
  }
  folders->root = fd;
  g_free(folders->title);
  folders->title = g_path_get_basename(path);
  folders->depth = 0;
  folders->current = *updated;
  g_free(updated);
  return TRUE;
}

static void chosen(GtkDialog *dialog, int response, void *opaque) {
  Folders *folders = opaque;
  if (response == GTK_RESPONSE_ACCEPT) {
    char *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
    folders->selected = path ? realpath(path, NULL) : NULL;
    g_free(path);
    if (folders->selected && (strlen(folders->selected) >= PATH_BYTES ||
                              !g_utf8_validate(folders->selected, -1, NULL))) {
      free(folders->selected);
      folders->selected = NULL;
    }
    folders->choice = folders->selected ? "ready" : "error";
  } else {
    folders->choice = "cancelled";
  }
  folders->picker = NULL;
  gtk_widget_destroy(GTK_WIDGET(dialog));
}

static ZxValue pick(ZxRuntime *runtime, Folders *folders) {
  if (folders->picker || folders->choice) {
    return error(runtime, "busy");
  }
  if (!gtk_init_check(NULL, NULL)) {
    return error(runtime, "unavailable");
  }
  folders->picker = gtk_file_chooser_dialog_new(
      "Choose a local photo folder", NULL, GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,
      "Cancel", GTK_RESPONSE_CANCEL, "Open", GTK_RESPONSE_ACCEPT, NULL);
  gtk_file_chooser_set_local_only(GTK_FILE_CHOOSER(folders->picker), TRUE);
  g_signal_connect(folders->picker, "response", G_CALLBACK(chosen), folders);
  gtk_widget_show(folders->picker);
  return zx_utf8(runtime, "{\"state\":\"pending\"}");
}

static ZxValue choice(ZxRuntime *runtime, Folders *folders) {
  if (folders->picker) {
    for (unsigned i = 0; i < 32 && g_main_context_pending(NULL); i++) {
      g_main_context_iteration(NULL, FALSE);
    }
  }
  if (!folders->choice) {
    return zx_utf8(runtime, folders->picker ? "{\"state\":\"pending\"}"
                                            : "{\"state\":\"empty\"}");
  }
  ZxValue result;
  if (folders->selected) {
    result = state(runtime, folders->choice, "location",
                   zx_utf8(runtime, folders->selected));
  } else if (!strcmp(folders->choice, "cancelled")) {
    ZxValue key = zx_utf8(runtime, "state");
    ZxValue value = zx_utf8(runtime, folders->choice);
    result = image_folders_wire(runtime, zx_object(runtime, &key, &value, 1));
  } else {
    result = error(runtime, "location");
  }
  free(folders->selected);
  folders->selected = NULL;
  folders->choice = NULL;
  return result;
}

static void preview_size(int *width, int *height) {
  int longest = *width > *height ? *width : *height;
  if (longest <= PREVIEW_EDGE) {
    return;
  }
  *width = MAX(1, (*width * PREVIEW_EDGE + longest / 2) / longest);
  *height = MAX(1, (*height * PREVIEW_EDGE + longest / 2) / longest);
}

typedef struct {
  const ZxFolderPhoto *photo;
  gboolean known; /* the loader found the size that was checked */
} Preview;

static void size_prepared(GdkPixbufLoader *loader, int width, int height,
                          void *opaque) {
  Preview *preview = opaque;
  preview->known = width > 0 && height > 0 &&
                   (unsigned)width == preview->photo->width &&
                   (unsigned)height == preview->photo->height;
  if (preview->known) {
    preview_size(&width, &height);
  } else {
    width = height = 1;
  }
  gdk_pixbuf_loader_set_size(loader, width, height);
}

static GdkPixbuf *preview_webp(const unsigned char *bytes, size_t length) {
  WebPDecoderConfig decoder;
  if (!WebPInitDecoderConfig(&decoder) ||
      WebPGetFeatures(bytes, length, &decoder.input) != VP8_STATUS_OK ||
      decoder.input.width < 1 || decoder.input.height < 1 ||
      (unsigned)decoder.input.width >
          ZX_FOLDER_IMAGE_PIXELS / (unsigned)decoder.input.height) {
    return NULL;
  }
  int width = decoder.input.width, height = decoder.input.height;
  preview_size(&width, &height);
  GdkPixbuf *image = gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8, width, height);
  if (!image) {
    return NULL;
  }
  decoder.options.use_scaling = 1;
  decoder.options.scaled_width = width;
  decoder.options.scaled_height = height;
  decoder.output.colorspace = MODE_RGBA;
  decoder.output.is_external_memory = 1;
  decoder.output.u.RGBA.rgba = gdk_pixbuf_get_pixels(image);
  decoder.output.u.RGBA.stride = gdk_pixbuf_get_rowstride(image);
  decoder.output.u.RGBA.size = gdk_pixbuf_get_byte_length(image);
  VP8StatusCode result = WebPDecode(bytes, length, &decoder);
  WebPFreeDecBuffer(&decoder.output);
  if (result != VP8_STATUS_OK) {
    g_clear_object(&image);
  }
  return image;
}

static GdkPixbuf *preview_pixbuf(const ZxFolderPhoto *photo, const unsigned char *bytes,
                                 size_t length) {
  if (!strcmp(photo->mime, "image/webp")) {
    return preview_webp(bytes, length);
  }
  GdkPixbufLoader *loader = gdk_pixbuf_loader_new_with_mime_type(photo->mime, NULL);
  if (!loader) {
    return NULL;
  }
  Preview preview = {.photo = photo};
  g_signal_connect(loader, "size-prepared", G_CALLBACK(size_prepared), &preview);
  /* A JPEG in rounds takes hundreds of megabytes while it's read: one at a time. */
  static GMutex rounds;
  if (photo->rounds) {
    g_mutex_lock(&rounds);
  }
  gboolean written = gdk_pixbuf_loader_write(loader, bytes, length, NULL);
  gboolean closed = gdk_pixbuf_loader_close(loader, NULL);
  GdkPixbuf *image =
      written && closed && preview.known ? gdk_pixbuf_loader_get_pixbuf(loader) : NULL;
  if (image) {
    g_object_ref(image);
  }
  g_object_unref(loader);
  if (photo->rounds) {
    g_mutex_unlock(&rounds);
  }
  return image;
}

static const char *read_photo(int fd, int edge, unsigned char **output, size_t *size,
                              ZxFolderPhoto *decoded) {
  struct stat info;
  if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size < 0) {
    return "read";
  }
  if (info.st_size > ZX_FOLDER_IMAGE_BYTES) {
    return "size";
  }
  size_t length = (size_t)info.st_size;
  if (length < 30) {
    return "format";
  }
  unsigned char *bytes = g_try_malloc(length);
  if (!bytes) {
    return "read";
  }
  size_t used = 0;
  while (used < length) {
    ssize_t amount = read(fd, bytes + used, length - used);
    if (amount < 0 && errno == EINTR) {
      continue;
    }
    if (amount <= 0) {
      g_free(bytes);
      return "read";
    }
    used += (size_t)amount;
  }
  unsigned char extra;
  if (read(fd, &extra, 1) != 0) {
    g_free(bytes);
    return "read";
  }
  ZxFolderPhoto photo;
  const char *problem = zx_folder_photo(bytes, length, &photo);
  if (problem) {
    g_free(bytes);
    return problem;
  }
  if (!edge) {
    *output = bytes;
    *size = length;
    *decoded = photo;
    return NULL;
  }
  GdkPixbuf *image = preview_pixbuf(&photo, bytes, length);
  g_free(bytes);
  if (!image) {
    return "format";
  }
  gsize written = 0;
  gchar *png = NULL;
  *decoded = (ZxFolderPhoto){"image/png", (unsigned)gdk_pixbuf_get_width(image),
                             (unsigned)gdk_pixbuf_get_height(image), 0};
  gboolean saved = gdk_pixbuf_save_to_buffer(image, &png, &written, "png", NULL, NULL);
  g_object_unref(image);
  if (!saved) {
    g_free(png);
    return "format";
  }
  *output = (unsigned char *)png;
  *size = written;
  return NULL;
}

static void free_photo(Photo *image) {
  if (g_atomic_ref_count_dec(&image->ref)) {
    g_mutex_clear(&image->mutex);
    if (image->file >= 0) {
      close(image->file);
    }
    g_free(image->bytes);
    g_free(image);
  }
}

static void worker(void *opaque, void *unused) {
  (void)unused;
  Photo *image = opaque;
  if (g_atomic_ref_count_compare(&image->ref, 1)) {
    free_photo(image);
    return;
  }
  unsigned char *bytes = NULL;
  size_t length = 0;
  ZxFolderPhoto info = {0};
  const char *problem = read_photo(image->file, image->edge, &bytes, &length, &info);
  close(image->file);
  image->file = -1;
  g_mutex_lock(&image->mutex);
  image->bytes = bytes;
  image->length = length;
  image->info = info;
  image->problem = problem;
  image->done = TRUE;
  g_mutex_unlock(&image->mutex);
  free_photo(image);
}

static int slot(Folders *folders, int id) {
  for (int i = 0; i < IMAGE_SLOTS; i++) {
    if ((!id && !folders->images[i]) ||
        (folders->images[i] && folders->images[i]->id == id)) {
      return i;
    }
  }
  return -1;
}

static void release_images(Folders *folders) {
  for (int i = 0; i < IMAGE_SLOTS; i++) {
    if (folders->images[i]) {
      free_photo(folders->images[i]);
      folders->images[i] = NULL;
    }
  }
}

static int load(void *opaque, int id, const unsigned char **bytes, size_t *length,
                const char **mime, int *edge) {
  Folders *folders = opaque;
  int index = slot(folders, id);
  if (index < 0) {
    return 0;
  }
  Photo *image = folders->images[index];
  g_mutex_lock(&image->mutex);
  gboolean ready = image->done && !image->problem;
  if (ready) {
    *bytes = image->bytes;
    *length = image->length;
    *mime = image->info.mime;
    *edge = 0;
  }
  g_mutex_unlock(&image->mutex);
  return ready;
}

static void decoded(void *opaque, int id, int opened) {
  Folders *folders = opaque;
  int index = slot(folders, id);
  if (index >= 0 && !opened) {
    Photo *image = folders->images[index];
    g_mutex_lock(&image->mutex);
    image->problem = "format";
    g_mutex_unlock(&image->mutex);
  }
}

static ZxValue image_start(ZxRuntime *runtime, Folders *folders, int dir,
                           const char *filename, gboolean preview) {
  int index = slot(folders, 0);
  if (index < 0 || folders->next + 1 >= ZX_IMAGE_SPAN) {
    return error(runtime, "capacity");
  }
  if (dir < 0) {
    return error(runtime, "read");
  }
  int fd = openat(dir, filename, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) {
    return error(runtime, "read");
  }
  Photo *image = g_new0(Photo, 1);
  image->file = fd;
  image->edge = preview ? PREVIEW_EDGE : 0;
  image->id = folders->base + ++folders->next;
  g_mutex_init(&image->mutex);
  g_atomic_ref_count_init(&image->ref);
  g_atomic_ref_count_inc(&image->ref);
  if (!g_thread_pool_push(folders->workers, image, NULL)) {
    free_photo(image);
    free_photo(image);
    return error(runtime, "read");
  }
  folders->images[index] = image;
  return state(runtime, "pending", "image", zx_number(image->id));
}

static ZxValue image_status(ZxRuntime *runtime, Photo *image) {
  g_mutex_lock(&image->mutex);
  gboolean done = image->done;
  const char *problem = image->problem;
  ZxFolderPhoto info = image->info;
  g_mutex_unlock(&image->mutex);
  if (!done) {
    return zx_utf8(runtime, "{\"state\":\"pending\"}");
  }
  return problem ? error(runtime, problem) : zx_folder_image_ready(runtime, &info);
}

static ZxValue folder_image(ZxRuntime *runtime, Folders *folders, Entry *entry,
                            int cover, gboolean preview) {
  int parent = directory(folders, folders->depth);
  if (parent < 0) {
    return error(runtime, "read");
  }
  ZxValue result;
  if (!entry->folder && cover == -1) {
    result = image_start(runtime, folders, parent, entry->name, preview);
  } else if (entry->folder && cover >= 0) {
    Listing *items = g_new(Listing, 1);
    int album = child_directory(parent, entry->name);
    if (scan(album < 0 ? -1 : child_directory(album, "."), items, TRUE)) {
      result =
          items->count > (size_t)cover
              ? image_start(runtime, folders, album, items->entries[cover].name, TRUE)
              : zx_utf8(runtime, "{\"state\":\"empty\"}");
    } else {
      result = error(runtime, "read");
    }
    if (album >= 0) {
      close(album);
    }
    g_free(items);
  } else {
    result = error(runtime, "request");
  }
  close(parent);
  return result;
}

static ZxValue navigate(ZxRuntime *runtime, Folders *folders, size_t depth) {
  Listing *updated = g_new(Listing, 1);
  if (!scan(directory(folders, depth), updated, FALSE)) {
    g_free(updated);
    return error(runtime, "read");
  }
  release_images(folders);
  folders->depth = depth;
  folders->current = *updated;
  g_free(updated);
  return listing_value(runtime, folders);
}

static void reset(Folders *folders) {
  if (folders->picker) {
    GtkWidget *dialog = folders->picker;
    folders->picker = NULL;
    gtk_widget_destroy(dialog);
  }
  free(folders->selected);
  folders->selected = NULL;
  folders->choice = NULL;
  g_clear_pointer(&folders->title, g_free);
  if (folders->root >= 0) {
    close(folders->root);
    folders->root = -1;
  }
  folders->depth = 0;
  folders->current = (Listing){0};
  release_images(folders);
}

static ZxValue call(ZxRuntime *runtime, void *opaque, ZxValue input) {
  Folders *folders = opaque;
  if (input.type != ZX_STRING || input.heap->length > 4096) {
    return error(runtime, "request");
  }
  ZxValue request = ziran_json_host_read(runtime, input).value;
  ZxValue operation = field(runtime, request, "op");
  if (operation.type != ZX_STRING || operation.heap->length > 15) {
    return error(runtime, "request");
  }
  char *op = zx_to_utf8(runtime, operation);
  ZxValue result = error(runtime, "request");
  if (!strcmp(op, "choose")) {
    result = pick(runtime, folders);
  } else if (!strcmp(op, "choice")) {
    result = choice(runtime, folders);
  } else if (!strcmp(op, "close")) {
    reset(folders);
    result = zx_utf8(runtime, "{\"state\":\"empty\"}");
  } else if (!strcmp(op, "restore")) {
    ZxValue location = field(runtime, request, "location");
    if (location.type == ZX_STRING && location.heap->length < PATH_BYTES) {
      gboolean valid = TRUE;
      for (size_t i = 0; i < location.heap->length; i++) {
        valid = valid && location.heap->text[i] != 0;
      }
      char *path = zx_to_utf8(runtime, location);
      if (valid && restore(folders, path)) {
        release_images(folders);
        result = listing_value(runtime, folders);
      } else {
        result = error(runtime, "read");
      }
      free(path);
    }
  } else if (folders->root < 0) {
    result = zx_utf8(runtime, "{\"state\":\"empty\"}");
  } else if (!strcmp(op, "list")) {
    result = listing_value(runtime, folders);
  } else if (!strcmp(op, "refresh") || !strcmp(op, "up")) {
    size_t depth = folders->depth;
    if (!strcmp(op, "up") && depth > 0) {
      depth--;
    }
    result = navigate(runtime, folders, depth);
  } else if (!strcmp(op, "enter") || !strcmp(op, "image")) {
    ZxValue value = field(runtime, request, "index");
    int index = index_value(value, (int)folders->current.count);
    if (index >= 0) {
      Entry *entry = &folders->current.entries[index];
      if (!strcmp(op, "image")) {
        ZxValue cover = field(runtime, request, "cover");
        ZxValue preview = field(runtime, request, "preview");
        result = folder_image(runtime, folders, entry, index_value(cover, COVER),
                              zx_truth(preview));
      } else if (entry->folder && folders->depth < LEVELS) {
        strcpy(folders->levels[folders->depth], entry->name);
        result = navigate(runtime, folders, folders->depth + 1);
      }
    }
  } else if (!strcmp(op, "poll") || !strcmp(op, "release")) {
    int id = index_value(field(runtime, request, "image"),
                         ZX_IMAGE_SPAN * ZX_IMAGE_PROVIDERS);
    int index = id > 0 ? slot(folders, id) : -1;
    if (index >= 0) {
      if (!strcmp(op, "poll")) {
        result = image_status(runtime, folders->images[index]);
      } else {
        free_photo(folders->images[index]);
        folders->images[index] = NULL;
        result = zx_utf8(runtime, "{\"state\":\"empty\"}");
      }
    }
  }
  free(op);
  return result;
}

static void dispose(void *opaque) {
  Folders *folders = opaque;
  reset(folders);
  g_thread_pool_free(folders->workers, FALSE, TRUE);
  zx_image_provider_close(folders->runtime, folders);
  g_free(folders);
}

void zx_image_folders_prepare(ZxRuntime *runtime, void *platform) {
  (void)platform;
  Folders *folders = g_new0(Folders, 1);
  folders->workers = g_thread_pool_new(worker, NULL, 2, TRUE, NULL);
  if (!folders->workers) {
    g_free(folders);
    return;
  }
  folders->runtime = runtime;
  folders->root = -1;
  folders->base = zx_image_provider(runtime, load, decoded, folders);
  zx_register_service(runtime, "image-folders", call, folders, dispose);
}
