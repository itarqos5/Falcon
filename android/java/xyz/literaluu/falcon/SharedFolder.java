package xyz.literaluu.falcon;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;

/**
 * The Falcon folder in shared storage: mods/, game/ (the downloaded game files) and minecraft/ (worlds, packs, settings). What was inside the app
 * before is copied there once. Mods and game files are then removed from the app; worlds are left where they were too, as a copy to go back to.
 * Sign-ins are never moved: any app that may read files could read them there.
 */
final class SharedFolder {
    /** The folder's path, or "" when it cannot be used (then everything stays inside the app). */
    static String prepare(File files, File folder) {
        File own = new File(files, ".local/share/Falcon");
        File moved = new File(files, "shared-moved");
        try {
            if (!folder.isDirectory() && !folder.mkdirs()) return "";
            new File(folder, ".nomedia").createNewFile();  // (the game's thousands of textures are not photos)
            new File(folder, "mods").mkdirs();
            if (!moved.exists()) {
                File mods = new File(own, "mods"), game = new File(own, "game"), worlds = new File(files, ".minecraft");
                copy(mods, new File(folder, "mods"));
                copy(game, new File(folder, "game"));
                copy(worlds, new File(folder, "minecraft"));
                moved.createNewFile();
                delete(mods);
                delete(game);
            }
            return folder.getAbsolutePath();
        } catch (IOException e) {
            return "";
        }
    }

    // A file already there is left alone: it is the player's.
    private static void copy(File from, File to) throws IOException {
        if (from.isDirectory()) {
            if (!to.isDirectory() && !to.mkdirs()) throw new IOException("no folder " + to);
            File[] children = from.listFiles();
            if (children == null) throw new IOException("cannot list " + from);
            for (File child : children) copy(child, new File(to, child.getName()));
        } else if (from.isFile() && !to.exists()) {
            File part = new File(to.getPath() + ".part");
            try (InputStream in = new FileInputStream(from); OutputStream out = new FileOutputStream(part)) {
                byte[] buffer = new byte[65536];
                for (int n = in.read(buffer); n > 0; n = in.read(buffer)) out.write(buffer, 0, n);
            }
            if (!part.renameTo(to)) throw new IOException("cannot write " + to);
        }
    }

    private static void delete(File file) {
        File[] children = file.listFiles();
        if (children != null) {
            for (File child : children) delete(child);
        }
        file.delete();
    }
}
