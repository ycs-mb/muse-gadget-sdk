package dev.cgotchi.bridge.core

/*
 * =====================================================================================
 *  WIRE CONSTANTS from docs/protocol-v3-frozen.md. The UUIDs are the only copy in the
 *  app: if 24A firmware ships different ones, change them HERE and nowhere else.
 * =====================================================================================
 */
object BleConstants {
    const val SERVICE_UUID = "4d757365-0010-4000-8000-6a6f6c6c7900" // §2.1 Note Transfer Service
    const val RX_UUID = "4d757365-0011-4000-8000-6a6f6c6c7900" // phone writes (with response)
    const val TX_UUID = "4d757365-0012-4000-8000-6a6f6c6c7900" // Gotchi notifies
    const val CCCD_UUID = "00002902-0000-1000-8000-00805f9b34fb"
}

object Proto {
    const val VERSION = 1
    const val REQUEST_MTU = 517 // §2.4
    const val MIN_MTU = 185
    const val MAX_FRAME = 244 // §2.3
    const val MAX_NOTE = 2 * 1024 * 1024 // §3.2
    const val WINDOW_STEP = 8192 // §2.3 rule 4
    const val SILENCE_MS = 30_000L // §2.3 timers
}
