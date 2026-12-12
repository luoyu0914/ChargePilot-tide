import java.io.*;
import java.nio.charset.StandardCharsets;
import java.util.regex.Pattern;
import java.util.zip.CRC32;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/** Standalone, read-only APK reader. No Android framework classes are loaded. */
public final class AppLabels {
    private static final int MANIFEST_MAX = 2 << 20, TABLE_MAX = 32 << 20;
    private static final String ANDROID = "http://schemas.android.com/apk/res/android";
    private static final Pattern PACKAGE = Pattern.compile("[A-Za-z][A-Za-z0-9_]*(?:\\.[A-Za-z][A-Za-z0-9_]*)*");
    private static final String[] SPLITS = {"split_config.zh.apk", "split_config.zh_CN.apk",
        "split_config.zh-rCN.apk", "split_config.zh_Hans.apk"};

    private static void check(boolean ok) throws IOException {
        if (!ok) throw new IOException("invalid or unsupported APK");
    }
    private static int u16(byte[] b, int p) { return (b[p] & 255) | (b[p+1] & 255) << 8; }
    private static int i32(byte[] b, int p) { return u16(b, p) | u16(b, p+2) << 16; }

    // Bound ZipFile's central-directory parsing as well as the decompressed payloads.
    private static ZipFile open(File f) throws IOException {
        check(f.isFile());
        try (RandomAccessFile r = new RandomAccessFile(f, "r")) {
            long size = r.length();
            check(size >= 22 && size <= 0xffffffffL);
            byte[] tail = new byte[(int)Math.min(size, 65535+22)];
            r.seek(size-tail.length); r.readFully(tail);
            int p = tail.length-22;
            while (p >= 0 && !(i32(tail,p) == 0x06054b50 && p+22+u16(tail,p+20) == tail.length)) p--;
            check(p >= 0 && i32(tail,p+4) == 0 && u16(tail,p+8) == u16(tail,p+10)
                && u16(tail,p+10) < 65535);
            int n = i32(tail,p+12); long off = i32(tail,p+16) & 0xffffffffL;
            check(n >= 0 && n <= 8<<20 && off+n == size-tail.length+p);
        }
        return new ZipFile(f);
    }
    private static byte[] read(ZipFile z, String name, int limit) throws IOException {
        ZipEntry entry = z.getEntry(name);
        check(entry != null && entry.getSize() > 0 && entry.getSize() <= limit
            && entry.getCompressedSize() >= 0 && entry.getCompressedSize() <= limit+65536);
        byte[] bytes = new byte[(int)entry.getSize()];
        try (DataInputStream in = new DataInputStream(z.getInputStream(entry))) {
            in.readFully(bytes); check(in.read() == -1);
        }
        CRC32 crc = new CRC32(); crc.update(bytes); check(entry.getCrc() == crc.getValue());
        return bytes;
    }

