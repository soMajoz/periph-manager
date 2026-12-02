package com.periphmanager.android.state

import com.periphmanager.android.transport.ControllerContext
import java.nio.charset.StandardCharsets
import java.util.Base64
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertNotNull
import kotlin.test.assertNull

class ControllerArchiveTest {
    @Test
    fun versionOneMigratesToPrimaryWithoutLosingControllerOwnedCollections() {
        val method = byteArrayOf(1, 2, 3, 4)
        val bytes = """
            {
              "format_version":1,
              "created_at_utc":"2026-08-10T12:00:00Z",
              "control_state":{"selected_weapon":"AK-47","profile_order":["AK-47"]},
              "macro_vault":{"index_pvault":null,"pack_files":[
                {"path":"packs/example/method.pmethod","contents":"${method.b64()}"}
              ]},
              "presets":{"Desk":{"name":"Desk","pack_name":"example","macro_name":"method",
                "sight":"None","muzzle":"None","sensitivity":0.7,"ads_sensitivity":0.8,
                "fov":90,"pull_strength":100,"humanize":false,"delay_ms":15,
                "trigger_button":"Mouse Left","toggle_button":null}}
            }
        """.trimIndent().toByteArray(StandardCharsets.UTF_8)

        val archive = ControllerArchiveCodec.decode(bytes)

        assertEquals(3, archive.formatVersion)
        assertNull(archive.gamepadMapping)
        assertEquals(ControllerContext.RUST, archive.context)
        assertEquals("AK-47", archive.controlState?.get("selected_weapon"))
        assertNull(archive.apexSettings)
        assertEquals("method", archive.presets.getValue("Desk").macroName)
        assertContentEquals(method, archive.macroVault.packFiles.single().contents)
    }

    @Test
    fun secondaryRoundTripPreservesOpaqueApexPayloadVaultAndPresetSchema() {
        val index = byteArrayOf(9, 8, 7)
        val archive = ControllerArchive(
            createdAtUtc = "2026-08-10T12:30:00Z",
            context = ControllerContext.APEX,
            controlState = null,
            apexSettings = linkedMapOf(
                "resolution" to "R2560x1440",
                "armor_idle_ms" to 20,
                "future_controller_field" to listOf(true, 3),
            ),
            macroVault = ControllerVault(
                indexPvault = index,
                packFiles = listOf(ControllerVaultFile("packs/a/b.pmethod", byteArrayOf(5, 6))),
            ),
            presets = sortedMapOf("P" to preset("P")),
            gamepadMapping = byteArrayOf(1, 2, 3, 4),
        )

        val decoded = ControllerArchiveCodec.decode(ControllerArchiveCodec.encode(archive))

        assertEquals(ControllerContext.APEX, decoded.context)
        assertNull(decoded.controlState)
        assertNotNull(decoded.apexSettings)
        assertEquals("R2560x1440", decoded.apexSettings["resolution"])
        assertEquals(listOf(true, 3), decoded.apexSettings["future_controller_field"])
        assertContentEquals(index, decoded.macroVault.indexPvault)
        assertContentEquals(byteArrayOf(5, 6), decoded.macroVault.packFiles.single().contents)
        assertEquals(preset("P"), decoded.presets["P"])
        assertContentEquals(byteArrayOf(1, 2, 3, 4), decoded.gamepadMapping)
    }

    @Test
    fun versionTwoMigratesWithoutInventingControllerMapping() {
        val archive = ControllerArchiveCodec.decode(v2("Primary", "{}", "null").toByteArray())
        assertEquals(3, archive.formatVersion)
        assertNull(archive.gamepadMapping)
    }

    @Test
    fun rejectsUnknownVersionMismatchedPayloadUnsafePathAndInvalidBase64() {
        assertFailsWith<IllegalArgumentException> {
            ControllerArchiveCodec.decode("{\"format_version\":9}".toByteArray())
        }
        assertFailsWith<IllegalArgumentException> {
            ControllerArchiveCodec.decode(
                v2("Primary", "{}", "null")
                    .replace("\"format_version\":2", "\"format_version\":\"2\"")
                    .toByteArray(),
            )
        }
        assertFailsWith<IllegalArgumentException> {
            ControllerArchiveCodec.decode(v2("Primary", "null", "{}").toByteArray())
        }
        assertFailsWith<IllegalArgumentException> {
            ControllerArchiveCodec.decode(
                v2("Primary", "{}", "null", "../escape.pmethod", "AA==").toByteArray(),
            )
        }
        assertFailsWith<IllegalArgumentException> {
            ControllerArchiveCodec.decode(
                v2("Primary", "{}", "null", "packs/a/b.pmethod", "not base64!").toByteArray(),
            )
        }
        assertFailsWith<IllegalArgumentException> {
            ControllerArchiveCodec.decode(
                v2("Primary", "{}", "null")
                    .replace("\"presets\":{}", "\"presets\":\"invalid\"")
                    .toByteArray(),
            )
        }
    }

