package android.content;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileNotFoundException;
import java.io.InputStream;

/**
 * 主机侧打桩。原先只求编译通过；2026-12-09 起要跑通 `PracticeGenerator.generateLocked`
 * （E 项：尾部夹紧分支零覆盖），所以 `getAssets().open()` 改成真读一个解出来的 assets 目录。
 * 没设根目录时行为与旧桩一致（抛 FileNotFoundException），旧驱动不受影响。
 */
public class Context {
    private static File sAssetsRoot;

    /** 指向解出来的 APK `assets/` 目录，例如 `.tmp/r47/assets`。 */
    public static void setAssetsRoot(File dir) { sAssetsRoot = dir; }

    private final File root;

    public Context(File root) { this.root = root; }

    public File getExternalFilesDir(String type) {
        final File d = new File(root, "ext");
        //noinspection ResultOfMethodCallIgnored
        d.mkdirs();
        return d;
    }

    public File getCacheDir() {
        final File d = new File(root, "cache");
        //noinspection ResultOfMethodCallIgnored
        d.mkdirs();
        return d;
    }

    public AssetManager getAssets() { return new AssetManager(); }

    public static class AssetManager {
        public InputStream open(String name) throws java.io.IOException {
            if (sAssetsRoot == null) throw new FileNotFoundException("未设置 assets 根目录：" + name);
            final File f = new File(sAssetsRoot, name);
            if (!f.isFile()) throw new FileNotFoundException(name);
            return new FileInputStream(f);
        }
    }
}
