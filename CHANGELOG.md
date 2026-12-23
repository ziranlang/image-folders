# Changelog

## Unreleased

- Open JPEG photos of up to 256 megapixels, and progressive ones of up to 64.

- Open a remembered folder on Linux also when a folder above it can't be listed.

- Report a cancelled Linux folder picker as `cancelled` again, and a folder whose
  path cannot be stored as the error `location`. Both replies failed to encode.

- Read and write service JSON with the raw `ziran/json` host codec instead of
  the runner's JavaScript `JSON`. Malformed requests fail as before; a reply
  value with no JSON form is now a named error rather than silently omitted.

- Expose the portable image header and size checks to other C99 providers.
  Keep the existing folder picker interface and limits unchanged.
