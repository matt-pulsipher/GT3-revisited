package org.gt3revisited.gt3r;

import android.app.Activity;
import android.app.Instrumentation;
import android.os.Bundle;
import android.provider.DocumentsContract;

import java.io.File;
import java.io.FileNotFoundException;
import java.nio.file.Files;

// Run in an isolated test APK. The provider uses real files and changes ids on rename.
public class DocumentTreeTest extends Instrumentation {
    public static class Provider extends GT3DocumentsProvider {
        static String reject;

        @Override
        public String renameDocument(String id, String name) throws FileNotFoundException {
            if (id.endsWith("/" + reject)) throw new FileNotFoundException("Injected rename failure");
            return super.renameDocument(id, name);
        }
    }

    private static void check(boolean ok, String action) {
        if (!ok) throw new AssertionError(action);
    }

    @Override
    public void onCreate(Bundle args) {
        start();
    }

    @Override
    public void onStart() {
        Bundle result = new Bundle();
        try {
            String root = DocumentsContract.buildTreeDocumentUri(GT3DocumentsProvider.authority(getContext()), "gt3r") + "/";
            for (String suffix : new String[]{".tmp", ".new"}) {
                File dir = getContext().getFilesDir();
                File save = new File(dir, "garage"), stage = new File(dir, "garage" + suffix);
                File backup = new File(dir, "garage.gt3r-rollback");
                String path = root + save.getName();
                DocumentTree tree = new DocumentTree(getContext().getContentResolver());
                Files.write(save.toPath(), new byte[]{1});
                Files.write(stage.toPath(), new byte[]{2});
                Provider.reject = save.getName();
                check(!tree.rename(path + suffix, path), "cannot move old save aside");
                check(save.exists() && stage.exists(), "both documents stay in place");
                Provider.reject = stage.getName();
                check(!tree.rename(path + suffix, path), "publish should fail");
                check(tree.remove(path + suffix), "caller cleanup");
                check(Files.readAllBytes(save.toPath())[0] == 1, "old save survives cleanup");

                check(save.renameTo(backup), "interrupt after first rename");
                tree = new DocumentTree(getContext().getContentResolver());
                Provider.reject = backup.getName();
                check(tree.create(path, false) == null, "failed recovery blocks creation");
                Provider.reject = null;
                check(tree.list(root) != null && tree.uri(path) != null && save.exists(), "recover on discovery");
                Files.write(stage.toPath(), new byte[]{2});
                check(tree.rename(path + suffix, path), "publish");
                check(Files.readAllBytes(save.toPath())[0] == 2 && !backup.exists(), "new save and cleanup");

                Files.write(backup.toPath(), new byte[]{1}); // interrupted after publication
                tree = new DocumentTree(getContext().getContentResolver());
                check(tree.info(path) != null && Files.readAllBytes(save.toPath())[0] == 2, "keep committed save");
                check(tree.remove(path) && tree.info(path) == null && !backup.exists(), "explicit deletion");
            }
            result.putString("stream", "DocumentTree tests passed\n");
            finish(Activity.RESULT_OK, result);
        } catch (Throwable error) {
            result.putString("stream", android.util.Log.getStackTraceString(error));
            finish(Activity.RESULT_CANCELED, result);
        }
    }
}
