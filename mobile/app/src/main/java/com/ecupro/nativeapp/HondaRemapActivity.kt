package com.ecupro.nativeapp

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.content.res.ColorStateList
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Bundle
import android.text.InputType
import android.view.Gravity
import android.view.View
import android.widget.*
import org.json.JSONObject
import java.util.Locale
import java.util.concurrent.Executors

class HondaRemapActivity : Activity() {
    private var project = HondaRemapMap.example()
    private var channel = MapChannel.FUEL
    private var selectedRow = 0
    private var selectedColumn = 0
    private lateinit var savedSnapshot: String
    private lateinit var heading: TextView
    private lateinit var summary: TextView
    private lateinit var chartTitle: TextView
    private lateinit var curve: RemapCurveView
    private lateinit var table: TableLayout
    private lateinit var rowPicker: Spinner
    private lateinit var fuelButton: Button
    private lateinit var ignitionButton: Button
    private lateinit var iapButton: Button
    private lateinit var sourceButton: Button
    private var pendingSource: String? = null
    private val loadAxis get() = project.loadAxis(channel)
    private val loadUnit get() = if (channel == MapChannel.FUEL_IAP) "IAP" else "TPS"
    private fun loadLabel(value: Double) =
        if (channel == MapChannel.FUEL_IAP) "${format(value)} kPa" else "${format(value)}%"
    private lateinit var importButton: Button
    private lateinit var exportButton: Button
    private var transferring = false
    private var destroyed = false
    private val files = Executors.newSingleThreadExecutor()
    private val ink = 0xff1c2550.toInt()
    private val muted = 0xff4c5a78.toInt()
    private val violet = 0xff473bad.toInt()
    private val pale = 0xffeeecff.toInt()
    private val positive = 0xffd3f3e7.toInt()
    private val negative = 0xffffe2eb.toInt()

    override fun onCreate(state: Bundle?) {
        super.onCreate(state)
        state?.getString("project")?.let { project = HondaRemapMap.fromJson(JSONObject(it)) }
        savedSnapshot = state?.getString("saved") ?: project.snapshot().toString()
        channel = MapChannel.values()[state?.getInt("channel") ?: 0]
        if (!project.hasChannel(channel)) channel = MapChannel.FUEL
        pendingSource = state?.getString("pendingSource")
        selectedRow = (state?.getInt("row") ?: 0).coerceIn(loadAxis.indices)
        selectedColumn = (state?.getInt("column") ?: 0).coerceIn(project.rpm.indices)
        buildUI()
        showProject()
    }

    private fun dp(n: Int) = (n * resources.displayMetrics.density + .5f).toInt()
    private fun surface(color: Int) = GradientDrawable().apply {
        setColor(color)
        cornerRadius = dp(12).toFloat()
    }

    private fun label(value: String, size: Int, color: Int = ink, bold: Boolean = false) = TextView(this).apply {
        text = value
        textSize = size.toFloat()
        setTextColor(color)
        if (bold) setTypeface(null, Typeface.BOLD)
    }

