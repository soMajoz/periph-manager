package com.periphmanager.android.state

import org.json.JSONArray
import org.json.JSONObject

/** Pure edits for controller-owned profile metadata and activation batches. */
object ControllerProfileEditor {
    private val moduleDefaults = linkedMapOf(
        "bind" to "Unbound",
        "sight" to "None",
        "muzzle" to "None",
        "burst" to "0",
        "gas" to "0",
        "extmag" to "0",
        "clicker" to "0",
        "hipfire" to "1.00",
        "burst_delay" to "1.43",
    )

    fun rename(encodedNames: String?, profileId: String, requestedName: String): String {
        val names = parseNames(encodedNames)
        val name = requestedName.trim()
        if (name.isEmpty() || name == profileId) names.remove(profileId) else names[profileId] = name
        return JSONObject().also { output ->
            names.toSortedMap().forEach { (id, label) -> output.put(id, label) }
        }.toString()
    }

    fun move(
        encodedOrder: String?,
        availableProfiles: List<String>,
        profileId: String,
        delta: Int,
    ): String {
        val available = availableProfiles.filter { it.isNotBlank() }.distinct()
        require(profileId in available) { "Profile was not found" }
        val order = parseOrder(encodedOrder).filter { it in available }.distinct().toMutableList()
        available.forEach { if (it !in order) order += it }
        val current = order.indexOf(profileId)
        val target = (current + delta).coerceIn(0, order.lastIndex)
        if (current != target) order.add(target, order.removeAt(current))
        return JSONArray().also { array -> order.forEach(array::put) }.toString()
    }

    fun bindingConflict(params: Map<String, String>, targetKey: String, requestedBind: String): String? {
        val bind = normalizeBind(requestedBind)
        if (bind == "Unbound") return null
        val conflict = params.entries.firstOrNull { (key, value) ->
            key != targetKey && key.startsWith("w_") && key.endsWith("_bind") && normalizeBind(value) == bind
        } ?: return null
        val profile = conflict.key.removePrefix("w_").removeSuffix("_bind")
        return "$bind is already assigned to $profile"
    }

    fun activationBatch(params: Map<String, String>, profileId: String): List<Pair<String, String>> {
        require(profileId.isNotBlank()) { "Profile cannot be empty" }
        val prefix = "w_${profileId.replace(' ', '_')}"
        return buildList {
            add("active_weapon" to profileId)
            moduleDefaults.forEach { (field, default) ->
                val key = "${prefix}_$field"
                add(key to (params[key] ?: default))
            }
            if (profileId.replace('_', ' ').equals("PROTOTYPE 17", ignoreCase = true)) {
                add("${prefix}_firemode" to (params["${prefix}_firemode"] ?: "Burst (3)"))
            }
        }
    }

    private fun parseNames(encoded: String?): MutableMap<String, String> {
        if (encoded.isNullOrBlank()) return sortedMapOf()
        val value = try {
            JSONObject(encoded)
        } catch (error: Exception) {
            throw IllegalArgumentException("Controller profile names are invalid", error)
        }
        return value.keys().asSequence().toList().sorted().associateWithTo(sortedMapOf()) { key ->
            value.optString(key, "").also { require(it.isNotBlank()) { "Controller profile name is invalid" } }
        }
    }

    private fun parseOrder(encoded: String?): List<String> {
        if (encoded.isNullOrBlank()) return emptyList()
        val value = try {
            JSONArray(encoded)
        } catch (error: Exception) {
            throw IllegalArgumentException("Controller profile order is invalid", error)
        }
        return (0 until value.length()).map { index ->
            value.optString(index, "").also { require(it.isNotBlank()) { "Controller profile order is invalid" } }
        }
    }

    fun normalizeBind(value: String): String {
        val normalized = value.trim().split(Regex("\\s+"))
            .filter { it.isNotEmpty() }
            .joinToString(" ")
        return if (normalized.isEmpty() || normalized.equals("Unbound", true)) "Unbound" else normalized
    }
}
