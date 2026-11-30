package org.oneipados.diagnostics

import android.app.Activity
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Path
import android.os.Bundle
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.ViewGroup
import android.widget.Button
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import java.io.IOException
import java.io.File
import java.util.zip.ZipInputStream
import java.util.concurrent.TimeUnit
import kotlin.concurrent.thread

class MainActivity : Activity() {
    private lateinit var report: TextView
    private lateinit var surface: BenchmarkSurface
    private var lastReport = "No diagnostic has run yet."
    private val createReport = 4102
    private val selectRuntime = 4104

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val root = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(20, 16, 20, 8) }
        val title = TextView(this).apply { text = "OneiPadOS · SM-X110 diagnostics"; textSize = 22f }
        root.addView(title)
        val actions = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        actions.addView(button("Run device checks") { runChecks() }, weighted())
        actions.addView(button("Copy report") { copyReport() }, weighted())
        root.addView(actions)
        val actions2 = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        actions2.addView(button("Export report") { exportReport() }, weighted())
        actions2.addView(button("Check root") { checkRoot() }, weighted())
        root.addView(actions2)
        root.addView(button("Run Vulkan GPU tests") { runVulkanTests() })
        root.addView(button("Import runtime ZIP + run guest instruction fixture (KernelSU)") { chooseRuntime() })
        root.addView(TextView(this).apply {
            text = "Vulkan tests render an offscreen triangle and sample a checker texture in a fragment shader, then verify pixel readback. The panel test draws a moving triangle and bitmap texture using Android's accelerated Surface Canvas; its FPS is a host-presentation measurement, not iPadOS or Vulkan FPS. Root check may show a prompt from your root manager."
            textSize = 13f
        })
        surface = BenchmarkSurface(this)
        root.addView(surface, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 220))
        root.addView(button("Run texture + presentation benchmark") { surface.runBenchmark { result -> appendResult(result) } })
        report = TextView(this).apply { text = lastReport; textSize = 12f; typeface = android.graphics.Typeface.MONOSPACE; setTextIsSelectable(true) }
        val scroll = ScrollView(this).apply { addView(report) }
        root.addView(scroll, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
        setContentView(root)
    }

    private fun weighted() = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
    private fun button(label: String, action: () -> Unit) = Button(this).apply { text = label; setOnClickListener { action() } }

    private fun runChecks() {
        report.text = "Collecting host diagnostics…"
        thread(name = "oneios-diagnostics") {
            val value = try { NativeDiag.collect() } catch (e: Throwable) { "Native diagnostic failed: ${e.javaClass.simpleName}: ${e.message}" }
            runOnUiThread {
                lastReport = value
                report.text = value
                // Include the display-surface benchmark in the same exportable report as the Vulkan suite.
                surface.runBenchmark { result -> appendResult(result) }
            }
        }
    }

    private fun appendResult(value: String) {
        lastReport += "\n\n$value"
        report.text = lastReport
    }

    private fun runVulkanTests() {
        appendResult("Vulkan diagnostic suite: RUNNING (native Vulkan; offscreen triangle, checker texture sampling/readback, and fenced GPU benchmark)")
        thread(name = "oneios-vulkan-tests") {
            val value = try { NativeDiag.vulkanTests() }
            catch (e: Throwable) { "Vulkan diagnostic suite: FAIL ${e.javaClass.simpleName}: ${e.message}" }
            runOnUiThread { appendResult(value) }
        }
    }

    private fun copyReport() {
        val clipboard = getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        clipboard.setPrimaryClip(ClipData.newPlainText("OneiPadOS diagnostics", lastReport))
        Toast.makeText(this, "Complete report copied", Toast.LENGTH_SHORT).show()
    }

    private fun exportReport() {
        val intent = Intent(Intent.ACTION_CREATE_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE); type = "text/plain"; putExtra(Intent.EXTRA_TITLE, "oneipados-sm-x110-diagnostics.txt")
        }
        startActivityForResult(intent, createReport)
    }

    @Deprecated("platform document picker result")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode == selectRuntime && resultCode == RESULT_OK) {
            val uri = data?.data ?: return
            appendResult("Runtime ZIP selected; extracting privately, then requesting KernelSU to run the host self-test and packaged synthetic guest instruction fixture. This does not boot Apple XNU.")
            thread(name = "oneios-runtime-import") {
                val value = try { importAndSelftest(uri) }
                catch (e: Exception) { "Runtime self-test failed: ${e.javaClass.simpleName}: ${e.message}" }
                runOnUiThread { appendResult(value) }
            }
        } else if (requestCode == createReport && resultCode == RESULT_OK) {
            val uri = data?.data ?: return
            try { contentResolver.openOutputStream(uri)?.bufferedWriter()?.use { it.write(lastReport) } }
            catch (e: IOException) { Toast.makeText(this, "Export failed: ${e.message}", Toast.LENGTH_LONG).show(); return }
            Toast.makeText(this, "Report exported", Toast.LENGTH_SHORT).show()
        }
    }

    private fun chooseRuntime() {
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE); type = "application/zip"; putExtra(Intent.EXTRA_TITLE, "oneipados-sm-x110-hosted-runtime-arm64.zip")
        }
        startActivityForResult(intent, selectRuntime)
    }

    private fun importAndSelftest(uri: android.net.Uri): String {
        val rootDir = File(filesDir, "hosted-runtime-import")
        rootDir.deleteRecursively()
        if (!rootDir.mkdirs()) return "Runtime self-test: FAIL could not create ${rootDir.absolutePath}"
        var expanded = 0L
        var entries = 0
        contentResolver.openInputStream(uri)?.use { input ->
            ZipInputStream(input.buffered()).use { zip ->
                while (true) {
                    val entry = zip.nextEntry ?: break
                    entries++
                    if (entries > 10000) throw IOException("ZIP has too many entries")
                    val name = entry.name.replace('\\', '/')
                    val parts = name.split('/')
                    if (name.startsWith('/') || parts.any { it == ".." } || name.contains(':')) throw IOException("unsafe ZIP path: $name")
                    val out = File(rootDir, name).canonicalFile
                    if (!out.toPath().startsWith(rootDir.canonicalFile.toPath())) throw IOException("ZIP path escapes destination")
                    if (entry.isDirectory) out.mkdirs() else {
                        out.parentFile?.mkdirs()
                        out.outputStream().buffered().use { target ->
                            val buffer = ByteArray(64 * 1024)
                            while (true) {
                                val n = zip.read(buffer)
                                if (n < 0) break
                                expanded += n
                                if (expanded > 1024L * 1024 * 1024) throw IOException("ZIP expands beyond 1 GiB limit")
                                target.write(buffer, 0, n)
                            }
                        }
                        if (name.startsWith("bin/")) out.setExecutable(true, false)
                    }
                    zip.closeEntry()
                }
            }
        } ?: throw IOException("could not open selected ZIP")
        val host = File(rootDir, "bin/xnuhost")
        if (!host.isFile) return "Runtime self-test: FAIL ZIP did not contain bin/xnuhost (entries=$entries)"
        val unprivileged = try {
            val process = ProcessBuilder(host.absolutePath, "--selftest").redirectErrorStream(true).start()
            val captured = StringBuilder()
            val reader = thread(name = "oneios-selftest-user-log") {
                process.inputStream.bufferedReader().useLines { lines -> lines.forEach { captured.append(it).append('\n') } }
            }
            val exited = process.waitFor(120, TimeUnit.SECONDS)
            if (!exited) {
                process.destroyForcibly()
                reader.join(2000)
                "app-UID execution: TIMEOUT after 120 s\n$captured"
            } else {
                reader.join(3000)
                "app-UID execution: exit=${process.exitValue()}\n${captured.toString().trim()}"
            }
        } catch (e: Exception) {
            "app-UID execution: unavailable (${e.javaClass.simpleName}: ${e.message})"
        }
        val target = "/data/local/tmp/oneipados-sm-x110-runtime"
        val command = "echo ROOT_UID=\$(id -u); set -e; rm -rf '$target'; mkdir -p '$target'; cp -R '${rootDir.absolutePath}/.' '$target/'; chmod 0755 '$target/bin/xnuhost'; " +
            "host_rc=0; '$target/bin/xnuhost' --selftest || host_rc=\$?; echo HOST_SELFTEST_EXIT=\$host_rc; " +
            "if [ -f '$target/testimage/kernel.kc' ] && [ -f '$target/testimage/os.img' ]; then " +
            "mkdir -p '$target/testdata'; echo GUEST_INSTRUCTION_FIXTURE=BEGIN; " +
            "'$target/bin/xnuhost' --mode bench --image '$target/testimage' --data '$target/testdata' --display none --no-input --width 64 --height 64 --cpus 1 --ram 256M --boot-args testkernel-arm64e; " +
            "else echo GUEST_INSTRUCTION_FIXTURE=UNAVAILABLE; exit 2; fi"
        // Use the root manager's supported `su` entry points first. Direct execution of KernelSU's
        // private /data/adb path can be denied by Android's app-domain execute policy.
        val suCandidates = listOf("su", "/system/bin/su", "/system/xbin/su")
        var lastError = "no su command was executable"
        for (su in suCandidates) {
            try {
                val process = ProcessBuilder(su, "-c", command).redirectErrorStream(true).start()
                val captured = StringBuilder()
                val reader = thread(name = "oneios-selftest-log") {
                    process.inputStream.bufferedReader().useLines { lines -> lines.forEach { captured.append(it).append('\n') } }
                }
                val exited = process.waitFor(120, TimeUnit.SECONDS)
                if (!exited) { process.destroyForcibly(); reader.join(2000); return "KernelSU runtime self-test: TIMEOUT after 120 s\n$unprivileged\n${captured}" }
                reader.join(3000)
                val output = captured.toString().trim()
                if (!output.contains("ROOT_UID=0")) {
                    lastError = "$su returned exit=${process.exitValue()} without uid 0: $output"
                    continue
                }
                return "KernelSU guest instruction fixture: ${if (process.exitValue() == 0) "PASS" else "FAIL"} root=PASS exit=${process.exitValue()}\nZIP_entries=$entries expanded_bytes=$expanded\n$unprivileged\n$output"
            } catch (e: Exception) { lastError = "$su: ${e.javaClass.simpleName}: ${e.message}" }
        }
        return "KernelSU runtime self-test: FAIL could not start su command ($lastError). ZIP_entries=$entries expanded_bytes=$expanded\n$unprivileged"
    }

    private fun checkRoot() {
        report.append("\n\nRoot availability check started (a root-manager approval dialog may appear).")
        thread(name = "oneios-root-check") {
            val value = try {
                val p = ProcessBuilder("su", "-c", "id").redirectErrorStream(true).start()
                val exited = p.waitFor(15, TimeUnit.SECONDS)
                if (!exited) { p.destroyForcibly(); "Root request timed out or was not approved within 15 seconds" }
                else { val output = p.inputStream.bufferedReader().readText().trim(); "Root request exit=${p.exitValue()} output=$output" }
            } catch (e: Exception) { "Root request unavailable: ${e.javaClass.simpleName}: ${e.message}" }
            runOnUiThread { appendResult(value) }
        }
    }
}

