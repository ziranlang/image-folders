package com.ziran.modules;

import android.app.Activity;
import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.content.UriPermission;
import android.database.Cursor;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.net.Uri;
import android.os.CancellationSignal;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;
import com.ziran.app.ResultActivity;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.HashMap;
import java.util.Locale;
import java.util.Map;
import java.util.PriorityQueue;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicReference;
import org.json.JSONArray;
import org.json.JSONObject;

public final class ImageFolders {
    private static final int FILE_LIMIT = 64 * 1024 * 1024;
    // As in photo.h.
    private static final int PIXELS = 32000000, JPEG_PIXELS = 1 << 28,
                             ROUND_PIXELS = 1 << 26;
    private static final int DEPTH = 64;
    private static final int ENTRIES = 512;
    private static final int COVER = 4;
    private static final int IMAGE_SLOTS = 256;
    private static final int EDGE = 320;
    private static final String[] FIELDS = {Document.COLUMN_DOCUMENT_ID,
        Document.COLUMN_DISPLAY_NAME, Document.COLUMN_MIME_TYPE};
    private final ContentResolver resolver;
    private final AtomicReference<Activity> window;
    private final ExecutorService work = Executors.newFixedThreadPool(2);
    private final Map<Integer, Photo> photos = new HashMap<>();
    private final ArrayList<Entry> albumPath = new ArrayList<>();
    private Listing listing;
    private Uri root;
    private Navigation navigation;
    private ResultActivity picker;
    private int pickerRequest;
    private JSONObject choice;
    private int imageBase, imageLimit, nextImage;
    private boolean closed;

    private static final class Entry {
        final String id, name;
        final byte[] utf8;
        final boolean folder;

        Entry(String id, String name, boolean folder) {
            this.id = id;
            this.name = name;
            this.folder = folder;
            this.utf8 = name.getBytes(StandardCharsets.UTF_8);
        }
    }

    private static int byBytes(byte[] a, byte[] b) {
        for (int i = 0; i < Math.min(a.length, b.length); i++) {
            int order = Integer.compare(a[i] & 255, b[i] & 255);
            if (order != 0)
                return order;
        }
        return Integer.compare(a.length, b.length);
    }

    private static final Comparator<Entry> ORDER = (a, b) -> {
        if (a.folder != b.folder)
            return a.folder ? -1 : 1;
        int name = byBytes(a.utf8, b.utf8);
        return name != 0 ? name : a.id.compareTo(b.id);
    };

    private static final class Listing {
        final ArrayList<Entry> entries;
        final boolean limited;

        Listing(ArrayList<Entry> entries, boolean limited) {
            this.entries = entries;
            this.limited = limited;
        }
    }

    private static final class Navigation {
        final Uri root;
        final ArrayList<Entry> path;
        final CancellationSignal cancel = new CancellationSignal();
        volatile Listing listing;
        volatile String error;
        Navigation(Uri root, ArrayList<Entry> path) {
            this.root = root;
            this.path = path;
        }
    }

    private static final class Photo {
        final CancellationSignal cancel = new CancellationSignal();
        byte[] bytes;
        String error;
        boolean complete;
    }

    public ImageFolders(Context context, AtomicReference<Activity> window) {
        this.resolver = context.getContentResolver();
        this.window = window;
    }

    public void setImageRange(int base, int limit) {
        imageBase = base;
        imageLimit = limit;
    }

    private static JSONObject state(String state) {
        return value(state, null, null);
    }

    private static JSONObject value(String state, String key, Object value) {
        JSONObject result = new JSONObject();
        try {
            result.put("state", state);
            if (key != null)
                result.put(key, value);
        } catch (Exception ignored) {
            throw new IllegalStateException();
        }
        return result;
    }

    private static JSONObject error(String reason) {
        return value("error", "reason", reason);
    }

    private static boolean imageName(String name) {
        int dot = name.lastIndexOf('.');
        if (dot < 0)
            return false;
        switch (name.substring(dot).toLowerCase(Locale.ROOT)) {
            case ".jpg":
            case ".jpeg":
            case ".png":
            case ".webp":
            case ".gif":
            case ".bmp":
                return true;
            default:
                return false;
        }
    }

    private static boolean valid(Uri tree) {
        return "content".equals(tree.getScheme()) && tree.getAuthority() != null
            && tree.getQuery() == null && tree.getFragment() == null
            && tree.getPathSegments().size() == 2 && DocumentsContract.isTreeUri(tree)
            && tree.toString().getBytes(StandardCharsets.UTF_8).length < 1024;
    }

    private boolean permitted(Uri tree) {
        for (UriPermission permission : resolver.getPersistedUriPermissions()) {
            if (permission.isReadPermission() && permission.getUri().equals(tree))
                return true;
        }
        return false;
    }

