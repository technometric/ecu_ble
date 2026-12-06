package com.ecupro.nativeapp

import org.json.JSONArray
import org.json.JSONObject
import kotlin.math.abs
import kotlin.math.round

internal enum class MapChannel(val label: String, val unit: String, val key: String) {
    FUEL("Fuel TPS", "ms", "fuel_ms"),
    FUEL_IAP("Fuel IAP", "ms", "fuel_iap_ms"),
    IGNITION("Pengapian", "°", "ignition_deg");

    fun accepts(value: Double): Boolean =
        value.isFinite() && abs(value) <= 1_000_000 && (this == IGNITION || value >= 0)
}

internal class HondaRemapMap private constructor(
    val name: String,
    val rpm: List<Int>,
    val tps: List<Double>,
    val iap: List<Double>,
    private val profile: String?,
    private val reference: Map<MapChannel, List<List<Double>>>,
    private val tables: Map<MapChannel, List<MutableList<Double>>>
) {
    fun hasChannel(channel: MapChannel) = channel in tables

    fun loadAxis(channel: MapChannel) = if (channel == MapChannel.FUEL_IAP) iap else tps

    fun value(channel: MapChannel, row: Int, column: Int) = tables.getValue(channel)[row][column]

    fun original(channel: MapChannel, row: Int, column: Int) = reference.getValue(channel)[row][column]

    fun set(channel: MapChannel, row: Int, column: Int, value: Double) {
        require(channel.accepts(value)) { "Nilai ${channel.label} tidak valid." }
        tables.getValue(channel)[row][column] = value
    }

    fun snapshot(): JSONObject = JSONObject()
        .put("format", FORMAT)
        .put("name", name)
        .put("rpm", JSONArray(rpm))
        .put("tps_percent", JSONArray(tps))
        .apply {
            if (iap.isNotEmpty()) put("iap_kpa", JSONArray(iap))
            if (profile != null) put("profile", profile)
        }
        .put("tables", serializeTables(tables))
        .put("reference", serializeTables(reference))

    private fun serializeTables(values: Map<MapChannel, List<List<Double>>>): JSONObject =
        JSONObject().apply {
            for ((channel, rows) in values) put(channel.key, JSONArray(rows.map { JSONArray(it) }))
        }

    companion object {
        private const val PCX_PROFILE = "pcx150-k97g-n01"
        private const val FORMAT = "ecupro-honda-map/1"

        fun fromJson(json: JSONObject): HondaRemapMap {
            require(json.optString("format") == FORMAT) { "Format proyek map tidak dikenali." }
            val profile = json.optString("profile").takeIf { it == PCX_PROFILE }
            val ordered = profile == null
            val rpm = axis(json.getJSONArray("rpm"), 0.0..30_000.0, ordered).map {
                require(it == it.toInt().toDouble()) { "Sumbu RPM harus bilangan bulat." }
                it.toInt()
            }
            val tps = axis(json.getJSONArray("tps_percent"), 0.0..100.0, ordered)
            val iap = json.optJSONArray("iap_kpa")?.let { axis(it, 0.0..110.0, ordered) }.orEmpty()
            val tables = readTables(json.getJSONObject("tables"), tps.size, iap.size, rpm.size)
            val reference = json.optJSONObject("reference")?.let { readTables(it, tps.size, iap.size, rpm.size) } ?: tables
            return HondaRemapMap(json.optString("name").trim().take(80).ifEmpty { "Map Honda" },
                rpm, tps, iap, profile, reference, tables.mapValues { (_, rows) -> rows.map { it.toMutableList() } })
        }

        private fun axis(array: JSONArray, bounds: ClosedFloatingPointRange<Double>, ordered: Boolean): List<Double> {
            require(array.length() in 2..64) { "Setiap sumbu harus memiliki 2–64 titik." }
            val result = List(array.length()) { numeric(array, it) }
            require(result.all { it in bounds } && (!ordered || result.zipWithNext().all { (left, right) -> left < right })) {
                "Urutan atau rentang nilai sumbu tidak valid."
            }
            return result
        }

        private fun readTables(doc: JSONObject, tpsRows: Int, iapRows: Int, columns: Int): Map<MapChannel, List<List<Double>>> =
            MapChannel.values().filter { it != MapChannel.FUEL_IAP || iapRows > 0 }.associateWith { channel ->
                val rows = if (channel == MapChannel.FUEL_IAP) iapRows else tpsRows
                val table = doc.getJSONArray(channel.key)
                require(table.length() == rows) { "Jumlah baris ${channel.label} harus sama dengan sumbu beban." }
                List(rows) { row ->
                    val values = table.getJSONArray(row)
                    require(values.length() == columns) { "Jumlah kolom ${channel.label} harus sama dengan sumbu RPM." }
                    List(columns) { column ->
                        numeric(values, column).also {
                            require(channel.accepts(it)) { "Nilai ${channel.label} tidak valid." }
                        }
                    }
                }
            }

        private fun numeric(array: JSONArray, index: Int): Double =
            (array.get(index) as? Number)?.toDouble()?.takeIf { it.isFinite() }
                ?: throw IllegalArgumentException("Titik sumbu dan sel harus berupa angka.")

        fun fromPcx150Bin(name: String, data: ByteArray): HondaRemapMap {
            require(data.size == PCX_BIN_SIZE) {
                "Pilih BIN PCX 150 K97G-N01 yang sudah didekode (393.216 byte)."
            }
            val bytes = java.nio.ByteBuffer.wrap(data).order(java.nio.ByteOrder.LITTLE_ENDIAN)
            fun u8(offset: Int) = bytes.get(offset).toInt() and 0xff
            fun u16(offset: Int) = bytes.getShort(offset).toInt() and 0xffff
            val rpm = List(35) { u16(0x19666 + it * 2) }
            val tps = List(25) { u16(0x19634 + it * 2) / 10.0 }
            val iap = List(25) { u8(0x1961B + it) / 2.514 }
            require(rpm.distinct().size > 1 && tps.distinct().size > 1 && iap.distinct().size > 1) {
                "Sumbu BIN tidak cocok dengan profil PCX 150 K97G-N01."
            }
            val tables = MapChannel.values().associateWith { channel ->
                // The binary stores RPM rows. The editor displays RPM columns.
                JSONArray(List(25) { load ->
                    JSONArray(List(35) { speed ->
                        val index = speed * 25 + load
                        when (channel) {
                            MapChannel.FUEL -> u16(0x19D82 + index * 2) / 1000.0
                            MapChannel.FUEL_IAP -> u16(0x196AC + index * 2) / 1000.0
                            MapChannel.IGNITION -> u8(0x1A47B + index) / 255.0 * 87.85 - 14.7
                        }
                    })
                })
            }
            return fromJson(JSONObject().put("format", FORMAT).put("name", name).put("profile", PCX_PROFILE)
                .put("rpm", JSONArray(rpm)).put("tps_percent", JSONArray(tps))
                .put("iap_kpa", JSONArray(iap)).put("tables", JSONObject().apply {
                    for ((channel, grid) in tables) put(channel.key, grid)
                }))
        }

        const val PCX_BIN_SIZE = 393_216

        fun example(): HondaRemapMap {
            val rpm = listOf(1000, 2000, 3000, 4000, 5000, 6500, 8000, 9500)
            val tps = listOf(0.0, 10.0, 25.0, 45.0, 70.0, 100.0)
            val reference = listOf(MapChannel.FUEL, MapChannel.IGNITION).associateWith { channel ->
                tps.map { load ->
                    rpm.map { speed ->
                        when (channel) {
                            MapChannel.FUEL, MapChannel.FUEL_IAP -> round((1.15 + load * .048 + speed * .00014) * 100) / 100
                            MapChannel.IGNITION -> round((9 + speed * .0021 - load * .047) * 10) / 10
                        }
                    }
                }
            }
            return HondaRemapMap("Contoh sintetis Honda", rpm, tps, emptyList(), null, reference,
                reference.mapValues { (_, rows) -> rows.map { it.toMutableList() } })
        }
    }
}
