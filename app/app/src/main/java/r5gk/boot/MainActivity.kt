package r5gk.boot

import android.content.Intent
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.view.WindowManager
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import r5gk.boot.ui.HomeScreen
import r5gk.boot.ui.theme.KagerouTheme
import java.io.File

/**
 * Kagerou — one-tap bootless Magisk v31.1 root control for AQUOS R5G (SH-51A / S3290).
 *
 * Runs through Shizuku (shell domain), keeps everything in RAM (tmpfs + overlayfs),
 * writes no partitions, and uses official Magisk v31.1 strictly as the Superuser manager.
 */
class MainActivity : ComponentActivity() {

    companion object {
        private const val MANAGER = "com.topjohnwu.magisk"
        private const val SHIZUKU = "moe.shizuku.privileged.api"
        private const val TMP_DIR = "/data/local/tmp/r5gk"
    }

    private val ui = Handler(Looper.getMainLooper())
    private val logBuffer = StringBuilder()

    private var phase by mutableStateOf(BootPhase.IDLE)
    private var status by mutableStateOf(
        "就绪。点击「获取临时 Root」开始，执行期间请保持本界面位于前台。",
    )
    private var rows by mutableStateOf(emptyList<Pair<String, String>>())
    private var log by mutableStateOf("")
    private var needsShizukuGrant by mutableStateOf(false)
    private var showShizuku by mutableStateOf(true)

    /** Last few log lines, for the scrolling status card. */
    private var ticker by mutableStateOf(emptyList<String>())

    /** Whether live magiskd is running during this boot. */
    private var magiskReady by mutableStateOf(false)
    private var magiskVersion by mutableStateOf("未启动")

