package dev.nxnative.android;

import android.content.Context;

import java.util.ArrayList;
import java.util.List;

/**
 * P3R-Android: settings for an 8 GB-class device (MemTotal under 10 GiB; 8 GB phones and tablets report about 7.2 to 7.6 GiB).
 *
 * Persona 3 Reload's defaults were measured on a 16 GB AYN Thor only. There the guest takes about 2.5 GB and the image cache was seen at 3.5 GB of buffer images
 * (dm/games/040091C0232EE000/README.md, "Memory growth with the camera moving"), which together are past what Android leaves a foreground app on an 8 GB device:
 * lmkd ends the game before the cache's own pressure rule (an eighth of RAM reserved only once PSI stalls) can react. So on that class:
 *  - DM_VK_IMG_RESERVE_MB: a fixed reserve of a twelfth of RAM (about 630 MiB on 7.4 GiB), held from the start, not only under pressure (vka_texlimit.h vktl_reserve).
 *    1.1.3.1-1.1.3.4 held a sixth (1.2 GiB): with MemAvailable near 1.2 GiB in play on the Lenovo TB710FU that left the cache no room past its working set, and the
 *    pause menu was slower with it than without
 *  - DM_VK_IMG_BURST_MB=48: when the game places 48 MiB or more of new pool memory within 5 frames (Persona 3 Reload's pause menu: 172 MB), textures unused for 2 frames
 *    go at once instead of after the working set's 8 frames and the limit's next measure (the school + menu crash, 1.1.3.8)
 *  - DM_VK_SCRATCH_IDLE_MB=96: at most six idle 16 MiB staging blocks kept, not sixteen
 *  - DM_VK_TBUF_SWEEP=60: buffer images unused for 60 frames go, not 120 (60 was run live on the Thor without the black frames 30 gave), when the option is on
 *  - DM_VK_IMG_PSI=1,hold=6,ease=2,shrink=15: the pressure policy reacts earlier (default hold 10 / ease 3 / shrink 25)
 *  (1.1.3.1-1.1.3.4 also set DM_MEM_FILEBACK=1. Not any more: the profile turns file-backed pools off, game.tsv mem_fileback, and this line would have overridden it)
 * The lines go before the player's (Advanced, env.txt, the game's own lines, env-&lt;id&gt;.txt), so any of those still wins. DM_LOWRAM=0 in env.txt does not undo
 * these lines; set the keys themselves there instead.
 */
final class LowRam {
    private LowRam() {}

    static final long CLASS_LIMIT = 10L << 30;

    /** /proc/meminfo MemTotal in bytes (ActivityManager's totalMem), 0 when unknown */
    static long memTotal(Context c) {
        android.app.ActivityManager am = (android.app.ActivityManager) c.getSystemService(Context.ACTIVITY_SERVICE);
        if (am == null) return 0;
        android.app.ActivityManager.MemoryInfo m = new android.app.ActivityManager.MemoryInfo();
        am.getMemoryInfo(m);
        return m.totalMem;
    }

    static boolean applies(long memTotal) { return true; }   // P3R-Android (Lenovo TB710FU build): this build runs on one 8 GB tablet; the 8 GB memory mode row still turns it off

    /** The lines for this device, given the settings' lines so far (env); empty on a larger device */
    static List<String> env(long memTotal, List<String> env) {
        List<String> out = new ArrayList<>();
        if (!applies(memTotal) || !env.contains("DM_LOWRAM=1")) return out;   // the game menu's "8 GB memory mode" (game.tsv option DM_LOWRAM, on by default)
        long reserveMb = (memTotal >> 20) / 10;   // (1.1.3.26: a tenth, 758 MiB, was a twelfth: Android ended the game at 141 MiB MemAvailable as a scene's pools came)
        if (reserveMb < 512) reserveMb = 512;
        out.add("DM_VK_IMG_RESERVE_MB=" + reserveMb);
        out.add("DM_VK_IMG_PSI=1,hold=6,ease=2,shrink=15");
        out.add("DM_VK_SCRATCH_IDLE_MB=48");   // (1.1.3.26: three idle 16 MiB staging blocks, was six; the log held 112-128 MiB of them at the kill)
        out.add("DM_VK_IMG_BURST_MB=48");
        // 1.1.3.24: RAM under the reserve takes that much back from the image cache (vka_texlimit.h vktl_limit): this tablet does not let an app read PSI, so the
        // pressure term never shrank it, and Android swapped the game out instead (1.3 GiB at a 1113 MiB cache with a 236 MiB working set)
        out.add("DM_VK_IMG_DEFICIT=1");
        out.add("DM_VK_GPU_CENSUS=1");   // the GPU-written images by kind in the log (vka_tex.c gpu_census_locked): what the next memory cut has to aim at
        out.add("DM_VK_MEMLOG=512,img=15");   // the image cache's pressure line every 15 s: MemAvailable, PSI and the cache as the game runs   // a burst of new pool memory (48 MiB within 5 frames: the pause menu's 172 MB) frees the textures the scene no longer draws (vka_tex.c burst_prune_locked)   // idle 16 MiB staging blocks kept: 96 MiB, not 256 (the school held 192 MiB of them in 1.1.3.7)
        boolean sweep = false;
        for (String l : env) if (l.startsWith("DM_VK_TBUF_SWEEP=")) sweep = !l.endsWith("=0") && !l.endsWith("=");
        if (sweep) out.add("DM_VK_TBUF_SWEEP=60");
        return out;
    }

    /** The log line that says what ran */
    static String note(long memTotal, List<String> lines) {
        return "[nxlaunch] low-RAM tier: MemTotal " + String.format(java.util.Locale.ROOT, "%.1f", memTotal / (double) (1L << 30)) + " GiB (under 10 GiB): " + String.join(" ", lines);
    }
}