    private static Uri document(Uri tree, Entry entry) {
        return DocumentsContract.buildDocumentUriUsingTree(tree, entry.id);
    }

    private Entry name(Uri tree, String id, CancellationSignal cancel)
        throws IOException {
        Uri uri = DocumentsContract.buildDocumentUriUsingTree(tree, id);
        try (Cursor cursor = resolver.query(uri, FIELDS, null, null, null, cancel)) {
            if (cursor == null || !cursor.moveToFirst()
                || !Document.MIME_TYPE_DIR.equals(cursor.getString(2)))
                throw new IOException();
            String name = cursor.getString(1);
            if (name == null || name.isEmpty())
                throw new IOException();
            Entry entry = new Entry(id, name, true);
            if (entry.utf8.length >= 256)
                throw new IOException();
            return entry;
        }
    }

    private Listing children(Uri tree, String id, int limit, boolean photosOnly,
        CancellationSignal cancel) throws IOException {
        Uri uri = DocumentsContract.buildChildDocumentsUriUsingTree(tree, id);
        PriorityQueue<Entry> first = new PriorityQueue<>(limit, ORDER.reversed());
        boolean limited = false;
        try (Cursor cursor = resolver.query(uri, FIELDS, null, null, null, cancel)) {
            if (cursor == null)
                throw new IOException();
            while (cursor.moveToNext()) {
                cancel.throwIfCanceled();
                String name = cursor.getString(1), child = cursor.getString(0);
                boolean folder = Document.MIME_TYPE_DIR.equals(cursor.getString(2));
                if (child == null || child.isEmpty() || child.equals(id) || name == null
                    || name.isEmpty() || name.charAt(0) == '.'
                    || (folder ? photosOnly : !imageName(name)))
                    continue;
                Entry entry = new Entry(child, name, folder);
                if (entry.utf8.length >= 256
                    || document(tree, entry).toString().length() >= 1024)
                    continue;
                if (first.size() == limit) {
                    limited = true;
                    if (ORDER.compare(entry, first.peek()) >= 0)
                        continue;
                    first.remove();
                }
                first.add(entry);
            }
        }
        ArrayList<Entry> entries = new ArrayList<>(first);
        entries.sort(ORDER);
        return new Listing(entries, limited);
    }

    private synchronized void picked(int code, Intent data) {
        picker = null;
        if (closed)
            return;
        Uri uri = data == null ? null : data.getData();
        if (code != Activity.RESULT_OK) {
            choice = state("cancelled");
        } else if (uri == null || !valid(uri)) {
            choice = error("read");
        } else {
            try {
                resolver.takePersistableUriPermission(
                    uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
                choice = value("ready", "location", uri.toString());
            } catch (Exception ignored) {
                choice = error("permission");
            }
        }
    }

    private JSONObject pick() {
        if (picker != null || choice != null || navigation != null)
            return error("busy");
        Activity attached = window.get();
        if (!(attached instanceof ResultActivity) || attached.isFinishing())
            return error("unavailable");
        ResultActivity activity = (ResultActivity) attached;
        try {
            Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
            intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION
                | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION
                | Intent.FLAG_GRANT_PREFIX_URI_PERMISSION);
            pickerRequest = activity.registerResult(this::picked);
            picker = activity;
            activity.startActivityForResult(intent, pickerRequest);
            return state("pending");
        } catch (Exception ignored) {
            activity.removeResult(pickerRequest);
            picker = null;
            return error("unavailable");
        }
    }

    private JSONObject navigate(Uri uri, ArrayList<Entry> path) {
        if (navigation != null)
            return error("busy");
        Navigation job = new Navigation(uri, path);
        navigation = job;
        work.execute(() -> {
            try {
                if (path.isEmpty()) {
                    String id = DocumentsContract.getTreeDocumentId(uri);
                    path.add(name(uri, id, job.cancel));
                }
                job.listing = children(
                    uri, path.get(path.size() - 1).id, ENTRIES, false, job.cancel);
            } catch (SecurityException ignored) {
                job.error = "permission";
            } catch (Exception ignored) {
                job.error = "read";
            }
        });
        return state("pending");
    }

