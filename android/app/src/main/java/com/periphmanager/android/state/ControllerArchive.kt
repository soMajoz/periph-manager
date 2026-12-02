package com.periphmanager.android.state

import com.periphmanager.android.transport.ControllerContext
import com.periphmanager.android.transport.PmBase64
import org.json.JSONArray
import org.json.JSONException
import org.json.JSONObject
import java.nio.charset.StandardCharsets

data class ControllerVaultFile(
    val path: String,
    val contents: ByteArray,
)

data class ControllerVault(
    val indexPvault: ByteArray? = null,
    val packFiles: List<ControllerVaultFile> = emptyList(),
)

data class ControllerPreset(
    val name: String,
    val packName: String?,
    val macroName: String,
    val sight: String,
    val muzzle: String,
    val sensitivity: Double,
    val adsSensitivity: Double,
    val fov: Int,
    val pullStrength: Int,
    val humanize: Boolean,
    val delayMs: Long,
    val triggerButton: String?,
    val toggleButton: String?,
)

/**
 * A Rust loadout is a named view of an existing firmware profile.  It stores
 * only the profile selector and module choices; global sensitivity/ADS/FOV
 * deliberately do not belong here because they are controller-wide settings.
 */
data class ControllerLoadout(
    val name: String,
    val baseProfile: String,
    val sight: String = "None",
    val muzzle: String = "None",
    val burst: Boolean = false,
    val gas: Boolean = false,
    val extendedMags: Boolean = false,
    val autoClicker: Boolean = false,
    val fireMode: String = "Burst (3)",
    val hipfireMultiplier: Double = 1.0,
    val burstDelayMultiplier: Double = 1.43,
)

data class ControllerArchive(
    val formatVersion: Int = CURRENT_VERSION,
    val createdAtUtc: String,
    val context: ControllerContext,
    val controlState: Map<String, Any?>?,
    val apexSettings: Map<String, Any?>?,
    val macroVault: ControllerVault,
    val presets: Map<String, ControllerPreset>,
    val loadouts: Map<String, ControllerLoadout> = emptyMap(),
    val gamepadMapping: ByteArray? = null,
) {
    companion object {
        const val CURRENT_VERSION = 3
        const val MAX_GAMEPAD_MAPPING_BYTES = 216
    }
}

object ControllerArchiveEditor {
    fun saveLoadout(archive: ControllerArchive, loadout: ControllerLoadout): ControllerArchive {
        val name = loadout.name.trim()
        require(name.isNotEmpty()) { "Loadout name cannot be empty" }
        require(loadout.baseProfile.isNotBlank()) { "Loadout base profile cannot be empty" }
        require(!(loadout.burst && loadout.gas)) { "Burst module and gas compression are mutually exclusive" }
        require(loadout.fireMode == "Burst (3)" || loadout.fireMode.equals("Semi-auto", true)) {
            "Unsupported loadout fire mode"
        }
        require(loadout.hipfireMultiplier.isFinite() && loadout.hipfireMultiplier in 0.1..3.0) {
            "Hip-fire multiplier is outside the supported range"
        }
        require(loadout.burstDelayMultiplier.isFinite() && loadout.burstDelayMultiplier in 0.5..10.0) {
            "Burst delay multiplier is outside the supported range"
        }
        return archive.copy(
            loadouts = (archive.loadouts + (name to loadout.copy(name = name))).toSortedMap(),
        )
    }

    fun deleteLoadout(archive: ControllerArchive, name: String): ControllerArchive {
        require(name in archive.loadouts) { "Loadout was not found" }
        return archive.copy(loadouts = archive.loadouts - name)
    }

    fun renameLoadout(archive: ControllerArchive, currentName: String, requestedName: String): ControllerArchive {
        val loadout = archive.loadouts[currentName] ?: throw IllegalArgumentException("Loadout was not found")
        val newName = requestedName.trim()
        require(newName.isNotEmpty()) { "Loadout name cannot be empty" }
        require(newName == currentName || newName !in archive.loadouts) { "Loadout $newName already exists" }
        return archive.copy(
            loadouts = ((archive.loadouts - currentName) + (newName to loadout.copy(name = newName))).toSortedMap(),
        )
    }

