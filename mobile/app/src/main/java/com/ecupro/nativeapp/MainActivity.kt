package com.ecupro.nativeapp

import android.Manifest
import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.provider.OpenableColumns
import android.util.Base64
import android.util.Log
import android.view.Gravity
import android.view.View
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
    private var page = "home"
    private var connected = false
    private var busy = false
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
    private var telemetry: TelemetryView? = null
    private val rpmHistory = ArrayDeque<Float?>()
    private var brand = "HONDA"
    private var chart = false
    private var dtcStatus = "Tekan Read DTC untuk memindai ECU."
    private var dtcAction: String? = null
    private var dtcResult: JSONObject? = null
    private var dtcScan: JSONObject? = null
    private val liveTimeout = Runnable {
        if (streaming) {
            live = JSONObject()
            updateTelemetry()
        }
    }
    private var progressText: TextView? = null
    private var progressBar: ProgressBar? = null
    private var fwText: TextView? = null
    private val pending get() = prefs.getString("pending_slot", null)
    private val ink = Color.parseColor("#202631")
    private val muted = Color.parseColor("#475569")
    private val teal = Color.parseColor("#147D70")
    private val red = Color.parseColor("#CC383C")
    private val blue = Color.parseColor("#2566AD")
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
    @android.annotation.SuppressLint("MissingPermission")
    private fun chooseInterface() {
        if (busy) return
        if (Build.VERSION.SDK_INT >= 31 &&
            checkSelfPermission(Manifest.permission.BLUETOOTH_CONNECT) != PackageManager.PERMISSION_GRANTED
        ) {
            requestPermissions(arrayOf(Manifest.permission.BLUETOOTH_CONNECT), 10)
            return
        }
        val paired = link.pairedFlashPro()
        val labels = listOf("ESP32-C3 • BLE") + paired.map { "FLASHPRO • ${it.address}" }
        AlertDialog.Builder(this).setTitle("Pilih perangkat")
            .setMessage(if (paired.isEmpty()) "Pasangkan FLASHPRO di pengaturan Bluetooth Android." else null)
            .apply {
                if (paired.isEmpty()) {
                    setPositiveButton(labels.first()) { _, _ -> selectInterface(null) }
                } else {
                    setItems(labels.toTypedArray()) { _, index ->
                        selectInterface(paired.getOrNull(index - 1)?.address)
                    }
                }
            }
            .setNegativeButton("Batal", null)
            .show()
    }

    private fun selectInterface(address: String?) {
        if (busy || classicAddress == address) return
        classicAddress = address
        prefs.edit().putString("flashpro_address", address).apply()
        handler.removeCallbacks(reconnect)
        link.close()
        connected = false
        device = JSONObject()
        resetDiagnostic()
        connect()
    }

    private fun lost() {
        connected = false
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
        busy = true; status = "Menghubungkan perangkat..."; render()
        worker.execute {
            try {
                val id = link.connect(address)
                ui {
                    if (link.isAlive()) {
                        connected = true; device = id; ecu = JSONObject(); live = JSONObject(); status = if (address == null) "ESP32-C3 terhubung lewat BLE" else "FLASHPRO terhubung lewat Bluetooth Classic"
                        pending?.takeIf { address == null }?.let { slot ->
                            val same = id.optString("id") == prefs.getString("pending_id", "")
                            val match = id.optString("runningSlot") == slot
                            fwMessage = if (same && match) "Slot baru aktif. Firmware ${id.optString("version", "—")} terhubung." else "Slot baru belum terkonfirmasi. Periksa versi melalui USB; jangan ulangi otomatis."
                            if (same && match) prefs.edit().remove("pending_slot").remove("pending_id").apply()
                        }
                    } else lost()
                    busy = false; render(); if (!connected) schedule()
                }
            } catch (e: Exception) { log(e); ui { busy = false; connected = false; status = if (address == null) "Menunggu ESP32-C3 menyala" else "FLASHPRO belum terhubung. ${e.message.orEmpty()}"; render(); schedule() } }
        }
    }
    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, grantResults: IntArray) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
        if (requestCode == 10) connect()
    }
    override fun onResume() { super.onResume(); if (::link.isInitialized && !connected && !busy) connect() }
    private fun receive(m: JSONObject) {
        when (m.optString("type")) {
            "detect_result" -> if (connected && page == "vehicle" && brand == "HONDA") ecu = m
            "diag_sensor" -> if (connected && streaming && page == "live") {
                live = m
                if (rpmHistory.size == 120) rpmHistory.removeFirst()
                rpmHistory.addLast(m.optDouble("rpm").toFloat().takeIf { it.isFinite() })
                updateTelemetry()
                handler.removeCallbacks(liveTimeout)
                handler.postDelayed(liveTimeout, 3000)
            }
            "error" -> if (connected && page == "live" && m.optString("cmd") == "diag_sensor_start") {
                streaming = false
                handler.removeCallbacks(liveTimeout)
                status = m.optString("message", "Live data gagal dimulai")
                render()
            }
            "diag_clear_result", "diag_reset_result" -> if (dtcAction != null) dtcResult = m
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
        ecu = JSONObject()
        operation {
            try {
                link.ask("info", "detect_result", timeout = 20)
                ui { if (connected) status = "INFO ECU selesai" }
            } catch (e: Exception) {
                log(e)
                ui { if (connected) status = "ECU tidak merespons INFO" }
            }
        }
    }

    private fun startLive() {
        if (!connected || busy) return
        streaming = true
        live = JSONObject()
        rpmHistory.clear()
        handler.postDelayed(liveTimeout, 3000)
        operation {
            try {
                link.send("diag_sensor_start", JSONObject().put("interval", 250))
            } catch (e: Exception) {
                ui { streaming = false; handler.removeCallbacks(liveTimeout) }
                throw e
            }
        }
    }

    private fun stopDiagnosticStream() {
        link.ask("diag_sensor_stop", "diag_sensor_stopped")
        ui {
            streaming = false
            handler.removeCallbacks(liveTimeout)
        }
    }

    private fun stopLive(destination: String? = null) = operation {
        stopDiagnosticStream()
        if (destination != null) ui { if (connected) go(destination) }
    }

    private fun runDtc(command: String, working: String) {
        if (!connected || busy) return
        dtcAction = working
        dtcScan = null
        dtcResult = null
        operation {
            try {
                link.ask(command, "diag_dtc_end", timeout = 30)
                ui {
                    if (connected) {
                        val action = dtcResult
                        val scan = dtcScan
                        val result = when {
                            action != null && !action.optBoolean("ok") ->
                                action.optString("error", "ECU tidak memberi ACK")
                            command != "diag_read_dtc" && action == null ->
                                "Respons tindakan ECU tidak diterima."
                            command == "diag_reset_ecm" ->
                                action?.optString("note", "Reset ECM mendapat ACK.") ?: ""
                            command == "diag_clear_dtc" && action?.optBoolean("readbackValid") != true ->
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
                ui { dtcAction = null }
            }
        }
    }

    private fun confirmDtc(reset: Boolean) {
        val label = if (reset) "Reset ECM" else "Clear DTC"
        AlertDialog.Builder(this).setTitle(label)
            .setMessage(if (reset) "Kirim perintah reset ke ECU Honda?" else "Hapus kode tersimpan di ECU Honda?")
            .setNegativeButton("Batal", null)
            .setPositiveButton(label) { _, _ ->
                val capability = if (reset) "diagResetEcm" else "diagClearDtc"
                if (page == "dtc" && brand == "HONDA" && ecu.optBoolean("success") &&
                    device.optBoolean(capability)
                ) {
                    if (reset) runDtc("diag_reset_ecm", "Mengirim reset ECM…")
                    else runDtc("diag_clear_dtc", "Menghapus kode DTC…")
                }
            }.show()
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
    private fun panel(title: String, body: String = "", accent: Int = ink): LinearLayout = vertical().apply { background = bg(Color.WHITE,0xffe1e4e9.toInt()); setPadding(dp(14),dp(14),dp(14),dp(14)); add(this,text(title,14,accent,true),8); if(body.isNotEmpty()) add(this,text(body,14,muted),0) }
    private fun button(label: String, enabled: Boolean = true, action: () -> Unit) = Button(this).apply { text = label; isAllCaps = false; isEnabled = enabled; setOnClickListener { action() } }
    private fun statusPanel() = panel(if(connected) "INTERFACE SIAP" else "INTERFACE STANDBY", status + if(connected) "\nFirmware ${device.optString("version","—")}" else "",if(connected) teal else 0xffad741e.toInt()).apply { background = bg(if(connected) 0xffe2f5ef.toInt() else 0xfffff4e2.toInt()) }
    private fun go(next: String) { if (next != "home" && (!connected || !link.isAlive())) return; page = next; findViewById<ScrollView>(R.id.scroll).scrollTo(0,0); render() }
    private fun render() {
        if(destroyed) return
        content.removeAllViews(); liveText=null; telemetry=null; sensorValues.clear(); progressText=null; progressBar=null; fwText=null
        findViewById<View>(R.id.header).visibility = if(page=="home") View.GONE else View.VISIBLE
        findViewById<TextView>(R.id.title).text = when(page){"diag"->"DIAGNOSTIC";"vehicle"->"$brand DIAGNOSTIC";"live"->"Live Diagnostic";"dtc"->"ECU Diagnostic";"about"->"ABOUT ECUPRO";"update"->"UPDATE FIRMWARE";"pins"->"PIN ECU";"hondaPins"->"HONDA PIN ECM";"yamahaPins"->"YAMAHA PIN ECU";else->"ECUPRO"}
        findViewById<TextView>(R.id.subtitle).text = if(page.contains("pins",true)) "REFERENSI KONEKTOR" else "SMART DIAGNOSTIC TOOL"
        when(page) {
            "home" -> home()
            "diag" -> diagnosticBrands()
            "vehicle" -> diagnosticOverview()
            "live" -> livePage()
            "dtc" -> dtcPage()
            "about" -> { add(content,statusPanel()); add(content,panel("APP INFO","ECUPRO v${BuildConfig.VERSION_NAME}\nAntarmuka: ${device.optString("connection", "ESP32-C3 BLE")}\nKoneksi otomatis\nDiagnostic, Update, About, PIN ECU")); add(content,panel("FIRMWARE INFO","Firmware: ${device.optString("version","—")}\nStatus: ${if(connected) "Terhubung" else "Offline"}")); add(content,panel("ECU LAST INFO","Model: ${ecu.optString("model","—")}\nPart: ${ecu.optString("part","—")}\nECM ID: ${ecu.optString("rawId","—")}")) }
            "update" -> updatePage()
            "pins" -> { add(content,text("PILIH MEREK",12,muted,true)); for(b in listOf("honda","yamaha")) add(content,panel(b.uppercase(),"Referensi pin konektor\n${pins.getJSONArray(b).length()} tipe konektor tersedia\n\nLIHAT REFERENSI  ›",if(b=="honda") red else blue).apply { setOnClickListener { go(b+"Pins") } }) }
            "hondaPins","yamahaPins" -> pinPage(page=="hondaPins")
        }
    }
    private fun diagnosticBrands() {
        add(content, statusPanel())
        for ((name, accent) in listOf("HONDA" to red, "YAMAHA" to blue)) {
            add(content, panel(name, "Diagnostik ECU ${name.lowercase().replaceFirstChar { it.uppercase() }}  ›", accent).apply {
                setOnClickListener {
                    brand = name
                    resetDiagnostic()
                    go("vehicle")
                }
            })
        }
    }

    private fun diagnosticOverview() {
        val honda = brand == "HONDA"
        val ready = honda && ecu.optBoolean("success")
        val details = when {
            !honda -> "Backend diagnostik Yamaha belum tersedia di firmware."
            ready -> listOf(
                ecu.optString("model", "—"),
                "ECM ID  ${ecu.optString("rawId", "—")}",
                "Part No.  ${ecu.optString("part", "—")}",
                "Flash Count  ${if (ecu.optBoolean("flashCountValid")) ecu.optString("flashCount") else "—"}"
            ).joinToString("\n")
            else -> "Tekan Info ECU untuk mengidentifikasi ECU."
        }
        add(content, statusPanel())
        val infoCard = panel("Info ECU", details)
        add(infoCard, button(if (ready) "Refresh ECU Info" else "Info ECU", honda && !busy && connected) { info() }, 0)
        add(content, infoCard)
        for ((title, detail, target) in listOf(
            Triple("Live Dashboard", "Gauge, grafik RPM dan nilai sensor", "live"),
            Triple("Diagnostic / DTC", "Baca dan hapus kode gangguan", "dtc")
        )) {
            val card = panel(title, detail)
            add(card, button("Buka", !busy && connected && (ready || !honda)) { go(target) }, 0)
            add(content, card)
        }
    }

    private fun livePage() {
        val supported = brand == "HONDA" && ecu.optBoolean("success")
        add(content, statusPanel())
        val card = panel(if (chart) "Grafik RPM" else "Putaran mesin")
        liveText = text("", 16, ink, true)
        add(card, liveText!!)
        val view = TelemetryView(this, teal)
        telemetry = view
        card.addView(view, LinearLayout.LayoutParams(-1, dp(190)))
        add(card, button(if (chart) "Tampilkan gauge" else "Tampilkan grafik") { chart = !chart; render() }, 0)
        add(content, card)
        val actions = LinearLayout(this)
        val enabled = connected && !busy && supported
        actions.addView(button(if (streaming) "Stop" else "Start Live", enabled) {
            if (streaming) stopLive() else startLive()
        }, LinearLayout.LayoutParams(0, -2, 1f))
        actions.addView(button("DTC", enabled) {
            if (streaming) stopLive("dtc") else go("dtc")
        }, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(8) })
        add(content, actions)
        if (!supported) add(content, text("Telemetri $brand belum tersedia.", color = muted))

        for ((group, fields) in sensorGroups) {
            val section = panel(group, accent = muted)
            for (field in fields) {
                val row = LinearLayout(this).apply {
                    gravity = Gravity.CENTER_VERTICAL
                    background = bg(0xfff2f5f8.toInt(), radius = 10)
                    setPadding(dp(10), dp(8), dp(10), dp(8))
                }
                val name = vertical()
                add(name, text(field.label, 14, ink, true), 0)
                if (field.description.isNotEmpty()) add(name, text(field.description, 12, muted), 0)
                row.addView(name, LinearLayout.LayoutParams(0, -2, 1f))
                val value = text("—", 16, teal, true).apply {
                    gravity = Gravity.END
                    setPadding(dp(8), 0, 0, 0)
                }
                row.addView(value)
                sensorValues[field.key] = value
                add(section, row, 5)
            }
            add(content, section)
        }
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
            SensorField("GEAR", "gear", "Posisi Gigi")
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
            SensorField("O2 RES", "o2", "O2 Response", decimals = 4),
            SensorField("AFR", "afr", "Rasio Udara-BBM", ":1", 2),
            SensorField("STF", "stf", "Koreksi BBM", decimals = 4)
        ),
        "SWITCH" to listOf(
            SensorField("Starter", "starter", isSwitch = true),
            SensorField("Side Stand", "side_stand", isSwitch = true),
            SensorField("Bank Angle", "bank_angle", isSwitch = true),
            SensorField("Fuel Pump", "fuelPump", isSwitch = true),
            SensorField("Fan", "fan", isSwitch = true)
        )
    )
    private val sensorValues = mutableMapOf<String, TextView>()

    private fun updateTelemetry() {
        liveText?.text = when {
            !streaming -> "Standby"
            live.length() == 0 -> "Menunggu data sensor ECU"
            else -> "Live"
        }
        val rpm = live.optDouble("rpm").toFloat().takeIf { it.isFinite() }
        telemetry?.update(chart, rpm, rpmHistory.toList())
        for ((_, fields) in sensorGroups) {
            for (field in fields) {
                val value = if (field.isSwitch) {
                    when (live.opt(field.key)) {
                        true, 1 -> "ON"
                        false, 0 -> "OFF"
                        else -> "—"
                    }
                } else {
                    val number = live.optDouble(field.key)
                    if (number.isFinite()) {
                        val digits = String.format(java.util.Locale.getDefault(), "%.${field.decimals}f", number)
                        if (field.unit.isEmpty()) digits else "$digits ${field.unit}"
                    } else "—"
                }
                sensorValues[field.key]?.text = value
            }
        }
    }

    private fun dtcPage() {
        val supported = brand == "HONDA" && ecu.optBoolean("success")
        val enabled = connected && !busy && supported
        add(content, statusPanel())
        val controls = panel("Trouble Code Management")
        add(controls, button("Read DTC", enabled) { runDtc("diag_read_dtc", "Memindai kode DTC…") })
        val clearSupported = device.optBoolean("diagClearDtc")
        val resetSupported = device.optBoolean("diagResetEcm")
        add(controls, button("Clear DTC", enabled && clearSupported) { confirmDtc(false) })
        add(controls, button("Reset ECM", enabled && resetSupported) { confirmDtc(true) }, 0)
        if (supported && (!clearSupported || !resetSupported)) {
            add(controls, text("Clear DTC dan Reset ECM memerlukan dukungan firmware.", 13, muted), 0)
        }
        add(content, controls)
        val message = when {
            !supported -> "Fungsi DTC $brand belum tersedia."
            dtcAction != null -> dtcAction.orEmpty()
            else -> dtcStatus
        }
        val results = panel("Hasil pemindaian", message)
        if (dtcAction != null) add(results, ProgressBar(this))
        for (item in dtcs) {
            add(results, text("${item.optString("code", "DTC")}  ${item.optString("desc")}", 15, ink, true))
        }
        add(content, results)
    }

    private fun updatePage() { add(content,statusPanel()); add(content,panel("INFORMASI INTERFACE","Antarmuka: NX\nVersi: ${device.optString("version","—")}\nKapasitas: ${device.optInt("updateMaxSize")/1024} KiB")); val file=panel("FILE FIRMWARE",if(fwName.isBlank()) "Belum ada file dipilih" else "$fwName\n${fwBytes?.size ?: 0} byte"); add(file,button("PILIH FILE BIN",!busy&&pending==null){pickFirmware()}); add(file,button("UPDATE FIRMWARE",connected&&!busy&&pending==null&&fwBytes!=null&&device.optBoolean("localUpdate")){confirmUpdate()},0); add(content,file); val p=panel("PROGRESS"); progressText=text("",24,blue,true); progressBar=ProgressBar(this,null,android.R.attr.progressBarStyleHorizontal).apply{max=100}; fwText=text(fwMessage); add(p,progressText!!); add(p,progressBar!!); add(p,fwText!!,0); updateProgress(); add(content,p); add(content,text("Gunakan application firmware.bin untuk antarmuka NX. Jangan gunakan BIN ECU, bootloader, atau image gabungan. Jaga suplai daya.",12,muted)); if(pending!=null&&!updating) add(content,text("Status aktivasi belum pasti. Verifikasi melalui USB apabila slot baru tidak terkonfirmasi.",12,red,true)) }
    private data class Feature(val title:String,val desc:String,val color:Int,val fill:Int,val icon:Int,val target:String?)
    private fun home() {
        val word=text("ECUPRO",30,ink,true); word.text=android.text.SpannableString("ECUPRO").apply { setSpan(android.text.style.ForegroundColorSpan(red),0,3,0) }; add(content,word,2); add(content,text("SMART DIAGNOSTIC TOOL",11,muted,true).apply{letterSpacing=.12f},18); add(content,statusPanel(),8); add(content,button(if (classicAddress == null) "Perangkat • ESP32-C3 BLE" else "Perangkat • FLASHPRO SPP", !busy) { chooseInterface() },18); add(content,text("TOOLS",14,teal,true),2); add(content,text("Pilih fungsi yang ingin digunakan",13,muted),12)
        val f=listOf(Feature("DIAGNOSTIC","Baca DTC dan monitor sensor",0xffcf505f.toInt(),0xfffff1f3.toInt(),R.drawable.ic_diag,"diag"),Feature("REMAP ECU","Edit map dan limiter",0xff7865da.toInt(),0xfff4f0ff.toInt(),R.drawable.ic_map,null),Feature("UPDATE","Pembaruan firmware",blue,0xfff0f5ff.toInt(),R.drawable.ic_update,"update"),Feature("ABOUT","Informasi perangkat",0xffbd802c.toInt(),0xfffff7eb.toInt(),R.drawable.ic_info,"about"),Feature("PIN ECU","Referensi pin konektor",0xff31975d.toInt(),0xffedfbf2.toInt(),R.drawable.ic_pin,"pins"),Feature("IMMO ID","Immobilizer dan smartkey",teal,0xffecfbfa.toInt(),R.drawable.ic_key,null))
        val cols=if(resources.configuration.screenWidthDp>=340 && resources.configuration.fontScale<=1.25f) 2 else 1
        for(group in f.chunked(cols)) { val row=LinearLayout(this).apply{orientation=LinearLayout.HORIZONTAL;setBaselineAligned(false)}; for((index,item) in group.withIndex()) { val card=layoutInflater.inflate(R.layout.feature_card,row,false); card.background=bg(item.fill,item.color and 0x66ffffff); card.findViewById<TextView>(R.id.card_title).text=item.title; card.findViewById<TextView>(R.id.card_desc).text=item.desc; card.findViewById<ImageView>(R.id.card_icon).apply{setImageResource(item.icon);setColorFilter(item.color)}; card.findViewById<TextView>(R.id.card_footer).apply{text=if(!connected) "Terkunci" else if(item.target==null) "Segera hadir" else if(item.target=="update" && classicAddress!=null) "Khusus BLE" else "›";setTextColor(item.color)}; card.isEnabled = connected && item.target != null && (item.target != "update" || classicAddress == null); card.alpha = if (connected) 1f else .6f; if (card.isEnabled) item.target?.let { dest -> card.setOnClickListener { go(dest) } }; row.addView(card,LinearLayout.LayoutParams(0,-1,1f).apply{if(index>0)marginStart=dp(10)}) }; add(content,row) }
    }
    private val pinColors=linkedMapOf("12V" to 0xffe33439.toInt(),"12V B+" to 0xffe33439.toInt(),"12V IGP" to 0xffff646d.toInt(),"GND" to 0xff191c20.toInt(),"K-Line" to 0xffffd000.toInt(),"CAN-H" to 0xff1678df.toInt(),"CAN-L" to 0xff9ea4a9.toInt(),"IMMO" to 0xff159a61.toInt())
    private fun pinPage(honda:Boolean) { val accent=if(honda)red else blue; add(content,panel("KETERANGAN PIN", "Cocokkan kode ECU, orientasi konektor dan pin dengan manual servis sebelum memberi tegangan 12V. Referensi belum diverifikasi.")); val profiles=pins.getJSONArray(if(honda)"honda" else "yamaha"); for(i in 0 until profiles.length()){ val p=profiles.getJSONObject(i); val card=panel(p.getString("title"),accent=accent); val scroll=HorizontalScrollView(this).apply{isFillViewport=true}; scroll.addView(PinGrid(this,p,pinColors)); add(card,scroll); val roles=p.getJSONObject("pins"); for((role,color) in pinColors){val a=roles.optJSONArray(role)?:continue; val values=(0 until a.length()).joinToString(", "){if(p.optBoolean("alpha")) "A${a.getInt(it)}" else "Pin ${a.getInt(it)}"}; val line=LinearLayout(this).apply{gravity=Gravity.CENTER_VERTICAL}; line.addView(View(this).apply{background=bg(color, radius=3)},LinearLayout.LayoutParams(dp(10),dp(10)).apply{marginEnd=dp(8)}); line.addView(text("$role: $values",13,ink,true),LinearLayout.LayoutParams(0,-2,1f)); add(card,line,5)}; val models=p.getJSONArray("models"); add(card,text((0 until models.length()).joinToString("  •  "){models.getString(it)},12,muted),0); add(content,card) } }
    @Deprecated("Native Activity back navigation")
    override fun onBackPressed() {
        if (updating || (busy && page in setOf("vehicle", "live", "dtc"))) return
        when (page) {
            "home" -> super.onBackPressed()
            "vehicle" -> go("diag")
            "live" -> if (streaming) stopLive("vehicle") else go("vehicle")
            "dtc" -> go("vehicle")
            "hondaPins", "yamahaPins" -> go("pins")
            else -> go("home")
        }
    }
    override fun onDestroy(){destroyed=true;handler.removeCallbacksAndMessages(null);link.close();worker.shutdownNow();super.onDestroy()}
}
