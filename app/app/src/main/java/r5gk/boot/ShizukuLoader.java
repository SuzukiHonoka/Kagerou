package r5gk.boot;

import android.os.ParcelFileDescriptor;

import java.io.File;
import java.io.FileInputStream;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;

import moe.shizuku.server.IRemoteProcess;

/**
 * Same sequence as {@link Loader}, but every command runs through Shizuku,
 * i.e. as uid 2000 in the shell domain.
 *
 * Files cannot come from the app's private dir in this mode: the shell
 * process has no access to /data/data/<pkg>.  They are published to the
 * app's external files dir instead (readable by shell, no permission need)
 * and copied into /data/local/tmp, which is where the exploit can be exec'd
 * from and where the module can be insmod'ed.
 *
 * Each step is an argv list handed straight to execve() by the Shizuku
 * server; no shell, no word splitting, no command strings.
 */
final class ShizukuLoader {

    /** Working dir the shell side uses; shell may write this, apps may not. */
    private static final String TMP = "/data/local/tmp/r5gk";

    /** getExternalFilesDir(null) + "/bin" for package r5gk.boot, user 0. */
    static final String EXT = "/storage/emulated/0/Android/data/r5gk.boot/files/bin";

    private static final String SELINUX_OFF = "0x31b6000";
    private static final String SELINUX_VAL_OFF = "0x2a20000";
    private static final long STEP_TIMEOUT_MS = 180000L;

    private final File assetsDir;
    private final LogSink log;
    private final boolean installManagerApk;
    private String lastOutput = "";

    ShizukuLoader(File assetsDir, LogSink log, boolean installManagerApk) {
        this.assetsDir = assetsDir;
        this.log = log;
        this.installManagerApk = installManagerApk;
    }

    static boolean environmentReady(String path) {
        return EXT.equals(path);
    }

    /** @return null on success, otherwise a diagnostic */
    String run() {
        try {
            prepare();
            sync();

            // Guard: if Magisk is already running on this boot, do not re-run.
            try {
                Reply existing = spawn(new String[]{"/debug_ramdisk/magisk", "-v"}, new String[0], TMP);
                if (existing.out.contains("MAGISK")) {
                    log.line("[+] Magisk 已运行：" + existing.out.trim());
                    if (installManagerApk) {
                        installManager();
                    }
                    return null;
                }
            } catch (Exception ignored) {
                // /debug_ramdisk/magisk does not exist yet on a clean boot.
            }

            if (installManagerApk) {
                installManager();
            } else {
                log.line("[*] Magisk 管理器已是最新版本");
            }

            log.line("[*] 读取 KASLR slide …");
            Reply fit = fit();
            String slide = parseSlide(fit.out);
            if (slide == null) {
                return "无法获取 KASLR slide 原始输出：\n" + lastOutput;
            }
            log.line("[+] slide = " + slide);

            log.line("[*] Step 1/2：SELinux → Permissive");
            if (!chainPermissive(slide)) {
                return "切换 SELinux 宽容模式失败：" + shortReason(lastOutput);
            }
            log.line("[+] " + readEnforce());

            log.line("[*] Step 2/2：启动 RAM 态 Magisk 守护进程");
            Reply rw = rootWrite(slide);
            log.line(rw.out.trim());

            log.line("[*] 验证 Magisk …");
            Reply mv = retry(new String[]{"/debug_ramdisk/magisk", "-v"}, "MAGISK");
            if (!mv.out.contains("MAGISK")) {
                return "magiskd 未确认启动：\n" + mv.out + "\n" + rw.out;
            }
            log.line("[+] magisk: " + mv.out.trim());

            Reply sv = retry(new String[]{"/system/bin/su", "-v"}, "MAGISKSU");
            if (sv.out.contains("MAGISKSU")) {
                log.line("[+] su: " + sv.out.trim());
            } else {
                log.line("[!] /system/bin/su 未就绪：" + sv.out.trim());
            }

            Reply enf = retry(new String[]{"/system/bin/getenforce"}, "Enforcing");
            log.line("[+] SELinux: " + enf.out.trim());
            if (!enf.out.contains("Enforcing")) {
                return "SELinux 未回到 Enforcing：\n" + enf.out;
            }
            return null;
        } catch (Exception e) {
            return e.getClass().getSimpleName() + ": " + e.getMessage();
        }
    }

    /** Publish the staged assets where the shell process can read them. */
    private void prepare() throws Exception {
        File bin = new File(EXT);
        if (!bin.isDirectory() && !bin.mkdirs()) {
            throw new IllegalStateException("无法创建 " + EXT);
        }
        for (String name : Loader.ASSETS) {
            try (InputStream in = new FileInputStream(new File(assetsDir, name))) {
                Util.copy(in, new File(bin, name));
            }
        }
    }

