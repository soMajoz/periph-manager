package com.periphmanager.android.state

import java.io.ByteArrayOutputStream
import java.util.Base64
import java.util.zip.CRC32
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFails
import kotlin.test.assertFalse
import kotlin.test.assertIs
import kotlin.test.assertNull
import kotlin.test.assertTrue

class GamepadMappingTest {
    @Test
    fun `replace and camera tuning stay numeric on wire`() {
        assertEquals(
            "ZK 9 6 26 769",
            GamepadMutation.replaceTarget(9, GamepadTargetId(26), GamepadSourceId(0x0301)).command(),
        )
        assertEquals("ZK 10 4 0 1024", GamepadMutation.setSensitivity(10, 1024).command())
        assertEquals("ZK 11 5 0 3000", GamepadMutation.setDeadzone(11, 3000).command())
    }

    @Test
    fun decodesTheByteIdenticalRustMaximumVectorAndRejectsCorruption() {
        val maximum = payload(0x1234_5678, 64)
        assertEquals(208, maximum.size)
        val snapshot = GamepadMappingCodec.decodeResponse(response(maximum))
        assertEquals(1, snapshot.version)
        assertEquals(0x1234_5678L, snapshot.revision)
        assertEquals(64, snapshot.entries.size)
        assertEquals(256, snapshot.sensitivityQ8_8)
        assertEquals(32767, snapshot.radialMax)

        val crc = CRC32().apply { update(maximum) }.value
        assertFails {
            GamepadMappingCodec.decodeResponse(
                response(maximum).replace(crc.toString(), (crc xor 1L).toString()),
            )
        }
        assertFails {
            GamepadMappingCodec.decodeResponse(response(maximum.copyOf().apply { this[0] = 2 }))
        }
        assertFails { GamepadMappingCodec.decodeResponse(response(payload(7, 65))) }
        assertFails { GamepadMappingCodec.decodeResponse("PM1 ZJ 7 0 !!!") }
    }

    @Test
    fun correspondenceTableIsLocalAndWireCommandsStayNumeric() {
        assertEquals((1..26).toList(), (1..26).map { GamepadTargetId(it).value })
        assertEquals("A", targetLabel(GamepadTargetId(1)))
        assertEquals("Right stick · Mouse X/Y", targetLabel(GamepadTargetId(26)))
        assertEquals("Keyboard A", sourceLabel(GamepadSourceId(0x0004)))
        assertEquals("Mouse 4", sourceLabel(GamepadSourceId(0x0104)))
        assertEquals("Mouse X/Y", sourceLabel(GamepadSourceId(0x0301)))
        val validSources =
            (0x0004..0x00e7) + (0x0101..0x0108) + (0x0201..0x0204) + listOf(0x0301)
        assertTrue(validSources.all { sourceLabel(GamepadSourceId(it)).isNotBlank() })
        assertFails { GamepadTargetId(0) }
        assertFails { GamepadTargetId(27) }
        assertFails { GamepadSourceId(0x0001) }
        assertFails { GamepadSourceId(0x0109) }

        val mutation = GamepadMutation.add(
            expectedRevision = 41,
            target = GamepadTargetId(1),
            source = GamepadSourceId(4),
        )
        assertEquals("ZK 41 0 1 4", mutation.command())
        assertFalse(mutation.command().contains("Keyboard"))
    }

    @Test
    fun confirmedStateSurvivesTimeoutGapRejectionAndSessionReplacement() {
        val first = GamepadMappingCodec.decodePayload(payload(7, 2))
        val second = GamepadMappingCodec.decodePayload(payload(8, 3))
        val model = GamepadMappingModel()

        assertTrue(model.acceptSnapshot(first))
        assertEquals(first, model.confirmed)
        assertEquals(GamepadMappingConfirmation.Confirmed(7), model.confirmation)
        assertEquals(8, model.beginMutation(7))
        model.transientTimeout()
        assertEquals(first, model.confirmed)
        assertEquals(GamepadMappingConfirmation.Pending(8), model.confirmation)
        model.rejectPending("stale revision")
        assertEquals(first, model.confirmed)
        assertIs<GamepadMappingConfirmation.Rejected>(model.confirmation)
        model.markEventGap()
        assertEquals(first, model.confirmed)
        assertTrue(model.needsRefresh)
        assertTrue(model.acceptSnapshot(second))
        assertEquals(second, model.confirmed)
        assertFalse(model.needsRefresh)

        model.replaceSession()
        assertNull(model.confirmed)
    }

    @Test
    fun staleOrDuplicateSnapshotsCannotRollbackOrCompleteTheWrongRevision() {
        val current = GamepadMappingCodec.decodePayload(payload(44, 2))
        val stale = GamepadMappingCodec.decodePayload(payload(43, 1))
        val model = GamepadMappingModel()
        assertTrue(model.acceptSnapshot(current))
        assertEquals(45, model.beginMutation(44))
        assertFalse(model.acceptSnapshot(current))
        assertFalse(model.acceptSnapshot(stale))
        assertEquals(current, model.confirmed)
        assertEquals(GamepadMappingConfirmation.Pending(45), model.confirmation)
        assertFails { model.beginMutation(44) }
    }

    private fun payload(revision: Long, count: Int): ByteArray {
        val out = ByteArrayOutputStream(16 + count * 3)
        out.write(1)
        repeat(4) { shift -> out.write(((revision shr (shift * 8)) and 0xff).toInt()) }
        out.write(count)
        repeat(count) { index ->
            out.write(index % 26 + 1)
            val source = if (index % 2 == 0) 0x0004 + index % 32 else 0x0101 + index % 8
            out.write(source and 0xff)
            out.write((source shr 8) and 0xff)
        }
        listOf(256, 2048, 256, 32767).forEach { value ->
            out.write(value and 0xff)
            out.write((value shr 8) and 0xff)
        }
        out.write(0)
        out.write(0)
        return out.toByteArray()
    }

    private fun response(bytes: ByteArray): String {
        val revision = bytes.sliceArray(1..4).foldIndexed(0L) { index, value, byte ->
            value or ((byte.toLong() and 0xff) shl (index * 8))
        }
        val crc = CRC32().apply { update(bytes) }.value
        return "PM1 ZJ $revision $crc ${Base64.getEncoder().encodeToString(bytes)}"
    }
}
