package com.ecupro.nativeapp

import android.Manifest
import android.app.Activity
import android.app.AlertDialog
import android.app.Dialog
import android.content.Intent
import android.content.res.ColorStateList
import android.content.pm.PackageManager
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.RippleDrawable
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.provider.OpenableColumns
import android.provider.Settings
import android.text.SpannableString
import android.text.Spanned
import android.text.style.ForegroundColorSpan
import android.text.style.RelativeSizeSpan
import android.util.Base64
import android.util.Log
import android.view.Gravity
import android.view.View
import android.view.Window
import android.view.WindowManager
import android.widget.*
import org.json.JSONObject
import java.util.concurrent.Executors
import java.util.zip.CRC32

class MainActivity : Activity() {
    private val handler = Handler(Looper.getMainLooper())
    private val worker = Executors.newSingleThreadExecutor()
    private lateinit var link: DeviceLink
    private lateinit var content: LinearLayout
    private lateinit var prefs: android.content.SharedPreferences
    private lateinit var pins: JSONObject
    private val mapCatalog by lazy {
        val source = assets.open("map_catalog.json").bufferedReader().use { it.readText() }
        MapCatalog(JSONObject(source))
    }
    private var page = "home"
    private var connected = false
    private var busy = false
    private var readingEcuInfo = false
    private var connecting = false
    private var streaming = false
    private var updating = false
    private var destroyed = false
    private var permissionAsked = false
    private var classicAddress: String? = null
    private var status = "Menunggu perangkat menyala"
    private var device = JSONObject(); private var ecu = JSONObject(); private var live = JSONObject()
    private val dtcs = mutableListOf<JSONObject>()
    private var fwBytes: ByteArray? = null
    private var fwName = ""
    private var fwProgress = 0
    private var fwMessage = "Pilih file firmware dari penyimpanan HP."
    private var liveText: TextView? = null
    private var liveGear: TextView? = null
    private var liveIssue: String? = null
    private var telemetry: TelemetryView? = null
    private val rpmHistory = ArrayDeque<Float?>()
    private var brand = "HONDA"
    private var chart = false
    private var dtcStatus = "Tekan Read DTC untuk memindai ECU."
    private var dtcAction: DtcOperation? = null
    private var dtcDialog: Dialog? = null
    private var dtcDialogContent: LinearLayout? = null
    private var dtcConfirmation: Dialog? = null
    private var resumeLiveAfterDtc = false
    private var dtcResult: JSONObject? = null
    private var dtcScan: JSONObject? = null
    private val liveTimeout = Runnable {
        if (streaming) {
            liveIssue = "Belum ada paket sensor dari perangkat. Cek kontak ECU dan ulangi Info ECU."
            updateTelemetry()
        }
    }
    private var progressText: TextView? = null
    private var progressBar: ProgressBar? = null
    private var fwText: TextView? = null
    private val pending get() = prefs.getString("pending_slot", null)
    private val ink = Color.parseColor("#1C2550")
    private val muted = Color.parseColor("#4C5A78")
    private val teal = Color.parseColor("#08736D")
    private val red = Color.parseColor("#B82F59")
    private val blue = Color.parseColor("#2459B6")
    private val violet = Color.parseColor("#5344B9")
    private val amber = Color.parseColor("#935207")
    private val border = Color.parseColor("#DCE4FA")
    private val reconnect = Runnable { connect() }
    private fun dp(n: Int) = (n * resources.displayMetrics.density + .5f).toInt()
    private fun ui(f: () -> Unit) { handler.post { if (!destroyed) f() } }
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        prefs = getSharedPreferences("update_state", MODE_PRIVATE)
        classicAddress = prefs.getString("flashpro_address", null)
        pins = JSONObject(assets.open("pins.json").bufferedReader().use { it.readText() })
        if (pending != null) fwMessage = "Aktivasi belum terkonfirmasi. Menunggu interface kembali."
        link = DeviceLink(this, { m -> ui { receive(m) } }, { ui { lost() } })
        setContentView(R.layout.activity_main)
        content = findViewById(R.id.content)
        findViewById<View>(R.id.back).setOnClickListener { onBackPressed() }
        render(); connect()
    }
    private fun log(e: Throwable) { if (BuildConfig.DEBUG) Log.d("ECUPRO", "Operation", e) }
    private fun schedule() { handler.removeCallbacks(reconnect); if (!destroyed && !connected) handler.postDelayed(reconnect, 4000) }
    private fun chooseInterface() {
        if (updating || (busy && !connecting)) return
        if (Build.VERSION.SDK_INT >= 31 &&
            checkSelfPermission(Manifest.permission.BLUETOOTH_CONNECT) != PackageManager.PERMISSION_GRANTED
        ) {
            requestPermissions(arrayOf(Manifest.permission.BLUETOOTH_CONNECT), 11)
            return
        }
        val choices = arrayOf("ESP32-C3 • BLE", "FLASHPRO • Bluetooth Classic (SPP)")
        AlertDialog.Builder(this).setTitle("Pilih perangkat")
            .setSingleChoiceItems(choices, if (classicAddress == null) 0 else 1) { dialog, index ->
                dialog.dismiss()
                if (index == 0) selectInterface(null) else chooseClassicDevice()
            }
            .setNegativeButton("Batal", null)
            .show()
    }

    @android.annotation.SuppressLint("MissingPermission")
    private fun chooseClassicDevice() {
        val paired = link.pairedClassicDevices()
        if (paired.isEmpty()) {
            AlertDialog.Builder(this).setTitle("Bluetooth Classic (SPP)")
                .setMessage("Pasangkan FLASHPRO atau simulator di pengaturan Bluetooth Android, lalu pilih perangkatnya di ECUPro.")
                .setPositiveButton("Buka Bluetooth") { _, _ ->
                    startActivity(Intent(Settings.ACTION_BLUETOOTH_SETTINGS))
                }
                .setNegativeButton("Kembali") { _, _ -> chooseInterface() }
                .show()
            return
        }
        val labels = paired.map { "${it.name ?: "Perangkat"} • ${it.address}" }.toTypedArray()
        AlertDialog.Builder(this).setTitle("Pilih perangkat Bluetooth Classic")
            .setItems(labels) { _, index -> selectInterface(paired[index].address) }
            .setNeutralButton("Pengaturan Bluetooth") { _, _ ->
                startActivity(Intent(Settings.ACTION_BLUETOOTH_SETTINGS))
            }
            .setNegativeButton("Kembali") { _, _ -> chooseInterface() }
            .show()
    }

    private fun selectInterface(address: String?) {
        if (updating || (busy && !connecting) || classicAddress == address) return
        classicAddress = address
        prefs.edit().putString("flashpro_address", address).apply()
        handler.removeCallbacks(reconnect)
        link.close()
        connected = false
        device = JSONObject()
        resetDiagnostic()
        if (connecting) {
            status = "Mengganti perangkat…"
            render()
        } else connect()
    }

    private fun connectionAttemptFinished(address: String?): Boolean {
        connecting = false
        busy = false
        if (classicAddress == address) return true
        link.close()
        connect()
        return false
    }

    private fun lost() {
        connected = false
        dismissDtc()
        device = JSONObject()
        resetDiagnostic()
        if (!updating) page = "home"
        status = "Interface terputus"
        render()
        schedule()
    }

    private fun resetDiagnostic() {
        ecu = JSONObject()
        live = JSONObject()
        liveIssue = null
        streaming = false
        chart = false
        rpmHistory.clear()
        dtcs.clear()
        dtcStatus = "Tekan Read DTC untuk memindai ECU."
        dtcAction = null
        handler.removeCallbacks(liveTimeout)
    }
    private fun connect() {
        if (destroyed || connected) return
        if (busy) { schedule(); return }
        if (Build.VERSION.SDK_INT >= 31 && checkSelfPermission(Manifest.permission.BLUETOOTH_CONNECT) != PackageManager.PERMISSION_GRANTED) {
            if (!permissionAsked) { permissionAsked = true; requestPermissions(arrayOf(Manifest.permission.BLUETOOTH_CONNECT), 10) }
            status = "Izinkan akses perangkat di sekitar"; render(); return
        }
        val address = classicAddress
        connecting = true
        busy = true
        status = if (address == null) "Menghubungkan ESP32-C3 lewat BLE…" else "Menghubungkan Bluetooth Classic…"
        render()
        worker.execute {
            try {
                val id = link.connect(address)
                ui {
                    if (!connectionAttemptFinished(address)) return@ui
                    if (link.isAlive()) {
                        connected = true; device = id; ecu = JSONObject(); live = JSONObject(); status = if (address == null) "ESP32-C3 terhubung lewat BLE" else "FLASHPRO terhubung lewat Bluetooth Classic"
                        pending?.takeIf { address == null }?.let { slot ->
                            val same = id.optString("id") == prefs.getString("pending_id", "")
                            val match = id.optString("runningSlot") == slot
                            fwMessage = if (same && match) "Slot baru aktif. Firmware ${id.optString("version", "—")} terhubung." else "Slot baru belum terkonfirmasi. Periksa versi melalui USB; jangan ulangi otomatis."
                            if (same && match) prefs.edit().remove("pending_slot").remove("pending_id").apply()
                        }
                    } else lost()
                    render(); if (!connected) schedule()
                }
            } catch (e: Exception) {
                log(e)
                ui {
                    if (!connectionAttemptFinished(address)) return@ui
                    connected = false
                    status = if (address == null) "Menunggu ESP32-C3 menyala"
                    else "FLASHPRO belum terhubung. ${e.message.orEmpty()}"
                    render()
                    schedule()
                }
            }
        }
    }
    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, grantResults: IntArray) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
        if (requestCode == 10) connect()
        if (requestCode == 11 && grantResults.firstOrNull() == PackageManager.PERMISSION_GRANTED) chooseInterface()
    }
    override fun onResume() { super.onResume(); if (::link.isInitialized && !connected && !busy) connect() }
    private fun receive(m: JSONObject) {
        when (m.optString("type")) {
            "diag_sensor", "live_data" -> if (connected && streaming && page == "live" && hasSensorData(m)) {
                live = m
                liveIssue = null
                if (rpmHistory.size == 120) rpmHistory.removeFirst()
                rpmHistory.addLast(m.optDouble("rpm").toFloat().takeIf { it.isFinite() })
                updateTelemetry()
                handler.removeCallbacks(liveTimeout)
                handler.postDelayed(liveTimeout, 3000)
            }
            "diag_sensor_status" -> if (connected && streaming && page == "live") {
                liveIssue = m.optString("message")
                handler.removeCallbacks(liveTimeout)
                updateTelemetry()
            }
            "error" -> if (connected && page == "live" && m.optString("cmd") == "diag_sensor_start") {
                streaming = false
                handler.removeCallbacks(liveTimeout)
                liveIssue = m.optString("error", m.optString("message", "Live data gagal dimulai"))
                render()
            }
            "diag_clear_result" -> if (dtcAction == DtcOperation.CLEAR) dtcResult = m
            "diag_reset_result" -> if (dtcAction == DtcOperation.RESET) {
                dtcResult = m
                renderDtcDialog()
            }
            "diag_dtc_start" -> if (dtcAction != null) {
                dtcScan = m
                if (m.optBoolean("ok")) dtcs.clear()
            }
            "diag_dtc_item" -> if (dtcAction != null && dtcScan?.optBoolean("ok") == true) dtcs.add(m)
            "fw_result" -> { if (!m.optBoolean("ok", true) && pending != null) { prefs.edit().remove("pending_slot").remove("pending_id").apply() } }
        }
    }
    private fun operation(action: () -> Unit) {
        if (busy || !connected) return
        busy = true; render()
        worker.execute {
            try { action() } catch(e: Exception) { log(e); ui { status = if (connected) "Operasi gagal. Interface tetap terhubung." else "Interface terputus" } }
            finally { ui { busy = false; render(); if (!connected) schedule() } }
        }
    }
    private fun info() {
        if (!connected || busy) return
        readingEcuInfo = true
        ecu = JSONObject()
        operation {
            try {
                val result = link.ask("info", "detect_result", timeout = 20)
                ui {
                    if (connected && page == "vehicle") {
                        ecu = result
                        status = "INFO ECU selesai"
                        if (ecu.optBoolean("success") && ecu.optString("rawId").isNotBlank()) go("mapCatalog")
                    }
                }
            } catch (e: Exception) {
                log(e)
                ui { if (connected) status = "Info ECU gagal. ${e.message.orEmpty()}" }
            } finally {
                ui { readingEcuInfo = false }
            }
        }
    }

    private fun startLive(keepHistory: Boolean = false) {
        if (!connected || busy) return
        streaming = true
        if (!keepHistory) {
            live = JSONObject()
            rpmHistory.clear()
        }
        liveIssue = null
        handler.postDelayed(liveTimeout, 5000)
        operation {
            try {
                link.send("diag_sensor_start", JSONObject().put("interval", 250))
            } catch (e: Exception) {
                ui {
                    streaming = false
                    liveIssue = "Perintah Start Live gagal dikirim."
                    handler.removeCallbacks(liveTimeout)
                }
                throw e
            }
        }
    }

    private fun stopDiagnosticStream() {
        link.ask("diag_sensor_stop", "diag_sensor_stopped")
        link.send("live_stop")
        ui {
            streaming = false
            liveIssue = null
            handler.removeCallbacks(liveTimeout)
        }
    }

    private fun stopLive(destination: String? = null) = operation {
        stopDiagnosticStream()
        if (destination != null) ui { if (connected) go(destination) }
    }

    private enum class DtcOperation(
        val command: String, val caption: String, val label: String,
        val busyLabel: String, val progressLabel: String, val working: String
    ) {
        READ("diag_read_dtc", "SCAN", "READ DTC", "SCANNING", "SCANNING DTC", "Memindai kode DTC…"),
        CLEAR("diag_clear_dtc", "CLR", "CLEAR DTC", "CLEARING", "CLEARING MEMORY", "Menghapus kode DTC…"),
        RESET("diag_reset_ecm", "ECM", "RESET ECM", "RESETTING", "RESETTING ECM", "Mengirim reset ECM…")
    }

    private fun runDtc(task: DtcOperation) {
        val dialog = dtcDialog ?: return
        if (!connected || busy || dtcAction != null || !dialog.isShowing) return
        val wasStreaming = streaming
        val showUntil = SystemClock.uptimeMillis() + 650
        dtcAction = task
        dtcScan = null
        dtcResult = null
        operation {
            try {
                if (wasStreaming) stopDiagnosticStream()
                link.ask(task.command, "diag_dtc_end", timeout = 30)
                ui {
                    if (connected) {
                        val action = dtcResult
                        val scan = dtcScan
                        val result = when {
                            action != null && !action.optBoolean("ok") ->
                                action.optString("error", "ECU tidak memberi ACK")
                            task != DtcOperation.READ && action == null ->
                                "Respons tindakan ECU tidak diterima."
                            task == DtcOperation.RESET ->
                                action?.optString("note", "Reset ECM mendapat ACK.") ?: ""
                            task == DtcOperation.CLEAR && action?.optBoolean("readbackValid") != true ->
                                "Clear DTC mendapat ACK. Hasil baca ulang belum lengkap."
                            scan?.optBoolean("ok") != true ->
                                scan?.optString("error", "Respons DTC tidak valid") ?: "Respons DTC tidak diterima"
                            scan.optBoolean("partial") -> "Pemindaian parsial • ${dtcs.size} DTC terbaca"
                            dtcs.isEmpty() -> "Tidak ada DTC pada halaman yang terbaca."
                            else -> "${dtcs.size} DTC ditemukan"
                        }
                        dtcStatus = result
                    }
                }
            } catch (e: Exception) {
                log(e)
                ui { if (connected) dtcStatus = "Operasi DTC gagal. ${e.message.orEmpty()}" }
            } finally {
                ui {
                    handler.postDelayed({
                        if (dtcDialog === dialog) {
                            dtcAction = null
                            renderDtcDialog()
                        }
                    }, (showUntil - SystemClock.uptimeMillis()).coerceAtLeast(0))
                }
            }
        }
    }

    private fun confirmResetEcm() {
        val confirmation = Dialog(this)
        confirmation.requestWindowFeature(Window.FEATURE_NO_TITLE)
        val surface = vertical().apply {
            gravity = Gravity.CENTER_HORIZONTAL
            background = bg(Color.WHITE, tint(amber), 24)
            setPadding(dp(17), dp(17), dp(17), dp(17))
        }
        surface.addView(DtcGearView(this, amber, rotating = false), LinearLayout.LayoutParams(dp(64), dp(64)).apply {
            bottomMargin = dp(12)
        })
        add(surface, text("RESET ECM?", 20, ink, true).apply {
            gravity = Gravity.CENTER
            letterSpacing = .06f
        }, 8)
        add(surface, text(
            "Perintah ini meminta ECU mengatur ulang data adaptasi. Pastikan kendaraan dalam kondisi aman.",
            14, muted
        ).apply { gravity = Gravity.CENTER }, 16)
        val actions = LinearLayout(this)
        actions.addView(button("BATAL", accent = violet, filled = false) { confirmation.dismiss() },
            LinearLayout.LayoutParams(0, -2, 1f))
        actions.addView(button("RESET ECM", accent = amber) {
            confirmation.dismiss()
            if (dtcDialog?.isShowing == true && brand == "HONDA" && ecu.optBoolean("success") &&
                device.optBoolean("diagResetEcm")
            ) runDtc(DtcOperation.RESET)
        }, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(8) })
        add(surface, actions, 0)
        confirmation.setContentView(surface)
        confirmation.setCanceledOnTouchOutside(false)
        confirmation.setOnDismissListener { if (dtcConfirmation === confirmation) dtcConfirmation = null }
        dtcConfirmation = confirmation
        confirmation.show()
        configureDtcWindow(confirmation, widthMargin = 46, height = -2)
    }

    private fun pickFirmware() {
        if (busy || pending != null) return
        startActivityForResult(Intent(Intent.ACTION_OPEN_DOCUMENT).apply { addCategory(Intent.CATEGORY_OPENABLE); type = "*/*" }, 20)
    }
    @Deprecated("Activity result retained for dependency-free native Activity")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode != 20 || resultCode != RESULT_OK || busy) return
        val uri = data?.data ?: return
        busy = true; render()
        worker.execute {
            try {
                val name = contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { if (it.moveToFirst()) it.getString(0) else null } ?: "firmware.bin"
                val bytes = contentResolver.openInputStream(uri)?.use { input ->
                    val out = java.io.ByteArrayOutputStream(); val b = ByteArray(8192)
                    while (true) { val n = input.read(b); if (n < 0) break; if (n == 0) continue; check(out.size() + n <= 0x1b0000) { "File terlalu besar" }; out.write(b, 0, n) }; out.toByteArray()
                } ?: error("File tidak dapat dibuka")
                check(bytes.size >= 256 && u(bytes[0]) == 0xe9 && u(bytes[1]) in 1..16 && (32..35).map { u(bytes[it]) } == listOf(0x32,0x54,0xcd,0xab)) { "File bukan application BIN yang valid" }
                ui { fwBytes = bytes; fwName = name; fwProgress = 0; fwMessage = "File dipilih. Pastikan firmware sesuai antarmuka NX." }
            } catch(e: Exception) { log(e); ui { fwBytes = null; fwName = ""; fwProgress = 0; fwMessage = "File BIN tidak valid atau tidak dapat dibuka." } }
            finally { ui { busy = false; render(); if (!connected) schedule() } }
        }
    }
    private fun u(b: Byte) = b.toInt() and 255
    private fun confirmUpdate() {
        val bytes = fwBytes ?: return
        if (busy || !connected || pending != null || !device.optBoolean("localUpdate")) return
        val chip = u(bytes[12]) or (u(bytes[13]) shl 8)
        if (chip != device.optInt("chipCode", -1) || bytes.size > device.optInt("updateMaxSize",0)) { fwMessage = "File firmware atau ukurannya tidak cocok."; render(); return }
        AlertDialog.Builder(this).setTitle("Update firmware interface").setMessage("File: $fwName\nTarget: NX\n\nLepaskan ECU. Gunakan suplai stabil. Tahan tombol BOOT minimal 2 detik, lalu lepaskan. Jangan menekan RESET. Tekan MULAI dalam 60 detik.").setNegativeButton("Batal",null).setPositiveButton("MULAI") { _,_ -> beginUpdate(bytes,chip) }.show()
    }
    private fun beginUpdate(bytes: ByteArray, chip: Int) {
        if (busy || !connected || pending != null) return
        val target = device.optString("id"); val was = streaming
        if (target.isBlank()) return
        updating = true; fwProgress = 0; fwMessage = "Memeriksa kesiapan interface..."
        operation {
            var started = false; var finishing = false; var fast = false
            try {
                if (was) stopDiagnosticStream()
                val check = link.ask("fw_status", "fw_status")
                require(check.optBoolean("armed")) { "Tahan tombol BOOT 2 detik lalu lepaskan." }
                require(check.optInt("chipCode",-1) == chip && bytes.size <= check.optInt("maxSize",0)) { "File tidak cocok." }
                val crc = CRC32().apply { update(bytes) }.value
                started = true
                val ready = link.ask("fw_start", "fw_ready", JSONObject().put("size", bytes.size).put("crc32",crc).put("target_id",target).put("chunkSize",1024).put("batchSize",65536), timeout=45)
                val chunk = ready.optInt("chunkSize",0); val batch = ready.optInt("batchSize",chunk); val slot = ready.optString("slot")
                require(chunk in listOf(256,1024) && slot.isNotBlank() && (batch == chunk || (chunk == 1024 && batch == 65536))) { "Respons slot/blok tidak valid." }
                fast = batch == 65536; if (fast) link.priority(true)
                var offset = 0; var seq = 0
                while (offset < bytes.size) {
                    val end = minOf(offset + batch, bytes.size); val frames = mutableListOf<JSONObject>()
                    while (offset < end) { val next = minOf(offset + chunk,end); frames.add(JSONObject().put("seq",seq++).put("data",Base64.encodeToString(bytes.copyOfRange(offset,next),Base64.NO_WRAP))); offset = next }
                    val ack = link.ask("fw_chunk","fw_ack",frames=frames,timeout=if(fast) 180 else 20)
                    require(ack.optInt("seq",-1)==seq-1 && ack.optInt("received",-1)==end) { "ACK transfer tidak cocok." }
                    val pct = end * 100 / bytes.size; ui { fwProgress = pct; fwMessage = "Mengirim firmware: $end / ${bytes.size} byte"; updateProgress() }
                }
                check(prefs.edit().putString("pending_slot",slot).putString("pending_id",target).commit()) { "Gagal menyimpan status aktivasi" }
                finishing = true; ui { fwMessage = "Memvalidasi firmware..."; updateProgress() }
                val result = link.ask("fw_end","fw_result",timeout=45)
                require(result.optBoolean("ok") && result.optString("slot")==slot) { "Aktivasi belum terkonfirmasi." }
                ui { fwMessage = "Firmware diterima. Menunggu restart dan koneksi otomatis..."; updateProgress() }
            } catch(e: Exception) {
                log(e)
                if (started && !finishing && link.isAlive()) try { link.ask("fw_cancel","fw_result",timeout=5) } catch (_: Exception) {}
                ui { fwMessage = if (finishing) "Hasil aktivasi belum pasti. Periksa setelah koneksi kembali; jangan ulangi otomatis." else "Update gagal. Periksa file, suplai, dan persetujuan BOOT."; updateProgress() }
            } finally { if (fast && link.isAlive()) link.priority(false); ui { updating = false } }
        }
    }
    private fun updateProgress() { progressText?.text = "$fwProgress% data terkirim"; progressBar?.progress = fwProgress; fwText?.text = fwMessage }
    private fun text(value: String, size: Int = 14, color: Int = ink, bold: Boolean = false) = TextView(this).apply { text = value; textSize = size.toFloat(); setTextColor(color); if(bold) setTypeface(null,Typeface.BOLD); setLineSpacing(dp(2).toFloat(),1f) }
    private fun vertical() = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
    private fun bg(fill: Int, stroke: Int = 0, radius: Int = 18) = GradientDrawable().apply { setColor(fill); cornerRadius = dp(radius).toFloat(); if(stroke != 0) setStroke(dp(1),stroke) }
    private fun add(parent: LinearLayout, child: View, bottom: Int = 10) { parent.addView(child, LinearLayout.LayoutParams(-1,-2).apply { bottomMargin = dp(bottom) }) }
    private fun gradient(start: Int, end: Int, radius: Int = 22) =
        GradientDrawable(GradientDrawable.Orientation.TL_BR, intArrayOf(start, end)).apply {
            cornerRadius = dp(radius).toFloat()
        }

    private fun ripple(fill: android.graphics.drawable.Drawable, radius: Int, light: Boolean) =
        RippleDrawable(ColorStateList.valueOf(if (light) 0x45ffffff else 0x264031af),
            fill, bg(Color.WHITE, radius = radius))

    private fun tint(color: Int) = Color.rgb(
        (Color.red(color) + 7 * 255) / 8,
        (Color.green(color) + 7 * 255) / 8,
        (Color.blue(color) + 7 * 255) / 8
    )

    private fun panel(title: String, body: String = "", accent: Int = ink): LinearLayout = vertical().apply {
        background = bg(Color.WHITE, border, 20)
        setPadding(dp(12), dp(10), dp(12), dp(10))
        add(this, text(title, 15, accent, true), if (body.isEmpty()) 6 else 4)
        if (body.isNotEmpty()) add(this, text(body, 13, muted), 2)
    }

    private fun button(
        label: String,
        enabled: Boolean = true,
        accent: Int = violet,
        filled: Boolean = true,
        action: () -> Unit
    ) = Button(this).apply {
        text = label
        textSize = 14f
        isAllCaps = false
        isEnabled = enabled
        minHeight = dp(48)
        minimumHeight = dp(48)
        minimumWidth = 0
        setPadding(dp(13), dp(9), dp(13), dp(9))
        setTypeface(null, Typeface.BOLD)
        stateListAnimator = null
        backgroundTintList = null
        val fill = when {
            !enabled -> bg(0xffe9edf9.toInt(), radius = 14)
            filled -> bg(accent, radius = 14)
            else -> bg(tint(accent), radius = 14)
        }
        background = ripple(fill, 14, filled)
        setTextColor(when {
            !enabled -> muted
            filled -> Color.WHITE
            else -> accent
        })
        setOnClickListener { action() }
    }

    private fun statusPanel(): LinearLayout {
        val accent = if (connected) teal else amber
        val title = if (connected) "Perangkat terhubung" else "Status perangkat"
        val detail = status + if (connected) "  •  FW ${device.optString("version", "—")}" else ""
        return panel(title, detail, accent).apply { background = bg(tint(accent), radius = 18) }
    }

    private fun go(next: String) {
        if (next != "home" && (!connected || !link.isAlive())) return
        if (next == "remap") {
            startActivity(Intent(this, HondaRemapActivity::class.java)
                .putExtra(HondaRemapActivity.ECU_ID, ecu.optString("rawId"))
                .putExtra(HondaRemapActivity.ECU_PART, ecu.optString("part")))
            return
        }
        if (next == "live" && page != "live") findViewById<ScrollView>(R.id.sensor_scroll).scrollTo(0, 0)
        page = next
        findViewById<ScrollView>(R.id.scroll).scrollTo(0, 0)
        render()
    }
    private fun render() {
        if(destroyed) return
        content.removeAllViews(); liveText=null; liveGear=null; telemetry=null; sensorValues.clear(); progressText=null; progressBar=null; fwText=null
        val diagnosticLive = page == "live"
        findViewById<View>(R.id.scroll).visibility = if (diagnosticLive) View.GONE else View.VISIBLE
        findViewById<View>(R.id.live_content).visibility = if (diagnosticLive) View.VISIBLE else View.GONE
        findViewById<View>(R.id.header).visibility = if (page == "home" || diagnosticLive) View.GONE else View.VISIBLE
        if (!diagnosticLive) {
            findViewById<LinearLayout>(R.id.live_controls).removeAllViews()
            findViewById<LinearLayout>(R.id.sensor_content).removeAllViews()
        }
        findViewById<TextView>(R.id.title).text = when(page){"diag"->"DIAGNOSTIC";"vehicle"->"$brand DIAGNOSTIC";"mapCatalog"->"PILIH FILE MAP";"live"->"Live Diagnostic";"about"->"ABOUT ECUPRO";"update"->"UPDATE FIRMWARE";"pins"->"PIN ECU";"hondaPins"->"HONDA PIN ECM";"yamahaPins"->"YAMAHA PIN ECU";else->"ECUPRO"}
        findViewById<TextView>(R.id.subtitle).visibility = if (page.contains("pins", true)) View.VISIBLE else View.GONE
        findViewById<TextView>(R.id.subtitle).text = "REFERENSI KONEKTOR"
        when(page) {
            "home" -> home()
            "diag" -> brandPicker(forPins = false)
            "vehicle" -> diagnosticOverview()
            "mapCatalog" -> mapCatalogPage()
            "live" -> livePage()
            "about" -> { add(content,statusPanel()); add(content,panel("APP INFO","ECUPRO v${BuildConfig.VERSION_NAME}\nAntarmuka: ${device.optString("connection", "ESP32-C3 BLE")}\nKoneksi otomatis\nDiagnostic, Update, About, PIN ECU")); add(content,panel("FIRMWARE INFO","Firmware: ${device.optString("version","—")}\nStatus: ${if(connected) "Terhubung" else "Offline"}")); add(content,panel("ECU LAST INFO","Model: ${ecu.optString("model","—")}\nPart: ${ecu.optString("part","—")}\nECM ID: ${ecu.optString("rawId","—")}")) }
            "update" -> updatePage()
            "pins" -> brandPicker(forPins = true)
            "hondaPins","yamahaPins" -> pinPage(page=="hondaPins")
        }
        if (dtcDialog?.isShowing == true) renderDtcDialog()
    }
    private data class EcuBrand(val name: String, val accent: Int, val logo: Int)

    // Marks identify motorcycle brands in the picker.
    // https://commons.wikimedia.org/wiki/File:Honda_Logo.svg
    // https://commons.wikimedia.org/wiki/File:Yamaha_Motor_2025.svg
    private val ecuBrands = listOf(
        EcuBrand("Honda", 0xffac263c.toInt(), R.drawable.brand_honda),
        EcuBrand("Yamaha", 0xff28488a.toInt(), R.drawable.brand_yamaha)
    )
    private val selectedBrand get() = ecuBrands.first { it.name.equals(brand, ignoreCase = true) }

    private fun actionCard(
        title: String, detail: String, accent: Int, icon: Int,
        enabled: Boolean = true, brandLogo: Boolean = false, action: () -> Unit
    ): LinearLayout {
        val card = LinearLayout(this).apply {
            gravity = Gravity.CENTER_VERTICAL
            minimumHeight = dp(66)
            setPadding(dp(12), dp(9), dp(12), dp(9))
            val fill = bg(if (enabled) tint(accent) else Color.WHITE, border, 16)
            background = if (enabled) ripple(fill, 16, false) else fill
            isEnabled = enabled
            if (enabled) {
                isFocusable = true
                setOnClickListener { action() }
            }
        }
        val badge = ImageView(this).apply {
            setImageResource(icon)
            if (!brandLogo) setColorFilter(accent)
            background = bg(Color.WHITE, radius = 11)
            scaleType = ImageView.ScaleType.FIT_CENTER
            val padding = dp(if (brandLogo) 4 else 9)
            setPadding(padding, padding, padding, padding)
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
        }
        card.addView(badge, LinearLayout.LayoutParams(dp(if (brandLogo) 58 else 40), dp(42)))
        val labels = vertical()
        add(labels, text(title, 15, if (enabled) accent else muted, true), 2)
        add(labels, text(detail, 12, muted), 0)
        card.addView(labels, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(10) })
        if (enabled) card.addView(text("›", 23, accent).apply {
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
        })
        return card
    }

    private fun brandPicker(forPins: Boolean) {
        for (item in ecuBrands) {
            val key = item.name.lowercase()
            val detail = if (forPins) "${pins.getJSONArray(key).length()} tipe konektor"
                else "Diagnostik ECU ${item.name}"
            add(content, actionCard(item.name, detail, item.accent, item.logo, brandLogo = true) {
                if (forPins) go(key + "Pins") else {
                    brand = item.name.uppercase()
                    resetDiagnostic()
                    go("vehicle")
                }
            }, 9)
        }
    }

    private fun diagnosticOverview() {
        val honda = brand == "HONDA"
        val ready = honda && ecu.optBoolean("success")
        val enabled = connected && !busy
        val profile = selectedBrand
        val details = when {
            !honda -> "Diagnostik Yamaha belum tersedia di firmware."
            ready -> listOf(
                ecu.optString("model", "—"),
                "ECM ID  ${ecu.optString("rawId", "—")}",
                "Part No.  ${ecu.optString("part", "—")}",
                "Flash Count  ${if (ecu.optBoolean("flashCountValid")) ecu.optString("flashCount") else "—"}"
            ).joinToString("\n")
            else -> "Ketuk untuk membaca identitas ECU."
        }
        val interfaceStatus = text(status, 12, if (connected) teal else amber, true).apply {
            setPadding(dp(10), dp(7), dp(10), dp(7))
            background = bg(tint(if (connected) teal else amber), radius = 10)
        }
        add(content, interfaceStatus, 9)
        add(content, actionCard(if (ready) "Refresh Info ECU" else "Info ECU", details,
            profile.accent, profile.logo, enabled && honda, brandLogo = true) { info() }, 8)
        if (connected && readingEcuInfo) {
            val progress = panel("Membaca Info ECU", "Menunggu respons identitas dari ECU.")
            add(progress, ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal).apply {
                isIndeterminate = true
                indeterminateTintList = ColorStateList.valueOf(profile.accent)
                contentDescription = "Sedang membaca identitas ECU"
            }, 0)
            add(content, progress, 8)
        }
        if (ready && ecu.optString("rawId").isNotBlank()) {
            add(content, actionCard("File Map", "Lihat katalog untuk ECU ini",
                violet, R.drawable.ic_map, enabled) { go("mapCatalog") }, 8)
        }
        val canOpen = enabled && (ready || !honda)
        add(content, actionCard("Live Dashboard", "Gauge RPM dan data sensor",
            teal, R.drawable.ic_diag, canOpen) {
            go("live")
            if (page == "live" && ready) startLive()
        }, 8)
        add(content, actionCard("Diagnostic / DTC", "Baca atau hapus kode gangguan",
            blue, R.drawable.ic_info, canOpen) { showDtcDialog() }, 0)
    }

    private fun mapCatalogPage() {
        val id = ecu.optString("rawId")
        val part = ecu.optString("part")
        val model = ecu.optString("model")
        val matches = mapCatalog.find(id, part)
        add(content, panel("Info ECU", listOf(
            "ECM ID  $id",
            "Model  ${model.ifBlank { "—" }}",
            "Part No.  ${part.ifBlank { "—" }}"
        ).joinToString("\n")))
        add(content, actionCard("Lanjut ke Diagnostik", "Kembali ke menu ECU",
            violet, R.drawable.ic_diag, !busy && connected) { go("vehicle") }, 8)
        if (id.equals("0102C70F01", ignoreCase = true)) {
            add(content, actionCard("Buka Map Source", "Pilih kalibrasi PCX 150 untuk editor remap",
                violet, R.drawable.ic_map, !busy && connected) { go("remap") }, 8)
        }
        add(content, text("Katalog file map • referensi", 13, violet, true))

        add(content, panel("ORIGINAL",
            if (matches.originals.isEmpty()) "Tidak ada nama file original yang cocok."
            else matches.originals.flatMap { it.files }.joinToString("\n")))

        add(content, text("FILE REMAP", 13, teal, true), 6)
        if (matches.presets.isEmpty()) {
            add(content, panel("Tidak ada file remap yang cocok"))
        }
        for (preset in matches.presets) {
            val group = panel(preset.name)
            for (filename in preset.files) add(group, text(filename, 14), 6)
            add(content, group)
        }
    }

    private fun livePage() {
        val supported = brand == "HONDA" && ecu.optBoolean("success")
        val controls = findViewById<LinearLayout>(R.id.live_controls)
        val sensorScroll = findViewById<ScrollView>(R.id.sensor_scroll)
        val sensorContent = findViewById<LinearLayout>(R.id.sensor_content)
        val scrollPosition = sensorScroll.scrollY
        controls.removeAllViews()
        sensorContent.removeAllViews()
        val dashboard = vertical().apply {
            background = gradient(0xff192451.toInt(), 0xff382876.toInt(), 24)
            setPadding(dp(10), dp(8), dp(10), dp(10))
        }
        val title = LinearLayout(this).apply { gravity = Gravity.CENTER_VERTICAL }
        title.addView(button("‹", accent = blue, filled = false) { onBackPressed() }.apply {
            contentDescription = "Kembali"
            textSize = 24f
            includeFontPadding = false
            setPadding(0, 0, 0, 0)
        }, LinearLayout.LayoutParams(dp(48), dp(48)))
        title.addView(text("Live Diagnostic", 18, Color.WHITE, true).apply { gravity = Gravity.CENTER },
            LinearLayout.LayoutParams(0, -2, 1f))
        liveGear = text("GEAR —", 12, 0xffbcf3ff.toInt(), true).apply {
            background = bg(0x28ffffff, radius = 12)
            setPadding(dp(8), dp(7), dp(8), dp(7))
        }
        title.addView(liveGear)
        add(dashboard, title, 0)
        liveText = text("", 12, 0xffdcf1ff.toInt(), true).apply { gravity = Gravity.CENTER }
        add(dashboard, requireNotNull(liveText), 0)
        val view = TelemetryView(this, 0xff66e1ea.toInt()).apply {
            contentDescription = "Gauge RPM. Ketuk untuk mengubah tampilan grafik."
            setOnClickListener { chart = !chart; updateTelemetry() }
        }
        telemetry = view
        val height = (resources.configuration.screenHeightDp * .30f).toInt().coerceIn(98, 220)
        dashboard.addView(view, LinearLayout.LayoutParams(-1, dp(height)))
        val actions = LinearLayout(this)
        val enabled = connected && !busy && supported
        actions.addView(button(if (streaming) "Stop Live" else "Start Live", enabled,
            if (streaming) red else teal) {
            if (streaming) stopLive() else startLive()
        }, LinearLayout.LayoutParams(0, -2, 1f))
        actions.addView(button("DTC", enabled, blue, filled = false) {
            showDtcDialog()
        }, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(8) })
        add(dashboard, actions, 0)
        add(controls, dashboard, 7)
        if (!supported) add(controls, text("Telemetri $brand belum tersedia.", color = muted), 4)

        val groupColors = listOf(violet, blue, red, amber, teal, violet, blue)
        for ((index, groupAndFields) in sensorGroups.withIndex()) {
            val (group, fields) = groupAndFields
            val accent = groupColors[index]
            val section = panel(group, accent = accent)
            for (field in fields) {
                val row = LinearLayout(this).apply {
                    gravity = Gravity.CENTER_VERTICAL
                    background = bg(tint(accent), radius = 12)
                    setPadding(dp(9), dp(4), dp(9), dp(4))
                    minimumHeight = dp(40)
                }
                val name = vertical()
                add(name, text(field.label, 13, ink, true).apply { includeFontPadding = false }, 0)
                if (field.description.isNotEmpty()) add(name, text(field.description, 11, muted).apply {
                    includeFontPadding = false
                }, 0)
                row.addView(name, LinearLayout.LayoutParams(0, -2, 1f))
                val value = text("—", 15, accent, true).apply {
                    typeface = Typeface.create("monospace", Typeface.BOLD)
                    gravity = Gravity.END
                    setPadding(dp(8), 0, 0, 0)
                }
                row.addView(value)
                sensorValues[field.key] = value
                add(section, row, 3)
            }
            add(sensorContent, section, 7)
        }
        sensorScroll.post { if (page == "live") sensorScroll.scrollTo(0, scrollPosition) }
        updateTelemetry()
    }

    private data class SensorField(
        val label: String,
        val key: String,
        val description: String = "",
        val unit: String = "",
        val decimals: Int = 0,
        val isSwitch: Boolean = false
    )

    private val sensorGroups = listOf(
        "ENGINE" to listOf(
            SensorField("RPM", "rpm", "Putaran Mesin", "rpm"),
            SensorField("IGN", "ign_deg", "Maju Pengapian", "°", 1),
            SensorField("INJ", "inj_ms", "Durasi Injeksi", "ms", 3),
            SensorField("MODE", "mode", "Mode ECU"),
            SensorField("VSS", "vss", "Kecepatan", "km/h"),
            SensorField("BAT", "bat", "Tegangan Baterai", "V", 2),
            SensorField("GEAR", "gearPos", "Posisi Gigi")
        ),
        "TPS" to listOf(
            SensorField("TPS °", "tps_deg", "Throttle Position Sudut", "°", 1),
            SensorField("TPS V", "tps_v", "Throttle Position Volt", "V", 4)
        ),
        "ECT" to listOf(
            SensorField("ECT °C", "ect_c", "Suhu Coolant", "°C", 1),
            SensorField("ECT V", "ect_v", "Tegangan Sensor", "V", 4)
        ),
        "IAT" to listOf(
            SensorField("IAT °C", "iat_c", "Suhu Udara Masuk", "°C", 1),
            SensorField("IAT V", "iat_v", "Tegangan Sensor IAT", "V", 4)
        ),
        "MAP" to listOf(
            SensorField("MAP kPa", "map_kpa", "Tekanan Manifold", "kPa"),
            SensorField("MAP V", "map_v", "Tegangan Sensor MAP", "V", 4)
        ),
        "O2 / FUEL" to listOf(
            SensorField("O2 V", "o2_v", "Tegangan Sensor O2", "V", 4),
            SensorField("O2 RES", "o2_raw", "O2 Response", decimals = 4),
            SensorField("AFR", "afr", "Rasio Udara-BBM", ":1", 2),
            SensorField("STF", "stf", "Koreksi BBM", decimals = 4)
        ),
        "SWITCH" to listOf(
            SensorField("Starter", "starter", isSwitch = true),
            SensorField("Side Stand", "sideStand", isSwitch = true),
            SensorField("Bank Angle", "bankAngle", isSwitch = true),
            SensorField("Fuel Pump", "fuelPump", isSwitch = true),
            SensorField("Fan", "fan", isSwitch = true)
        )
    )
    private val sensorValues = mutableMapOf<String, TextView>()

    private val legacySensorKeys = mapOf(
        "ign_deg" to "ign", "inj_ms" to "inj", "tps_deg" to "tps",
        "tps_v" to "tpsVoltage", "ect_c" to "ect", "iat_c" to "iat",
        "map_kpa" to "map", "bat" to "batt", "o2_raw" to "o2",
        "gearPos" to "gear", "sideStand" to "side_stand", "bankAngle" to "bank_angle"
    )

    private fun sensorNumber(frame: JSONObject, key: String): Double {
        val canonical = frame.optDouble(key)
        if (frame.has(key)) return canonical
        val legacy = legacySensorKeys[key] ?: return canonical
        val value = frame.optDouble(legacy)
        return if (key == "inj_ms") value / 1000 else value
    }

    private fun sensorState(frame: JSONObject, key: String): String? {
        val value = if (frame.has(key)) frame.opt(key) else legacySensorKeys[key]?.let { frame.opt(it) }
        return when (value) {
            is String -> value.trim().takeUnless { it.isEmpty() || it == "-" || it == "—" }
            is Boolean -> if (value) "ON" else "OFF"
            is Number -> if (key == "gearPos") value.toString() else when (value.toDouble()) {
                1.0 -> "ON"
                0.0 -> "OFF"
                else -> null
            }
            else -> null
        }
    }

    private fun hasSensorData(frame: JSONObject): Boolean =
        sensorGroups.any { (_, fields) ->
            fields.any { field ->
                if (field.isSwitch || field.key == "gearPos") sensorState(frame, field.key) != null
                else sensorNumber(frame, field.key).isFinite()
            }
        }

    private fun updateTelemetry() {
        liveText?.text = when {
            liveIssue != null -> if (live.length() == 0) liveIssue else "Data terakhir • $liveIssue"
            !streaming -> "Standby"
            live.length() == 0 -> "Menunggu data sensor ECU"
            else -> "Live"
        }
        liveGear?.text = "GEAR ${sensorState(live, "gearPos") ?: "—"}"
        val rpm = live.optDouble("rpm").toFloat().takeIf { it.isFinite() }
        telemetry?.update(chart, rpm, rpmHistory.toList())
        for ((_, fields) in sensorGroups) {
            for (field in fields) {
                val value = if (field.isSwitch || field.key == "gearPos") {
                    sensorState(live, field.key) ?: "—"
                } else {
                    val number = sensorNumber(live, field.key)
                    if (number.isFinite()) {
                        val digits = String.format(java.util.Locale.getDefault(), "%.${field.decimals}f", number)
                        if (field.unit.isEmpty()) digits else "$digits ${field.unit}"
                    } else "—"
                }
                sensorValues[field.key]?.text = value
            }
        }
    }

    private fun showDtcDialog() {
        if (!connected || busy || !link.isAlive() || dtcDialog != null) return
        if (page != "live") go("live")
        if (page != "live") return
        resumeLiveAfterDtc = streaming
        val dialog = Dialog(this)
        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE)
        val surface = vertical().apply {
            background = bg(Color.WHITE, border, 24)
            setPadding(dp(14), dp(14), dp(14), dp(14))
        }
        dtcDialogContent = surface
        dtcDialog = dialog
        dialog.setContentView(surface)
        dialog.setCanceledOnTouchOutside(false)
        dialog.setOnDismissListener {
            if (dtcDialog !== dialog) return@setOnDismissListener
            dtcDialog = null
            dtcDialogContent = null
            val resume = resumeLiveAfterDtc
            resumeLiveAfterDtc = false
            if (resume && !streaming && connected && page == "live" && link.isAlive()) {
                startLive(keepHistory = true)
            }
        }
        renderDtcDialog()
        dialog.show()
        val height = (resources.configuration.screenHeightDp * .80f).toInt().coerceAtMost(680)
        configureDtcWindow(dialog, widthMargin = 24, height = dp(height))
    }

    private fun configureDtcWindow(dialog: Dialog, widthMargin: Int, height: Int) {
        dialog.window?.apply {
            setBackgroundDrawable(ColorDrawable(Color.TRANSPARENT))
            addFlags(WindowManager.LayoutParams.FLAG_DIM_BEHIND)
            setDimAmount(.52f)
            val width = (resources.configuration.screenWidthDp - widthMargin).coerceAtMost(500)
            setLayout(dp(width), height)
        }
    }

    private fun dismissDtc() {
        resumeLiveAfterDtc = false
        dtcConfirmation?.dismiss()
        dtcDialog?.dismiss()
        dtcDialogContent = null
        dtcDialog = null
    }

    private fun renderDtcDialog() {
        val surface = dtcDialogContent ?: return
        val supported = brand == "HONDA" && ecu.optBoolean("success")
        val task = dtcAction
        val canClose = !busy && task == null
        val enabled = connected && canClose && supported
        dtcDialog?.setCancelable(canClose)
        surface.removeAllViews()

        val heading = LinearLayout(this).apply { gravity = Gravity.CENTER_VERTICAL }
        val icon = ImageView(this).apply {
            setImageResource(R.drawable.ic_diag)
            setColorFilter(violet)
            background = bg(tint(violet), radius = 12)
            setPadding(dp(9), dp(9), dp(9), dp(9))
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
        }
        heading.addView(icon, LinearLayout.LayoutParams(dp(42), dp(42)))
        val title = vertical()
        add(title, text("ECU DIAGNOSTIC", 16, ink, true).apply { letterSpacing = .05f }, 0)
        add(title, text("Trouble Code Management", 12, muted), 0)
        heading.addView(title, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(10) })
        heading.addView(button("×", canClose, violet, filled = false) { dtcDialog?.dismiss() }.apply {
            contentDescription = "Tutup DTC"
            textSize = 22f
            setPadding(0, 0, 0, 0)
        }, LinearLayout.LayoutParams(dp(48), dp(48)))
        add(surface, heading, 10)

        val clearSupported = device.optBoolean("diagClearDtc")
        val resetSupported = device.optBoolean("diagResetEcm")
        val row = LinearLayout(this).apply { isBaselineAligned = false }
        val tasks = listOf(
            dtcControl(DtcOperation.READ, task, enabled, blue) { runDtc(DtcOperation.READ) },
            dtcControl(DtcOperation.CLEAR, task, enabled && clearSupported, red) { runDtc(DtcOperation.CLEAR) },
            dtcControl(DtcOperation.RESET, task, enabled && resetSupported, amber) { confirmResetEcm() }
        )
        for ((index, control) in tasks.withIndex()) {
            row.addView(control, LinearLayout.LayoutParams(0, -1, 1f).apply {
                if (index > 0) marginStart = dp(6)
            })
        }
        add(surface, row)
        if (supported && (!clearSupported || !resetSupported)) {
            add(surface, text("Clear DTC dan Reset ECM memerlukan dukungan firmware.", 12, muted), 8)
        }

        val accent = when {
            task == DtcOperation.CLEAR -> red
            task == DtcOperation.RESET -> amber
            task != null -> violet
            dtcs.isNotEmpty() -> red
            else -> teal
        }
        val summary = when {
            !supported -> "Fungsi DTC $brand belum tersedia."
            task != null -> "ECU BUSY"
            else -> dtcStatus
        }
        add(surface, text(summary, 13, accent, true).apply {
            background = bg(tint(accent), radius = 12)
            setPadding(dp(10), dp(8), dp(10), dp(8))
            accessibilityLiveRegion = View.ACCESSIBILITY_LIVE_REGION_POLITE
        })

        val body = vertical().apply {
            background = bg(0xfff2f5fd.toInt(), border, 16)
            setPadding(dp(10), dp(10), dp(10), dp(10))
        }
        val scroll = ScrollView(this).apply {
            isFillViewport = true
            addView(body)
        }
        surface.addView(scroll, LinearLayout.LayoutParams(-1, 0, 1f))
        if (task != null || dtcs.isEmpty()) {
            body.gravity = Gravity.CENTER
            if (task != null) {
                body.addView(DtcGearView(this, accent, rotating = true), LinearLayout.LayoutParams(dp(76), dp(76)).apply {
                    bottomMargin = dp(10)
                })
                add(body, text(task.progressLabel, 15, accent, true).apply {
                    gravity = Gravity.CENTER
                    letterSpacing = .07f
                    contentDescription = if (task == DtcOperation.RESET) null else task.working
                }, 0)
                if (task == DtcOperation.RESET) {
                    val stage = when (dtcResult?.optBoolean("ok")) {
                        true -> "ACK diterima · membaca ulang DTC"
                        false -> "Reset ECM ditolak atau ACK tidak diterima"
                        null -> "Mengirim perintah reset dan menunggu ACK ECU"
                    }
                    if (dtcResult?.optBoolean("ok") != false) {
                        body.addView(ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal).apply {
                            isIndeterminate = true
                            indeterminateTintList = ColorStateList.valueOf(accent)
                            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
                        }, LinearLayout.LayoutParams(-1, dp(18)).apply {
                            setMargins(dp(24), dp(10), dp(24), dp(4))
                        })
                    }
                    add(body, text(stage, 12, muted).apply {
                        gravity = Gravity.CENTER
                        accessibilityLiveRegion = View.ACCESSIBILITY_LIVE_REGION_POLITE
                    }, 0)
                }
            } else if (supported) {
                body.addView(DtcGearView(this, blue, rotating = false),
                    LinearLayout.LayoutParams(dp(57), dp(57)).apply { bottomMargin = dp(10) })
                add(body, text("TEKAN READ DTC", 14, blue, true).apply { gravity = Gravity.CENTER }, 3)
                add(body, text("untuk memindai kode gangguan ECU", 13, muted).apply { gravity = Gravity.CENTER }, 0)
            }
            return
        }

        for (item in dtcs) {
            val result = LinearLayout(this).apply {
                gravity = Gravity.CENTER_VERTICAL
                background = bg(tint(red), radius = 12)
                setPadding(dp(10), dp(9), dp(10), dp(9))
            }
            result.addView(text(item.optString("code", "DTC"), 14, red, true).apply {
                background = bg(Color.WHITE, radius = 9)
                setPadding(dp(8), dp(5), dp(8), dp(5))
            })
            result.addView(text(item.optString("desc"), 14, ink), LinearLayout.LayoutParams(0, -2, 1f).apply {
                marginStart = dp(10)
            })
            add(body, result, 6)
        }
    }

    private fun dtcControl(
        operation: DtcOperation, active: DtcOperation?, enabled: Boolean, accent: Int, action: () -> Unit
    ): Button {
        val label = if (active == operation) operation.busyLabel else operation.label
        return button(label, enabled, accent, filled = false, action = action).apply {
            val caption = operation.caption
            text = SpannableString("$caption\n$label").apply {
                setSpan(ForegroundColorSpan(if (enabled) accent else muted), 0, caption.length,
                    Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
                setSpan(RelativeSizeSpan(.80f), 0, caption.length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
            }
            textSize = 12f
            setPadding(dp(3), dp(8), dp(3), dp(8))
            minimumHeight = dp(54)
            contentDescription = label
        }
    }

    private fun updatePage() { add(content,statusPanel()); add(content,panel("INFORMASI INTERFACE","Antarmuka: NX\nVersi: ${device.optString("version","—")}\nKapasitas: ${device.optInt("updateMaxSize")/1024} KiB")); val file=panel("FILE FIRMWARE",if(fwName.isBlank()) "Belum ada file dipilih" else "$fwName\n${fwBytes?.size ?: 0} byte"); add(file,button("PILIH FILE BIN",!busy&&pending==null){pickFirmware()}); add(file,button("UPDATE FIRMWARE",connected&&!busy&&pending==null&&fwBytes!=null&&device.optBoolean("localUpdate")){confirmUpdate()},0); add(content,file); val p=panel("PROGRESS"); progressText=text("",24,blue,true); progressBar=ProgressBar(this,null,android.R.attr.progressBarStyleHorizontal).apply{max=100}; fwText=text(fwMessage); add(p,progressText!!); add(p,progressBar!!); add(p,fwText!!,0); updateProgress(); add(content,p); add(content,text("Gunakan application firmware.bin untuk antarmuka NX. Jangan gunakan BIN ECU, bootloader, atau image gabungan. Jaga suplai daya.",12,muted)); if(pending!=null&&!updating) add(content,text("Status aktivasi belum pasti. Verifikasi melalui USB apabila slot baru tidak terkonfirmasi.",12,red,true)) }
    private data class Feature(
        val title: String, val description: String, val color: Int, val icon: Int, val target: String?
    )

    private fun home() {
        val heading = LinearLayout(this).apply { gravity = Gravity.CENTER_VERTICAL }
        heading.addView(ImageView(this).apply {
            setImageResource(R.drawable.ic_ecupro)
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
        }, LinearLayout.LayoutParams(dp(36), dp(36)))
        heading.addView(text("ECUPRO", 26, ink, true).apply { letterSpacing = .04f },
            LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(8) })
        heading.addView(text("v${BuildConfig.VERSION_NAME}", 11, muted))
        add(content, heading, 12)

        val connection = if (classicAddress == null) "ESP32-C3 BLE" else "FLASHPRO SPP"
        add(content, actionCard(connection, status, if (connected) teal else blue, R.drawable.ic_connection,
            !updating && (!busy || connecting)) { chooseInterface() }.apply {
                contentDescription = "$connection. $status. Pilih perangkat."
            }, 13)
        add(content, text("Menu ECUPro", 15, ink, true), 7)

        val features = listOf(
            Feature("Diagnostic", "Sensor live dan DTC", 0xff9f275b.toInt(), R.drawable.ic_diag, "diag"),
            Feature("Remap Honda", "Editor fuel dan pengapian", 0xff48349e.toInt(), R.drawable.ic_map, "remap"),
            Feature("Update", "Firmware antarmuka", 0xff194b9d.toInt(), R.drawable.ic_update, "update"),
            Feature("About", "Informasi perangkat", 0xff854514.toInt(), R.drawable.ic_info, "about"),
            Feature("Pin ECU", "Referensi konektor", 0xff09684b.toInt(), R.drawable.ic_pin, "pins"),
            Feature("IMMO ID", "Immobilizer dan smartkey", 0xff086278.toInt(), R.drawable.ic_key, null)
        )
        val columns = if (resources.configuration.screenWidthDp >= 340 &&
            resources.configuration.fontScale <= 1.25f) 2 else 1
        for (group in features.chunked(columns)) {
            val row = LinearLayout(this).apply { setBaselineAligned(false) }
            for ((index, feature) in group.withIndex()) {
                val enabled = connected && feature.target != null &&
                    (feature.target != "update" || classicAddress == null)
                val card = layoutInflater.inflate(R.layout.feature_card, row, false)
                val fill = gradient(tint(feature.color), Color.WHITE, 16).apply { setStroke(dp(1), border) }
                card.background = if (enabled) ripple(fill, 16, false) else fill
                card.findViewById<TextView>(R.id.card_title).text = feature.title
                card.findViewById<TextView>(R.id.card_desc).text = feature.description
                card.findViewById<ImageView>(R.id.card_icon).apply {
                    setImageResource(feature.icon)
                    setColorFilter(feature.color)
                    background = bg(Color.WHITE, radius = 9)
                }
                card.findViewById<TextView>(R.id.card_footer).apply {
                    setTextColor(if (enabled) feature.color else muted)
                    text = when {
                        !connected -> "Terkunci"
                        feature.target == null -> "Segera hadir"
                        !enabled -> "Khusus BLE"
                        else -> "›"
                    }
                    if (enabled) importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
                }
                card.isEnabled = enabled
                if (enabled) feature.target?.let { target ->
                    card.isFocusable = true
                    card.setOnClickListener { go(target) }
                }
                row.addView(card, LinearLayout.LayoutParams(0, -1, 1f).apply {
                    if (index > 0) marginStart = dp(8)
                })
            }
            add(content, row, 8)
        }
    }
    private val pinColors=linkedMapOf("12V" to 0xffe33439.toInt(),"12V B+" to 0xffe33439.toInt(),"12V IGP" to 0xffff646d.toInt(),"GND" to 0xff191c20.toInt(),"K-Line" to 0xffffd000.toInt(),"CAN-H" to 0xff1678df.toInt(),"CAN-L" to 0xff9ea4a9.toInt(),"IMMO" to 0xff159a61.toInt())
    private fun pinPage(honda:Boolean) { val accent=if(honda)red else blue; add(content,panel("KETERANGAN PIN", "Cocokkan kode ECU, orientasi konektor dan pin dengan manual servis sebelum memberi tegangan 12V. Referensi belum diverifikasi.")); val profiles=pins.getJSONArray(if(honda)"honda" else "yamaha"); for(i in 0 until profiles.length()){ val p=profiles.getJSONObject(i); val card=panel(p.getString("title"),accent=accent); val scroll=HorizontalScrollView(this).apply{isFillViewport=true}; scroll.addView(PinGrid(this,p,pinColors)); add(card,scroll); val roles=p.getJSONObject("pins"); for((role,color) in pinColors){val a=roles.optJSONArray(role)?:continue; val values=(0 until a.length()).joinToString(", "){if(p.optBoolean("alpha")) "A${a.getInt(it)}" else "Pin ${a.getInt(it)}"}; val line=LinearLayout(this).apply{gravity=Gravity.CENTER_VERTICAL}; line.addView(View(this).apply{background=bg(color, radius=3)},LinearLayout.LayoutParams(dp(10),dp(10)).apply{marginEnd=dp(8)}); line.addView(text("$role: $values",13,ink,true),LinearLayout.LayoutParams(0,-2,1f)); add(card,line,5)}; val models=p.getJSONArray("models"); add(card,text((0 until models.length()).joinToString("  •  "){models.getString(it)},12,muted),0); add(content,card) } }
    @Deprecated("Native Activity back navigation")
    override fun onBackPressed() {
        if (updating || (busy && page in setOf("vehicle", "live"))) return
        when (page) {
            "home" -> super.onBackPressed()
            "vehicle" -> go("diag")
            "live" -> if (streaming) stopLive("vehicle") else go("vehicle")
            "mapCatalog" -> go("vehicle")
            "hondaPins", "yamahaPins" -> go("pins")
            else -> go("home")
        }
    }
    override fun onDestroy(){destroyed=true;dismissDtc();handler.removeCallbacksAndMessages(null);link.close();worker.shutdownNow();super.onDestroy()}
}
