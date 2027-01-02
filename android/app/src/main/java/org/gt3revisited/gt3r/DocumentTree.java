package org.gt3revisited.gt3r;

import android.content.ContentResolver;
import android.content.Intent;
import android.content.UriPermission;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;
import android.util.Log;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashMap;
import java.util.Locale;
import java.util.Map;

/**
 * The files of a folder the player picked (ACTION_OPEN_DOCUMENT_TREE), through its documents
 * provider: src/platform/document_tree.h. Native code names them by paths, the folder's tree URI
 * then "/" and the names inside it; each name's document is found among its folder's children
 * (by its exact name, else ignoring case) and remembered, folder by folder. A remembered
 * document is checked before use: other apps (a sync app) change the folder too.
 */
final class DocumentTree {
    private static final String TAG = "GT3R";
    // Every file is plain bytes: a provider then keeps the name as given (with another type it
    // may add the type's extension).
    private static final String FILE_TYPE = "application/octet-stream";

    // Reserved for an existing document while its replacement takes the original name.
    private static final String ROLLBACK = ".gt3r-rollback";

    private final ContentResolver resolver;
    // A listed folder's path -> its children's names -> their document ids. Listing a folder
    // replaces its own map only, so a tree of many files lists in time linear in its size.
    private final HashMap<String, HashMap<String, String>> folders = new HashMap<>();

    DocumentTree(ContentResolver resolver) {
        this.resolver = resolver;
    }

    /** A path split into its tree and the names in it; null when it is not in a tree. */
    private static final class Path {
        final String tree; // the tree URI as given
        final Uri treeUri;
        final String[] names;

        Path(String tree, String[] names) {
            this.tree = tree;
            this.treeUri = Uri.parse(tree);
            this.names = names;
        }

        /** The path of the first `n` names. */
        String key(int n) {
            StringBuilder b = new StringBuilder(tree);
            for (int i = 0; i < n; i++) b.append('/').append(names[i]);
            return b.toString();
        }

        Path parent() {
            return new Path(tree, Arrays.copyOf(names, names.length - 1));
        }

        String name() {
            return names[names.length - 1];
        }
    }

    // As tree_end in document_tree.cpp.
    private static Path split(String path) {
        if (path == null || !path.startsWith("content://")) return null;
        int authEnd = path.indexOf('/', 10);
        if (authEnd < 0 || !path.startsWith("/tree/", authEnd)) return null;
        int id = authEnd + 6;
        int end = path.indexOf('/', id);
        if (end < 0) end = path.length();
        if (end == id || path.startsWith("/document/", end)) return null;
        ArrayList<String> names = new ArrayList<>();
        for (String n : path.substring(end).split("/"))
            if (!n.isEmpty()) names.add(n);
        return new Path(path.substring(0, end), names.toArray(new String[0]));
    }

    private Uri docUri(Path p, String id) {
        return DocumentsContract.buildDocumentUriUsingTree(p.treeUri, id);
    }

    /** One document's type, last change and size: {mime, modified (ms), size}; null when gone. */
    private String[] query(Path p, String id) {
        String[] cols = {Document.COLUMN_MIME_TYPE, Document.COLUMN_LAST_MODIFIED, Document.COLUMN_SIZE};
        try (Cursor c = resolver.query(docUri(p, id), cols, null, null, null)) {
            if (c == null || !c.moveToFirst()) return null;
            return new String[] {c.getString(0), c.isNull(1) ? "0" : Long.toString(c.getLong(1)),
                                 c.isNull(2) ? "0" : Long.toString(c.getLong(2))};
        } catch (RuntimeException e) {
            return null;
        }
    }

    /** A child of a listed folder. */
    private static final class Child {
        final String id, name;
        final boolean dir;
        final long modified, size;

        Child(String id, String name, boolean dir, long modified, long size) {
            this.id = id;
            this.name = name;
            this.dir = dir;
            this.modified = modified;
            this.size = size;
        }

        /** As document_tree.cpp parses it: "F" or "D", modified ms, ':', size, ':', `name`. */
        String entry(String name) {
            return (dir ? "D" : "F") + modified + ":" + size + ":" + name;
        }
    }

