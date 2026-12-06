package com.ecupro.nativeapp

import android.annotation.SuppressLint
import android.bluetooth.*
import android.content.Context
import android.os.Build
import android.util.Log
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.util.UUID
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit

/** All blocking operations run on a single worker. Callbacks never block. */
@SuppressLint("MissingPermission")
@Suppress("DEPRECATION")
class DeviceLink(private val context: Context, private val onMessage: (JSONObject) -> Unit, private val onLost: () -> Unit) {
    companion object {
        const val ADDRESS = "02:71:9A:46:83:42"
        const val PROTOCOL = "ecupro-direct/1"
        val SERVICE = UUID.fromString("6e400001-b5a3-f393-e0a9-e50e24dcca9e")
        val RX = UUID.fromString("6e400002-b5a3-f393-e0a9-e50e24dcca9e")
        val TX = UUID.fromString("6e400003-b5a3-f393-e0a9-e50e24dcca9e")
        private val SPP = UUID.fromString("00001101-0000-1000-8000-00805f9b34fb")
        val CCC = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")
    }
    private data class Event(val kind: String, val status: Int)
    private val events = LinkedBlockingQueue<Event>()
    private val messages = LinkedBlockingQueue<JSONObject>()
    private val buffer = ByteArrayOutputStream()
    private var dropping = false
    @Volatile private var gatt: BluetoothGatt? = null
    @Volatile private var alive = false
    @Volatile private var mtu = 23
    @Volatile private var classic: BluetoothSocket? = null
    private var writer: BluetoothGattCharacteristic? = null
    @Volatile private var waiting = false
    private val cb = object : BluetoothGattCallback() {
        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) {
            if (g !== gatt) return
            if (status == BluetoothGatt.GATT_SUCCESS && newState == BluetoothProfile.STATE_CONNECTED) {
                alive = true; events.offer(Event("connect", status))
            } else if (status != BluetoothGatt.GATT_SUCCESS || newState == BluetoothProfile.STATE_DISCONNECTED) {
                alive = false; events.offer(Event("closed", status)); messages.offer(JSONObject().put("type", "transport_closed")); onLost()
            }
        }
        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) { if (g === gatt) events.offer(Event("services", status)) }
        override fun onMtuChanged(g: BluetoothGatt, value: Int, status: Int) { if (g === gatt) { if (status == 0) mtu = value; events.offer(Event("mtu", status)) } }
        override fun onDescriptorWrite(g: BluetoothGatt, d: BluetoothGattDescriptor, status: Int) { if (g === gatt && d.uuid == CCC) events.offer(Event("notify", status)) }
        override fun onCharacteristicWrite(g: BluetoothGatt, c: BluetoothGattCharacteristic, status: Int) { if (g === gatt && c.uuid == RX) events.offer(Event("write", status)) }
        override fun onCharacteristicChanged(g: BluetoothGatt, c: BluetoothGattCharacteristic, value: ByteArray) { if (g === gatt && c.uuid == TX) receive(value) }
        override fun onCharacteristicChanged(g: BluetoothGatt, c: BluetoothGattCharacteristic) { if (Build.VERSION.SDK_INT < 33 && g === gatt && c.uuid == TX) receive(c.value ?: byteArrayOf()) }
    }
    @Synchronized private fun receive(data: ByteArray, count: Int = data.size) {
        for (index in 0 until count) {
            val b = data[index]
            if (dropping) { if (b.toInt() == 10) dropping = false; continue }
            if (b.toInt() == 10) {
                val line = buffer.toString("UTF-8").trim(); buffer.reset()
                if (line.isNotEmpty()) try {
                    val m = JSONObject(line)
                    onMessage(m)
                    if (waiting && m.optString("type") !in setOf("log", "live_data", "diag_sensor", "diag_dtc_item", "diag_dtc_start")) messages.offer(m)
                } catch (e: Exception) { if (BuildConfig.DEBUG) Log.d("ECUPRO", "Frame invalid", e) }
            } else {
                buffer.write(b.toInt()); if (buffer.size() > 32768) { buffer.reset(); dropping = true }
            }
        }
    }
    private fun event(kind: String, seconds: Long = 10) {
        val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(seconds)
        while (true) {
            val left = deadline - System.nanoTime(); check(left > 0) { "Timeout antarmuka ($kind)" }
            val e = events.poll(left, TimeUnit.NANOSECONDS) ?: error("Timeout antarmuka ($kind)")
            check(e.kind != "closed") { "Antarmuka terputus" }
            if (e.kind == kind) { check(e.status == 0) { "Operasi antarmuka gagal ($kind)" }; return }
        }
    }
    fun pairedClassicDevices(): List<BluetoothDevice> =
        context.getSystemService(BluetoothManager::class.java).adapter?.bondedDevices.orEmpty()
            .filter { it.type != BluetoothDevice.DEVICE_TYPE_LE }
            .sortedWith(compareBy<BluetoothDevice> { !it.name.orEmpty().contains("FLASHPRO", ignoreCase = true) }
                .thenBy { it.address })

    fun connect(classicAddress: String? = null): JSONObject {
        close(); events.clear(); messages.clear(); mtu = 23
        val adapter = context.getSystemService(BluetoothManager::class.java).adapter ?: error("Antarmuka nirkabel tidak tersedia")
        check(adapter.isEnabled) { "Aktifkan koneksi nirkabel di HP" }
        if (classicAddress != null) return connectFlashPro(classicAddress)
        val d = adapter.getRemoteDevice(ADDRESS)
        // Callback is dispatched asynchronously by Android's GATT client.
        gatt = d.connectGatt(context, false, cb, BluetoothDevice.TRANSPORT_LE) ?: error("Koneksi gagal")
        try {
            event("connect", 8); val g = requireNotNull(gatt)
            if (g.requestMtu(247)) { try { event("mtu", 5) } catch (e: Exception) { if (!alive) throw e; mtu = 23 } }
            check(g.discoverServices()); event("services")
            val s = g.getService(SERVICE) ?: error("Firmware tidak sesuai")
            writer = s.getCharacteristic(RX) ?: error("Antarmuka tidak sesuai")
            val tx = s.getCharacteristic(TX) ?: error("Antarmuka tidak sesuai")
            check(g.setCharacteristicNotification(tx, true))
            val desc = tx.getDescriptor(CCC) ?: error("Notifikasi tidak tersedia")
            val enable = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
            val sent = if (Build.VERSION.SDK_INT >= 33) g.writeDescriptor(desc, enable) == 0 else { desc.value = enable; g.writeDescriptor(desc) }
            check(sent); event("notify")
            val id = ask("get_device_id", "device_id", timeout = 5)
            check(id.optString("protocol") == PROTOCOL && id.optString("id").isNotBlank()) { "Firmware tidak sesuai" }
            return id
        } catch (e: Exception) { close(); throw e }
    }
    private fun connectFlashPro(address: String): JSONObject {
        val device = pairedClassicDevices().firstOrNull { it.address == address }
            ?: error("Pasangkan perangkat FLASHPRO di pengaturan Bluetooth")
        val socket = device.createRfcommSocketToServiceRecord(SPP)
        classic = socket
        try {
            socket.connect()
            synchronized(this) {
                check(classic === socket) { "Koneksi dibatalkan" }
                alive = true
            }
            Thread({ readFlashPro(socket) }, "ECUPro-RFCOMM").apply {
                isDaemon = true
                start()
            }
            val id = ask("get_device_id", "device_id", timeout = 5)
            check(id.optString("id").isNotBlank()) { "Identitas FLASHPRO tidak tersedia" }
            val features = ask("get_features", "features", timeout = 5)
            check(features.optBoolean("honda_diag")) { "Firmware diagnostik FLASHPRO tidak sesuai" }
            val knownFirmware = id.optString("version") in setOf("0.0.2.8", "0.0.2.9", "0.0.2.9-honda-diag")
            return id.put("connection", "FLASHPRO SPP")
                .put("diagClearDtc", knownFirmware)
                .put("diagResetEcm", knownFirmware)
                .put("localUpdate", false)
        } catch (e: Exception) {
            close()
            throw e
        }
    }

    private fun readFlashPro(socket: BluetoothSocket) {
        try {
            val input = socket.inputStream
            val buffer = ByteArray(1024)
            while (classic === socket) {
                val count = input.read(buffer)
                if (count < 0) break
                synchronized(this) {
                    if (classic === socket && count > 0) receive(buffer, count)
                }
            }
        } catch (e: java.io.IOException) {
            if (BuildConfig.DEBUG) Log.d("ECUPRO", "RFCOMM closed", e)
        } finally {
            synchronized(this) {
                if (classic === socket) {
                    close()
                    onLost()
                }
            }
        }
    }

    fun priority(high: Boolean) { try { gatt?.requestConnectionPriority(if (high) BluetoothGatt.CONNECTION_PRIORITY_HIGH else BluetoothGatt.CONNECTION_PRIORITY_BALANCED) } catch (_: Exception) {} }
    fun send(cmd: String, fields: JSONObject = JSONObject()) {
        val data = JSONObject().put("type", "cmd").put("name", cmd)
        fields.keys().forEach { data.put(it, fields.get(it)) }
        val bytes = (data.toString() + "\n").toByteArray(Charsets.UTF_8)
        classic?.let { socket ->
            check(alive) { "Antarmuka terputus" }
            socket.outputStream.write(bytes)
            return
        }
        val g = gatt ?: error("Antarmuka belum terhubung"); val c = writer ?: error("Antarmuka belum siap")
        val max = (mtu - 3).coerceIn(20, 244)
        var i = 0
        while (i < bytes.size) {
            check(alive && g === gatt) { "Antarmuka terputus" }
            val end = minOf(i + max, bytes.size); val part = bytes.copyOfRange(i, end)
            val sent = if (Build.VERSION.SDK_INT >= 33) g.writeCharacteristic(c, part, BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT) == 0 else { c.writeType = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT; c.value = part; g.writeCharacteristic(c) }
            check(sent) { "Pengiriman gagal" }; event("write"); i = end
        }
    }
    fun ask(cmd: String, type: String, fields: JSONObject = JSONObject(), frames: List<JSONObject>? = null, timeout: Long = 15): JSONObject {
        messages.clear(); waiting = true
        val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(timeout)
        fun relevant(m: JSONObject): Boolean = m.optString("type") == type || m.optString("type") == "transport_closed" || (cmd.startsWith("fw_") && m.optString("type") == "fw_result" && !m.optBoolean("ok", true)) || (m.optString("type") == "error" && m.optString("cmd") == cmd)
        fun validate(m: JSONObject): JSONObject {
            check(m.optString("type") == type && m.optBoolean("ok", true) && m.optBoolean("success", true)) { m.optString("error", m.optString("message", "Operasi gagal")) }; return m
        }
        try {
            if (frames == null) send(cmd, fields) else for (f in frames) {
                check(System.nanoTime() < deadline) { "Transfer timeout" }
                while (true) { val m = messages.poll() ?: break; if (relevant(m)) return validate(m) }
                send(cmd, f)
            }
            while (true) {
                val left = deadline - System.nanoTime(); check(left > 0) { "Operasi timeout" }
                val m = messages.poll(left, TimeUnit.NANOSECONDS) ?: error("Operasi timeout")
                if (relevant(m)) return validate(m)
            }
        } finally { waiting = false; messages.clear() }
    }
    fun isAlive() = alive
    @Synchronized fun close() {
        val socket = classic
        classic = null
        if (socket != null) try { socket.close() } catch (_: java.io.IOException) {}
        val old = gatt; gatt = null; alive = false; writer = null
        if (old != null) { try { old.disconnect() } catch (_: Exception) {}; try { old.close() } catch (_: Exception) {} }
        events.offer(Event("closed", -1)); messages.offer(JSONObject().put("type", "transport_closed"))
        buffer.reset(); dropping = false
    }
}
