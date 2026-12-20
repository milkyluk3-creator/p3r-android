package dev.nxnative.android;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.Context;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/**
 * P3R-Android (Lenovo TB710FU build): the problem report that Share log sends (StartCover.share). One zip, &lt;log name&gt;.report.zip beside the logs (LogProvider):
 * report.txt first, the run's whole log, the game-stopped digest when there is one, and the pictures of the player's marks (SoloMenu Mark a problem: logs/marks/).
 * report.txt reads the log back: how the run ended (Android's exit record for a finished run), the findings that point at a fix, each mark with the frame drops of the
 * 30 s before it, every frame over 50 ms by its cause, memory, the texture cache and swap (textures made again over all-zero storage: black ones), the settings and the
 * warnings, counted. No Android classes but the exit record: the rest is plain parsing.
 */
public final class P3RReport {
    private P3RReport() {}

    static final String SUFFIX = ".report.zip";
    static final double LONG_MS = 50;

    /** One frame over LONG_MS: its time, length and cause */
    static final class Drop { double t, ms, pool, major, imgMade, imgAlloc, imgFirst, imgSwap; String cause; long frame; int line; Drop(long f, double t, double ms, String c) { frame = f; this.t = t; this.ms = ms; cause = c; } }
    /** What was happening near a drop: a line of the log that names one of these, by its line number */
    static final String[][] EVENTS = {{"burst of", "a burst of new memory pools (menu, scene change)"}, {"finalized pool", "pools freed by the game"}, {"[movie]", "a cutscene playing"},
            {"texture swap:", "texture swap"}, {"pipeline cache", "shader cache save"}, {"give-backs", "pool give-backs"}, {"is not in the shader library", "a shader missing"},
            {"RAM under the reserve", "RAM under the reserve"}, {"[mark]", "your mark"}, {"audio: the output device changed", "Android's media services restarting"},
            {"placed when the GPU", "pools set up"}, {"[RED]", "a warning"}, {"lifecycle", "the app paused or resumed"}};
    /** One mark: its line's label, time, frame and the state lines the host logged for it */
    static final class Mark { String label; double t = -1; long frame; final List<String> lines = new ArrayList<>(); String png; }
    /**
     * 1.1.3.35: the menu's "Test: find over-bright pixels" (DM_VK_NANSCAN big=1000, and DM_VK_TEX_STATS of the two character base materials that read the volumetric lightmap,
     * README "Over-bright scene"): the passes that wrote texels over 1000 or NaN, each input of those materials with the largest value it held (the hot one first), what the
     * scan of the frame after each Mark saw, and storage the dirty tracker missed. Nothing when the test was off
     */
    static final class BrightTest {
        private static final Pattern PASS = Pattern.compile("NaN scan: frame (\\d+) pass (\\d+): (\\d+) NaN \\+ (\\d+) infinite texels in serial (\\d+) \\(format (\\S+) (\\d+x\\d+) level (\\d+) layer (\\d+)\\).*?vertex/fragment ?(\\S*)");
        private static final Pattern DESC = Pattern.compile("tex stats: fragment ([0-9a-f]{16}) input binding (\\d+) dim (\\S+) texture ID (-?\\d+) sampler (-?\\d+): (.*)$");
        private static final Pattern STAT = Pattern.compile("tex stats: frame (\\d+) fragment ([0-9a-f]{16}) binding (-?\\d+) texture ID (-?\\d+) serial (\\d+) \\(format (\\S+) (\\S+) level 0 layer (\\d+)\\): (\\d+) texels; "
                + "above 1/1024 x ([\\d.]+)% y ([\\d.]+)% z ([\\d.]+)% w ([\\d.]+)%; max x (\\S+) y (\\S+) z (\\S+) w (\\S+); (\\d+) NaN \\+ (\\d+) infinite");
        static final class In { String key, desc = ""; long serial, maxFrame = -1, nanInf; int n; final double[] mx = {0, 0, 0, 0}; double top = -1; final double[] nz = new double[4];
            final List<long[]> at = new ArrayList<>(); final List<double[]> val = new ArrayList<>(); }
        final Map<String, In> ins = new LinkedHashMap<>(); final Map<String, String> descs = new LinkedHashMap<>();
        final List<String> passes = new ArrayList<>(), missed = new ArrayList<>(); int passN, missedN; long passFirst = -1; boolean any;
        private static double num(String v) { v = v.toLowerCase(Locale.ROOT); if (v.contains("nan")) return Double.NaN; if (v.contains("inf")) return Double.POSITIVE_INFINITY;
            try { return Double.parseDouble(v); } catch (NumberFormatException e) { return 0; } }
        // 1.1.3.39: a Mark's capture (vka_nanscan.c vka_texstats_mark): the scene's main pass, each draw once per fragment shader, its inputs' largest values
        private static final Pattern MCW = Pattern.compile("mark capture: frames (\\d+)-(\\d+):"), MCD = Pattern.compile("mark capture: frame (\\d+), a draw in a (\\d+)-target pass: vertex ([0-9a-f]{16}) fragment ([0-9a-f]{16}), (indices|vertices) (-?\\d+), instances (-?\\d+)"),
                MCZ = Pattern.compile("depth test (\\d+) write (\\d+) func (\\d+).*?depth target (.*)$"), MCDO = Pattern.compile("mark capture: frame (\\d+), a depth-only draw: vertex ([0-9a-f]{16}).*?(indices|vertices) (-?\\d+), instances (-?\\d+); depth test (\\d+) write (\\d+) func (\\d+), stencil (\\d+); depth target (.*)$"),
                IMG = Pattern.compile("image of serial (\\d+)");
        static final String[] ZF = {"?", "NEVER", "LESS", "EQUAL", "LEQUAL", "GREATER", "NOTEQUAL", "GEQUAL", "ALWAYS"};
        static String zf(String n) { try { int i = Integer.parseInt(n); return i >= 0 && i < ZF.length ? ZF[i] : n; } catch (NumberFormatException e) { return n; } }
        final List<String[]> mcDepthOnly = new ArrayList<>(); final Map<String, String[]> mcDrawZ = new LinkedHashMap<>();
        static final class Cin { String fs, what; long frame; int bind; double[] mx; double nzMax; long naninf; }
        final List<long[]> mcWin = new ArrayList<>(); final List<String[]> mcDraws = new ArrayList<>(); final List<Cin> mcIns = new ArrayList<>(); final Map<String, String> mcDesc = new LinkedHashMap<>();
        private boolean inCapture(long fr) { for (long[] w : mcWin) if (fr >= w[0] && fr <= w[1]) return true; return false; }
        int mpPasses, mpPictures; final java.util.Set<String> mpFrames = new java.util.LinkedHashSet<>();   // 1.1.3.41: a Mark's pass pictures
        void line(String s) {
            if (s.contains("mark pass #")) { mpPasses++; return; }
            if (s.contains("mark picture #")) { if (s.contains(": pass #")) mpPictures++; return; }
            if (s.contains("mark pictures: frame ")) { int i = s.indexOf("mark pictures: frame ") + 21, j = s.indexOf(':', i); if (j > i) mpFrames.add(s.substring(i, j)); return; }
            if (!s.contains("NaN scan:") && !s.contains("tex stats:") && !s.contains("mark capture:")) return;
            Matcher m;
            if ((m = MCW.matcher(s)).find()) { mcWin.add(new long[] {Long.parseLong(m.group(1)), Long.parseLong(m.group(2))}); return; }
            if ((m = MCD.matcher(s)).find()) { if (mcDraws.size() < 400) mcDraws.add(new String[] {m.group(1), m.group(3), m.group(4), m.group(5), m.group(6), m.group(7)});
                Matcher z = MCZ.matcher(s); if (z.find()) { Matcher im = IMG.matcher(z.group(4)); mcDrawZ.put(m.group(1) + "/" + m.group(4), new String[] {z.group(1), z.group(2), z.group(3), im.find() ? im.group(1) : "none", clip(z.group(4), 160)}); }
                return; }
            if ((m = MCDO.matcher(s)).find()) { Matcher im = IMG.matcher(m.group(10)); if (mcDepthOnly.size() < 200) mcDepthOnly.add(new String[] {m.group(1), m.group(2), m.group(3), m.group(4), m.group(5), m.group(6), m.group(7), m.group(8), im.find() ? im.group(1) : "none", clip(m.group(10), 160)}); return; }
            if (s.contains("mark capture:")) return;
            if (!mcWin.isEmpty() && (m = DESC.matcher(s)).find() && !m.group(1).startsWith("f245be5a") && !m.group(1).startsWith("83c449fe")) { mcDesc.put(m.group(1) + "/" + m.group(2), clip(m.group(6), 200)); descs.put(m.group(1) + "/" + m.group(2), clip(m.group(6), 230)); return; }
            if (!mcWin.isEmpty() && (m = STAT.matcher(s)).find() && inCapture(Long.parseLong(m.group(1)))) {
                Cin c = new Cin(); c.frame = Long.parseLong(m.group(1)); c.fs = m.group(2); c.bind = Integer.parseInt(m.group(3));
                c.what = "format " + m.group(6) + " " + m.group(7) + " serial " + m.group(5);
                c.mx = new double[] {num(m.group(14)), num(m.group(15)), num(m.group(16)), num(m.group(17))};
                for (int k = 0; k < 3; k++) c.nzMax = Math.max(c.nzMax, Double.parseDouble(m.group(10 + k)));   // (red, green, blue: an empty texture often reads alpha 1)
                c.naninf = Long.parseLong(m.group(18)) + Long.parseLong(m.group(19));
                if (mcIns.size() < 4000) mcIns.add(c); return; }
            if ((m = PASS.matcher(s)).find()) { any = true; passN++; long fr = Long.parseLong(m.group(1)); if (passFirst < 0) passFirst = fr;
                if (passes.size() < 8) passes.add(String.format(Locale.ROOT, "frame %s pass %s: %s NaN + %s over 1000 in serial %s (format %s %s level %s layer %s); first draws' vertex/fragment %s",
                        m.group(1), m.group(2), m.group(3), m.group(4), m.group(5), m.group(6), m.group(7), m.group(8), m.group(9), m.group(10))); return; }
            if (s.contains("changed since its upload")) { if (s.contains("MISSED")) { any = true; missedN++; if (missed.size() < 4) missed.add(clip(s.substring(s.indexOf("texture ID")), 260)); } return; }
            if ((m = DESC.matcher(s)).find()) { descs.put(m.group(1) + "/" + m.group(2), clip(m.group(6), 230)); return; }
            if (!(m = STAT.matcher(s)).find()) return;
            any = true;
            String key = m.group(2).substring(0, 8) + " binding " + m.group(3) + " format " + m.group(6) + " " + m.group(7) + (m.group(8).equals("0") ? "" : " layer " + m.group(8));
            In in = ins.computeIfAbsent(key, k -> { In x = new In(); x.key = k; return x; });
            long fr = Long.parseLong(m.group(1)); double[] v = {num(m.group(14)), num(m.group(15)), num(m.group(16)), num(m.group(17))};
            in.n++; in.serial = Long.parseLong(m.group(5)); in.nanInf += Long.parseLong(m.group(18)) + Long.parseLong(m.group(19));
            String d = descs.get(m.group(2) + "/" + m.group(3)); if (d != null) in.desc = d;
            double top = 0; for (int c = 0; c < 4; c++) { if (!(v[c] <= in.mx[c])) in.mx[c] = v[c]; top = Math.max(top, Double.isNaN(v[c]) ? Double.POSITIVE_INFINITY : v[c]); in.nz[c] = Math.max(in.nz[c], Double.parseDouble(m.group(10 + c))); }
            if (top > in.top) { in.top = top; in.maxFrame = fr; }
            if (in.at.size() < 600) { in.at.add(new long[] {fr}); in.val.add(v); }
        }
        private static String vals(double[] v) { return String.format(Locale.ROOT, "%.4g / %.4g / %.4g / %.4g", v[0], v[1], v[2], v[3]); }
        void writeCapture(StringBuilder b) {
            if (mcDraws.isEmpty()) return;
            b.append("\nMARK CAPTURE (the frame after each Mark: the scene's main pass, each draw once per fragment shader, the textures it read)\n-------------------------------------------------------------------------------------------------------\n");
            {   // 1.1.3.40: the depth match: what the depth-only pass wrote into, and how the main pass tested against it
                Map<String, Integer> fo = new LinkedHashMap<>(), fm = new LinkedHashMap<>(); java.util.Set<String> io = new java.util.LinkedHashSet<>(), imm = new java.util.LinkedHashSet<>(); String to = "", tm = "";
                for (String[] d : mcDepthOnly) { fo.merge(zf(d[7]) + (d[6].equals("1") ? " writing" : " not writing"), 1, Integer::sum); io.add(d[8]); if (to.isEmpty()) to = d[9]; }
                for (String[] z : mcDrawZ.values()) { fm.merge((z[0].equals("1") ? zf(z[2]) : "no test") + (z[1].equals("1") ? " writing" : " not writing"), 1, Integer::sum); imm.add(z[3]); if (tm.isEmpty()) tm = z[4]; }
                b.append("Depth-only pass: ").append(mcDepthOnly.size()).append(" draws logged ").append(fo).append(", depth images ").append(io).append('\n');
                if (!to.isEmpty()) b.append("    first depth target: ").append(to).append('\n');
                b.append("Main pass: ").append(mcDrawZ.size()).append(" draws ").append(fm).append(", depth images ").append(imm).append('\n');
                if (!tm.isEmpty()) b.append("    first depth target: ").append(tm).append('\n');
                java.util.Set<String> both = new java.util.LinkedHashSet<>(io); both.retainAll(imm);
                b.append("    the two passes share a depth image: ").append(io.isEmpty() || imm.isEmpty() ? "unknown" : both.isEmpty() ? "NO (the main pass tests against another image)" : "yes " + both).append('\n');
            }
            Map<String, Integer> zeroUse = new LinkedHashMap<>(); int drawsWithZero = 0, drawsWithBad = 0;
            for (String[] d : mcDraws) {
                long fr = Long.parseLong(d[0]); List<Cin> mine = new ArrayList<>();
                for (Cin c : mcIns) if (c.fs.equals(d[2]) && c.frame == fr) mine.add(c);
                StringBuilder z = new StringBuilder(), bad = new StringBuilder(); int nf = 0, nv = 0;
                for (Cin c : mine) {
                    boolean vert = c.bind >= 10000; if (vert) nv++; else nf++;
                    boolean zero = c.nzMax == 0 && c.mx[0] == 0 && c.mx[1] == 0 && c.mx[2] == 0;   // (alpha left out: an empty texture often reads alpha 1)
                    String tag = (vert ? "v" + (c.bind - 10000) : "f" + c.bind) + " " + c.what;
                    if (zero && !c.what.contains(" 1x1")) { z.append(z.length() == 0 ? "" : "; ").append(tag); zeroUse.merge(c.what.replaceAll(" serial \\d+", ""), 1, Integer::sum); }
                    if (c.naninf > 0) bad.append(bad.length() == 0 ? "" : "; ").append(tag).append(" (").append(c.naninf).append(" NaN or infinite)");
                }
                if (z.length() > 0) drawsWithZero++; if (bad.length() > 0) drawsWithBad++;
                String[] zz = mcDrawZ.get(d[0] + "/" + d[2]); String zs = zz == null ? "" : "; depth " + (zz[0].equals("1") ? zf(zz[2]) : "off") + (zz[1].equals("1") ? " +write" : "");
                b.append(String.format(Locale.ROOT, "    frame %s vertex %s fragment %s: %s %s x%s%s; inputs scanned %d fragment + %d vertex%s%s%n", d[0], d[1].substring(0, 8), d[2].substring(0, 8), d[3], d[4], d[5], zs, nf, nv,
                        z.length() > 0 ? "; ALL ZERO: " + clip(z.toString(), 240) : "", bad.length() > 0 ? "; BROKEN: " + clip(bad.toString(), 200) : ""));
            }
            if (mpPictures > 0 || mpPasses > 0) b.append("Pass pictures: ").append(mpPictures).append(" pictures of the frame's targets after ").append(mpPasses).append(" passes and dispatches (frames ").append(mpFrames).append("), in the log for the developer\n");
            b.append("Draws captured: ").append(mcDraws.size()).append(", with an all-zero texture (not 1x1) among their inputs: ").append(drawsWithZero).append(", with NaN or infinite texels: ").append(drawsWithBad).append('\n');
            List<Map.Entry<String, Integer>> zl = new ArrayList<>(zeroUse.entrySet()); zl.sort((x, y) -> y.getValue() - x.getValue());
            int k = 0; for (Map.Entry<String, Integer> e : zl) { if (k++ >= 12) break; b.append("    all zero in ").append(e.getValue()).append(" draw(s): ").append(e.getKey()).append('\n');
                for (Cin c : mcIns) if (c.what.replaceAll(" serial \\d+", "").equals(e.getKey())) { String d = mcDesc.get(c.fs + "/" + c.bind); if (d != null) { b.append("        ").append(d).append('\n'); break; } } }
        }
        void write(StringBuilder b, java.util.Collection<Mark> marks) {
            writeCapture(b);
            if (!any) return;
            b.append("\nOVER-BRIGHT TEST (Test: find over-bright pixels)\n------------------------------------------------\n");
            b.append("Passes that wrote texels over 1000 or NaN: ").append(passN).append(" logged").append(passFirst >= 0 ? " (first at frame " + passFirst + ")" : "").append('\n');
            for (String p : passes) b.append("    ").append(p).append('\n');
            List<In> l = new ArrayList<>(ins.values()); l.sort((x, y) -> Double.compare(y.top, x.top));
            b.append("Character materials' inputs (MB_CH_OlMk f245be5a, MB_CH_FuMeMk 83c449fe; 3D volumes whole), the largest value of each channel over ")
                    .append(l.isEmpty() ? 0 : l.get(0).n).append(" scans, hottest first:\n");
            int k = 0; for (In in : l) { if (k++ >= 24) break;
                b.append("    ").append(in.key).append(": max ").append(vals(in.mx)).append(" (frame ").append(in.maxFrame).append(")")
                        .append(String.format(Locale.ROOT, ", above 1/1024 up to %.0f/%.0f/%.0f/%.0f %%", in.nz[0], in.nz[1], in.nz[2], in.nz[3]))
                        .append(in.nanInf > 0 ? ", NaN or infinite " + in.nanInf : "").append(in.desc.isEmpty() ? "" : "; " + in.desc).append('\n'); }
            for (Mark mk : marks) { if (mk.frame <= 0) continue;
                b.append("At mark ").append(mk.label == null ? "" : mk.label).append(" (frame ").append(mk.frame).append("), the scan right after it:\n");
                int shown = 0; for (In in : l) { for (int i = 0; i < in.at.size(); i++) { long fr = in.at.get(i)[0]; if (fr >= mk.frame && fr <= mk.frame + 90) {
                    if (shown++ < 12) b.append("    ").append(in.key).append(": max ").append(vals(in.val.get(i))).append(" (frame ").append(fr).append(")\n"); break; } } }
                if (shown == 0) b.append("    (no scan of the character materials within 3 s of it: no character drawn, or the line budget spent)\n"); }
            b.append("Storage changed behind the dirty tracker (MISSED): ").append(missedN).append('\n');
            for (String x : missed) b.append("    ").append(x).append('\n');
        }
    }