    fun savePreset(archive: ControllerArchive, preset: ControllerPreset): ControllerArchive {
        val name = preset.name.trim()
        require(name.isNotEmpty()) { "Preset name cannot be empty" }
        return archive.copy(
            presets = (archive.presets + (name to preset.copy(name = name))).toSortedMap(),
        )
    }

    fun deletePreset(archive: ControllerArchive, name: String): ControllerArchive {
        require(name in archive.presets) { "Preset was not found" }
        return archive.copy(presets = archive.presets - name)
    }

    fun renamePreset(archive: ControllerArchive, currentName: String, requestedName: String): ControllerArchive {
        val preset = archive.presets[currentName] ?: throw IllegalArgumentException("Preset was not found")
        val newName = requestedName.trim()
        require(newName.isNotEmpty()) { "Preset name cannot be empty" }
        require(newName == currentName || newName !in archive.presets) { "Preset $newName already exists" }
        return archive.copy(
            presets = ((archive.presets - currentName) + (newName to preset.copy(name = newName))).toSortedMap(),
        )
    }
}

/** Strict v1/v2/v3 codec for the archive stored by ESP32-S3. */
object ControllerArchiveCodec {
    fun decode(bytes: ByteArray): ControllerArchive = try {
        val root = JSONObject(String(bytes, StandardCharsets.UTF_8))
        when (val version = root.requiredInt("format_version")) {
            1 -> decodeLegacy(root)
            2 -> decodeCurrent(root, false)
            ControllerArchive.CURRENT_VERSION -> decodeCurrent(root)
            else -> throw IllegalArgumentException("Unsupported controller archive version $version")
        }
    } catch (error: IllegalArgumentException) {
        throw error
    } catch (error: JSONException) {
        throw IllegalArgumentException("Invalid controller archive JSON", error)
    }

    fun encode(archive: ControllerArchive): ByteArray {
        require(archive.formatVersion == ControllerArchive.CURRENT_VERSION) {
            "Only controller archive v${ControllerArchive.CURRENT_VERSION} can be encoded"
        }
        validatePayload(archive.context, archive.controlState, archive.apexSettings)
        validateVault(archive.macroVault)
        val mapping = requireNotNull(archive.gamepadMapping) {
            "Controller archive v3 requires gamepad_mapping_b64"
        }
        require(mapping.isNotEmpty() && mapping.size <= ControllerArchive.MAX_GAMEPAD_MAPPING_BYTES) {
            "Controller archive contains an invalid gamepad mapping"
        }
        val root = JSONObject()
            .put("format_version", ControllerArchive.CURRENT_VERSION)
            .put("created_at_utc", archive.createdAtUtc)
            .put("context", if (archive.context == ControllerContext.RUST) "Primary" else "Secondary")
            .put("control_state", archive.controlState?.let(::mapToJson) ?: JSONObject.NULL)
            .put("apex_settings", archive.apexSettings?.let(::mapToJson) ?: JSONObject.NULL)
            .put("macro_vault", vaultToJson(archive.macroVault))
            .put("presets", presetsToJson(archive.presets))
            .put("loadouts", loadoutsToJson(archive.loadouts))
            .put("gamepad_mapping_b64", mapping.encodeBase64())
        return root.toString().toByteArray(StandardCharsets.UTF_8)
    }

    private fun decodeLegacy(root: JSONObject): ControllerArchive {
        val control = root.requiredObject("control_state").toValueMap()
        return ControllerArchive(
            createdAtUtc = root.requiredString("created_at_utc"),
            context = ControllerContext.RUST,
            controlState = control,
            apexSettings = null,
            macroVault = decodeVault(root.requiredObject("macro_vault")),
            presets = decodePresets(root.optionalObject("presets")),
            loadouts = decodeLoadouts(root.optionalObject("loadouts")),
        )
    }