    /** SELinux state is queried via shell / root. */
    private var selinux by mutableStateOf("未知")
    private var selinuxChecked = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)

        setContent {
            KagerouTheme {
                HomeScreen(
                    phase = phase,
                    status = status,
                    ticker = ticker,
                    rows = rows,
                    log = log,
                    needsShizukuGrant = needsShizukuGrant,
                    showShizuku = showShizuku,
                    onStart = ::start,
                    onManager = ::openManager,
                    onSelfCheck = ::selfCheck,
                    onShizuku = ::openShizuku,
                    onGrant = { ShizukuRunner.request() },
                    onClearLog = ::clearLog,
                )
            }
        }
        refresh()

        if (intent?.getBooleanExtra("autorun", false) == true) {
            ui.postDelayed(::start, 800)
        }
        if (intent?.getBooleanExtra("self_check", false) == true) {
            ui.postDelayed(::selfCheck, 800)
        }
    }

    override fun onResume() {
        super.onResume()
        refresh()
    }

    // ---- the one-tap flow -------------------------------------------------

    private fun start() {
        if (phase == BootPhase.RUNNING) {
            return
        }
        phase = BootPhase.RUNNING
        status = "正在提权,请保持本界面位于前台"
        clearLog()
        val startedAt = SystemClock.elapsedRealtime()

        Thread({
            val error = runBoot()
            val seconds = (SystemClock.elapsedRealtime() - startedAt) / 1000
            ui.post {
                phase = if (error == null) BootPhase.SUCCESS else BootPhase.FAILURE
                if (error == null) {
                    magiskReady = true
                    status = "完成（用时 $seconds 秒），请在 Magisk 管理器中授权应用"
                } else {
                    // The raw output can be hundreds of lines; keep the card
                    // readable and leave the detail in the log.
                    if (error.contains('\n')) {
                        logLine(error)
                    }
                    val brief = error.substringBefore('\n')
                    status = "失败（用时 $seconds 秒）：$brief" +
                            if (error.contains('\n')) "（详见日志）" else ""
                }
                selinuxChecked = false
                refresh()
            }
        }, "kagerou-boot").start()
    }

    /** @return null on success, otherwise a diagnostic for the status card */
    private fun runBoot(): String? = try {
        val appBin = Loader.appBin(this)
        Loader.stage(assets, appBin)
        val shellBin = Loader.shellBin(this)
        logLine("[*] 已释放文件")

        when {
            !ShizukuRunner.available() ->
                "Shizuku未运行,应用无perf_event权限，请授予Shizuku权限"

            !ShizukuRunner.permitted() -> {
                ui.post { ShizukuRunner.request() }
                "请在Shizuku弹窗中允许本应用，然后再点一次"
            }

            !ShizukuLoader.environmentReady(shellBin.absolutePath) ->
                "外部存储路径与预期不符：" + shellBin.absolutePath

            else -> {
                logLine("[*] 以 shell 身份启动临时 Magisk")
                val installManager = managerNeedsInstall(appBin)
                ShizukuLoader(appBin, LogSink { line -> logLine(line) }, installManager).run()
            }
        }
    } catch (t: Throwable) {
        android.util.Log.e("r5gk.boot", "boot failed", t)
        t.toString()
    }

    /** Install the bundled manager when it is missing or newer than what is there. */
    private fun managerNeedsInstall(shellBin: File): Boolean {
        val bundled = try {
            packageManager.getPackageArchiveInfo(
                File(shellBin, "manager.apk").absolutePath,
                0,
            )?.versionCode
        } catch (t: Throwable) {
            null
        } ?: return true
        val installed = try {
            packageManager.getPackageInfo(MANAGER, 0).versionCode
        } catch (t: Throwable) {
            0
        }
        return installed < bundled
    }

    // ---- self-check -------------------------------------------------------

    private fun selfCheck() {
        if (phase == BootPhase.RUNNING) {
            return
        }
        phase = BootPhase.RUNNING
        status = "正在自检…"
        clearLog()

        Thread({
            try {
                val canRoot = Root.prepare()
                val mver = queryMagiskVersion()
                val enforce = if (canRoot) {
                    Root.run("/system/bin/getenforce", 10_000).trim()
                } else if (ShizukuRunner.available() && ShizukuRunner.permitted()) {
                    ShizukuRunner.capture(arrayOf("/system/bin/getenforce"), "/data/local/tmp", 5000).trim()
                } else {
                    ""
                }

                val ready = canRoot || mver.contains("MAGISK")
                logLine("=== 环境自检 ===")
                logLine("设备：" + Build.MODEL + " · " + Build.DISPLAY)
                logLine("内核：" + Probe.kernel())
                logLine("SELinux：" + enforce.ifBlank { selinux })
                logLine("Magisk：" + if (mver.contains("MAGISK")) mver else if (ready) "运行中" else "未启动")
                logLine("Shizuku：" + shizukuLabel())

                if (canRoot) {
                    logLine("")
                    logLine("[root] id")
                    logLine(Root.run("/system/bin/id", 15_000).trim())
                    logLine("")
                    logLine("[root] /debug_ramdisk/magisk -v")
                    logLine(Root.run("/debug_ramdisk/magisk -v", 10_000).trim())
                    logLine("")
                    logLine("[root] ls -l /system/bin/su")
                    logLine(Root.run("/system/bin/ls -l /system/bin/su", 10_000).trim())
                } else if (ShizukuRunner.available() && ShizukuRunner.permitted()) {
                    logLine("")
                    logLine("[shell] /system/bin/su -v")
                    logLine(ShizukuRunner.capture(arrayOf("/system/bin/su", "-v"), "/data/local/tmp", 5000).trim())
                    logLine("")
                    logLine("[shell] id（Shell 未在 Magisk 授权时无 root）")
                    logLine(ShizukuRunner.capture(arrayOf("/system/bin/id"), "/data/local/tmp", 8000).trim())
                } else {
                    logLine("")
                    logLine("没有 root 权限, 且 Shizuku 未就绪, 跳过检查")
                }

                ui.post {
                    if (enforce.contains("Enforcing")) {
                        selinux = "Enforcing"
                    } else if (enforce.contains("Permissive")) {
                        selinux = "Permissive"
                    }
                    if (mver.contains("MAGISK")) {
                        magiskVersion = mver
                        magiskReady = true
                    } else if (canRoot) {
                        magiskReady = true
                        magiskVersion = "运行中"
                    }
                }
            } catch (t: Throwable) {
                logLine("自检异常：$t")
            }

            ui.post {
                val loaded = magiskReady
                phase = if (loaded) BootPhase.SUCCESS else BootPhase.IDLE
                status = if (loaded) {
                    "Magisk 运行中（$magiskVersion）"
                } else {
                    "未启动，点击「获取临时 Root」开始"
                }
                selinuxChecked = false
                refresh()
            }
        }, "kagerou-check").start()
    }

    // ---- state ------------------------------------------------------------

    private fun refresh() {
        needsShizukuGrant = ShizukuRunner.available() && !ShizukuRunner.permitted()
        showShizuku = !ShizukuRunner.available() || needsShizukuGrant
        rows = listOf(
            "设备型号" to Build.MODEL,
            "系统版本" to "Android ${Build.VERSION.RELEASE}（API ${Build.VERSION.SDK_INT}）· ${Build.DISPLAY}",
            "内核版本" to Probe.kernel(),
            "SELinux" to selinux,
            "Magisk 状态" to if (magiskReady) magiskVersion else "未启动",
            "Shizuku" to shizukuLabel(),
        )
        querySelinux()
    }

    private fun queryMagiskVersion(): String {
        if (ShizukuRunner.available() && ShizukuRunner.permitted()) {
            val v = ShizukuRunner.capture(arrayOf("/system/bin/su", "-v"), "/data/local/tmp", 4000).trim()
            if (v.contains("MAGISK")) {
                return v
            }
        }
        return ""
    }

    private fun querySelinux() {
        if (selinuxChecked) {
            return
        }
        selinuxChecked = true
        Thread({
            var raw = ""
            var rooted = false
            var mver = ""
            try {
                mver = queryMagiskVersion()
                rooted = Root.prepare()
                raw = if (rooted) {
                    Root.run("/system/bin/getenforce", 10_000)
                } else if (ShizukuRunner.available() && ShizukuRunner.permitted()) {
                    ShizukuRunner.capture(arrayOf("/system/bin/getenforce"), "/data/local/tmp", 5000)
                } else {
                    ""
                }
            } catch (t: Throwable) {
                android.util.Log.w("r5gk.boot", "selinux query failed", t)
            }
            val value = when {
                raw.contains("Enforcing") -> "Enforcing"
                raw.contains("Permissive") -> "Permissive"
                else -> selinux
            }
            ui.post {
                if (value != selinux) {
                    selinux = value
                }
                if (mver.contains("MAGISK")) {
                    magiskVersion = mver
                    magiskReady = true
                } else if (rooted && !magiskReady) {
                    magiskReady = true
                    magiskVersion = "运行中"
                }
                refresh()
            }
        }, "kagerou-selinux").start()
    }

    private fun shizukuLabel(): String = when {
        !ShizukuRunner.available() -> "未运行"
        ShizukuRunner.permitted() -> "已连接 · 已授权"
        else -> "已连接 · 等待授权"
    }

    // ---- logging ----------------------------------------------------------

    private fun logLine(line: String) {
        android.util.Log.i("r5gk.boot", line)
        val snapshot: String
        synchronized(logBuffer) {
            logBuffer.append(line).append('\n')
            snapshot = logBuffer.toString()
        }
        val recent = synchronized(logBuffer) {
            logBuffer.lineSequence()
                .map { it.trim() }
                .filter { it.isNotEmpty() }
                .toList()
                .takeLast(3)
        }
        ui.post {
            log = snapshot
            ticker = recent
        }
    }

    private fun clearLog() {
        synchronized(logBuffer) { logBuffer.setLength(0) }
        log = ""
        ticker = emptyList()
    }

    // ---- shortcuts --------------------------------------------------------

    private fun openManager() = openPackage(MANAGER, "未安装 Magisk 管理器（$MANAGER）")

    private fun openShizuku() = openPackage(SHIZUKU, "未安装 Shizuku（$SHIZUKU）")

    private fun openPackage(pkg: String, missing: String) {
        val launch: Intent? = packageManager.getLaunchIntentForPackage(pkg)
        if (launch == null) {
            status = missing
            logLine(missing)
            return
        }
        startActivity(launch)
    }
}
