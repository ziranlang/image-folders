# Image folders

`image-folders` is a host service for local albums. Linux uses a GTK folder
chooser and anchors enumeration and reads to a directory descriptor. Android
uses the Storage Access Framework and persists the selected tree's read grant.
The service skips hidden entries, sorts folders before files in UTF-8 name
order, and retains the first 512 entries in that order.

The application host saves the location string from `choice` in its private
storage, then passes it to `restore`. Keep the location in the trusted host.
A guest can browse a listing and request image handles through the host's
broker. It has no reason to receive a filesystem path or Android tree URI.

| Operation | Result |
| --- | --- |
| `choose`, `choice` | Open the system picker and poll for `pending`, `cancelled` or a `ready` location. |
| `restore` | Open a saved `location`. Poll `list` if the operation returns `pending`. |
| `list`, `refresh` | Read or rebuild a listing with `title`, `depth`, `limited` and indexed `entries`. |
| `enter`, `up` | Navigate by the current folder entry's `index` or step up within the grant. |
| `image` | Request a photo by `index`. `preview` produces a smaller PNG. A folder can instead supply a `cover` photo from slots 0–3. Returns an `image` ID to poll. |
| `poll` | Resolve the `image` ID to `pending`, an error, or `ready` with a `mime`. Use `{ __ziranImage: id, mime }` with Ziran's image view. |
| `release`, `close` | Release an `image` ID or close the session, including the picker, album listing and pending reads. |

The provider accepts JPEG, PNG, GIF, WebP and BMP and bounds encoded input at
64 MiB and decoded input at 32 megapixels. Album images are loaded on worker
threads. The web host reports the system album picker as unavailable.

C99 providers that already have encoded bytes can include
`ziran/image-folders/photo.h` and call `zx_photo_inspect(bytes, size, &info)`.
It returns `NULL` and fills `ZxFolderPhoto` for a recognized header, or returns
`format` or `size`. It does not decode pixels or access a device. The folder
picker uses the same implementation through `zx_folder_photo`.