    /**
     * The children of the folder `dir` (document `id`), remembered in place of those listed
     * before; null when the folder cannot be read.
     */
    private synchronized ArrayList<Child> children(Path dir, String id) {
        ArrayList<Child> out = listChildren(dir, id);
        // A process can die between the two provider renames. Repair before exposing the
        // listing (save discovery also uses list, before opening any particular document).
        if (out != null) {
            for (int i = 0; i < out.size(); i++) {
                Child child = out.get(i);
                if (child.dir || !child.name.endsWith(ROLLBACK)) continue;
                String name = child.name.substring(0, child.name.length() - ROLLBACK.length());
                if (name.isEmpty() || named(out, name) != null) continue;
                try {
                    String restored = move(dir, child.id, name);
                    out.set(i, new Child(restored, name, false, child.modified, child.size));
                } catch (Exception e) {
                    Log.w(TAG, "Cannot restore " + name + ": " + e);
                    out = null; // do not create an empty save over a pending recovery
                    break;
                }
            }
        }
        remember(dir, out);
        return out;
    }

    /** The children of the folder `dir` (document `id`) as its provider lists them; null when it cannot be read. */
    private ArrayList<Child> listChildren(Path dir, String id) {
        String[] cols = {Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME, Document.COLUMN_MIME_TYPE,
                         Document.COLUMN_LAST_MODIFIED, Document.COLUMN_SIZE};
        Uri uri = DocumentsContract.buildChildDocumentsUriUsingTree(dir.treeUri, id);
        try (Cursor c = resolver.query(uri, cols, null, null, null)) {
            if (c == null) return null;
            ArrayList<Child> out = new ArrayList<>();
            while (c.moveToNext()) {
                String child = c.getString(0), name = c.getString(1), mime = c.getString(2);
                if (child == null || name == null || name.isEmpty() || name.indexOf('/') >= 0) continue;
                out.add(new Child(child, name, Document.MIME_TYPE_DIR.equals(mime), c.isNull(3) ? 0 : c.getLong(3),
                                  c.isNull(4) ? 0 : c.getLong(4)));
            }
            return out;
        } catch (RuntimeException e) {
            Log.w(TAG, "Cannot list " + dir.key(dir.names.length) + ": " + e);
            return null;
        }
    }

    /** Remembers the children of the folder `dir` in place of those listed before (none: forgets them). */
    private synchronized void remember(Path dir, ArrayList<Child> children) {
        String key = dir.key(dir.names.length);
        if (children == null) {
            folders.remove(key);
            return;
        }
        HashMap<String, String> kids = new HashMap<>();
        for (Child k : children) kids.put(k.name, k.id);
        folders.put(key, kids);
    }

    /** The document id of the first `n` names of `p`, or null when one is missing. */
    private String find(Path p, int n) {
        if (n == 0) {
            try {
                return DocumentsContract.getTreeDocumentId(p.treeUri);
            } catch (IllegalArgumentException e) {
                return null;
            }
        }
        String folder = p.key(n - 1), name = p.names[n - 1];
        HashMap<String, String> kids = folders.get(folder);
        String id = kids != null ? kids.get(name) : null;
        if (id != null) {
            if (query(p, id) != null) return id;
            kids.remove(name);
        }
        String parent = find(p, n - 1);
        if (parent == null) return null;
        Path dir = new Path(p.tree, Arrays.copyOf(p.names, n - 1));
        if (children(dir, parent) == null) return null;
        kids = folders.get(folder);
        id = kids.get(name);
        if (id != null) return id;
        // The same name in another case: storage that ignores case keeps one of them.
        String want = name.toLowerCase(Locale.ROOT);
        for (Map.Entry<String, String> e : kids.entrySet())
            if (e.getKey().toLowerCase(Locale.ROOT).equals(want)) return e.getValue();
        return null;
    }

    private String find(Path p) {
        return find(p, p.names.length);
    }

    /** Forgets `path` and everything under it. */
    private void forget(String path) {
        String prefix = path + "/";
        folders.keySet().removeIf(k -> k.equals(path) || k.startsWith(prefix));
        int slash = path.lastIndexOf('/');
        HashMap<String, String> kids = slash > 0 ? folders.get(path.substring(0, slash)) : null;
        if (kids != null) kids.remove(path.substring(slash + 1));
    }

    synchronized String uri(String path) {
        Path p = split(path);
        String id = p != null ? find(p) : null;
        return id != null ? docUri(p, id).toString() : null;
    }

    /** "F" or "D", modified ms, ':', size; null when it is not there. */
    synchronized String info(String path) {
        Path p = split(path);
        String id = p != null ? find(p) : null;
        String[] q = id != null ? query(p, id) : null;
        if (q == null) return null;
        return (Document.MIME_TYPE_DIR.equals(q[0]) ? "D" : "F") + q[1] + ":" + q[2];
    }