    private static final Pattern LF = Pattern.compile("\\[longframe\\] frame (\\d+) \\(([\\d.]+) s\\) whole frame ([\\d.]+) ms, submit\\+present ([\\d.]+) ms, GPU ([\\d.]+) ms");
    private static final Pattern MAJOR = Pattern.compile("page faults (\\d+) major"), PSO = Pattern.compile("shader libraries \\d+, ([\\d.]+) ms in all"),
            UPMS = Pattern.compile("MB / ([\\d.]+) ms"), REC = Pattern.compile("replay recording ([\\d.]+)"), NEWIMG = Pattern.compile("new images (\\d+), ([\\d.]+) ms"),
            BUSY = Pattern.compile("busiest threads over \\d+ ms: '([^']+)' (\\d+)"), AVAIL = Pattern.compile("MemAvailable (\\d+) MiB"),
            VKMEM = Pattern.compile("\\[vk\\] memory: placed pools (\\d+) MiB, images (\\d+) MiB .*: (\\d+) MiB"), FPS = Pattern.compile("\\[vk\\] fps: ([\\d.]+) game frames a second"),
            MARK = Pattern.compile("\\[mark\\] (#\\d+ [^:(]*?)(?: \\((.*?)\\))? at frame (\\d+) \\(([\\d.]+) s\\)"), MARKX = Pattern.compile("\\[mark\\] (#\\d+ [^:(]*?)(?: \\(.*?\\))?: "),
            SWAPOUT = Pattern.compile("texture swap: \\d+ stale copies out to the file .*?; (\\d+) so far, ([\\d.]+) MiB; (\\d+) out now"), TIME = Pattern.compile("\\(([\\d.]+) s\\)"),
            DIGITS = Pattern.compile("(0x)?[0-9a-f]*[0-9][0-9a-f]*"),
            PREPWORST = Pattern.compile("the slowest frame ([\\d.]+) ms"),
            SHMISS = Pattern.compile("shader ([0-9a-f]{16}) \\(program stage \\d\\) is not in the shader library"),
            LIVELIB = Pattern.compile("shaders/live/lib-[0-9-]+\\.lib added: (\\d+) shaders.*?; (\\d+) programs with missing shaders resolved"),
            THROTTLE = Pattern.compile("\\[overlay\\] throttle ([a-z]+): thermal status (\\d+)"),
            GIVEBACK = Pattern.compile("placed memory: (\\d+) give-backs: ([\\d.]+) MiB non-zero of [\\d.]+ MiB \\(\\d+% skipped\\), (\\d+) ms");

