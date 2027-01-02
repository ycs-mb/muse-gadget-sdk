package dev.cgotchi.bridge

import android.annotation.SuppressLint
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothProfile
import android.bluetooth.BluetoothStatusCodes
import android.content.Context
import android.os.Handler
import android.os.PowerManager
import dev.cgotchi.bridge.core.BleConstants
import dev.cgotchi.bridge.core.Proto
import dev.cgotchi.bridge.core.Session
import java.util.UUID

/** What is said over one connection once notifications are on: a transfer session or ENROL. */
interface Conversation {
    fun opening(): ByteArray
    fun onFrame(frame: ByteArray): Session.Step
}

/**
 * One GATT connection in the §2.3 order: connect, MTU, discover, enable notifications, then talk.
 * GATT operations are serialised. Every callback and call runs on [handler].
 */
@SuppressLint("MissingPermission") // the service checks BLUETOOTH_CONNECT before creating one
class GotchiLink(
    private val context: Context,
    private val handler: Handler,
    private val device: BluetoothDevice,
    private val autoConnect: Boolean,
    private val newConversation: () -> Conversation,
    private val onStep: (Session.Step) -> Unit,
    /** Called once, unless [close] was used. [error] is null for an ordinary disconnect. */
    private val onClosed: (error: String?) -> Unit,
) : BluetoothGattCallback() {
    private var gatt: BluetoothGatt? = null
    private var rx: BluetoothGattCharacteristic? = null
    private var conversation: Conversation? = null
    private val outbox = ArrayDeque<ByteArray>()
    private var writing = false
    private var done = false
    private val silence = Runnable { finish("Gotchi silent for 30 s") }
    private val retryWrite = Runnable { pump() }
    private val wakeLock = context.getSystemService(PowerManager::class.java)
        .newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "cgotchi:ble")
        .apply { setReferenceCounted(false) }

    fun open() {
        gatt = device.connectGatt(
            context, autoConnect, this, BluetoothDevice.TRANSPORT_LE, BluetoothDevice.PHY_LE_1M_MASK, handler,
        )
        if (gatt == null) finish("Could not start a Bluetooth connection")
    }

    fun close() {
        if (done) return
        done = true
        handler.removeCallbacks(silence)
        handler.removeCallbacks(retryWrite)
        gatt?.disconnect()
        gatt?.close()
        if (wakeLock.isHeld) wakeLock.release()
    }

    private fun finish(error: String?) {
        if (done) return
        close()
        onClosed(error)
    }

    private fun heard() {
        handler.removeCallbacks(silence)
        handler.postDelayed(silence, Proto.SILENCE_MS)
    }

    override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) {
        if (done) return
        if (status != BluetoothGatt.GATT_SUCCESS || newState != BluetoothProfile.STATE_CONNECTED) {
            return finish(null)
        }
        wakeLock.acquire(6 * 60_000L) // longer than the Gotchi's 5 min window cap
        heard()
        // §2.4: optimisations only, results ignored.
        g.requestConnectionPriority(BluetoothGatt.CONNECTION_PRIORITY_HIGH)
        g.setPreferredPhy(BluetoothDevice.PHY_LE_2M_MASK, BluetoothDevice.PHY_LE_2M_MASK, BluetoothDevice.PHY_OPTION_NO_PREFERRED)
        if (!g.requestMtu(Proto.REQUEST_MTU)) finish("MTU request failed")
    }

    override fun onMtuChanged(g: BluetoothGatt, mtu: Int, status: Int) {
        if (done) return
        if (status != BluetoothGatt.GATT_SUCCESS || mtu < Proto.MIN_MTU) return finish("Bluetooth MTU too small ($mtu)")
        if (!g.discoverServices()) finish("Service discovery failed")
    }

    override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
        if (done) return
        val service = g.getService(UUID.fromString(BleConstants.SERVICE_UUID))
        rx = service?.getCharacteristic(UUID.fromString(BleConstants.RX_UUID))
        val tx = service?.getCharacteristic(UUID.fromString(BleConstants.TX_UUID))
        val cccd = tx?.getDescriptor(UUID.fromString(BleConstants.CCCD_UUID))
        if (rx == null || tx == null || cccd == null) {
            return finish("No note service found. Forget the Gotchi in Bluetooth settings, then enrol again")
        }
        if (!g.setCharacteristicNotification(tx, true) ||
            g.writeDescriptor(cccd, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE) != BluetoothStatusCodes.SUCCESS
        ) {
            finish("Could not subscribe to the Gotchi")
        }
    }

    override fun onDescriptorWrite(g: BluetoothGatt, descriptor: BluetoothGattDescriptor, status: Int) {
        if (done) return
        if (status != BluetoothGatt.GATT_SUCCESS) return finish("Subscribe refused (status $status): check pairing")
        heard()
        guarded {
            val c = newConversation()
            conversation = c
            send(listOf(c.opening()))
        }
    }

    override fun onCharacteristicChanged(g: BluetoothGatt, characteristic: BluetoothGattCharacteristic, value: ByteArray) {
        val c = conversation
        if (done || c == null) return
        heard()
        guarded {
            val step = c.onFrame(value)
            onStep(step)
            if (step.drop != null) finish(null) else send(step.send)
        }
    }

    override fun onCharacteristicWrite(g: BluetoothGatt, characteristic: BluetoothGattCharacteristic, status: Int) {
        if (done) return
        if (status != BluetoothGatt.GATT_SUCCESS) return finish("Write to Gotchi failed (status $status)")
        writing = false
        pump()
    }

    /** A Keystore or programming failure must drop the link, not kill the service. */
    private fun guarded(block: () -> Unit) {
        try {
            block()
        } catch (e: Exception) {
            finish("Internal error: ${e.javaClass.simpleName}")
        }
    }

    private fun send(frames: List<ByteArray>) {
        outbox.addAll(frames)
        pump()
    }

    private fun pump() {
        if (done || writing) return
        val g = gatt ?: return
        val target = rx ?: return
        val frame = outbox.firstOrNull() ?: return
        when (g.writeCharacteristic(target, frame, BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT)) {
            BluetoothStatusCodes.SUCCESS -> {
                writing = true
                outbox.removeFirst()
            }
            BluetoothStatusCodes.ERROR_GATT_WRITE_REQUEST_BUSY -> {
                handler.removeCallbacks(retryWrite)
                handler.postDelayed(retryWrite, 50)
            }
            else -> finish("Write to Gotchi was rejected")
        }
    }
}
