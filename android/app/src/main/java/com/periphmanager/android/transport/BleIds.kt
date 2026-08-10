package com.periphmanager.android.transport

import java.util.UUID

object BleIds {
    val SERVICE: UUID = UUID.fromString("6f5d9c72-3a41-4e8b-91c6-7b20d4f1a8e3")
    val RX: UUID = UUID.fromString("a16c2e53-7d40-49bf-8e12-35f9c0ab7461")
    val TX: UUID = UUID.fromString("c84b710d-5e62-43a9-b7f0-91d326ac58e4")
    const val OWNER_RESET_OPCODE = "YW"
}
