package org.tw2005;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/* The game partition of an Original Xbox disc image (XDVDFS), read and
 * unpacked. No Android classes, so it also runs on a PC:
 *   java DiscImage.java <image> <folder> */
public final class DiscImage {
    /** The file that makes an unpacked folder a game; written last. */
    public static final String MAIN_FILE = "default.xbe";

    /** Why an image was refused. */
    public enum Problem { PS2, NOT_XBOX, NO_GAME, DAMAGED }

    public static final class DiscException extends IOException {
        public final Problem problem;

        DiscException(Problem problem, String detail) {
            super(detail);
            this.problem = problem;
        }
    }

    public interface Progress {
        /** Between blocks; false stops the copy. */
        boolean at(long done, long total, String file);
    }

    static final class Entry {
        final String path;
        final long at, size;

        Entry(String path, long at, long size) {
            this.path = path;
            this.at = at;
            this.size = size;
        }
    }

    private static final int SECTOR = 2048;
    private static final byte[] MAGIC = "MICROSOFT*XBOX*MEDIA".getBytes(StandardCharsets.US_ASCII);
    // Where the game partition starts: an .xiso has only that; a full image
    // has the video partition before it.
    private static final long[] STARTS = {0, 0x18300000L, 0x0FD90000L, 0x02080000L};
    private static final int BLOCK = 4 << 20;
    private static final int MAX_DIRECTORY = 16 << 20, MAX_FILES = 100000;

    private final FileChannel in;
    private final long base, length;
    private final List<Entry> files = new ArrayList<>();
    private Entry main;

    public DiscImage(FileChannel in) throws IOException {
        this.in = in;
        length = in.size();
        long start = -1;
        ByteBuffer head = null;
        for (long s : STARTS) {
            if (s + 33L * SECTOR > length) continue;
            ByteBuffer b = read(s + 32L * SECTOR, SECTOR);
            if (matches(b, 0, MAGIC) && matches(b, SECTOR - MAGIC.length, MAGIC)) {
                start = s;
                head = b;
                break;
            }
        }
        if (head == null) throw new DiscException(isPs2() ? Problem.PS2 : Problem.NOT_XBOX, "no Xbox partition");
        base = start;
        list(unsigned(head.getInt(20)), unsigned(head.getInt(24)));
        for (Entry e : files)
            if (e.path.equalsIgnoreCase(MAIN_FILE)) main = e;
        if (main == null) throw new DiscException(Problem.NO_GAME, "no " + MAIN_FILE);
        files.remove(main);
        // In disc order, the one that marks it complete at the end.
        files.sort((a, b) -> Long.compare(a.at, b.at));
        files.add(main);
    }

    public int fileCount() { return files.size(); }

    public long totalBytes() {
        long n = 0;
        for (Entry e : files) n += e.size;
        return n;
    }

    /** What unpack() still has to write into this folder. */
    public long missingBytes(File folder) {
        long n = 0;
        for (Entry e : files)
            if (!present(folder, e)) n += e.size;
        return n;
    }

    /** FNV-1a of default.xbe, as src/main.cpp computes it. */
    public long mainFileHash() throws IOException {
        long h = 0xCBF29CE484222325L;
        for (long at = 0; at < main.size; at += BLOCK) {
            ByteBuffer b = read(main.at + at, (int) Math.min(BLOCK, main.size - at));
            while (b.hasRemaining()) h = (h ^ (b.get() & 0xFF)) * 0x100000001B3L;
        }
        return h;
    }

    /** Copies every file not there yet. False if progress stopped it: what
     *  was copied stays, and the next call goes on from there. */
    public boolean unpack(File folder, Progress progress) throws IOException {
        final long total = totalBytes();
        long done = 0;
        ByteBuffer block = ByteBuffer.allocateDirect(BLOCK);
        for (Entry e : files) {
            if (!progress.at(done, total, e.path)) return false;
            if (present(folder, e)) {
                done += e.size;
                continue;
            }
            File out = new File(folder, e.path);
            File parent = out.getParentFile();
            if (!parent.isDirectory() && !parent.mkdirs()) throw new IOException("cannot create " + parent);
            File part = new File(parent, out.getName() + ".part");
            try (FileOutputStream f = new FileOutputStream(part); FileChannel c = f.getChannel()) {
                for (long at = 0; at < e.size;) {
                    block.clear();
                    block.limit((int) Math.min(BLOCK, e.size - at));
                    fill(block, e.at + at);
                    block.flip();
                    at += block.limit();
                    done += block.limit();
                    while (block.hasRemaining()) c.write(block);
                    if (!progress.at(done, total, e.path)) {
                        c.close();
                        part.delete();
                        return false;
                    }
                }
                if (e == main) f.getFD().sync();
            } catch (IOException x) {
                part.delete();
                throw x;
            }
            if (out.exists() && !out.delete() || !part.renameTo(out)) throw new IOException("cannot write " + out);
        }
        return true;
    }