    // Android ResChunk_header. All relative offsets are checked against their owning chunk.
    private static final class Chunk {
        final byte[] b; final int start, header, end, kind;
        Chunk(byte[] b, int p, int limit) throws IOException {
            check(p >= 0 && p <= limit-8); this.b = b; start = p;
            kind = u16(b,p); header = u16(b,p+2); int size = i32(b,p+4);
            check(header >= 8 && size >= header && size <= limit-p); end = p+size;
        }
        int pos(int off, int bytes) throws IOException {
            check(off >= 0 && bytes >= 0 && off <= end-start-bytes); return start+off;
        }
    }
    private static final class Pool {
        final Chunk c; final int count, base, limit; final boolean utf8;
        Pool(Chunk c) throws IOException {
            this.c = c; check(c.kind == 1 && c.header >= 28);
            byte[] b = c.b; int p = c.start;
            count = i32(b,p+8); int styles = i32(b,p+12);
            check(count >= 0 && styles >= 0 && (long)c.header+4L*(count+(long)styles) <= c.end-p);
            utf8 = (i32(b,p+16) & 256) != 0;
            base = c.pos(i32(b,p+20),0); int so = i32(b,p+24);
            limit = so == 0 ? c.end : c.pos(so,0);
            check(base >= p+c.header+4*(count+styles) && limit >= base);
        }
        String get(int index) throws IOException {
            check(index >= 0 && index < count);
            byte[] b = c.b; int off = i32(b,c.start+c.header+4*index);
            check(off >= 0 && off < limit-base); int p = base+off;
            if (utf8) {
                int chars = b[p++] & 255;
                if ((chars & 128) != 0) { check(p < limit); chars = ((chars & 127)<<8) | (b[p++] & 255); }
                check(p < limit); int n = b[p++] & 255;
                if ((n & 128) != 0) { check(p < limit); n = ((n & 127)<<8) | (b[p++] & 255); }
                check(n < limit-p && b[p+n] == 0);
                return chars > 1024 || n > 4096 ? "" : new String(b,p,n,StandardCharsets.UTF_8);
            }
            check(p <= limit-2); int n = u16(b,p); p += 2;
            if ((n & 32768) != 0) {
                check(p <= limit-2); n = (n & 32767)<<16 | u16(b,p); p += 2;
            }
            check((long)n*2+2 <= limit-p && u16(b,p+n*2) == 0);
            return n > 1024 ? "" : new String(b,p,n*2,StandardCharsets.UTF_16LE);
        }
    }
    private static final class Label {
        String text; int id, score;
    }
    private static Label manifest(byte[] b) throws IOException {
        Chunk root = new Chunk(b,0,b.length); check(root.kind == 3);
        Pool pool = null; int depth = 0, chunks = 0;
        for (int p = root.header; p < root.end;) {
            check(++chunks <= 65536); Chunk c = new Chunk(b,p,root.end); p = c.end;
            if (c.kind == 1) pool = new Pool(c);
            if (c.kind == 0x103) { check(depth > 0); depth--; }
            if (c.kind != 0x102) continue;
            check(pool != null && c.header >= 16); int e = c.pos(c.header,20);
            boolean bare = i32(b,e) == -1;
            if (depth == 0) check(bare && "manifest".equals(pool.get(i32(b,e+4))));
            if (depth++ != 1 || !bare || !"application".equals(pool.get(i32(b,e+4)))) continue;
            int off = u16(b,e+8), stride = u16(b,e+10), n = u16(b,e+12);
            check(off >= 20 && stride >= 20 && (long)off+(long)stride*n <= c.end-e);
            for (int i = 0; i < n; i++) {
                int a = e+off+i*stride, ns = i32(b,a);
                if (ns < 0 || !"label".equals(pool.get(i32(b,a+4))) || !ANDROID.equals(pool.get(ns))) continue;
                check(u16(b,a+12) == 8); int type = b[a+15] & 255, value = i32(b,a+16);
                Label label = new Label();
                if (type == 3) label.text = pool.get(value);
                else if (type == 1) label.id = value;
                return label;
            }
            break;
        }
        return new Label();
    }