    synchronized String[] list(String dir) {
        Path p = split(dir);
        String id = p != null ? find(p) : null;
        ArrayList<Child> c = id != null ? children(p, id) : null;
        if (c == null) return null;
        String[] out = new String[c.size()];
        for (int i = 0; i < out.length; i++) out[i] = c.get(i).entry(c.get(i).name);
        return out;
    }

    /**
     * The files under the folder `dir`, down to `depth` folders below it, as list() gives them
     * but named by their paths below `dir` ("a/b.png"), each folder's in the order of its names;
     * null when `dir` cannot be read. One listing per folder, all in one call. The provider is
     * asked without holding this object, so other threads' files are not held up by a long walk
     * (a texture pack listed again in the background).
     */
    String[] walk(String dir, int depth) {
        Path p = split(dir);
        String id;
        synchronized (this) {
            id = p != null ? find(p) : null;
        }
        if (id == null) return null;
        ArrayList<String> out = new ArrayList<>();
        if (!walk(p, id, "", depth, out)) return null;
        return out.toArray(new String[0]);
    }

    private boolean walk(Path dir, String id, String rel, int depth, ArrayList<String> out) {
        ArrayList<Child> kids = listChildren(dir, id);
        remember(dir, kids);
        if (kids == null) return false;
        Collections.sort(kids, (a, b) -> a.name.compareTo(b.name));
        for (Child k : kids) {
            if (!k.dir) {
                out.add(k.entry(rel + k.name));
            } else if (depth > 0) {
                String[] names = Arrays.copyOf(dir.names, dir.names.length + 1);
                names[names.length - 1] = k.name;
                walk(new Path(dir.tree, names), k.id, rel + k.name + "/", depth - 1, out);
            }
        }
        return true;
    }

    /** Makes the file or folder (and the folders above it); its URI, also when it was there. */
    synchronized String create(String path, boolean dir) {
        Path p = split(path);
        if (p == null) return null;
        return create(p, dir);
    }

    private String create(Path p, boolean dir) {
        String id = find(p);
        if (id != null) return docUri(p, id).toString();
        if (p.names.length == 0) return null;
        Path parent = p.parent();
        String parentId = find(parent);
        if (parentId == null) {
            if (create(parent, true) == null) return null;
            parentId = find(parent);
            if (parentId == null) return null;
        }
        // A failed listing (including a pending restore) is not evidence of an empty folder.
        if (!folders.containsKey(parent.key(parent.names.length))) {
            ArrayList<Child> files = children(parent, parentId);
            if (files == null || named(files, p.name()) != null) return null;
        }
        try {
            Uri made = DocumentsContract.createDocument(resolver, docUri(parent, parentId),
                                                        dir ? Document.MIME_TYPE_DIR : FILE_TYPE, p.name());
            if (made == null) return null;
            // The provider names it (its own name when one was there after all: "GAME (1).sav").
            children(parent, parentId);
            String madeId = DocumentsContract.getDocumentId(made);
            HashMap<String, String> kids = folders.get(parent.key(parent.names.length));
            if (kids == null || !madeId.equals(kids.get(p.name())))
                Log.w(TAG, "Made " + p.name() + " under another name");
            return made.toString();
        } catch (Exception e) { // FileNotFoundException, or what the provider throws
            Log.w(TAG, "Cannot make " + p.key(p.names.length) + ": " + e);
            return null;
        }
    }

    synchronized boolean remove(String path) {
        Path p = split(path);
        String id = p != null && p.names.length > 0 ? find(p) : null;
        if (id == null) return false;
        try {
            // A stop after publication but before cleanup must not resurrect a deleted save.
            HashMap<String, String> siblings = folders.get(p.key(p.names.length - 1));
            String previous = siblings == null ? null : siblings.get(p.name() + ROLLBACK);
            if (previous != null) {
                String[] info = query(p, previous);
                if (info == null || Document.MIME_TYPE_DIR.equals(info[0]) || !removeId(p, previous)) return false;
                siblings.remove(p.name() + ROLLBACK);
            }
            boolean ok = DocumentsContract.deleteDocument(resolver, docUri(p, id));
            forget(p.key(p.names.length));
            return ok;
        } catch (Exception e) {
            Log.w(TAG, "Cannot remove " + path + ": " + e);
            forget(p.key(p.names.length));
            return false;
        }
    }

    private static Child named(ArrayList<Child> files, String name) {
        Child match = null;
        for (Child file : files) {
            if (file.name.equals(name)) return file;
            if (file.name.equalsIgnoreCase(name)) match = file;
        }
        return match;
    }