    /** Builds the zip for a run's log; running: shared from the game while it runs (no exit record yet). Throws when it cannot be written */
    static File make(Context c, File log, boolean running) throws IOException {
        String base = log.getName().replaceFirst("\\.log$", "");
        File dir = log.getParentFile(), marks = new File(dir, "marks"), zip = new File(dir, base + SUFFIX);
        List<File> pngs = new ArrayList<>();
        File[] l = marks.listFiles((d, n) -> n.startsWith(base + "-mark") && n.endsWith(".png"));
        if (l != null) { java.util.Arrays.sort(l); for (File f : l) pngs.add(f); }
        String report = report(log, running ? "Still running: shared from the in-game menu." : exitText(c, log), pngs);
        { int at = report.indexOf("\nTHE LOG'S LAST LINES\n"); String live = liveShaders(c, log); if (at >= 0 && !live.isEmpty()) report = report.substring(0, at) + live + report.substring(at); }
        File tmp = new File(dir, base + SUFFIX + ".part");
        try (ZipOutputStream z = new ZipOutputStream(new FileOutputStream(tmp))) {
            z.putNextEntry(new ZipEntry("report.txt")); z.write(report.getBytes(StandardCharsets.UTF_8)); z.closeEntry();
            put(z, log, log.getName());
            File dg = ExitWatch.digestOf(log); if (dg.isFile()) put(z, dg, dg.getName());
            for (File p : pngs) put(z, p, "marks/" + p.getName());
        }
        if (!tmp.renameTo(zip)) { zip.delete(); if (!tmp.renameTo(zip)) throw new IOException("cannot write " + zip); }
        return zip;
    }