    @Test
    fun presetEditsAreImmutableTrimmedAndRemainInsideTheControllerArchive() {
        val original = ControllerArchive(
            createdAtUtc = "now",
            context = ControllerContext.RUST,
            controlState = emptyMap(),
            apexSettings = null,
            macroVault = ControllerVault(),
            presets = emptyMap(),
        )

        val saved = ControllerArchiveEditor.savePreset(original, preset("  Desk  "))
        assertEquals(setOf("Desk"), saved.presets.keys)
        assertEquals("Desk", saved.presets.getValue("Desk").name)
        assertEquals(emptyMap(), original.presets)

        val deleted = ControllerArchiveEditor.deletePreset(saved, "Desk")
        assertEquals(emptyMap(), deleted.presets)
        val renamed = ControllerArchiveEditor.renamePreset(saved, "Desk", "  Game  ")
        assertEquals(setOf("Game"), renamed.presets.keys)
        assertEquals("Game", renamed.presets.getValue("Game").name)
        assertFailsWith<IllegalArgumentException> {
            ControllerArchiveEditor.savePreset(original, preset("   "))
        }
    }

    @Test
    fun rustLoadoutRoundTripKeepsAllModulesWithoutGlobalSensitivityFields() {
        val original = ControllerArchive(
            createdAtUtc = "now",
            context = ControllerContext.RUST,
            controlState = emptyMap(),
            apexSettings = null,
            macroVault = ControllerVault(),
            presets = emptyMap(),
            loadouts = mapOf("AK 8x" to ControllerLoadout(
                name = "AK 8x",
                baseProfile = "AK47",
                sight = "X8 Scope",
                muzzle = "Silencer",
                burst = false,
                gas = true,
                extendedMags = true,
                autoClicker = false,
                fireMode = "Burst (3)",
                hipfireMultiplier = 1.05,
                burstDelayMultiplier = 1.43,
            )),
            gamepadMapping = byteArrayOf(1, 2, 3, 4),
        )

        val decoded = ControllerArchiveCodec.decode(ControllerArchiveCodec.encode(original))
        val loadout = decoded.loadouts.getValue("AK 8x")
        assertEquals("AK47", loadout.baseProfile)
        assertEquals("X8 Scope", loadout.sight)
        assertEquals("Silencer", loadout.muzzle)
        assertEquals(true, loadout.gas)
        assertEquals(true, loadout.extendedMags)
        assertEquals(1.05, loadout.hipfireMultiplier)
        assertEquals(1.43, loadout.burstDelayMultiplier)
        assertFailsWith<IllegalArgumentException> {
            ControllerArchiveEditor.saveLoadout(original, loadout.copy(name = "bad", burst = true, gas = true))
        }
    }

    private fun v2(
        context: String,
        control: String,
        apex: String,
        path: String = "packs/a/b.pmethod",
        contents: String = "AA==",
    ): String = """
        {"format_version":2,"created_at_utc":"now","context":"$context",
         "control_state":$control,"apex_settings":$apex,
         "macro_vault":{"index_pvault":null,"pack_files":[{"path":"$path","contents":"$contents"}]},
         "presets":{}}
    """.trimIndent()

    private fun preset(name: String) = ControllerPreset(
        name = name,
        packName = "pack",
        macroName = "method",
        sight = "None",
        muzzle = "None",
        sensitivity = 0.7,
        adsSensitivity = 0.8,
        fov = 90,
        pullStrength = 100,
        humanize = true,
        delayMs = 15,
        triggerButton = "Mouse Left",
        toggleButton = null,
    )

    private fun ByteArray.b64(): String = Base64.getEncoder().encodeToString(this)
}