    // A successful provider call may still have picked a different name (e.g. "garage (1)").
    private String move(Path p, String id, String name) throws IOException {
        Uri uri = DocumentsContract.renameDocument(resolver, docUri(p, id), name);
        if (uri != null) {
            try (Cursor c = resolver.query(uri, new String[] {Document.COLUMN_DISPLAY_NAME}, null, null, null)) {
                if (c != null && c.moveToFirst() && name.equals(c.getString(0)))
                    return DocumentsContract.getDocumentId(uri);
            }
        }
        throw new IOException("Cannot verify rename to " + name);
    }

    /** Renames a file in its folder, replacing `to`. */
    synchronized boolean rename(String from, String to) {
        Path a = split(from), b = split(to);
        if (a == null || b == null || a.names.length == 0 || b.names.length == 0) return false;
        Path dir = a.parent();
        if (!dir.key(dir.names.length).equals(b.key(b.names.length - 1))) return false;
        String parent = find(dir);
        ArrayList<Child> files = parent == null ? null : children(dir, parent);
        if (files == null) return false;
        Child source = named(files, a.name()), old = named(files, b.name());
        if (source == null || (old != null && (old.dir || source.dir))) return false;
        if (old != null && old.id.equals(source.id)) return true;
        String backup = b.name() + ROLLBACK;
        Child stale = named(files, backup);
        if (stale != null && (old == null || stale.dir || stale == source || !removeId(b, stale.id))) return false;
        forget(a.key(a.names.length));
        forget(b.key(b.names.length));
        folders.remove(dir.key(dir.names.length));
        try {
            // Callers remove the staged file on failure. Never delete the previous save
            // until the provider has published its replacement under the requested name.
            String previous = old == null ? null : move(b, old.id, backup);
            try {
                move(a, source.id, b.name());
            } catch (UnsupportedOperationException e) {
                if (previous != null) throw e;
                return copy(a, source.id, b) && removeId(a, source.id);
            }
            if (previous != null && !removeId(b, previous))
                Log.w(TAG, "Kept previous version of " + to);
            return true;
        } catch (Exception e) {
            Log.w(TAG, "Cannot rename " + from + ": " + e);
            children(dir, parent); // restore now, or retry on the next lookup after a provider outage
            return false;
        }
    }

    private boolean copy(Path from, String id, Path to) {
        String made = create(to, false);
        if (made == null) return false;
        try (InputStream in = resolver.openInputStream(docUri(from, id));
             OutputStream out = resolver.openOutputStream(Uri.parse(made), "wt")) {
            if (in == null || out == null) return false;
            byte[] buf = new byte[65536];
            for (int n; (n = in.read(buf)) > 0;) out.write(buf, 0, n);
            return true;
        } catch (Exception e) {
            Log.w(TAG, "Cannot copy " + from.key(from.names.length) + ": " + e);
            return false;
        }
    }

    private boolean removeId(Path p, String id) {
        try {
            return DocumentsContract.deleteDocument(resolver, docUri(p, id));
        } catch (Exception e) {
            return false;
        }
    }

    /** The picked folder's name as its provider shows it; null when it cannot be read. */
    synchronized String treeName(String tree) {
        Path p = split(tree);
        String id = p != null ? find(p, 0) : null;
        if (id == null) return null;
        try (Cursor c = resolver.query(docUri(p, id), new String[] {Document.COLUMN_DISPLAY_NAME}, null, null, null)) {
            return c != null && c.moveToFirst() ? c.getString(0) : null;
        } catch (RuntimeException e) {
            return null;
        }
    }

    /** Whether the game keeps read and write access to the folder. */
    boolean hasAccess(String tree) {
        for (UriPermission u : resolver.getPersistedUriPermissions())
            if (u.getUri().toString().equals(tree) && u.isReadPermission() && u.isWritePermission()) return true;
        return false;
    }

    /** Keeps the access to a picked folder across runs (false when the provider doesn't). */
    boolean keep(Uri tree) {
        try {
            resolver.takePersistableUriPermission(tree, Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
            return true;
        } catch (SecurityException e) {
            Log.w(TAG, "Could not keep access to " + tree, e);
            return false;
        }
    }

    synchronized void release(String tree) {
        forget(tree);
        try {
            resolver.releasePersistableUriPermission(Uri.parse(tree),
                                                     Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
        } catch (SecurityException e) {
            Log.i(TAG, "No access kept to " + tree);
        }
    }
}
