package com.periphmanager.android.state

import org.json.JSONArray
import org.json.JSONObject
import java.nio.ByteBuffer
import java.nio.charset.StandardCharsets
import java.security.SecureRandom
import java.util.Locale
import javax.crypto.Cipher
import javax.crypto.Mac
import javax.crypto.spec.GCMParameterSpec
import javax.crypto.spec.SecretKeySpec

data class ControllerMethodImport(
    val archive: ControllerArchive,
    val packName: String,
    val methodNames: List<String>,
)

private data class ControllerMethodStep(val dx: Int, val dy: Int, val delayMs: Long)
private data class ControllerMethodDefinition(
    val name: String,
    val steps: List<ControllerMethodStep>,
    val delayMs: Long,
)

/** Desktop-compatible versioned AES-256-GCM envelope for method-pack files. */
object ControllerVaultCrypto {
    private val password = "PeriphVault_session_key_2025".toByteArray(StandardCharsets.UTF_8)
    private const val iterations = 100_000
    private const val saltSize = 16
    private const val nonceSize = 12
    private const val keySize = 32
    private const val version: Byte = 1

    fun encrypt(data: ByteArray): ByteArray {
        val random = SecureRandom()
        val salt = ByteArray(saltSize).also(random::nextBytes)
        val nonce = ByteArray(nonceSize).also(random::nextBytes)
        return encrypt(data, salt, nonce)
    }

    fun encrypt(data: ByteArray, salt: ByteArray, nonce: ByteArray): ByteArray {
        require(salt.size == saltSize) { "Vault salt must contain $saltSize bytes" }
        require(nonce.size == nonceSize) { "Vault nonce must contain $nonceSize bytes" }
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(
            Cipher.ENCRYPT_MODE,
            SecretKeySpec(deriveKey(salt), "AES"),
            GCMParameterSpec(128, nonce),
        )
        return byteArrayOf(version) + salt + nonce + cipher.doFinal(data)
    }

    fun decrypt(data: ByteArray): ByteArray {
        require(data.size >= 1 + saltSize + nonceSize + 16 && data[0] == version) {
            "Unsupported vault data format"
        }
        val salt = data.copyOfRange(1, 1 + saltSize)
        val nonceStart = 1 + saltSize
        val nonce = data.copyOfRange(nonceStart, nonceStart + nonceSize)
        val ciphertext = data.copyOfRange(nonceStart + nonceSize, data.size)
        return try {
            val cipher = Cipher.getInstance("AES/GCM/NoPadding")
            cipher.init(
                Cipher.DECRYPT_MODE,
                SecretKeySpec(deriveKey(salt), "AES"),
                GCMParameterSpec(128, nonce),
            )
            cipher.doFinal(ciphertext)
        } catch (error: Exception) {
            throw IllegalArgumentException("Cannot decrypt vault data", error)
        }
    }

    /** PBKDF2-HMAC-SHA256 implemented from HMAC so it also works on Android API 23. */
    private fun deriveKey(salt: ByteArray): ByteArray {
        val mac = Mac.getInstance("HmacSHA256")
        mac.init(SecretKeySpec(password, "HmacSHA256"))
        val firstBlock = ByteBuffer.allocate(salt.size + 4)
            .put(salt)
            .putInt(1)
            .array()
        var block = mac.doFinal(firstBlock)
        val key = block.copyOf()
        repeat(iterations - 1) {
            block = mac.doFinal(block)
            for (index in key.indices) key[index] = (key[index].toInt() xor block[index].toInt()).toByte()
        }
        return key.copyOf(keySize)
    }
}

/** Immutable edits of the encrypted method vault inside a controller archive. */
object ControllerMethodVault {
    fun listPacks(vault: ControllerVault): Map<String, List<String>> =
        readIndex(vault).toSortedMap().mapValues { (_, methods) -> methods.keys.sorted() }

    fun importPack(
        archive: ControllerArchive,
        fileName: String,
        contents: ByteArray,
    ): ControllerMethodImport {
        val cleanFileName = fileName.trim().substringAfterLast('/').substringAfterLast('\\')
        val extension = cleanFileName.substringAfterLast('.', "").lowercase(Locale.ROOT)
        val packName = cleanFileName.substringBeforeLast('.', cleanFileName).trim()
        require(packName.isNotEmpty()) { "Method pack name cannot be empty" }
        val definitions = when (extension) {
            "json" -> parseJson(contents, packName)
            "amc" -> parseAmc(contents, packName)
            else -> throw IllegalArgumentException("Supported method formats: .json, .amc")
        }
        require(definitions.isNotEmpty()) { "No method movements were found in the selected file" }

        val index = mutableIndex(archive.macroVault)
        val pack = index.getOrPut(packName) { sortedMapOf() }
        val files = archive.macroVault.packFiles.associateByTo(linkedMapOf()) { it.path }
        definitions.forEach { definition ->
            val previousPath = pack[definition.name]
            val path = "packs/${safeFileName(packName)}/${safeFileName(definition.name)}.pmethod"
            if (previousPath != null && previousPath != path) files.remove(previousPath)
            pack[definition.name] = path
            files[path] = ControllerVaultFile(path, ControllerVaultCrypto.encrypt(encodeDefinition(definition)))
        }
        val updatedVault = ControllerVault(
            indexPvault = ControllerVaultCrypto.encrypt(encodeIndex(index)),
            packFiles = files.values.sortedBy { it.path },
        )
        return ControllerMethodImport(
            archive = archive.copy(macroVault = updatedVault),
            packName = packName,
            methodNames = definitions.map { it.name }.sorted(),
        )
    }