    private static boolean present(File folder, Entry e) {
        File f = new File(folder, e.path);
        return f.isFile() && f.length() == e.size;
    }

    // A directory is a binary tree of entries: left and right child (in
    // 4-byte units from the directory's start), sector, size, attributes,
    // name length, name.
    private void list(long rootSector, long rootSize) throws IOException {
        ArrayDeque<Object[]> dirs = new ArrayDeque<>();
        Set<Long> seenDirs = new HashSet<>();
        dirs.add(new Object[] {"", rootSector, rootSize});
        while (!dirs.isEmpty()) {
            Object[] d = dirs.remove();
            String prefix = (String) d[0];
            long sector = (Long) d[1], size = (Long) d[2];
            if (size == 0) continue;
            if (size > MAX_DIRECTORY || !seenDirs.add(sector)) throw damaged("directory " + prefix);
            ByteBuffer b = read(base + sector * SECTOR, (int) size);
            ArrayDeque<Integer> todo = new ArrayDeque<>();
            Set<Integer> seen = new HashSet<>();
            todo.add(0);
            while (!todo.isEmpty()) {
                int at = todo.remove();
                if (at + 14 > size || !seen.add(at)) throw damaged("directory " + prefix);
                int left = b.getShort(at) & 0xFFFF, right = b.getShort(at + 2) & 0xFFFF;
                if (left == 0xFFFF) continue;   // padding: an empty directory
                if (left != 0) todo.add(left * 4);
                if (right != 0 && right != 0xFFFF) todo.add(right * 4);
                long first = unsigned(b.getInt(at + 4)), bytes = unsigned(b.getInt(at + 8));
                boolean folder = (b.get(at + 12) & 0x10) != 0;
                int n = b.get(at + 13) & 0xFF;
                if (n == 0 || at + 14 + n > size) throw damaged("name in " + prefix);
                byte[] raw = new byte[n];
                for (int i = 0; i < n; i++) raw[i] = b.get(at + 14 + i);
                String name = new String(raw, StandardCharsets.ISO_8859_1);
                // A name is one path element: nothing may land outside.
                if (name.equals(".") || name.equals("..") || name.indexOf('/') >= 0 || name.indexOf('\\') >= 0
                        || name.indexOf('\0') >= 0) throw damaged("name in " + prefix);
                if (folder) {
                    dirs.add(new Object[] {prefix + name + "/", first, bytes});
                } else {
                    long start = base + first * SECTOR;
                    if (start + bytes > length) throw damaged(prefix + name + " is cut off");
                    files.add(new Entry(prefix + name, start, bytes));
                    if (files.size() > MAX_FILES) throw damaged("too many files");
                }
            }
        }
    }

    private boolean isPs2() throws IOException {
        if (length < 17L * SECTOR) return false;
        ByteBuffer b = read(16L * SECTOR, SECTOR);
        return matches(b, 1, "CD001".getBytes(StandardCharsets.US_ASCII))
                && matches(b, 8, "PLAYSTATION".getBytes(StandardCharsets.US_ASCII));
    }

    private ByteBuffer read(long at, int n) throws IOException {
        if (at < 0 || at + n > length) throw damaged("cut off");
        ByteBuffer b = ByteBuffer.allocate(n).order(ByteOrder.LITTLE_ENDIAN);
        fill(b, at);
        b.flip();
        return b;
    }

    private void fill(ByteBuffer b, long at) throws IOException {
        while (b.hasRemaining()) {
            int n = in.read(b, at);
            if (n <= 0) throw damaged("cut off");
            at += n;
        }
    }

    private static boolean matches(ByteBuffer b, int at, byte[] want) {
        for (int i = 0; i < want.length; i++)
            if (b.get(at + i) != want[i]) return false;
        return true;
    }

    private static long unsigned(int v) { return v & 0xFFFFFFFFL; }

    private static DiscException damaged(String what) { return new DiscException(Problem.DAMAGED, what); }

    public static void main(String[] a) throws IOException {
        try (java.io.FileInputStream f = new java.io.FileInputStream(a[0])) {
            DiscImage d = new DiscImage(f.getChannel());
            System.out.printf("%d files, %d bytes, default.xbe %016X%n", d.fileCount(), d.totalBytes(), d.mainFileHash());
            if (a.length < 2) return;
            final long stopAt = a.length > 2 ? Long.parseLong(a[2]) : Long.MAX_VALUE;
            System.out.println("to write " + d.missingBytes(new File(a[1])));
            System.out.println(d.unpack(new File(a[1]), (done, total, name) -> done < stopAt) ? "done" : "stopped");
        } catch (DiscException e) {
            System.out.println(e.problem + ": " + e.getMessage());
        }
    }
}