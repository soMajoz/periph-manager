package com.periphmanager.android.state

import com.periphmanager.android.transport.ControllerContext
import com.periphmanager.android.transport.PmBase64
import org.json.JSONObject
import java.nio.charset.StandardCharsets
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue

class ControllerMethodVaultTest {
    @Test
    fun cryptoMatchesTheDesktopVaultVector() {
        val fixture = JSONObject(
            requireNotNull(javaClass.classLoader?.getResourceAsStream("vault_crypto_vector.json"))
                .bufferedReader().use { it.readText() },
        )
        val plain = PmBase64.decode(fixture.getString("plain_b64"))
        val encrypted = PmBase64.decode(fixture.getString("encrypted_b64"))
        val salt = fixture.getString("salt_hex").hexBytes()
        val nonce = fixture.getString("nonce_hex").hexBytes()

        assertEquals(encrypted.toList(), ControllerVaultCrypto.encrypt(plain, salt, nonce).toList())
        assertEquals(plain.toList(), ControllerVaultCrypto.decrypt(encrypted).toList())
    }

    @Test
    fun jsonPackImportsListsExportsAndDeletesInsideControllerArchive() {
        val input = """
            {"macros":{"tap":{"steps":[[1,-2],[3,4]],"delay_ms":7}}}
        """.trimIndent().toByteArray(StandardCharsets.UTF_8)
        val original = emptyArchive()

        val imported = ControllerMethodVault.importPack(original, "  alpha.json  ", input)
        assertEquals("alpha", imported.packName)
        assertEquals(listOf("tap"), imported.methodNames)
        assertEquals(mapOf("alpha" to listOf("tap")), ControllerMethodVault.listPacks(imported.archive.macroVault))
        assertTrue(imported.archive.macroVault.packFiles.single().path.startsWith("packs/alpha/"))
        assertTrue(original.macroVault.packFiles.isEmpty())

        val exported = JSONObject(String(
            ControllerMethodVault.exportPack(imported.archive.macroVault, "alpha"),
            StandardCharsets.UTF_8,
        ))
        assertEquals(7L, exported.getJSONObject("macros").getJSONObject("tap").getLong("delay_ms"))

        val deleted = ControllerMethodVault.deletePack(imported.archive, "alpha")
        assertTrue(ControllerMethodVault.listPacks(deleted.macroVault).isEmpty())
        assertTrue(deleted.macroVault.packFiles.isEmpty())
        assertFalse(imported.archive === deleted)
    }

    @Test
    fun amcPackUsesDesktopMovementAndDelayRules() {
        val input = """
            Delay 9
            MoveRelative 5 -4
            Move 2 1
        """.trimIndent().toByteArray(StandardCharsets.UTF_8)
        val imported = ControllerMethodVault.importPack(emptyArchive(), "burst.amc", input)
        val exported = JSONObject(String(
            ControllerMethodVault.exportPack(imported.archive.macroVault, "burst"),
            StandardCharsets.UTF_8,
        ))
        val method = exported.getJSONObject("macros").getJSONObject("burst")
        assertEquals(9L, method.getLong("delay_ms"))
        assertEquals(2, method.getJSONArray("steps").length())
    }

    private fun emptyArchive() = ControllerArchive(
        createdAtUtc = "2026-08-10T12:00:00Z",
        context = ControllerContext.RUST,
        controlState = emptyMap(),
        apexSettings = null,
        macroVault = ControllerVault(),
        presets = emptyMap(),
    )

    private fun String.hexBytes(): ByteArray {
        require(length % 2 == 0)
        return chunked(2).map { it.toInt(16).toByte() }.toByteArray()
    }
}