private class BenchmarkSurface(context: Context) : SurfaceView(context), SurfaceHolder.Callback {
    private var ready = false
    init { holder.addCallback(this); setWillNotDraw(false) }
    override fun surfaceCreated(holder: SurfaceHolder) { ready = true }
    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) { ready = true }
    override fun surfaceDestroyed(holder: SurfaceHolder) { ready = false }

    fun runBenchmark(done: (String) -> Unit) {
        if (!ready) { done("Presentation benchmark: FAIL surface is not ready"); return }
        thread(name = "oneios-frame-bench") {
            val w = width.coerceAtLeast(1); val h = height.coerceAtLeast(1)
            val bitmap = Bitmap.createBitmap(64, 64, Bitmap.Config.ARGB_8888)
            for (y in 0 until 64) for (x in 0 until 64) bitmap.setPixel(x, y, if ((x / 8 + y / 8) % 2 == 0) Color.CYAN else Color.MAGENTA)
            val paint = Paint(Paint.ANTI_ALIAS_FLAG or Paint.FILTER_BITMAP_FLAG)
            val path = Path()
            var count = 0; var accelerated = false; val start = System.nanoTime(); val durationNs = 3_000_000_000L
            while (System.nanoTime() - start < durationNs && ready) {
                var canvas: Canvas? = null
                try {
                    canvas = holder.lockHardwareCanvas()
                    accelerated = canvas.isHardwareAccelerated
                    val t = (count % 120) / 120f
                    canvas.drawColor(Color.rgb(18, 22, 30))
                    paint.color = Color.WHITE
                    canvas.drawBitmap(bitmap, null, android.graphics.RectF(12f, 12f, 92f, 92f), paint)
                    paint.color = Color.rgb(64 + (t * 180).toInt(), 180, 255)
                    path.reset(); path.moveTo(w * (0.15f + 0.7f * t), h * .12f); path.lineTo(w * .25f, h * .88f); path.lineTo(w * .8f, h * .8f); path.close()
                    canvas.drawPath(path, paint)
                    paint.color = Color.WHITE; paint.textSize = 16f; canvas.drawText("Android Canvas texture + moving triangle", 110f, 32f, paint)
                    holder.unlockCanvasAndPost(canvas); canvas = null; count++
                } catch (_: Exception) { break }
                finally { if (canvas != null) holder.unlockCanvasAndPost(canvas) }
            }
            bitmap.recycle()
            val seconds = (System.nanoTime() - start) / 1_000_000_000.0
            val result = if (accelerated && count > 0) "PASS" else "NOT_VERIFIED"
            val message = "Surface texture + presentation benchmark: $result frames=$count duration_s=${"%.2f".format(seconds)} fps=${"%.1f".format(count / seconds)} hardware_canvas=$accelerated checkerboard_Bitmap_draws=$count (Android host only; not Vulkan or iPadOS)"
            post { done(message) }
        }
    }
}