    private fun add(parent: LinearLayout, child: View, margin: Int = 8) {
        parent.addView(child, LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = dp(margin) })
    }

    private fun button(value: String, action: () -> Unit) = Button(this).apply {
        text = value
        isAllCaps = false
        minHeight = dp(48)
        setTextColor(violet)
        backgroundTintList = ColorStateList.valueOf(pale)
        setOnClickListener { action() }
    }

    private fun row(vararg views: View) = LinearLayout(this).apply {
        for ((index, view) in views.withIndex()) addView(view, LinearLayout.LayoutParams(0, -2, 1f).apply {
            if (index != 0) marginStart = dp(7)
        })
    }

    private fun buildUI() {
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(0xfff2f5fd.toInt())
        }
        val header = LinearLayout(this).apply {
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(12), dp(4), dp(12), dp(4))
        }
        header.addView(button("‹") { onBackPressed() }.apply { contentDescription = "Kembali" },
            LinearLayout.LayoutParams(dp(48), -2))
        header.addView(label("Studio Remap Honda", 21, ink, true),
            LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(10) })
        add(root, header, 0)
        val scroll = ScrollView(this).apply { isFillViewport = true }
        val body = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(14), dp(7), dp(14), dp(14))
        }
        scroll.addView(body)
        root.addView(scroll, LinearLayout.LayoutParams(-1, 0, 1f))
        setContentView(root)
        heading = label("", 16, ink, true)
        add(body, heading, 3)
        sourceButton = button("Pilih Map Source dari katalog") { chooseSource() }
        add(body, sourceButton)
        importButton = button("Buka proyek") { importProject() }
        exportButton = button("Simpan JSON") { exportProject() }
        add(body, row(importButton, exportButton))
        fuelButton = button("Fuel · ms") { chooseChannel(MapChannel.FUEL) }
        ignitionButton = button("Pengapian · °") { chooseChannel(MapChannel.IGNITION) }
        iapButton = button("IAP · ms") { chooseChannel(MapChannel.FUEL_IAP) }
        add(body, row(fuelButton, iapButton, ignitionButton))
        chartTitle = label("", 15, ink, true)
        add(body, chartTitle, 3)
        rowPicker = Spinner(this).apply {
            contentDescription = "Pilih titik beban untuk grafik"
            minimumHeight = dp(42)
        }
        add(body, rowPicker, 4)
        curve = RemapCurveView(this).apply {
            background = surface(Color.WHITE)
            contentDescription = "Grafik nilai terhadap RPM"
        }
        body.addView(curve, LinearLayout.LayoutParams(-1, dp(188)).apply { bottomMargin = dp(5) })
        add(body, label("Abu-abu: referensi  ·  Ungu: hasil edit  ·  Sumbu X: RPM", 12, muted), 10)
        summary = label("", 13, violet, true).apply {
            background = surface(pale)
            setPadding(dp(9), dp(7), dp(9), dp(7))
        }
        add(body, summary)
        add(body, label("Tabel kalibrasi", 15, ink, true), 3)
        add(body, label("Baris beban, kolom RPM. Ketuk sel untuk mengedit. Hijau naik, merah muda turun.", 12, muted))
        table = TableLayout(this)
        body.addView(HorizontalScrollView(this).apply { addView(table) })
    }

    private fun showProject() {
        heading.text = project.name
        iapButton.visibility = if (project.hasChannel(MapChannel.FUEL_IAP)) View.VISIBLE else View.GONE
        rowPicker.onItemSelectedListener = null
        rowPicker.adapter = ArrayAdapter(this, android.R.layout.simple_spinner_dropdown_item,
            loadAxis.map { "$loadUnit ${loadLabel(it)}" })
        rowPicker.setSelection(selectedRow)
        rowPicker.onItemSelectedListener = object : android.widget.AdapterView.OnItemSelectedListener {
            override fun onNothingSelected(parent: AdapterView<*>?) = Unit
            override fun onItemSelected(parent: AdapterView<*>?, view: View?, position: Int, id: Long) {
                if (selectedRow != position) {
                    selectedRow = position
                    redraw()
                }
            }
        }
        redraw()
    }

    private fun chooseChannel(next: MapChannel) {
        if (channel != next) {
            channel = next
            selectedRow = selectedRow.coerceIn(loadAxis.indices)
            showProject()
        }
    }

    private fun redraw() {
        for ((kind, control) in listOf(MapChannel.FUEL to fuelButton, MapChannel.FUEL_IAP to iapButton, MapChannel.IGNITION to ignitionButton)) {
            val active = kind == channel
            control.isSelected = active
            control.setTextColor(if (active) Color.WHITE else violet)
            control.backgroundTintList = ColorStateList.valueOf(if (active) violet else pale)
        }
        chartTitle.text = "${channel.label} (${channel.unit}) · $loadUnit ${loadLabel(loadAxis[selectedRow])}"
        val originals = project.rpm.indices.map { project.original(channel, selectedRow, it) }
        val edits = project.rpm.indices.map { project.value(channel, selectedRow, it) }
        curve.update(project.rpm, originals, edits, selectedColumn)
        val edit = edits[selectedColumn]
        val base = originals[selectedColumn]
        summary.text = "${project.rpm[selectedColumn]} RPM · $loadUnit ${loadLabel(loadAxis[selectedRow])}\n" +
            "${format(base)} → ${format(edit)} ${channel.unit}  (Δ ${signed(edit - base)} ${channel.unit})"
        populateTable()
    }

    private fun populateTable() {
        table.removeAllViews()
        table.addView(TableRow(this).apply {
            addView(cell("$loadUnit / RPM", pale, true))
            for (speed in project.rpm) addView(cell(speed.toString(), pale, true))
        })
        for ((rowIndex, load) in loadAxis.withIndex()) {
            val row = TableRow(this)
            row.addView(cell(loadLabel(load), pale, true))
            for (column in project.rpm.indices) {
                val value = project.value(channel, rowIndex, column)
                val delta = value - project.original(channel, rowIndex, column)
                val selected = selectedRow == rowIndex && selectedColumn == column
                val color = when {
                    delta > 0 -> positive
                    delta < 0 -> negative
                    selected -> pale
                    else -> Color.WHITE
                }
                row.addView(cell(format(value), color, selected).apply {
                    isSelected = selected
                    isFocusable = true
                    contentDescription = "$loadUnit ${loadLabel(load)}, ${project.rpm[column]} RPM, ${format(value)} ${channel.unit}"
                    setOnClickListener { editCell(rowIndex, column) }
                })
            }
            table.addView(row)
        }
    }

    private fun cell(value: String, color: Int, bold: Boolean) = label(value, 12, ink, bold).apply {
        gravity = Gravity.CENTER
        setPadding(dp(7), 0, dp(7), 0)
        background = surface(color)
        layoutParams = TableRow.LayoutParams(-2, dp(48)).apply {
            rightMargin = dp(3)
            bottomMargin = dp(3)
        }
    }

    private fun editCell(row: Int, column: Int) {
        selectedRow = row
        selectedColumn = column
        rowPicker.setSelection(row)
        redraw()
        val value = project.value(channel, row, column)
        val original = project.original(channel, row, column)
        val field = EditText(this).apply {
            inputType = InputType.TYPE_CLASS_NUMBER or InputType.TYPE_NUMBER_FLAG_DECIMAL or InputType.TYPE_NUMBER_FLAG_SIGNED
            setText(value.toString())
            selectAll()
        }
        val form = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20), 0, dp(20), 0)
        }
        add(form, label("Referensi ${format(original)} ${channel.unit}", 14, muted), 4)
        add(form, field, 0)
        val dialog = AlertDialog.Builder(this)
            .setTitle("${channel.label} · ${project.rpm[column]} RPM · $loadUnit ${loadLabel(loadAxis[row])}")
            .setView(form)
            .setNegativeButton("Batal", null)
            .setNeutralButton("Pakai referensi") { _, _ ->
                project.set(channel, row, column, original)
                redraw()
            }
            .setPositiveButton("Terapkan", null).create()
        dialog.show()
        dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
            val next = field.text.toString().trim().replace(',', '.').toDoubleOrNull()
            if (next == null || !channel.accepts(next)) field.error = "Masukkan nilai ${channel.label} yang valid."
            else {
                project.set(channel, row, column, next)
                redraw()
                dialog.dismiss()
            }
        }
    }

    private fun format(value: Double) = String.format(Locale.getDefault(), "%.2f", value).trimEnd('0').trimEnd('.', ',')
    private fun signed(value: Double) = if (value > 0) "+${format(value)}" else format(value)

    private fun chooseSource() {
        val id = intent.getStringExtra(ECU_ID).orEmpty().trim().uppercase()
        val part = intent.getStringExtra(ECU_PART).orEmpty()
        if (id.isNotEmpty() && id != PCX_ID) {
            AlertDialog.Builder(this).setTitle("Profil map belum tersedia")
                .setMessage("Pembaca BIN tersedia untuk PCX 150 K97G-N01.")
                .setPositiveButton("Tutup", null).show()
            return
        }
        val catalog = assets.open("map_catalog.json").bufferedReader().use { MapCatalog(JSONObject(it.readText())) }
        val matches = catalog.find(PCX_ID, part.ifBlank { "30400-K97G-N01" })
        val sources = matches.originals.flatMap { group -> group.files.map { "ORIGINAL · $it" } } +
            matches.presets.flatMap { group -> group.files.map { "REMAP · $it" } }
        AlertDialog.Builder(this)
            .setTitle("Map Source · PCX 150 K97G-N01")
            .setItems(sources.toTypedArray()) { _, index ->
                afterConfirmingDiscard {
                    AlertDialog.Builder(this).setTitle(sources[index])
                        .setMessage("Pilih BIN kalibrasi yang sudah didekode untuk file ini.")
                        .setNegativeButton("Batal", null)
                        .setPositiveButton("Pilih BIN") { _, _ ->
                            pendingSource = sources[index]
                            startActivityForResult(Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
                                addCategory(Intent.CATEGORY_OPENABLE)
                                type = "*/*"
                            }, OPEN_BIN)
                        }.show()
                }
            }.setNegativeButton("Batal", null).show()
    }

    private fun importProject() = afterConfirmingDiscard {
        startActivityForResult(Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "*/*"
        }, OPEN_MAP)
    }

    private fun exportProject() {
        startActivityForResult(Intent(Intent.ACTION_CREATE_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "application/json"
            putExtra(Intent.EXTRA_TITLE, "honda-remap.ecupro.json")
        }, SAVE_MAP)
    }

    private fun hasUnsavedChanges() = project.snapshot().toString() != savedSnapshot

    private fun afterConfirmingDiscard(action: () -> Unit) {
        if (hasUnsavedChanges()) AlertDialog.Builder(this).setTitle("Perubahan belum disimpan")
            .setMessage("Lanjutkan tanpa menyimpan perubahan proyek ini?")
            .setNegativeButton("Batal", null)
            .setPositiveButton("Lanjutkan") { _, _ -> action() }.show()
        else action()
    }

    @Deprecated("Native document picker")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        val source = if (requestCode == OPEN_BIN) pendingSource.also { pendingSource = null } else null
        val uri = data?.data ?: return
        if (resultCode != RESULT_OK || requestCode !in setOf(OPEN_MAP, SAVE_MAP, OPEN_BIN) || transferring) return
        transferring = true
        importButton.isEnabled = false
        exportButton.isEnabled = false
        sourceButton.isEnabled = false
        val snapshot = project.snapshot().toString()
        files.execute {
            val result = runCatching {
                if (requestCode == OPEN_BIN) {
                    val bin = contentResolver.openInputStream(uri)?.use {
                        val buffer = ByteArray(HondaRemapMap.PCX_BIN_SIZE)
                        var count = 0
                        while (count < buffer.size) {
                            val read = it.read(buffer, count, buffer.size - count)
                            if (read < 0) break
                            count += read
                        }
                        require(count == buffer.size && it.read() == -1) {
                            "Ukuran BIN harus 393.216 byte."
                        }
                        buffer
                    } ?: error("BIN tidak dapat dibuka.")
                    HondaRemapMap.fromPcx150Bin(requireNotNull(source), bin)
                } else if (requestCode == OPEN_MAP) {
                    val json = contentResolver.openInputStream(uri)?.bufferedReader()?.use { input ->
                        val dataBuffer = StringBuilder()
                        val chars = CharArray(4096)
                        while (true) {
                            val length = input.read(chars)
                            if (length < 0) break
                            require(dataBuffer.length + length <= 180_000) { "Ukuran proyek terlalu besar." }
                            dataBuffer.append(chars, 0, length)
                        }
                        JSONObject(dataBuffer.toString())
                    } ?: error("File tidak dapat dibuka.")
                    HondaRemapMap.fromJson(json)
                } else {
                    contentResolver.openOutputStream(uri, "wt")?.bufferedWriter()?.use {
                        it.write(JSONObject(snapshot).toString(2))
                    } ?: error("File tidak dapat disimpan.")
                    null
                }
            }
            runOnUiThread {
                if (destroyed) return@runOnUiThread
                transferring = false
                importButton.isEnabled = true
                exportButton.isEnabled = true
                sourceButton.isEnabled = true
                result.onSuccess { loaded ->
                    if (loaded != null) {
                        project = loaded
                        savedSnapshot = loaded.snapshot().toString()
                        if (!project.hasChannel(channel)) channel = MapChannel.FUEL
                        selectedRow = 0
                        selectedColumn = 0
                        showProject()
                    } else {
                        savedSnapshot = snapshot
                        Toast.makeText(this, "Proyek tersimpan", Toast.LENGTH_SHORT).show()
                    }
                }.onFailure {
                    AlertDialog.Builder(this).setTitle("File proyek tidak tersedia")
                        .setMessage(it.message ?: "Gagal memproses proyek.").setPositiveButton("Tutup", null).show()
                }
            }
        }
    }

    override fun onSaveInstanceState(out: Bundle) {
        out.putString("project", project.snapshot().toString())
        out.putString("saved", savedSnapshot)
        out.putString("pendingSource", pendingSource)
        out.putInt("channel", channel.ordinal)
        out.putInt("row", selectedRow)
        out.putInt("column", selectedColumn)
        super.onSaveInstanceState(out)
    }

    @Deprecated("Native Activity back navigation")
    override fun onBackPressed() = afterConfirmingDiscard { finish() }

    override fun onDestroy() {
        destroyed = true
        files.shutdown()
        super.onDestroy()
    }

    companion object {
        private const val OPEN_MAP = 21
        private const val SAVE_MAP = 22
        private const val OPEN_BIN = 23
        private const val PCX_ID = "0102C70F01"
        internal const val ECU_ID = "ecu_id"
        internal const val ECU_PART = "ecu_part"
    }
}