    private JSONObject list() throws Exception {
        if (navigation != null) {
            Listing updated = navigation.listing;
            if (navigation.error != null) {
                String error = navigation.error;
                navigation = null;
                return error(error);
            }
            if (updated == null)
                return state("pending");
            root = navigation.root;
            albumPath.clear();
            albumPath.addAll(navigation.path);
            listing = updated;
            navigation = null;
            releasePhotos();
        }
        if (listing == null)
            return state("empty");
        JSONObject result = state("ready");
        StringBuilder title = new StringBuilder();
        for (Entry entry : albumPath) {
            if (title.length() != 0)
                title.append(" / ");
            title.append(entry.name);
        }
        result.put("title", title.toString());
        result.put("depth", albumPath.size() - 1);
        result.put("limited", listing.limited);
        JSONArray entries = new JSONArray();
        for (Entry entry : listing.entries) {
            JSONObject item = new JSONObject();
            item.put("name", entry.name);
            item.put("folder", entry.folder);
            entries.put(item);
        }
        result.put("entries", entries);
        return result;
    }

    private static final class PhotoFailure extends IOException {
        final String reason;
        PhotoFailure(String reason) {
            this.reason = reason;
        }
    }

    private byte[] read(Uri uri, CancellationSignal cancel) throws IOException {
        ParcelFileDescriptor fd = resolver.openFileDescriptor(uri, "r", cancel);
        if (fd == null)
            throw new IOException();
        try (InputStream input = new ParcelFileDescriptor.AutoCloseInputStream(fd)) {
            if (fd.getStatSize() > FILE_LIMIT)
                throw new PhotoFailure("size");
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buffer = new byte[32768];
            while (true) {
                cancel.throwIfCanceled();
                int length = input.read(buffer);
                if (length < 0)
                    return out.toByteArray();
                if (out.size() > FILE_LIMIT - length)
                    throw new PhotoFailure("size");
                out.write(buffer, 0, length);
            }
        }
    }

    private static final Object ROUNDS = new Object();

    // Whether the pixels of a JPEG come in more than one round.
    static boolean rounds(byte[] jpeg) {
        int parts = 0;
        for (int at = 2; at + 4 < jpeg.length && jpeg[at] == -1;) {
            int marker = jpeg[at + 1] & 255;
            if (marker == 255) {
                at++;
                continue;
            }
            int size = (jpeg[at + 2] & 255) << 8 | jpeg[at + 3] & 255;
            if (marker == 0xda)
                return (jpeg[at + 4] & 255) < parts;
            if (marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 && marker != 0xc8
                && marker != 0xcc && at + 9 < jpeg.length) {
                if ((marker & 3) == 2)
                    return true;
                parts = jpeg[at + 9] & 255;
            }
            at += 2 + size;
        }
        return false;
    }

    private static byte[] prepare(byte[] encoded, boolean preview) throws IOException {
        BitmapFactory.Options options = new BitmapFactory.Options();
        options.inJustDecodeBounds = true;
        BitmapFactory.decodeByteArray(encoded, 0, encoded.length, options);
        int width = options.outWidth, height = options.outHeight;
        String mime = options.outMimeType;
        if (width <= 0 || height <= 0 || mime == null)
            throw new PhotoFailure("format");
        boolean rounds = false;
        int most = PIXELS;
        if (mime.equals("image/jpeg")) {
            rounds = rounds(encoded);
            most = rounds ? ROUND_PIXELS : JPEG_PIXELS;
        }
        if (width > most / height)
            throw new PhotoFailure("size");
        if (!mime.equals("image/jpeg") && !mime.equals("image/png")
            && !mime.equals("image/webp") && !mime.equals("image/gif")
            && !mime.equals("image/bmp") && !mime.equals("image/x-ms-bmp"))
            throw new PhotoFailure("format");
        if (!preview)
            return encoded;
        options.inJustDecodeBounds = false;
        options.inSampleSize = 1;
        int longest = Math.max(width, height);
        while (longest / options.inSampleSize > 2 * EDGE)
            options.inSampleSize *= 2;
        Bitmap image;
        if (rounds) {
            // It takes hundreds of megabytes while it's read: one at a time.
            synchronized (ROUNDS) {
                image =
                    BitmapFactory.decodeByteArray(encoded, 0, encoded.length, options);
            }
        } else {
            image = BitmapFactory.decodeByteArray(encoded, 0, encoded.length, options);
        }
        if (image == null)
            throw new PhotoFailure("format");
        try {
            width = image.getWidth();
            height = image.getHeight();
            longest = Math.max(width, height);
            Bitmap resized = longest <= EDGE
                ? image
                : Bitmap.createScaledBitmap(image, Math.max(1, width * EDGE / longest),
                      Math.max(1, height * EDGE / longest), true);
            try {
                ByteArrayOutputStream out = new ByteArrayOutputStream();
                if (!resized.compress(Bitmap.CompressFormat.PNG, 100, out))
                    throw new PhotoFailure("format");
                return out.toByteArray();
            } finally {
                if (resized != image)
                    resized.recycle();
            }
        } finally {
            image.recycle();
        }
    }