    private void sync() throws Exception {
        Reply mk = mkdir();
        Reply cp = publish();
        Reply chmod = chmod();
        if (mk.rc != 0 || cp.rc != 0 || chmod.rc != 0) {
            throw new IllegalStateException("staging failed:\n" + mk.out + cp.out + chmod.out);
        }
    }

    private boolean chainPermissive(String slide) throws Exception {
        for (int attempt = 1; attempt <= 3; attempt++) {
            Reply r = probePermissive(slide);
            lastOutput = r.out;

            boolean done = r.out.contains("route done");
            boolean ok = done ? r.out.contains("success=1") : true;
            if (ok || attempt == 3) {
                return ok;
            }
            log.line("[!] 第 " + attempt + " 次失败（" + shortReason(r.out) + "），重试 …");
            Thread.sleep(2000);
        }
        return false;
    }

    // ---- individual steps -------------------------------------------------
    //
    // Each one is a fixed argument vector for a fixed binary.  Only the KASLR
    // slide, which the exploit itself prints, ever travels as a value, and it
    // goes in as an environment entry rather than as part of a command.

    private Reply fit() throws Exception {
        return spawn(new String[]{"/data/local/tmp/r5gk/r5g.bin", "--fit"}, new String[0], TMP);
    }

    private Reply mkdir() throws Exception {
        return spawn(new String[]{"/system/bin/mkdir", "-p", "/data/local/tmp/r5gk"},
                new String[0], "/data/local/tmp");
    }

    private Reply publish() throws Exception {
        return spawn(new String[]{"/system/bin/cp",
                "/storage/emulated/0/Android/data/r5gk.boot/files/bin/r5g.bin",
                "/storage/emulated/0/Android/data/r5gk.boot/files/bin/ctxrun",
                "/storage/emulated/0/Android/data/r5gk.boot/files/bin/magisk",
                "/storage/emulated/0/Android/data/r5gk.boot/files/bin/magiskpolicy",
                "/storage/emulated/0/Android/data/r5gk.boot/files/bin/busybox",
                "/storage/emulated/0/Android/data/r5gk.boot/files/bin/util_functions.sh",
                "/storage/emulated/0/Android/data/r5gk.boot/files/bin/magisk_load.sh",
                "/data/local/tmp/r5gk/"}, new String[0], "/data/local/tmp");
    }

    private Reply chmod() throws Exception {
        return spawn(new String[]{"/system/bin/chmod", "751",
                "/data/local/tmp/r5gk/r5g.bin",
                "/data/local/tmp/r5gk/ctxrun",
                "/data/local/tmp/r5gk/magisk",
                "/data/local/tmp/r5gk/magiskpolicy",
                "/data/local/tmp/r5gk/busybox",
                "/data/local/tmp/r5gk/magisk_load.sh"}, new String[0], "/data/local/tmp");
    }

    private Reply probePermissive(String slide) throws Exception {
        // Do NOT pass KEEPALIVE=1: leaving r5g.bin sleeping under Shizuku causes
        // Shizuku to SIGKILL it when the app closes, which panics in do_group_exit.
        return spawn(new String[]{"/data/local/tmp/r5gk/r5g.bin", "--stack-probe"},
                new String[]{"IMAGE_DELTA=0", "KASLR_SLIDE=" + slide,
                        "STACK_PARENT_WRITE=1", "STACK_VALUE_OFF=" + SELINUX_VAL_OFF,
                        "STACK_TARGET_OFF=" + SELINUX_OFF}, TMP);
    }

    private Reply rootWrite(String slide) throws Exception {
        return spawn(new String[]{"/data/local/tmp/r5gk/r5g.bin", "--root-write",
                "/data/local/tmp/r5gk/magisk_load.sh"},
                new String[]{"IMAGE_DELTA=0", "KASLR_SLIDE=" + slide}, TMP);
    }

    /**
     * Installs the bundled Magisk Manager APK through pm install -r.
     */
    private void installManager() {
        log.line("[*] 安装 Magisk 管理器");
        try {
            Reply cp = spawn(new String[]{"/system/bin/cp",
                    "/storage/emulated/0/Android/data/r5gk.boot/files/bin/manager.apk",
                    "/data/local/tmp/r5gk/manager.apk"}, new String[0], TMP);
            if (cp.rc != 0) {
                log.line("[-] 管理器拷贝失败：" + cp.out.trim());
                return;
            }
            Reply pm = spawn(new String[]{"/system/bin/pm", "install", "-r",
                    "/data/local/tmp/r5gk/manager.apk"}, new String[0], TMP, "Success");
            String out = pm.out.trim();
            if (out.contains("Success")) {
                log.line("[+] 管理器已安装");
            } else {
                log.line("[-] 管理器安装未成功：" + (out.isEmpty() ? "无输出" : out));
            }
        } catch (Exception e) {
            log.line("[-] 管理器安装异常：" + e);
        }
    }