    private fun decodeCurrent(root: JSONObject, mappingRequired: Boolean = true): ControllerArchive {
        val context = when (root.requiredString("context")) {
            "Primary" -> ControllerContext.RUST
            "Secondary" -> ControllerContext.APEX
            else -> throw IllegalArgumentException("Unknown controller archive context")
        }
        val control = root.nullableObject("control_state")?.toValueMap()
        val apex = root.nullableObject("apex_settings")?.toValueMap()
        validatePayload(context, control, apex)
        val mapping = if (mappingRequired) {
            root.requiredString("gamepad_mapping_b64").decodeBase64().also {
                require(it.isNotEmpty() && it.size <= ControllerArchive.MAX_GAMEPAD_MAPPING_BYTES) {
                    "Controller archive contains an invalid gamepad mapping"
                }
            }
        } else {
            null
        }
        return ControllerArchive(
            createdAtUtc = root.requiredString("created_at_utc"),
            context = context,
            controlState = control,
            apexSettings = apex,
            macroVault = decodeVault(root.requiredObject("macro_vault")),
            presets = decodePresets(root.optionalObject("presets")),
            loadouts = decodeLoadouts(root.optionalObject("loadouts")),
            gamepadMapping = mapping,
        )
    }

    private fun validatePayload(
        context: ControllerContext,
        control: Map<String, Any?>?,
        apex: Map<String, Any?>?,
    ) {
        val valid = when (context) {
            ControllerContext.RUST -> control != null && apex == null
            ControllerContext.APEX -> control == null && apex != null
        }
        require(valid) { "Controller archive payload does not match its context" }
    }

    private fun decodeVault(value: JSONObject): ControllerVault {
        val index = value.nullableString("index_pvault")?.decodeBase64()
        val files = value.requiredArray("pack_files").objects().map { file ->
            ControllerVaultFile(
                path = file.requiredString("path"),
                contents = file.requiredString("contents").decodeBase64(),
            )
        }
        return ControllerVault(index, files).also(::validateVault)
    }

    private fun validateVault(vault: ControllerVault) {
        vault.packFiles.forEach { file ->
            val path = file.path
            val parts = path.split('/')
            require(
                '\\' !in path && parts.size >= 2 && parts.first() == "packs" &&
                    parts.drop(1).all { it.isNotEmpty() && it != "." && it != ".." },
            ) { "Unsafe controller method-pack path: $path" }
        }
    }

    private fun decodePresets(value: JSONObject?): Map<String, ControllerPreset> {
        if (value == null) return emptyMap()
        return value.sortedKeys().associateWith { key ->
            val preset = value.optJSONObject(key)
                ?: throw IllegalArgumentException("Preset $key is not an object")
            ControllerPreset(
                name = preset.requiredString("name"),
                packName = preset.nullableString("pack_name"),
                macroName = preset.requiredString("macro_name"),
                sight = preset.requiredString("sight"),
                muzzle = preset.requiredString("muzzle"),
                sensitivity = preset.requiredFiniteDouble("sensitivity"),
                adsSensitivity = preset.requiredFiniteDouble("ads_sensitivity"),
                fov = preset.requiredInt("fov"),
                pullStrength = preset.requiredInt("pull_strength"),
                humanize = preset.requiredBoolean("humanize"),
                delayMs = preset.requiredNonNegativeLong("delay_ms"),
                triggerButton = preset.nullableString("trigger_button"),
                toggleButton = preset.nullableString("toggle_button"),
            )
        }
    }