    fun deletePack(archive: ControllerArchive, packName: String): ControllerArchive {
        val index = mutableIndex(archive.macroVault)
        val removed = index.remove(packName) ?: throw IllegalArgumentException("Method pack was not found")
        val removedPaths = removed.values.toSet()
        val updatedVault = ControllerVault(
            indexPvault = ControllerVaultCrypto.encrypt(encodeIndex(index)),
            packFiles = archive.macroVault.packFiles
                .filterNot { it.path in removedPaths }
                .sortedBy { it.path },
        )
        return archive.copy(macroVault = updatedVault)
    }

    fun exportPack(vault: ControllerVault, packName: String): ByteArray {
        val methods = readIndex(vault)[packName]
            ?: throw IllegalArgumentException("Method pack was not found")
        val byPath = vault.packFiles.associateBy { it.path }
        val output = JSONObject()
        val macros = JSONObject()
        methods.toSortedMap().forEach { (methodName, path) ->
            val file = byPath[path] ?: throw IllegalArgumentException("Method file is missing from controller archive")
            val definition = decodeDefinition(ControllerVaultCrypto.decrypt(file.contents))
            val steps = JSONArray()
            definition.steps.forEach { step -> steps.put(JSONArray().put(step.dx).put(step.dy)) }
            macros.put(methodName, JSONObject().put("steps", steps).put("delay_ms", definition.delayMs))
        }
        output.put("macros", macros)
        return output.toString(2).toByteArray(StandardCharsets.UTF_8)
    }

    private fun parseJson(contents: ByteArray, fallbackName: String): List<ControllerMethodDefinition> {
        val root = try {
            JSONObject(String(contents, StandardCharsets.UTF_8))
        } catch (error: Exception) {
            throw IllegalArgumentException("Invalid method JSON", error)
        }
        val macros = root.optJSONObject("macros")
        val entries = if (macros == null) listOf(fallbackName to root) else
            macros.keys().asSequence().toList().sorted().mapNotNull { name ->
                macros.optJSONObject(name)?.let { name to it }
            }
        return entries.mapNotNull { (name, value) ->
            val delay = value.optLongValue("delay_ms") ?: value.optLongValue("delay") ?: 15L
            val rows = value.optJSONArray("steps") ?: value.optJSONArray("pattern") ?: return@mapNotNull null
            val steps = (0 until rows.length()).mapNotNull { index ->
                val row = rows.optJSONArray(index) ?: return@mapNotNull null
                val dx = row.optIntValue(0) ?: return@mapNotNull null
                val dy = row.optIntValue(1) ?: return@mapNotNull null
                ControllerMethodStep(dx, dy, delay)
            }
            steps.takeIf { it.isNotEmpty() }?.let { ControllerMethodDefinition(name, it, delay) }
        }
    }

    private fun parseAmc(contents: ByteArray, fallbackName: String): List<ControllerMethodDefinition> {
        val steps = mutableListOf<ControllerMethodStep>()
        var delay = 15L
        String(contents, StandardCharsets.UTF_8).lineSequence().forEach { line ->
            val fields = line.trim().split(Regex("\\s+")).filter { it.isNotEmpty() }
            when {
                fields.size >= 3 && fields[0].lowercase(Locale.ROOT) in setOf("mover", "moverelative", "move") -> {
                    val dx = fields[1].toIntOrNull()
                    val dy = fields[2].toIntOrNull()
                    if (dx != null && dy != null) steps += ControllerMethodStep(dx, dy, delay)
                }
                fields.size >= 2 && fields[0].equals("delay", true) && steps.size < 2 ->
                    delay = fields[1].toLongOrNull()?.coerceAtLeast(0L) ?: 15L
            }
        }
        if (steps.isEmpty()) return emptyList()
        return listOf(ControllerMethodDefinition(
            fallbackName,
            steps.map { it.copy(delayMs = delay) },
            delay,
        ))
    }

