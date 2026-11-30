// CUDA fatbin tool for the GRB fix.
//   java FatbinPtx.java <fatbin.bin|dll> <outPrefix>
// Finds every fatbin (magic 0xBA55ED50) in the file, lists its entries and writes each PTX entry
// (LZ4-decompressed when flag 0x2000 is set) as <outPrefix>_<fatbin>.ptx, plus <outPrefix>_<fatbin>_fixed.ptx
// with the fix applied: "cvta.SPACE.uNN %r, symbol;" (rejected by today's ptxas: "Argument 1 of instruction
// 'cvt': must be register") -> "mov.uNN %r, symbol; cvta.SPACE.uNN %r, %r;" (same result, register operand).
import java.nio.*;
import java.nio.file.*;
import java.util.regex.*;

public class FatbinPtx {
  static final Pattern CVTA_SYM = Pattern.compile("cvta\\.(global|shared|const|local)\\.(u32|u64)\\s+(%\\w+),\\s*([A-Za-z_$][\\w$]*)\\s*;");

  public static String fix(String ptx, int[] count) {
    Matcher m = CVTA_SYM.matcher(ptx);
    StringBuilder sb = new StringBuilder();
    while (m.find()) {
      count[0]++;
      String sp = m.group(1), w = m.group(2), r = m.group(3), sym = m.group(4);
      m.appendReplacement(sb, Matcher.quoteReplacement("mov." + w + " " + r + ", " + sym + "; cvta." + sp + "." + w + " " + r + ", " + r + ";"));
    }
    m.appendTail(sb);
    return sb.toString();
  }

  // patch <in.dll> <out.dll>: every fatbin whose PTX needs the fix is rewritten in place as a fatbin with
  // a single (LZ4-compressed) PTX entry; the old SASS entries (sm_30..sm_52) are dropped, the rest zeroed.
  static void patch(String in, String out) throws Exception {
    byte[] b = Files.readAllBytes(Path.of(in));
    ByteBuffer bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
    int patched = 0, fixes = 0;
    for (int base = 0; base + 16 <= b.length; base += 4) {
      if (bb.getInt(base) != 0xBA55ED50) continue;
      long total = bb.getLong(base + 8);
      if (total <= 0 || base + 16 + total > b.length) continue;
      int p = base + 16;
      while (p < base + 16 + total) {
        int kind = bb.getShort(p) & 0xffff, hdr = bb.getInt(p + 4);
        long size = bb.getLong(p + 8);
        int eflags = bb.getInt(p + 0x28);
        if (kind == 1) {
          byte[] raw = (eflags & 0x2000) != 0 ? lz4(b, p + hdr, (int) size, bb.getInt(p + 0x38))
                                              : java.util.Arrays.copyOfRange(b, p + hdr, (int) (p + hdr + size));
          String ptx = new String(raw, "ISO-8859-1");
          int[] n = {0};
          String fixed = fix(ptx, n);
          if (n[0] > 0) {
            byte[] text = fixed.getBytes("ISO-8859-1");
            byte[] comp = lz4compress(text);
            if (!java.util.Arrays.equals(lz4(comp, 0, comp.length, text.length), text)) throw new Exception("LZ4 round trip failed");
            int padded = (comp.length + 7) & ~7;
            int need = 16 + hdr + padded;
            if (need > 16 + total) throw new Exception("fatbin @" + Integer.toHexString(base) + " does not fit");
            byte[] eh = java.util.Arrays.copyOfRange(b, p, p + hdr);
            ByteBuffer e = ByteBuffer.wrap(eh).order(ByteOrder.LITTLE_ENDIAN);
            e.putLong(8, padded); e.putInt(0x10, comp.length); e.putInt(0x28, eflags | 0x2000); e.putLong(0x38, text.length);
            java.util.Arrays.fill(b, base + 16, (int) (base + 16 + total), (byte) 0);
            bb.putLong(base + 8, hdr + padded);
            System.arraycopy(eh, 0, b, base + 16, hdr);
            System.arraycopy(comp, 0, b, base + 16 + hdr, comp.length);
            System.out.printf("fatbin @%x: %d fixes, %d -> %d bytes%n", base, n[0], 16 + total, need);
            patched++; fixes += n[0];
            break;
          }
        }
        p += hdr + size;
      }
      base += (int) (16 + total) - 4;
    }
    Files.write(Path.of(out), b);
    System.out.printf("patched %d fatbins, %d fixes -> %s%n", patched, fixes, out);
  }

