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
import java.util.concurrent.TimeUnit
import kotlin.concurrent.thread

class MainActivity : Activity() {
    private lateinit var report: TextView
    private lateinit var surface: BenchmarkSurface
    private var lastReport = "No diagnostic has run yet."
    private val createReport = 4102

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
            runOnUiThread { lastReport = value; report.text = value }
        }
    }

    private fun appendResult(value: String) {
        lastReport += "\n\n$value"
        report.text = lastReport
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
        if (requestCode == createReport && resultCode == RESULT_OK) {
            val uri = data?.data ?: return
            try { contentResolver.openOutputStream(uri)?.bufferedWriter()?.use { it.write(lastReport) } }
            catch (e: IOException) { Toast.makeText(this, "Export failed: ${e.message}", Toast.LENGTH_LONG).show(); return }
            Toast.makeText(this, "Report exported", Toast.LENGTH_SHORT).show()
        }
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
            done("Surface texture + presentation benchmark: $result frames=$count duration_s=${"%.2f".format(seconds)} fps=${"%.1f".format(count / seconds)} hardware_canvas=$accelerated checkerboard_Bitmap_draws=$count (Android host only; not Vulkan or iPadOS)")
        }
    }
}