    private fun readIndex(vault: ControllerVault): Map<String, Map<String, String>> {
        val encoded = vault.indexPvault ?: return fallbackIndex(vault)
        val root = try {
            JSONObject(String(ControllerVaultCrypto.decrypt(encoded), StandardCharsets.UTF_8))
        } catch (error: Exception) {
            throw IllegalArgumentException("Cannot read controller method-pack index", error)
        }
        val packs = root.optJSONObject("packs") ?: return emptyMap()
        return packs.keys().asSequence().toList().sorted().associateWith { packName ->
            val methods = packs.optJSONObject(packName)
                ?: throw IllegalArgumentException("Invalid controller method-pack index")
            methods.keys().asSequence().toList().sorted().associateWith { methodName ->
                methods.optString(methodName, "").also { path ->
                    require(path.isNotEmpty()) { "Invalid controller method path" }
                }
            }
        }
    }

    private fun fallbackIndex(vault: ControllerVault): Map<String, Map<String, String>> {
        val packs = sortedMapOf<String, MutableMap<String, String>>()
        vault.packFiles.forEach { file ->
            val path = file.path.removePrefix("packs/")
            val slash = path.indexOf('/')
            if (slash <= 0 || slash == path.lastIndex) return@forEach
            val pack = path.substring(0, slash)
            val method = path.substring(slash + 1)
                .removeSuffix(".pmacro")
                .removeSuffix(".pmethod")
            packs.getOrPut(pack) { sortedMapOf() }[method] = file.path
        }
        return packs
    }

    private fun mutableIndex(vault: ControllerVault): MutableMap<String, MutableMap<String, String>> =
        readIndex(vault).toSortedMap().mapValuesTo(sortedMapOf()) { (_, methods) -> methods.toSortedMap() }

    private fun encodeIndex(index: Map<String, Map<String, String>>): ByteArray {
        val packs = JSONObject()
        index.toSortedMap().forEach { (packName, methods) ->
            val encodedMethods = JSONObject()
            methods.toSortedMap().forEach { (methodName, path) -> encodedMethods.put(methodName, path) }
            packs.put(packName, encodedMethods)
        }
        return JSONObject().put("packs", packs).toString().toByteArray(StandardCharsets.UTF_8)
    }

    private fun encodeDefinition(definition: ControllerMethodDefinition): ByteArray {
        val steps = JSONArray()
        definition.steps.forEach { step ->
            steps.put(JSONObject().put("dx", step.dx).put("dy", step.dy).put("delay_ms", step.delayMs))
        }
        return JSONObject()
            .put("name", definition.name)
            .put("steps", steps)
            .put("delay_ms", definition.delayMs)
            .toString()
            .toByteArray(StandardCharsets.UTF_8)
    }

    private fun decodeDefinition(contents: ByteArray): ControllerMethodDefinition {
        val value = JSONObject(String(contents, StandardCharsets.UTF_8))
        val name = value.optString("name", "")
        require(name.isNotEmpty()) { "Encrypted method has no name" }
        val delay = value.optLongValue("delay_ms") ?: 15L
        val rows = value.optJSONArray("steps") ?: throw IllegalArgumentException("Encrypted method has no steps")
        val steps = (0 until rows.length()).map { index ->
            val row = rows.optJSONObject(index) ?: throw IllegalArgumentException("Encrypted method step is invalid")
            ControllerMethodStep(
                row.requiredInt("dx"),
                row.requiredInt("dy"),
                row.optLongValue("delay_ms") ?: delay,
            )
        }
        require(steps.isNotEmpty()) { "Encrypted method has no steps" }
        return ControllerMethodDefinition(name, steps, delay)
    }

    private fun safeFileName(name: String): String {
        val safe = name.map { char ->
            if (char.code < 128 && (char.isLetterOrDigit() || char == '-' || char == '_')) char else '_'
        }.joinToString("")
        return safe.ifEmpty { "item" }
    }

    private fun JSONObject.optLongValue(key: String): Long? = opt(key).let { raw ->
        when (raw) {
            is Byte, is Short, is Int, is Long -> (raw as Number).toLong().takeIf { it >= 0L }
            else -> null
        }
    }

    private fun JSONArray.optIntValue(index: Int): Int? = opt(index).let { raw ->
        when (raw) {
            is Byte, is Short, is Int -> (raw as Number).toInt()
            is Long -> raw.takeIf { it in Int.MIN_VALUE..Int.MAX_VALUE }?.toInt()
            else -> null
        }
    }

    private fun JSONObject.requiredInt(key: String): Int = opt(key).let { raw ->
        when (raw) {
            is Byte, is Short, is Int -> (raw as Number).toInt()
            is Long -> raw.takeIf { it in Int.MIN_VALUE..Int.MAX_VALUE }?.toInt()
            else -> null
        }
    } ?: throw IllegalArgumentException("Encrypted method field $key is invalid")
}