    // Accept only neutral device qualifiers; do not accidentally choose e.g. a night/TV string.
    private static int locale(Chunk c) throws IOException {
        byte[] b = c.b; int p = c.start+20, size = i32(b,p);
        check(size >= 28 && size <= c.header-20);
        for (int i = 4; i < size; i++) {
            if (i >= 8 && i < 12 || i >= 36 && i < 40) continue;
            if (b[p+i] != 0) return 0;
        }
        boolean script = size >= 40 && i32(b,p+36) != 0;
        if (script && i32(b,p+36) != 0x736e6148) return 0; // Hans
        int lang = u16(b,p+8), country = u16(b,p+10);
        if (lang == 0 && country == 0 && !script) return 1;
        if (lang != ('z' | 'h'<<8)) return 0;
        if (country == ('C' | 'N'<<8)) return 4;
        return country == 0 ? (script ? 3 : 2) : 0;
    }
    private static int entryOffset(Chunk c, int index, int offsetsEnd) throws IOException {
        byte[] b = c.b; int p = c.start, n = i32(b,p+12), flags = b[p+9] & 255;
        check(n >= 0 && n <= 65536 && flags <= 2);
        int offsets = p+c.header;
        check(offsets <= offsetsEnd && n <= (offsetsEnd-offsets)/(flags == 2 ? 2 : 4));
        if (flags == 1) { // sparse: sorted (entry index, offset / 4) pairs
            int lo = 0, hi = n;
            while (lo < hi) {
                int mid = (lo+hi)>>>1, at = offsets+4*mid, idx = u16(b,at);
                if (idx == index) return u16(b,at+2)*4;
                if (idx < index) lo = mid+1; else hi = mid;
            }
            return -1;
        }
        if (index >= n) return -1;
        if (flags == 2) { int units = u16(b,offsets+2*index); return units == 65535 ? -1 : units*4; }
        return i32(b,offsets+4*index);
    }
    private static void table(byte[] b, int id, Label best) throws IOException {
        Chunk root = new Chunk(b,0,b.length); check(root.kind == 2 && root.header >= 12);
        Pool pool = null; int chunks = 0;
        for (int p = root.header; p < root.end;) {
            check(++chunks <= 65536); Chunk pkg = new Chunk(b,p,root.end); p = pkg.end;
            if (pkg.kind == 1) pool = new Pool(pkg);
            if (pkg.kind != 0x200) continue;
            check(pkg.header >= 284 && pool != null);
            if (i32(b,pkg.start+8) != (id>>>24)) continue;
            int typeOffset = pkg.header >= 288 ? i32(b,pkg.start+284) : 0;
            for (int j = pkg.start+pkg.header; j < pkg.end;) {
                check(++chunks <= 65536); Chunk c = new Chunk(b,j,pkg.end); j = c.end;
                if (c.kind != 0x201) continue;
                check(c.header >= 48);
                if ((b[c.start+8] & 255)+typeOffset != ((id>>>16)&255)) continue;
                int rank = locale(c); if (rank <= best.score) continue;
                int entries = c.pos(i32(b,c.start+16),0), off = entryOffset(c,id & 65535,entries);
                if (off == -1) continue;
                check(off >= 0 && off <= c.end-entries-8);
                int e = entries+off, flags = u16(b,e+2), type, data;
                if ((flags & 1) != 0) continue; // complex bag, not a simple string
                if ((flags & 8) != 0) { type = flags>>>8; data = i32(b,e+4); } // compact entry
                else {
                    int size = u16(b,e); check(size >= 8 && size <= c.end-e-8);
                    int v = e+size; check(u16(b,v) == 8); type = b[v+3] & 255; data = i32(b,v+4);
                }
                if (type != 3) continue;
                String s = clean(pool.get(data));
                if (!s.isEmpty()) { best.text = s; best.score = rank; }
                if (best.score == 4) return;
            }
        }
    }
    private static String clean(String s) {
        StringBuilder out = new StringBuilder();
        for (int i = 0; i < s.length();) {
            int cp = s.codePointAt(i); i += Character.charCount(cp);
            if (Character.getType(cp) == Character.FORMAT || Character.isISOControl(cp) || cp == 0x2028 || cp == 0x2029) cp = ' ';
            if (out.length()+Character.charCount(cp) > 160) break;
            out.appendCodePoint(cp);
        }
        return out.toString().trim();
    }
    private static String label(File apk) throws IOException {
        Label best;
        try (ZipFile z = open(apk)) {
            best = manifest(read(z,"AndroidManifest.xml",MANIFEST_MAX));
            if (best.text != null) return clean(best.text);
            if (best.id == 0) return null;
            try { table(read(z,"resources.arsc",TABLE_MAX),best.id,best); } catch (IOException ignored) {}
        }
        if (apk.getName().equals("base.apk")) for (String name : SPLITS) {
            if (best.score == 4) break;
            File split = new File(apk.getParentFile(),name);
            if (!split.isFile()) continue;
            try (ZipFile z = open(split)) {
                table(read(z,"resources.arsc",TABLE_MAX),best.id,best);
            } catch (IOException | SecurityException ignored) { /* independent optional split */ }
        }
        return best.text;
    }
    private static void line(String s, Writer out) throws IOException {
        if (!s.startsWith("package:/")) return;
        int eq = s.lastIndexOf('='); if (eq < 9) return;
        String pkg = s.substring(eq+1), path = s.substring(8,eq);
        if (pkg.length() > 255 || !PACKAGE.matcher(pkg).matches() || !path.endsWith(".apk")) return;
        for (int i = 0; i < path.length(); i++) if (Character.isISOControl(path.charAt(i))) return;
        String name;
        try { name = label(new File(path)); } catch (IOException | RuntimeException badApk) { return; }
        if (name != null && !name.isEmpty()) { out.write(pkg); out.write('\t'); out.write(name); out.write('\n'); }
    }
    public static void main(String[] args) throws IOException {
        Reader in = new BufferedReader(new InputStreamReader(System.in,StandardCharsets.UTF_8));
        Writer out = new BufferedWriter(new OutputStreamWriter(System.out,StandardCharsets.UTF_8));
        StringBuilder s = new StringBuilder(); boolean overflow = false;
        for (;;) {
            int ch = in.read();
            if (ch == '\n' || ch == -1) {
                if (!overflow) {
                    int n = s.length(); if (n > 0 && s.charAt(n-1) == '\r') s.setLength(n-1);
                    line(s.toString(),out);
                }
                if (ch == -1) break;
                s.setLength(0); overflow = false;
            } else if (s.length() < 8192) s.append((char)ch); else overflow = true;
        }
        out.write(".\n"); out.flush();
    }
}