  // Greedy LZ4 block compressor (standard format: last 5 bytes literal, last match ends >= 12 bytes before the end).
  static byte[] lz4compress(byte[] in) {
    java.io.ByteArrayOutputStream o = new java.io.ByteArrayOutputStream(in.length / 2);
    int n = in.length, anchor = 0, ip = 0, limit = n - 12;
    int[] table = new int[1 << 16]; java.util.Arrays.fill(table, -1);
    while (ip < limit) {
      int h = ((in[ip] & 0xff) | (in[ip + 1] & 0xff) << 8 | (in[ip + 2] & 0xff) << 16 | (in[ip + 3] & 0xff) << 24) * -1640531535 >>> 16;
      int ref = table[h]; table[h] = ip;
      if (ref >= 0 && ip - ref <= 65535 && in[ref] == in[ip] && in[ref + 1] == in[ip + 1] && in[ref + 2] == in[ip + 2] && in[ref + 3] == in[ip + 3]) {
        int ml = 4;
        while (ip + ml < n - 5 && in[ref + ml] == in[ip + ml]) ml++;
        emit(o, in, anchor, ip - anchor, ip - ref, ml);
        ip += ml; anchor = ip;
      } else ip++;
    }
    emit(o, in, anchor, n - anchor, 0, 0);
    return o.toByteArray();
  }
  static void emit(java.io.ByteArrayOutputStream o, byte[] in, int lit, int litLen, int off, int ml) {
    int mlc = ml == 0 ? 0 : ml - 4;
    o.write((Math.min(litLen, 15) << 4) | Math.min(mlc, 15));
    if (litLen >= 15) { int r = litLen - 15; while (r >= 255) { o.write(255); r -= 255; } o.write(r); }
    o.write(in, lit, litLen);
    if (ml == 0) return;
    o.write(off & 0xff); o.write(off >>> 8);
    if (mlc >= 15) { int r = mlc - 15; while (r >= 255) { o.write(255); r -= 255; } o.write(r); }
  }

  public static void main(String[] a) throws Exception {
    if (a[0].equals("patch")) { patch(a[1], a[2]); return; }
    byte[] b = Files.readAllBytes(Path.of(a[0]));
    ByteBuffer bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
    int fb = 0;
    for (int base = 0; base + 16 <= b.length; base += 4) {
      if (bb.getInt(base) != 0xBA55ED50) continue;
      long total = bb.getLong(base + 8);
      if (total <= 0 || base + 16 + total > b.length) continue;
      int p = base + 16, i = 0;
      while (p < base + 16 + total) {
        int kind = bb.getShort(p) & 0xffff;
        int hdr = bb.getInt(p + 4);
        long size = bb.getLong(p + 8);
        int arch = bb.getInt(p + 0x1c);
        int eflags = bb.getInt(p + 0x28);
        if (kind == 1) {
          byte[] raw;
          if ((eflags & 0x2000) != 0) raw = lz4(b, p + hdr, (int) size, bb.getInt(p + 0x38));
          else raw = java.util.Arrays.copyOfRange(b, p + hdr, (int) (p + hdr + size));
          String ptx = new String(raw, "ISO-8859-1");
          int z = ptx.indexOf('\0'); if (z >= 0) ptx = ptx.substring(0, z);
          int[] n = {0};
          String fixed = fix(ptx, n);
          System.out.printf("fatbin %d @%x entry %d PTX sm_%d flags=%x %d bytes, cvta-symbol fixes: %d%n", fb, base, i, arch, eflags, ptx.length(), n[0]);
          Files.writeString(Path.of(a[1] + "_" + fb + ".ptx"), ptx, java.nio.charset.StandardCharsets.ISO_8859_1);
          Files.writeString(Path.of(a[1] + "_" + fb + "_fixed.ptx"), fixed, java.nio.charset.StandardCharsets.ISO_8859_1);
        }
        p += hdr + size; i++;
      }
      fb++;
      base += (int) (16 + total) - 4;
    }
  }

  // LZ4 block decoder (fatbin entry compression, flag 0x2000).
  static byte[] lz4(byte[] in, int off, int len, int usize) {
    byte[] o = new byte[usize];
    int ip = off, end = off + len, op = 0;
    while (ip < end && op < usize) {
      int tok = in[ip++] & 0xff;
      int lit = tok >>> 4;
      if (lit == 15) { int x; do { x = in[ip++] & 0xff; lit += x; } while (x == 255); }
      for (int k = 0; k < lit && op < usize; k++) o[op++] = in[ip++];
      if (ip >= end || op >= usize) break;
      int moff = (in[ip] & 0xff) | ((in[ip + 1] & 0xff) << 8); ip += 2;
      int ml = (tok & 15);
      if (ml == 15) { int x; do { x = in[ip++] & 0xff; ml += x; } while (x == 255); }
      ml += 4;
      for (int k = 0; k < ml && op < usize; k++, op++) o[op] = o[op - moff];
    }
    return op == usize ? o : java.util.Arrays.copyOf(o, op);
  }
}