    private fun decodeLoadouts(value: JSONObject?): Map<String, ControllerLoadout> {
        if (value == null) return emptyMap()
        return value.sortedKeys().associateWith { key ->
            val loadout = value.optJSONObject(key)
                ?: throw IllegalArgumentException("Loadout $key is not an object")
            ControllerLoadout(
                name = loadout.requiredString("name"),
                baseProfile = loadout.requiredString("base_profile"),
                sight = loadout.optString("sight", "None"),
                muzzle = loadout.optString("muzzle", "None"),
                burst = loadout.optBoolean("burst", false),
                gas = loadout.optBoolean("gas", false),
                extendedMags = loadout.optBoolean("extmag", false),
                autoClicker = loadout.optBoolean("clicker", false),
                fireMode = loadout.optString("firemode", "Burst (3)"),
                hipfireMultiplier = loadout.optDouble("hipfire", 1.0),
                burstDelayMultiplier = loadout.optDouble("burst_delay", 1.43),
            ).also {
                require(it.name.isNotBlank() && it.baseProfile.isNotBlank()) { "Loadout $key has an invalid identity" }
                require(!(it.burst && it.gas)) { "Loadout $key enables mutually exclusive modules" }
                require(it.fireMode == "Burst (3)" || it.fireMode.equals("Semi-auto", true)) {
                    "Loadout $key has an unsupported fire mode"
                }
                require(it.hipfireMultiplier.isFinite() && it.hipfireMultiplier in 0.1..3.0 &&
                    it.burstDelayMultiplier.isFinite() && it.burstDelayMultiplier in 0.5..10.0) {
                    "Loadout $key contains an out-of-range numeric value"
                }
            }
        }
    }

    private fun vaultToJson(vault: ControllerVault): JSONObject = JSONObject()
        .put("index_pvault", vault.indexPvault?.encodeBase64() ?: JSONObject.NULL)
        .put("pack_files", JSONArray().also { files ->
            vault.packFiles.forEach { file ->
                files.put(JSONObject().put("path", file.path).put("contents", file.contents.encodeBase64()))
            }
        })

    private fun presetsToJson(presets: Map<String, ControllerPreset>): JSONObject = JSONObject().also { output ->
        presets.toSortedMap().forEach { (key, preset) ->
            output.put(key, JSONObject()
                .put("name", preset.name)
                .put("pack_name", preset.packName ?: JSONObject.NULL)
                .put("macro_name", preset.macroName)
                .put("sight", preset.sight)
                .put("muzzle", preset.muzzle)
                .put("sensitivity", preset.sensitivity)
                .put("ads_sensitivity", preset.adsSensitivity)
                .put("fov", preset.fov)
                .put("pull_strength", preset.pullStrength)
                .put("humanize", preset.humanize)
                .put("delay_ms", preset.delayMs)
                .put("trigger_button", preset.triggerButton ?: JSONObject.NULL)
                .put("toggle_button", preset.toggleButton ?: JSONObject.NULL))
        }
    }

    private fun loadoutsToJson(loadouts: Map<String, ControllerLoadout>): JSONObject = JSONObject().also { output ->
        loadouts.toSortedMap().forEach { (key, loadout) ->
            output.put(key, JSONObject()
                .put("name", loadout.name)
                .put("base_profile", loadout.baseProfile)
                .put("sight", loadout.sight)
                .put("muzzle", loadout.muzzle)
                .put("burst", loadout.burst)
                .put("gas", loadout.gas)
                .put("extmag", loadout.extendedMags)
                .put("clicker", loadout.autoClicker)
                .put("firemode", loadout.fireMode)
                .put("hipfire", loadout.hipfireMultiplier)
                .put("burst_delay", loadout.burstDelayMultiplier))
        }
    }

    private fun mapToJson(values: Map<String, Any?>): JSONObject = JSONObject().also { output ->
        values.toSortedMap().forEach { (key, value) -> output.put(key, value.toJsonValue()) }
    }