    private void openPhoto(
        int id, Photo job, Uri tree, Entry entry, int cover, boolean preview) {
        byte[] encoded = null;
        String problem = null;
        try {
            if (cover >= 0) {
                Listing album = children(tree, entry.id, COVER, true, job.cancel);
                if (cover >= album.entries.size())
                    throw new PhotoFailure("empty");
                entry = album.entries.get(cover);
            }
            encoded =
                prepare(read(document(tree, entry), job.cancel), preview || cover >= 0);
        } catch (PhotoFailure e) {
            problem = e.reason;
        } catch (OutOfMemoryError ignored) {
            problem = "memory";
        } catch (SecurityException ignored) {
            problem = "permission";
        } catch (Exception ignored) {
            problem = "read";
        }
        synchronized (this) {
            if (photos.get(id) == job) {
                job.bytes = encoded;
                job.error = problem;
                job.complete = true;
            }
        }
    }

    private JSONObject image(JSONObject request) throws Exception {
        int index = request.getInt("index"), cover = request.optInt("cover", -1);
        boolean preview = request.optBoolean("preview");
        if (index < 0 || index >= listing.entries.size() || cover < -1
            || cover >= COVER)
            return error("request");
        Entry entry = listing.entries.get(index);
        if (entry.folder != (cover >= 0))
            return error("request");
        if (photos.size() >= IMAGE_SLOTS || nextImage + 1 >= imageLimit)
            return error("capacity");
        int id = imageBase + ++nextImage;
        Photo job = new Photo();
        photos.put(id, job);
        Uri tree = root;
        work.execute(() -> openPhoto(id, job, tree, entry, cover, preview));
        return value("pending", "image", id);
    }

    public synchronized byte[] takeImage(int id) {
        Photo job = photos.get(id);
        if (job == null || !job.complete)
            return null;
        byte[] result = job.bytes;
        job.bytes = null;
        return result;
    }

    private void releasePhotos() {
        for (Photo photo : photos.values())
            photo.cancel.cancel();
        photos.clear();
    }

    private void reset() {
        if (picker != null) {
            picker.removeResult(pickerRequest);
            picker.finishActivity(pickerRequest);
            picker = null;
        }
        choice = null;
        if (navigation != null) {
            navigation.cancel.cancel();
            navigation = null;
        }
        releasePhotos();
        root = null;
        listing = null;
        albumPath.clear();
    }

    private JSONObject invoke(JSONObject request) throws Exception {
        String op = request.getString("op");
        switch (op) {
            case "choose":
                return pick();
            case "choice": {
                JSONObject reply = choice;
                choice = null;
                return reply != null ? reply
                                     : state(picker != null ? "pending" : "empty");
            }
            case "close":
                reset();
                return state("empty");
            case "restore": {
                Uri uri = Uri.parse(request.getString("location"));
                return valid(uri) && permitted(uri) ? navigate(uri, new ArrayList<>())
                                                    : error("permission");
            }
            case "list":
                return list();
            case "poll": {
                Photo job = photos.get(request.getInt("image"));
                if (job == null)
                    return error("request");
                if (!job.complete)
                    return state("pending");
                if (job.error == null)
                    return state("ready");
                return job.error.equals("empty") ? state("empty") : error(job.error);
            }
            case "release": {
                Photo photo = photos.remove(request.getInt("image"));
                if (photo != null)
                    photo.cancel.cancel();
                return state("empty");
            }
            default:
                if (navigation != null)
                    return error("busy");
                if (listing == null)
                    return state("empty");
                ArrayList<Entry> path = new ArrayList<>(albumPath);
                switch (op) {
                    case "image":
                        return image(request);
                    case "refresh":
                        return navigate(root, path);
                    case "up":
                        if (path.size() > 1)
                            path.remove(path.size() - 1);
                        return navigate(root, path);
                    case "enter": {
                        int index = request.getInt("index");
                        if (index < 0 || index >= listing.entries.size()
                            || path.size() > DEPTH)
                            return error("request");
                        Entry entry = listing.entries.get(index);
                        if (!entry.folder)
                            return error("request");
                        for (Entry level : path) {
                            if (level.id.equals(entry.id))
                                return error("request");
                        }
                        path.add(entry);
                        return navigate(root, path);
                    }
                    default:
                        return error("request");
                }
        }
    }

    public synchronized String call(String request) {
        if (closed || request.length() > 4096)
            return error("request").toString();
        try {
            return invoke(new JSONObject(request)).toString();
        } catch (SecurityException ignored) {
            return error("permission").toString();
        } catch (Exception ignored) {
            return error("read").toString();
        }
    }

    public synchronized void close() {
        closed = true;
        reset();
        work.shutdownNow();
    }
}
