package com.ecupro.nativeapp

import org.json.JSONArray
import org.json.JSONObject

/** Names and match keys extracted from the bundled FLASHPRO asset paths. */
class MapCatalog(source: JSONObject) {
    data class Group(val name: String, val files: List<String>)
    data class Matches(val originals: List<Group>, val presets: List<Group>)

    private data class Entry(val ids: Set<String>, val parts: Set<String>, val group: Group)

    private val originals = entries(source.getJSONArray("original"))
    private val presets = entries(source.getJSONArray("remap"))

    fun find(ecmId: String, partNumber: String): Matches {
        val id = ecmId.trim().uppercase()
        val part = partNumber.uppercase().filter { it in 'A'..'Z' || it in '0'..'9' }
        return Matches(matching(originals, id, part), matching(presets, id, part))
    }

    private fun matching(entries: List<Entry>, id: String, part: String): List<Group> {
        val byId = entries.filter { id in it.ids }
        if (byId.isNotEmpty()) return byId.map { it.group }
        return entries.filter { it.ids.isEmpty() && part in it.parts }.map { it.group }
    }

    private fun entries(array: JSONArray): List<Entry> = List(array.length()) { index ->
        val record = array.getJSONObject(index)
        Entry(
            strings(record.getJSONArray("ids")).toSet(),
            strings(record.getJSONArray("parts")).toSet(),
            Group(record.getString("name"), strings(record.getJSONArray("files")))
        )
    }

    private fun strings(array: JSONArray): List<String> = List(array.length()) { array.getString(it) }
}