    private fun Any?.toJsonValue(): Any = when (this) {
        null -> JSONObject.NULL
        is Map<*, *> -> {
            val strings = entries.associate { (key, value) ->
                (key as? String ?: throw IllegalArgumentException("Archive object keys must be strings")) to value
            }
            mapToJson(strings)
        }
        is Iterable<*> -> JSONArray().also { array -> forEach { array.put(it.toJsonValue()) } }
        is Array<*> -> JSONArray().also { array -> forEach { array.put(it.toJsonValue()) } }
        is Double -> also { require(isFinite()) { "Archive contains a non-finite number" } }
        is Float -> also { require(isFinite()) { "Archive contains a non-finite number" } }
        is Number, is String, is Boolean -> this
        else -> throw IllegalArgumentException("Unsupported archive value ${this::class.java.simpleName}")
    }

    private fun JSONObject.toValueMap(): Map<String, Any?> = sortedKeys().associateWith { key ->
        get(key).toKotlinValue()
    }

    private fun Any.toKotlinValue(): Any? = when (this) {
        JSONObject.NULL -> null
        is JSONObject -> toValueMap()
        is JSONArray -> (0 until length()).map { get(it).toKotlinValue() }
        else -> this
    }

    private fun JSONObject.sortedKeys(): List<String> = keys().asSequence().toList().sorted()

    private fun JSONObject.requiredObject(key: String): JSONObject = optJSONObject(key)
        ?: throw IllegalArgumentException("Controller archive field $key must be an object")

    private fun JSONObject.nullableObject(key: String): JSONObject? = when {
        !has(key) || isNull(key) -> null
        else -> optJSONObject(key)
            ?: throw IllegalArgumentException("Controller archive field $key must be an object or null")
    }

    private fun JSONObject.optionalObject(key: String): JSONObject? {
        if (!has(key)) return null
        return optJSONObject(key)
            ?: throw IllegalArgumentException("Controller archive field $key must be an object")
    }

    private fun JSONObject.requiredArray(key: String): JSONArray = optJSONArray(key)
        ?: throw IllegalArgumentException("Controller archive field $key must be an array")

    private fun JSONArray.objects(): List<JSONObject> = (0 until length()).map { index ->
        optJSONObject(index) ?: throw IllegalArgumentException("Controller archive array item must be an object")
    }

    private fun JSONObject.requiredString(key: String): String = opt(key) as? String
        ?: throw IllegalArgumentException("Controller archive field $key must be a string")

    private fun JSONObject.nullableString(key: String): String? = when {
        !has(key) || isNull(key) -> null
        else -> opt(key) as? String
            ?: throw IllegalArgumentException("Controller archive field $key must be a string or null")
    }

    private fun JSONObject.requiredInt(key: String): Int {
        val raw = opt(key)
        require(raw is Number) { "Controller archive field $key must be an integer" }
        val value = raw.toString().toLongOrNull()
            ?: throw IllegalArgumentException("Controller archive field $key must be an integer")
        require(value in Int.MIN_VALUE..Int.MAX_VALUE) { "Controller archive field $key is out of range" }
        return value.toInt()
    }

    private fun JSONObject.requiredNonNegativeLong(key: String): Long {
        val raw = opt(key)
        require(raw is Number) { "Controller archive field $key must be an integer" }
        val value = raw.toString().toLongOrNull()
            ?: throw IllegalArgumentException("Controller archive field $key must be an integer")
        require(value >= 0L) { "Controller archive field $key must be non-negative" }
        return value
    }

    private fun JSONObject.requiredFiniteDouble(key: String): Double {
        val raw = opt(key)
        require(raw is Number) { "Controller archive field $key must be numeric" }
        return raw.toDouble().also {
            require(it.isFinite()) { "Controller archive field $key must be finite" }
        }
    }

    private fun JSONObject.requiredBoolean(key: String): Boolean = opt(key) as? Boolean
        ?: throw IllegalArgumentException("Controller archive field $key must be boolean")

    private fun String.decodeBase64(): ByteArray = try {
        PmBase64.decode(this)
    } catch (error: IllegalArgumentException) {
        throw IllegalArgumentException("Controller archive contains invalid base64", error)
    }

    private fun ByteArray.encodeBase64(): String = PmBase64.encode(this)
}