    /** 1.1.3.42: the tablet's builds of new shaders during this run (PackService MSG_LIVE_SHADERS: files/live_shaders/&lt;title&gt;.log): each ask's lines with its steps' times */
    static String liveShaders(Context c, File log) {
        String name = log.getName(); if (name.length() < 16) return "";
        File f = dev.peanuts.build.LiveShaders.logFile(c.getFilesDir(), name.substring(0, 16).toUpperCase(Locale.ROOT));
        if (!f.isFile() || f.lastModified() < log.lastModified() - 30 * 60_000L) return "";
        List<String> keep = new ArrayList<>();
        try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.InputStreamReader(new FileInputStream(f), StandardCharsets.UTF_8))) {
            for (String s; (s = r.readLine()) != null; ) if (s.startsWith("---") || s.startsWith("live shaders:") || s.matches("^shaders \\d+: ok.*")) { keep.add(clip(s, 220)); if (keep.size() > 400) keep.remove(0); }
        } catch (IOException e) { return ""; }
        if (keep.isEmpty()) return "";
        StringBuilder b = new StringBuilder("\nLIVE SHADER BUILDS (the tablet's own builds of shaders new to it: the game waits for them; the last 40 lines)\n");
        b.append("--------------------------------------------------------------------------------------------------------\n");
        for (String s : keep.subList(Math.max(0, keep.size() - 40), keep.size())) b.append("    ").append(s).append('\n');
        return b.toString();
    }

    private static void put(ZipOutputStream z, File f, String name) throws IOException {
        z.putNextEntry(new ZipEntry(name));
        try (InputStream in = new FileInputStream(f)) { byte[] b = new byte[65536]; for (int k; (k = in.read(b)) > 0; ) z.write(b, 0, k); }
        z.closeEntry();
    }

    // ---- How the run ended: Android's record of the game's process (":game") between the log's start and its last write ----
    static String exitText(Context c, File log) {
        long start = startOf(log), end = log.lastModified() + 5 * 60_000L;
        try {
            ActivityManager am = c.getSystemService(ActivityManager.class);
            if (am != null) for (ApplicationExitInfo e : am.getHistoricalProcessExitReasons(c.getPackageName(), 0, 32)) {
                String p = e.getProcessName();
                if (p == null || !p.endsWith(":game") || e.getTimestamp() < start || e.getTimestamp() > end) continue;
                return reason(e.getReason()) + " at " + new SimpleDateFormat("HH:mm:ss", Locale.ROOT).format(new Date(e.getTimestamp()))
                        + (e.getDescription() == null ? "" : " (" + e.getDescription() + ")") + "; the game's memory then: " + e.getPss() / 1024 + " MiB in use (PSS), " + e.getRss() / 1024 + " MiB resident.";
            }
        } catch (RuntimeException ignored) { }
        return "Android kept no exit record for this run (it may still run, or the record is gone).";
    }

    static String reason(int r) {
        switch (r) {
            case ApplicationExitInfo.REASON_LOW_MEMORY: return "CLOSED BY ANDROID FOR LOW MEMORY (the low-memory killer)";
            case ApplicationExitInfo.REASON_CRASH_NATIVE: return "CRASHED (native code)";
            case ApplicationExitInfo.REASON_CRASH: return "CRASHED (Java)";
            case ApplicationExitInfo.REASON_ANR: return "STOPPED: NOT RESPONDING (ANR)";
            case ApplicationExitInfo.REASON_SIGNALED: return "ENDED BY A SIGNAL (often Android's memory killer)";
            case ApplicationExitInfo.REASON_EXIT_SELF: return "Quit normally";
            case ApplicationExitInfo.REASON_USER_REQUESTED: return "Closed by the player (swiped away or force-stopped)";
            case ApplicationExitInfo.REASON_EXCESSIVE_RESOURCE_USAGE: return "CLOSED BY ANDROID FOR EXCESSIVE RESOURCE USE";
            case ApplicationExitInfo.REASON_FREEZER: return "Frozen by Android in the background";
            default: return "Ended (Android reason " + r + ")";
        }
    }

    /** The log's start from its name (<title ID>-yyyyMMdd-HHmmss.log), local time; else its last write less a day */
    static long startOf(File log) {
        Matcher m = Pattern.compile("-(\\d{8}-\\d{6})\\.log$").matcher(log.getName());
        if (m.find()) try { return new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).parse(m.group(1)).getTime(); } catch (java.text.ParseException ignored) { }
        return log.lastModified() - 86_400_000L;
    }

    // ---- The report ----
    static String report(File log, String ended, List<File> pngs) throws IOException {
        String build = "", ready = "", settings = "", lastLine = "";
        List<Drop> drops = new ArrayList<>(); Map<String, Mark> marks = new LinkedHashMap<>(); BrightTest bright = new BrightTest();   // 1.1.3.35
        Map<String, Integer> reds = new LinkedHashMap<>(); Map<String, String> redSample = new LinkedHashMap<>();
        List<String> black = new ArrayList<>(), tail = new ArrayList<>();
        long availMin = Long.MAX_VALUE, peakVk = 0, peakPools = 0, peakImg = 0, lines = 0; double availAt = 0, lastT = 0, fpsSum = 0, fpsMin = 1e9; int fpsN = 0;
        int underReserve = 0, blackN = 0, remadeN = 0, swapBackN = 0, gpuEvicted = 0, crashLines = 0, placedOnUse = 0; long ssboNot = 0, vtxZero = 0, drawsSkipped = 0; String swapOut = "";
        List<String> sceneSize = new ArrayList<>(), gameSet = new ArrayList<>();   // 1.1.3.42: the main pass's size as it changed; the Unreal settings the game wrote over the host's
        List<String> unplacedWhy = new ArrayList<>();
        List<Integer> evLine = new ArrayList<>(); List<String> evTag = new ArrayList<>(); String prepLast = "", prepWorst = "", placeStats = "", dropStats = "", keepStats = "", scrPct = "", noplaceStats = "", noplaceKept = "", gmlStats = "", reuseStats = "", imgReuseStats = "", tbufStats = "", tbufPoolStats = ""; List<String> gpCur = null, gpBest = null; double gpCurMs = 0, gpBestMs = -1; int gpN = 0; double prepWorstMs = 0;   // (gp*: 1.1.3.32)
        java.util.Set<String> missingSh = new java.util.HashSet<>(); int liveBuilt = 0, liveResolved = 0, heatMax = -1, throttleRed = 0; String heatWorst = ""; String giveBack = "", placedBy = "";
        String prev = "";
        try (BufferedReader r = new BufferedReader(new InputStreamReader(new FileInputStream(log), StandardCharsets.UTF_8), 1 << 16)) {
            for (String s; (s = r.readLine()) != null; prev = s) {
                lines++;
                tail.add(s); if (tail.size() > 40) tail.remove(0);
                bright.line(s);   // 1.1.3.35: Test: find over-bright pixels
                Matcher t = TIME.matcher(s); if (t.find()) try { lastT = Math.max(lastT, Double.parseDouble(t.group(1))); } catch (NumberFormatException ignored) { }
                if (build.isEmpty() && s.contains("build peanuts-native-")) build = s.substring(s.indexOf("build ") + 6);
                if (ready.isEmpty() && s.contains("[readiness]") && s.contains("PASS")) ready = s.substring(s.indexOf("PASS"));
                if (settings.isEmpty() && s.contains("settings: GPU driver")) settings = s.substring(s.indexOf("settings: ") + 10);
                Matcher m = LF.matcher(s);
                if (m.find()) {
                    double ms = Double.parseDouble(m.group(3));
                    double ft = Double.parseDouble(m.group(2));
                    if (ms >= LONG_MS) { Drop d = new Drop(Long.parseLong(m.group(1)), ft, ms, cause(s, Double.parseDouble(m.group(5)), prev, ft)); d.line = (int) lines; d.pool = num(POOL, s); d.major = num(MAJOR, s); { Matcher im = NEWIMG_SPLIT.matcher(s); if (im.find()) { d.imgMade = Double.parseDouble(im.group(1)); d.imgAlloc = Double.parseDouble(im.group(2)); d.imgFirst = Double.parseDouble(im.group(3)); d.imgSwap = Double.parseDouble(im.group(4)); } } drops.add(d); }
                    continue;
                }
                if ((m = AVAIL.matcher(s)).find() && (s.contains("image cache") || s.contains("[mark]") || s.contains("texture swap"))) {
                    long a = Long.parseLong(m.group(1)); if (a < availMin) { availMin = a; availAt = lastT; } }
                if (s.contains("RAM under the reserve")) underReserve++;
                if ((m = VKMEM.matcher(s)).find()) { long v = Long.parseLong(m.group(3)); if (v > peakVk) { peakVk = v; peakPools = Long.parseLong(m.group(1)); peakImg = Long.parseLong(m.group(2)); } }
                if ((m = FPS.matcher(s)).find()) { double f = Double.parseDouble(m.group(1)); fpsSum += f; fpsN++; if (f < fpsMin) fpsMin = f; }
                if ((m = SWAPOUT.matcher(s)).find()) swapOut = m.group(1) + " textures out (" + m.group(2) + " MiB in all), " + m.group(3) + " out at the time";
                if (s.contains("filled from the file")) swapBackN++;
                if (s.contains("made again") && s.contains("after the cache evicted it")) { remadeN++;
                    if (s.contains("ALL ZERO") && !s.matches(".*serial \\d+ \\d+x1 levels.*")) { blackN++; if (black.size() < 12) black.add(clip(s.substring(s.indexOf("serial")), 200)); } }   // (a WxH1 one is a data row, not a surface)
                if (s.contains("GPU-written image serial") && s.contains("evicted under memory pressure")) gpuEvicted++;
                if (s.contains("guest memory that is not placed")) {   // the running totals (in brackets) of what the GPU could not reach
                    ssboNot = Math.max(ssboNot, total(s, "storage buffers not bound")); vtxZero = Math.max(vtxZero, total(s, "vertex streams read zeros"));
                    drawsSkipped = Math.max(drawsSkipped, total(s, "draws skipped for their index buffer") + total(s, "draws or dispatches skipped for their indirect arguments")); }
                if (s.contains("placed on its first use by the GPU")) placedOnUse++;
                if (s.contains("scene size: the main pass draws at ") && sceneSize.size() < 30) sceneSize.add(String.format(Locale.ROOT, "%.0f s: ", lastT) + clip(s.substring(s.indexOf("draws at ") + 9), 80));
                if (s.contains("Unreal graphics: the game set ") && gameSet.size() < 12) gameSet.add(clip(s.substring(s.indexOf("the game set ")), 200));
                for (String[] e : EVENTS) if (s.contains(e[0])) { evLine.add((int) lines); evTag.add(e[1]); break; }
                if (s.contains("texture prepare, a frame over the last")) { prepLast = clip(s.substring(s.indexOf("texture prepare")), 330); Matcher pm = PREPWORST.matcher(s); if (pm.find()) { double w = Double.parseDouble(pm.group(1)); if (w > prepWorstMs) { prepWorstMs = w; prepWorst = prepLast; } } }
                if (s.contains("placements: allocation")) placeStats = clip(s.substring(s.indexOf("placed memory:")), 260);
                if (s.contains("given back empty") && s.contains("placed memory:")) dropStats = clip(s.substring(s.indexOf("placed memory:")), 160);
                if (s.contains("given back with their bytes")) keepStats = clip(s.substring(s.indexOf("placed memory:")), 200);   // 1.1.3.43
                if (s.contains("main: Unreal graphics: r.ScreenPercentage")) scrPct = clip(s.substring(s.indexOf("r.ScreenPercentage")), 160);   // 1.1.3.43
                if (s.contains("gpu prof: frame ") && s.contains(" ms GPU")) {   // 1.1.3.32: DM_VK_GPUPROF: the heaviest profiled frame's block
                    if (gpCur != null && gpCurMs > gpBestMs) { gpBest = gpCur; gpBestMs = gpCurMs; }
                    gpCur = new ArrayList<>(); gpN++; Matcher gm = GPMS.matcher(s); gpCurMs = gm.find() ? Double.parseDouble(gm.group(1)) : 0;
                }
                if (gpCur != null && s.contains("gpu prof") && gpCur.size() < 16) gpCur.add(clip(s.substring(s.indexOf("gpu prof")), 260));
                if (s.contains("left unplaced:")) noplaceStats = clip(s.substring(s.indexOf("plain textures")), 200);   // 1.1.3.28: DM_VK_TEX_NOPLACE
                if (s.contains("in shader-code pools still placed")) noplaceKept = clip(s.substring(s.indexOf("textures in shader-code pools")), 200);
                if (s.contains("freed pools' memory reused for")) reuseStats = clip(s.substring(s.indexOf("placed memory:")), 220);   // 1.1.3.29: DM_VK_PLACE_RECYCLE_MB
                if (s.contains("image memory reused:")) imgReuseStats = clip(s.substring(s.indexOf("image memory reused:")), 220);   // 1.1.3.29: DM_VK_IMG_RECYCLE_MB
                if (s.contains("row copies by the GPU from placed memory")) tbufStats = clip(s.substring(s.indexOf("buffer textures:")), 200);   // 1.1.3.31: DM_VK_TBUF_GPUCOPY
                if (s.contains("buffer texture images reused:")) tbufPoolStats = clip(s.substring(s.indexOf("buffer texture images reused:")), 200);   // 1.1.3.31: DM_VK_TBUF_POOL
                if (s.contains("buffer textures over raw-pointer stores:") && !s.contains("[mark]")) gmlStats = clip(s.substring(s.indexOf("buffer textures over raw-pointer stores:")), 200);   // 1.1.3.28: DM_VK_TBUF_GML
                else if (s.contains("buffer textures over memory that shaders store into") && gmlStats.isEmpty()) gmlStats = clip(s.substring(s.indexOf("buffer textures over memory")), 200);
                if ((m = SHMISS.matcher(s)).find()) missingSh.add(m.group(1));
                if ((m = LIVELIB.matcher(s)).find() && lastT > 0) { liveBuilt += Integer.parseInt(m.group(1)); liveResolved += Integer.parseInt(m.group(2)); }
                if ((m = THROTTLE.matcher(s)).find()) { int st = Integer.parseInt(m.group(2)); if (m.group(1).equals("red")) throttleRed++;
                    if (st > heatMax) { heatMax = st; heatWorst = clip(s.substring(s.indexOf("throttle")), 160); } }
                if (s.contains("placed memory by what asked")) placedBy = clip(s.substring(s.indexOf("placed memory by what asked")), 600);
                if ((m = GIVEBACK.matcher(s)).find()) giveBack = m.group(1) + " pools freed by the game, " + m.group(2) + " MiB of their contents copied back (" + m.group(3) + " ms of work)";
                if (s.contains("unplaced GPU address") && unplacedWhy.size() < 6) unplacedWhy.add(clip(s.substring(s.indexOf("unplaced GPU address")), 220));
                if (s.contains("Fatal signal") || s.contains("SIGSEGV") || s.contains("SIGABRT") || s.contains("SIGBUS") || s.contains("[crash]")) crashLines++;
                if ((m = MARK.matcher(s)).find()) {
                    Mark k = marks.computeIfAbsent(m.group(1).trim(), x -> new Mark()); k.label = m.group(1).trim() + (m.group(2) == null ? "" : " (" + m.group(2) + ")");
                    k.frame = Long.parseLong(m.group(3)); k.t = Double.parseDouble(m.group(4)); k.lines.add(clip(s.substring(s.indexOf("at frame")), 400));
                } else if ((m = MARKX.matcher(s)).find()) {
                    Mark k = marks.computeIfAbsent(m.group(1).trim(), x -> new Mark()); if (k.label == null) k.label = m.group(1).trim();
                    k.lines.add(clip(s.substring(m.end()), 600));
                }
                int red = s.indexOf("[RED]");
                if (red >= 0) { String body = s.substring(red + 5).trim(), key = DIGITS.matcher(body).replaceAll("#"); if (key.length() > 140) key = key.substring(0, 140);
                    reds.merge(key, 1, Integer::sum); redSample.putIfAbsent(key, clip(body, 220)); }
                lastLine = s;
            }
        }
        for (File p : pngs) { Matcher m = Pattern.compile("-mark(\\d+)\\.png$").matcher(p.getName()); if (m.find()) { Mark k = marks.get("#" + m.group(1) + " " ); if (k == null) for (Map.Entry<String, Mark> e : marks.entrySet()) if (e.getKey().startsWith("#" + m.group(1) + " ")) k = e.getValue(); if (k != null) k.png = "marks/" + p.getName(); } }

        StringBuilder b = new StringBuilder(16384);
        b.append("P3R-Android problem report\n==========================\n");
        b.append("Log: ").append(log.getName()).append(" (").append(log.length() / 1024).append(" KiB, ").append(lines).append(" lines, ").append(String.format(Locale.ROOT, "%.1f", lastT / 60)).append(" min of play)\n");
        b.append("Build: ").append(build).append('\n');
        if (!ready.isEmpty()) b.append("Device: ").append(clip(ready, 300)).append('\n');
        b.append("How the run ended: ").append(ended).append('\n');
        if (crashLines > 0) b.append("  The log has ").append(crashLines).append(" crash line(s): see its end, below.\n");

        // Findings: what the numbers below point at
        b.append("\nFINDINGS\n--------\n");
        int f0 = b.length();
        Map<String, Integer> by = new LinkedHashMap<>(); for (Drop d : drops) by.merge(d.cause, 1, Integer::sum);
        int paging = by.getOrDefault(C_PAGING, 0), played = drops.size() - by.getOrDefault(C_START, 0);
        if (ended.startsWith("CLOSED BY ANDROID FOR LOW MEMORY") || ended.startsWith("ENDED BY A SIGNAL")) b.append("* The game ran out of RAM and Android closed it.\n");
        if (blackN > 0) b.append("* BLACK TEXTURES: ").append(blackN).append(" texture(s) were made again over all-zero memory after the image cache evicted them (of ").append(remadeN).append(" made again). They draw black or empty: the black walls and floors.\n");
        if (ssboNot + vtxZero + drawsSkipped > 0) b.append("* MEMORY THE GPU COULD NOT REACH: ").append(ssboNot).append(" storage buffers not bound, ").append(vtxZero).append(" vertex streams read as zeros, ")
                .append(drawsSkipped).append(" draws skipped. Shaders read zeros there: black or missing walls, floors and objects.\n");
        // 1.1.3.34: a pool placed on first use was missing when the GPU needed it. Bound buffers there are rescued, but what shaders reached by raw pointer before that read zeros
        // and is counted nowhere: 0 in the 1.1.3.28-29 runs, 13 in 1.1.3.31's and 1-3 in each of 1.1.3.33's, with floors, walls and cutscene backgrounds missing (DM_VK_RT_NOPLACE)
        if (placedOnUse > 0) b.append("* LATE GPU MEMORY: ").append(placedOnUse).append(" memory pool(s) were not set up until the GPU first used them (the game never asked their address). ")
                .append("The use that found them was served; anything a shader read there by pointer before it got zeros. If floors, walls or backgrounds were missing near one, it is the likely cause.\n");
        if (!missingSh.isEmpty()) b.append("* ").append(missingSh.size()).append(" shader(s) were not in the shader library yet: their draws were skipped (black or missing surfaces) until the tablet built them; ")
                .append(liveBuilt).append(" built during this run. They are kept, so the same places draw right next time.\n");
        if (heatMax >= 2 || throttleRed > 0) b.append("* The tablet got hot: thermal status up to ").append(heatMax).append(" (0 none, 2 moderate, 3 severe), ").append(throttleRed).append(" red throttle reading(s). Heat slows the CPU: ").append(heatWorst).append("\n");
        if (gpuEvicted > 0) b.append("* ").append(gpuEvicted).append(" GPU-drawn image(s) were evicted under memory pressure: they come back empty.\n");
        if (played > 0 && paging * 3 >= played) b.append("* ").append(paging).append(" of ").append(played).append(" frame drops were Android paging the game's memory back in: RAM is the limit.\n");
        if (availMin != Long.MAX_VALUE && availMin < 400) b.append("* Free RAM fell to ").append(availMin).append(" MiB (at ").append(String.format(Locale.ROOT, "%.0f", availAt)).append(" s).\n");
        if (by.getOrDefault(C_SWAP, 0) > 0) b.append("* ").append(by.get(C_SWAP)).append(" frame drop(s) came with the texture swap's work on the graphics thread.\n");
        if (by.getOrDefault(C_POOL, 0) > 3) b.append("* ").append(by.get(C_POOL)).append(" frame drop(s) were new memory pools being placed: menus opening and new areas.\n");
        if (by.getOrDefault(C_PSO, 0) > 3) b.append("* ").append(by.get(C_PSO)).append(" frame drop(s) were shader builds: new areas or effects for the first time.\n");
        if (b.length() == f0) b.append("* Nothing stands out: see the marks and the numbers below.\n");

        // Marks
        b.append("\nMARKS (Mark a problem in the menu)\n----------------------------------\n");
        if (marks.isEmpty()) b.append("None in this run. Next time, open the menu at the moment of the problem: App & save data > Mark a problem.\n");
        for (Mark k : marks.values()) {
            b.append(k.label == null ? "?" : k.label);
            if (k.t >= 0) b.append(String.format(Locale.ROOT, " at %.1f s (frame %d)", k.t, k.frame));
            if (k.png != null) b.append("; picture: ").append(k.png);
            b.append('\n');
            for (String s : k.lines) b.append("    ").append(s).append('\n');
            if (k.t >= 0) {
                Map<String, Integer> near = new LinkedHashMap<>(); int n = 0; double worst = 0;
                for (Drop d : drops) if (d.t <= k.t && d.t >= k.t - 30) { n++; near.merge(d.cause, 1, Integer::sum); worst = Math.max(worst, d.ms); }
                b.append("    frame drops in the 30 s before: ").append(n);
                if (n > 0) b.append(String.format(Locale.ROOT, " (worst %.0f ms): ", worst)).append(join(near));
                b.append('\n');
            }
        }

        // Frame drops
        b.append("\nFRAME DROPS (frames over 50 ms)\n-------------------------------\n");
        long over200 = drops.stream().filter(d -> d.ms >= 200 && !C_START.equals(d.cause)).count();
        b.append(drops.size()).append(" frames over 50 ms (").append(by.getOrDefault(C_START, 0)).append(" while the game started), ").append(over200).append(" over 200 ms after that");
        if (fpsN > 0) b.append(String.format(Locale.ROOT, "; average %.1f fps, lowest 5 s average %.1f fps", fpsSum / fpsN, fpsMin));
        b.append('\n');
        by.entrySet().stream().sorted((x, y) -> y.getValue() - x.getValue()).forEach(e -> b.append(String.format(Locale.ROOT, "  %4d  %s%n", e.getValue(), e.getKey())));
        b.append("Worst 12:\n");
        drops.stream().filter(d -> !C_START.equals(d.cause)).sorted((x, y) -> Double.compare(y.ms, x.ms)).limit(12).forEach(d -> b.append(String.format(Locale.ROOT, "  %7.1f s  frame %6d  %6.0f ms  %s%n", d.t, d.frame, d.ms, d.cause)));

        // Every frame drop, in episodes: drops within 2 s of each other, each with its causes and what the log shows around it
        b.append("\nEPISODES (every frame drop, grouped: drops within 2 s of each other)\n--------------------------------------------------------------------\n");
        List<List<Drop>> eps = new ArrayList<>();
        for (Drop d : drops) { if (C_START.equals(d.cause)) continue; if (!eps.isEmpty() && d.t - eps.get(eps.size() - 1).get(eps.get(eps.size() - 1).size() - 1).t <= 2.0) eps.get(eps.size() - 1).add(d); else { List<Drop> e = new ArrayList<>(); e.add(d); eps.add(e); } }
        double lostAll = 0; for (Drop d : drops) if (!C_START.equals(d.cause)) lostAll += d.ms - 33.3;
        b.append(String.format(Locale.ROOT, "%d drops after the start in %d episodes, %.1f s lost in all (the time past 33 ms of each)%n", played, eps.size(), lostAll / 1000));
        for (List<Drop> e : eps) {
            Drop w = e.get(0); double lost = 0, pool = 0; long maj = 0; Map<String, Integer> c = new LinkedHashMap<>();
            double iMade = 0, iAlloc = 0, iFirst = 0, iSwap = 0;
            for (Drop d : e) { lost += d.ms - 33.3; c.merge(d.cause, 1, Integer::sum); if (d.ms > w.ms) w = d; pool += d.pool; maj += (long) d.major; iMade += d.imgMade; iAlloc += d.imgAlloc; iFirst += d.imgFirst; iSwap += d.imgSwap; }
            int lo = e.get(0).line - 40, hi = e.get(e.size() - 1).line + 3; Map<String, Integer> near = new LinkedHashMap<>();
            for (int i = 0; i < evLine.size(); i++) if (evLine.get(i) >= lo && evLine.get(i) <= hi) near.merge(evTag.get(i), 1, Integer::sum);
            b.append(String.format(Locale.ROOT, "  %7.1f-%7.1f s  %3d drops  %5.2f s lost  worst %5.0f ms  | %s", e.get(0).t, e.get(e.size() - 1).t, e.size(), lost / 1000, w.ms, join(c)));
            if (maj > 0) b.append(String.format(Locale.ROOT, "; %d pages paged in", maj));
            if (pool > 0) b.append(String.format(Locale.ROOT, "; pool setup %.0f ms", pool));
            if (iMade + iFirst + iSwap >= 20) b.append(String.format(Locale.ROOT, "; new images: made %.0f ms (driver memory %.0f), first content %.0f ms, from the swap file %.0f ms", iMade, iAlloc, iFirst, iSwap));   // 1.1.3.30
            if (!near.isEmpty()) b.append("  | around it: ").append(join(near));
            b.append('\n');
        }
        if (!prepLast.isEmpty()) b.append("Graphics thread, texture work: ").append(prepLast).append('\n');
        if (!prepWorst.isEmpty() && !prepWorst.equals(prepLast)) b.append("  its worst 300 frames: ").append(prepWorst).append('\n');

        // Memory and textures
        if (gpCur != null && gpCurMs > gpBestMs) { gpBest = gpCur; gpBestMs = gpCurMs; }
        if (gpBest != null) {   // 1.1.3.32
            b.append(String.format(Locale.ROOT, "%nGPU TIME (the heaviest of %d profiled frames: what the GPU spent its time on)%n--------------------------------------------------------------------%n", gpN));
            for (String g : gpBest) b.append("    ").append(g).append('\n');
        }
        if (!sceneSize.isEmpty() || !gameSet.isEmpty() || !scrPct.isEmpty()) {   // 1.1.3.42
            b.append("\nSCENE SIZE (the main pass's size each time it changed; the resolution setting in force or not)\n------------------------------------------------------------------------------------\n");
            if (!scrPct.isEmpty()) b.append("  Fights' resolution (r.ScreenPercentage, found as the game runs): ").append(scrPct).append('\n');
            for (String z : sceneSize) b.append("    ").append(z).append('\n');
            if (!gameSet.isEmpty()) { b.append("  Settings the game wrote over the host's (written back):\n"); for (String z : gameSet) b.append("    ").append(z).append('\n'); }
        }
        bright.write(b, marks.values());   // 1.1.3.35
        b.append("\nMEMORY AND TEXTURES\n-------------------\n");
        if (availMin != Long.MAX_VALUE) b.append("Lowest free RAM (MemAvailable): ").append(availMin).append(String.format(Locale.ROOT, " MiB at %.0f s", availAt)).append('\n');
        b.append("RAM fell under the image cache's reserve ").append(underReserve).append(" time(s)\n");
        if (peakVk > 0) b.append("Most graphics memory: ").append(peakVk).append(" MiB (memory pools ").append(peakPools).append(" MiB, images ").append(peakImg).append(" MiB)\n");
        b.append("Texture swap: ").append(swapOut.isEmpty() ? "nothing went out" : swapOut).append("; ").append(swapBackN).append(" logged back from the file\n");
        b.append("Textures made again after the cache evicted them: ").append(remadeN).append(" logged, ").append(blackN).append(" over all-zero memory\n");
        for (String s : black) b.append("    ").append(s).append('\n');
        if (!giveBack.isEmpty()) b.append("Memory pools: ").append(giveBack).append('\n');
        if (!placedBy.isEmpty()) b.append("    ").append(placedBy).append('\n');
        if (!placeStats.isEmpty()) b.append("    ").append(placeStats).append('\n');
        if (!dropStats.isEmpty()) b.append("    ").append(dropStats).append('\n');
        if (!keepStats.isEmpty()) b.append("    ").append(keepStats).append('\n');
        if (!noplaceStats.isEmpty()) b.append("    ").append(noplaceStats).append('\n');
        if (!noplaceKept.isEmpty()) b.append("    ").append(noplaceKept).append('\n');
        if (!gmlStats.isEmpty()) b.append("    ").append(gmlStats).append('\n');
        if (!reuseStats.isEmpty()) b.append("    ").append(reuseStats).append('\n');
        if (!imgReuseStats.isEmpty()) b.append("    ").append(imgReuseStats).append('\n');
        if (!tbufStats.isEmpty()) b.append("    ").append(tbufStats).append('\n');
        if (!tbufPoolStats.isEmpty()) b.append("    ").append(tbufPoolStats).append('\n');
        b.append("Shaders missing from the library: ").append(missingSh.size()).append(" (logged), ").append(liveBuilt).append(" built on the tablet during the run, ").append(liveResolved).append(" programs fixed by them\n");
        if (heatMax >= 0) b.append("Heat: thermal status up to ").append(heatMax).append("; ").append(heatWorst).append('\n');
        b.append("Memory the GPU could not reach: ").append(ssboNot).append(" storage buffers not bound, ").append(vtxZero).append(" vertex streams read as zeros, ").append(drawsSkipped).append(" draws skipped; ")
                .append(placedOnUse).append(" pool(s) set up on first use\n");
        for (String s : unplacedWhy) b.append("    ").append(s).append('\n');

        // Settings
        b.append("\nSETTINGS\n--------\n");
        for (String s : settings.split(", ")) if (!s.isEmpty()) b.append("  ").append(s.trim()).append('\n');

        // Warnings
        b.append("\nWARNINGS ([RED] lines, counted)\n-------------------------------\n");
        if (reds.isEmpty()) b.append("None.\n");
        reds.entrySet().stream().sorted((x, y) -> y.getValue() - x.getValue()).limit(20).forEach(e -> b.append(String.format(Locale.ROOT, "  %5dx  %s%n", e.getValue(), redSample.get(e.getKey()))));

        b.append("\nTHE LOG'S LAST LINES\n--------------------\n");
        for (String s : tail) b.append(clip(s, 300)).append('\n');
        return b.toString();
    }

    static final String C_PAGING = "Android paging the game's memory back in (RAM ran short)", C_PSO = "Shader builds (first time an effect or area is drawn)",
            C_UP = "Texture uploads", C_NEW = "New textures made", C_GPU = "GPU busy", C_SWAP = "Graphics thread: texture swap work", C_REPLAY = "Graphics thread busy",
            C_GAME = "The game's own threads (Unreal)", C_OTHER = "Other", C_START = "Game start (loading)", C_POOL = "New memory pools placed (menus, new areas)",
            C_MINOR = "New memory mapped in (many page faults)", C_FILES = "Reading the game's files", C_ACQ = "Waiting for the screen (frame pacing)",
            C_WAIT = "Game threads waiting on each other", C_SLEEP = "The game slept (its own frame timing)";
    // 1.1.3.30: the new images' split (vka_perf.c): made (driver memory), first content, from the swap file
    private static final Pattern GPMS = Pattern.compile("timestamps, ([\\d.]+) ms GPU");   // 1.1.3.32
    private static final Pattern NEWIMG_SPLIT = Pattern.compile("made ([\\d.]+) of which driver memory ([\\d.]+) in \\d+ allocations, first content ([\\d.]+), from the swap file ([\\d.]+)");
    private static final Pattern POOL = Pattern.compile("pool placement ([\\d.]+) ms"), MINOR = Pattern.compile("major / (\\d+) minor"), FILES = Pattern.compile("files: read [\\d.]+ MB ([\\d.]+) ms"),
            ACQ = Pattern.compile("acquire ([\\d.]+)"), GWAIT = Pattern.compile("guest waits ([\\d.]+)"), SLEEPS = Pattern.compile("sleeps ([\\d.]+)");

    /** A long frame's cause, from its own line (and the line before it: a texture swap's) */
    static String cause(String s, double gpu, String prev) { return cause(s, gpu, prev, 1e9); }
    static String cause(String s, double gpu, String prev, double t) {
        double major = num(MAJOR, s), pso = num(PSO, s), up = num(UPMS, s), rec = num(REC, s), ni = 0;
        Matcher m = NEWIMG.matcher(s); if (m.find()) ni = Double.parseDouble(m.group(2));
        if (t < 15) return C_START;
        if (major >= 20) return C_PAGING;
        if (pso >= 10) return C_PSO;
        if (up >= 10) return C_UP;
        if (ni >= 20) return C_NEW;
        if (gpu >= 45) return C_GPU;
        if (rec >= 45) return prev != null && prev.contains("texture swap") ? C_SWAP : C_REPLAY;
        if (num(POOL, s) >= 20) return C_POOL;
        if (num(FILES, s) >= 20) return C_FILES;
        if (num(MINOR, s) >= 20000) return C_MINOR;
        m = BUSY.matcher(s);
        if (m.find() && m.group(1).startsWith("0x")) return C_GAME;
        if (num(GWAIT, s) >= 20) return C_WAIT;
        if (num(ACQ, s) >= 10) return C_ACQ;
        if (num(SLEEPS, s) >= 5) return C_SLEEP;
        return C_OTHER;
    }

    /** The running total in brackets before what (the "guest memory that is not placed" line: "N (total) what") */
    private static long total(String s, String what) {
        Matcher m = Pattern.compile("(\\d+) \\((\\d+)\\) " + Pattern.quote(what)).matcher(s);
        return m.find() ? Long.parseLong(m.group(2)) : 0;
    }
    private static double num(Pattern p, String s) { Matcher m = p.matcher(s); return m.find() ? Double.parseDouble(m.group(1)) : 0; }
    private static String clip(String s, int n) { return s.length() <= n ? s : s.substring(0, n) + "…"; }
    private static String join(Map<String, Integer> m) { StringBuilder b = new StringBuilder(); for (Map.Entry<String, Integer> e : m.entrySet()) b.append(b.length() == 0 ? "" : ", ").append(e.getValue()).append(' ').append(e.getKey()); return b.toString(); }
}