    // ---- plumbing ---------------------------------------------------------

    private String parseSlide(String out) {
        lastOutput = out;
        for (String line : out.split("\n")) {
            String s = line.trim();
            if (s.startsWith("0x") && s.length() > 8) {
                return s;
            }
        }
        return null;
    }

    private static boolean contains(StringBuilder sb, String needle) {
        synchronized (sb) {
            return sb.indexOf(needle) >= 0;
        }
    }

    private static final class Reply {
        final int rc;
        final String out;

        Reply(int rc, String out) {
            this.rc = rc;
            this.out = out;
        }
    }

    private Reply spawn(String[] argv, String[] env, String dir) throws Exception {
        return spawn(argv, env, dir, null);
    }

    /**
     * Runs {@code argv} until its output contains {@code expect}.
     *
     * The policy patch and the su domain settle a moment after the root-write
     * child returns, so a single shot can see a half-applied state.
     */
    private Reply retry(String[] argv, String expect) throws Exception {
        Reply last = new Reply(-1, "");
        for (int attempt = 1; attempt <= 15; attempt++) {
            try {
                last = spawn(argv, new String[0], TMP);
                if (last.out.contains(expect)) {
                    return last;
                }
            } catch (Exception e) {
                last = new Reply(-1, String.valueOf(e.getMessage()));
            }
            Thread.sleep(1500);
        }
        return last;
    }

    /**
     * Runs one argv list and collects its output.
     *
     * With KEEPALIVE=1 the exploit leaves a helper behind that keeps the
     * pipes open, so waiting for exit burns the whole timeout even though the
     * step finished; when a marker is given we stop as soon as it shows up.
     */
    private Reply spawn(String[] argv, String[] env, String dir, String marker)
            throws Exception {
        final IRemoteProcess p = ShizukuRunner.start(argv, env, dir);
        final StringBuilder out = new StringBuilder();

        Thread so = reader(p.getInputStream(), out);
        Thread se = reader(p.getErrorStream(), out);

        final int[] rc = {Integer.MIN_VALUE};
        Thread waiter = new Thread(() -> {
            try {
                rc[0] = p.waitFor();
            } catch (Exception ignored) {
            }
        }, "shizuku-wait");
        waiter.start();

        long deadline = System.currentTimeMillis() + STEP_TIMEOUT_MS;
        while (System.currentTimeMillis() < deadline && waiter.isAlive()) {
            if (marker != null && contains(out, marker)) {
                Thread.sleep(500);
                break;
            }
            Thread.sleep(200);
        }
        boolean timedOut = waiter.isAlive();
        if (timedOut && marker == null) {
            try {
                p.destroy();
            } catch (Exception ignored) {
            }
            rc[0] = -1;
            out.append("\n[timeout]");
        }
        // A marker hit means the step is done; the exploit's keepalive helper
        // keeps its pipes open, so we leave it alone instead of killing it.
        so.join(5000);
        se.join(5000);
        return new Reply(rc[0], out.toString());
    }

    private Thread reader(final ParcelFileDescriptor pfd, final StringBuilder sink) {
        if (pfd == null) {
            return new Thread();
        }
        Thread t = new Thread(() -> {
            // Append as bytes arrive: the marker check below needs to see
            // progress before the process closes its pipes.
            try (InputStream in = new FileInputStream(pfd.getFileDescriptor())) {
                byte[] buf = new byte[4096];
                int n;
                while ((n = in.read(buf)) > 0) {
                    String s = new String(buf, 0, n, StandardCharsets.UTF_8);
                    synchronized (sink) {
                        sink.append(s);
                    }
                }
            } catch (Exception ignored) {
            }
        }, "shizuku-io");
        t.start();
        return t;
    }

    private static String shortReason(String out) {
        for (String line : out.split("\n")) {
            if (line.contains("route done")) {
                return line.trim();
            }
        }
        return out.isEmpty() ? "无输出" : out.trim();
    }

    private static String readEnforce() {
        try {
            java.util.List<String> v = Util.readLines(new File("/sys/fs/selinux/enforce"));
            String s = v.isEmpty() ? "?" : v.get(0).trim();
            return "SELinux enforce = " + s + (s.equals("1") ? " (Enforcing)" : " (Permissive)");
        } catch (Exception e) {
            return "SELinux enforce = 读取失败";
        }
    }
}
