package dev.cgotchi.bridge

import android.Manifest
import android.annotation.SuppressLint
import android.app.AlarmManager
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothManager
import android.companion.CompanionDeviceManager
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.content.pm.ServiceInfo
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.os.BatteryManager
import android.os.Handler
import android.os.HandlerThread
import android.os.IBinder
import android.os.PowerManager
import dev.cgotchi.bridge.core.Frames
import dev.cgotchi.bridge.core.Inbound
import dev.cgotchi.bridge.core.NoteStore
import dev.cgotchi.bridge.core.Session
import java.security.SecureRandom
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledFuture
import java.util.concurrent.TimeUnit

/**
 * The always-on half: keeps one autoConnect GATT link armed on the enrolled Gotchi (§1.4) and runs
 * the single forwarder (§4.1). BLE work stays on one handler thread, HTTP on one executor.
 */
@SuppressLint("MissingPermission") // every Bluetooth path is behind hasBluetooth()
class BridgeService : Service() {
    private val app get() = application as BridgeApp
    private val thread = HandlerThread("ble").apply { start() }
    private val ble by lazy { Handler(thread.looper) }
    private val http = Executors.newSingleThreadScheduledExecutor()

    // BLE thread only.
    private var link: GotchiLink? = null
    private var enrolling: BluetoothDevice? = null
    private val rearm = Runnable { arm() }

    // HTTP thread only.
    private var scheduled: ScheduledFuture<*>? = null
    private var lastHousekeeping = 0L
    private var lastNetwork: Network? = null

    private var started = false

    private val bluetooth get() = getSystemService(BluetoothManager::class.java).adapter

    private val bluetoothEvents = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            when (intent.action) {
                BluetoothAdapter.ACTION_STATE_CHANGED -> arm()
                BluetoothDevice.ACTION_BOND_STATE_CHANGED -> bondChanged(intent)
            }
        }
    }

    private val networkEvents = object : ConnectivityManager.NetworkCallback() {
        override fun onCapabilitiesChanged(network: Network, caps: NetworkCapabilities) {
            http.execute {
                if (network == lastNetwork) return@execute
                lastNetwork = network
                if (caps.hasTransport(NetworkCapabilities.TRANSPORT_VPN)) app.forwarder.networkBack()
                forward()
            }
        }
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        if (!hasBluetooth(this)) {
            app.link = "Bluetooth permission missing"
            stopSelf()
            return
        }
        getSystemService(NotificationManager::class.java).createNotificationChannel(
            NotificationChannel(CHANNEL, "Bridge status", NotificationManager.IMPORTANCE_LOW),
        )
        startForeground(NOTIFICATION, notification(), ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE)
        started = true
        val filter = IntentFilter(BluetoothAdapter.ACTION_STATE_CHANGED)
        filter.addAction(BluetoothDevice.ACTION_BOND_STATE_CHANGED)
        // Exported because the Bluetooth process, not the system server, sends these protected actions.
        registerReceiver(bluetoothEvents, filter, null, ble, RECEIVER_EXPORTED)
        ble.post {
            app.store.reconcile() // before any new offer
            arm()
            refresh()
        }
        getSystemService(ConnectivityManager::class.java).registerDefaultNetworkCallback(networkEvents)
        http.execute { forward() }
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (!started) return START_NOT_STICKY
        startForeground(NOTIFICATION, notification(), ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE)
        when (intent?.action) {
            ACTION_ENROL -> intent.getStringExtra(EXTRA_ADDRESS)?.let { ble.post { enrol(it) } }
            ACTION_FORGET -> ble.post { forget() }
            ACTION_CONFIG -> http.execute {
                app.forwarder.repaired()
                forward()
            }
            else -> {
                ble.post { if (link == null && enrolling == null) arm() }
                http.execute { forward() }
            }
        }
        return START_STICKY
    }

    override fun onDestroy() {
        if (started) {
            unregisterReceiver(bluetoothEvents)
            getSystemService(ConnectivityManager::class.java).unregisterNetworkCallback(networkEvents)
            ble.post { link?.close() }
        }
        thread.quitSafely()
        http.shutdown()
        super.onDestroy()
    }

    // ---- BLE ----

    private fun arm() {
        ble.removeCallbacks(rearm)
        link?.close()
        link = null
        enrolling = null
        app.receivingPercent = null
        val blocked = when {
            !bluetooth.isEnabled -> "Bluetooth is off"
            app.settings.enrolledAddress == null -> "Not enrolled"
            bluetooth.getRemoteDevice(app.settings.enrolledAddress).bondState != BluetoothDevice.BOND_BONDED ->
                "Pairing lost: enrol again"
            app.settings.hmac() == null -> "Enrolment key missing: enrol again"
            else -> null
        }
        app.link = blocked ?: "Waiting for Gotchi"
        refresh()
        if (blocked != null) return
        var session: Session? = null
        link = GotchiLink(
            this, ble, bluetooth.getRemoteDevice(app.settings.enrolledAddress), autoConnect = true,
            newConversation = {
                val nonce = ByteArray(16).also { SecureRandom().nextBytes(it) }
                val s = Session(app.store, app.settings.hmac()!!, System.currentTimeMillis() / 1000, nonce)
                session = s
                app.link = "Connected"
                app.problem = null
                object : Conversation {
                    override fun opening() = s.hello()
                    override fun onFrame(frame: ByteArray) = s.onFrame(frame)
                }
            },
            onStep = { step -> onStep(step, session) },
            onClosed = { error ->
                link = null
                app.receivingPercent = null
                if (error != null) app.problem = error
                app.link = "Waiting for Gotchi"
                refresh()
                ble.postDelayed(rearm, REARM_MS)
            },
        ).also { it.open() }
    }

    private fun onStep(step: Session.Step, session: Session?) {
        val percent = session?.progress?.let { (done, total) -> (done * 100L / total).toInt() }
        var changed = percent?.div(10) != app.receivingPercent?.div(10)
        app.receivingPercent = percent
        val problem = when (step.bye) {
            3 -> "Update needed: Gotchi and app speak different protocol versions"
            4 -> "Gotchi says this phone is not enrolled: enrol again"
            else -> step.problem
        }
        if (problem != null) {
            app.problem = problem
            changed = true
        }
        if (step.stored) {
            changed = true
            http.execute { forward() }
        }
        if (changed) refresh()
    }

    /** §2.5: bond first, then ENROL over a direct connection while the Gotchi is in phone setup. */
    private fun enrol(address: String) {
        ble.removeCallbacks(rearm)
        link?.close()
        link = null
        val device = bluetooth.getRemoteDevice(address)
        enrolling = device
        app.problem = null
        app.link = "Pairing…"
        refresh()
        if (device.bondState == BluetoothDevice.BOND_BONDED) sendEnrol(device)
        else if (!device.createBond()) enrolFailed("Pairing could not start")
    }

    private fun bondChanged(intent: Intent) {
        val device = intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE, BluetoothDevice::class.java) ?: return
        val state = intent.getIntExtra(BluetoothDevice.EXTRA_BOND_STATE, BluetoothDevice.BOND_NONE)
        if (device.address == enrolling?.address) {
            if (state == BluetoothDevice.BOND_BONDED && link == null) sendEnrol(device)
            if (state == BluetoothDevice.BOND_NONE) enrolFailed("Pairing failed")
        } else if (device.address == app.settings.enrolledAddress && enrolling == null) {
            arm() // a lost or restored bond changes whether we may connect at all
        }
    }

    private fun sendEnrol(device: BluetoothDevice) {
        val key = ByteArray(32).also { SecureRandom().nextBytes(it) }
        var outcome = "Gotchi did not confirm enrolment"
        var ok = false
        app.link = "Confirm on the Gotchi…"
        refresh()
        link = GotchiLink(
            this, ble, device, autoConnect = false,
            newConversation = {
                object : Conversation {
                    override fun opening() = Frames.enrol(key)
                    override fun onFrame(frame: ByteArray): Session.Step {
                        val reply = Frames.decode(frame) as? Inbound.Enrolled ?: return Session.Step()
                        when (reply.result) {
                            0 -> {
                                app.settings.saveEnrolment(device.address, key)
                                ok = true
                            }
                            1 -> outcome = "Turn phone setup on at the Gotchi, then try again"
                            else -> outcome = "Gotchi could not store the enrolment"
                        }
                        return Session.Step(drop = "enrolment finished")
                    }
                }
            },
            onStep = {},
            onClosed = { error ->
                key.fill(0)
                link = null
                if (!ok) return@GotchiLink enrolFailed(error ?: outcome)
                app.store.retryQuarantined() // §3.7: new enrolment is a retry trigger
                observePresence(device.address)
                arm()
                http.execute { forward() }
            },
        ).also { it.open() }
    }

    /** The previous enrolment, if any, stays in force. */
    private fun enrolFailed(why: String) {
        arm()
        app.problem = "Enrolment failed: $why"
        refresh()
    }

    private fun forget() {
        val address = app.settings.enrolledAddress
        app.settings.forgetEnrolment()
        if (address != null) {
            runCatching {
                val companions = getSystemService(CompanionDeviceManager::class.java)
                @Suppress("DEPRECATION")
                companions.stopObservingDevicePresence(address)
                companions.myAssociations
                    .filter { it.deviceMacAddress?.toString().equals(address, ignoreCase = true) }
                    .forEach { companions.disassociate(it.id) }
            }
        }
        arm()
    }

    private fun observePresence(address: String) {
        runCatching {
            @Suppress("DEPRECATION")
            getSystemService(CompanionDeviceManager::class.java).startObservingDevicePresence(address)
        }.onFailure { app.problem = "Companion presence unavailable; background restart is less reliable" }
    }

    // ---- Forwarding ----

    private fun forward() {
        val power = getSystemService(PowerManager::class.java)
        val wake = power.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "cgotchi:forward")
        wake.acquire(15 * 60_000L)
        var next: Long? = try {
            if (System.currentTimeMillis() - lastHousekeeping > DAY_MS) {
                lastHousekeeping = System.currentTimeMillis()
                app.store.reconcile()
            }
            val result = app.forwarder.pump {
                getSystemService(BatteryManager::class.java)
                    .getIntProperty(BatteryManager.BATTERY_PROPERTY_CAPACITY) >= MIN_BATTERY
            }
            app.forwardProblem = null
            result
        } catch (e: Exception) {
            app.forwardProblem = "Forwarding error: ${e.javaClass.simpleName}"
            System.currentTimeMillis() + IDLE_RETRY_MS
        } finally {
            if (wake.isHeld) wake.release()
        }
        // §4.1: no wake lock is held between attempts, so in Doze do not ask for less than 10 min.
        if (next != null && power.isDeviceIdleMode) next = maxOf(next, System.currentTimeMillis() + IDLE_RETRY_MS)
        schedule(next)
        refresh()
    }

    /** In-process timer while the CPU is awake, alarm for when it is not. */
    private fun schedule(at: Long?) {
        scheduled?.cancel(false)
        val alarms = getSystemService(AlarmManager::class.java)
        val wakeUp = PendingIntent.getForegroundService(
            this, 0, Intent(this, BridgeService::class.java), PendingIntent.FLAG_IMMUTABLE,
        )
        alarms.cancel(wakeUp)
        if (at == null || http.isShutdown) return
        scheduled = http.schedule({ forward() }, maxOf(at - System.currentTimeMillis(), 1_000), TimeUnit.MILLISECONDS)
        alarms.setAndAllowWhileIdle(AlarmManager.RTC_WAKEUP, at, wakeUp)
    }

    // ---- Notification ----

    private fun refresh() = getSystemService(NotificationManager::class.java).notify(NOTIFICATION, notification())

    private fun notification(): Notification {
        val pending = app.store.notes().count { it.state == NoteStore.State.QUEUED || it.state == NoteStore.State.QUARANTINED }
        val receiving = app.receivingPercent
        val text = when {
            receiving != null -> "Receiving $receiving%"
            app.problem != null -> app.problem
            app.forwarder.route.blocked != null -> "Forwarding blocked: open the app"
            app.link != "Waiting for Gotchi" && app.link != "Connected" -> app.link
            pending > 0 -> "$pending pending"
            else -> "Idle"
        }
        val open = PendingIntent.getActivity(this, 0, Intent(this, MainActivity::class.java), PendingIntent.FLAG_IMMUTABLE)
        return Notification.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.ic_note)
            .setContentTitle("CGOTCHI bridge")
            .setContentText(text)
            .setContentIntent(open)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setForegroundServiceBehavior(Notification.FOREGROUND_SERVICE_IMMEDIATE)
            .build()
    }

    companion object {
        const val ACTION_CONFIG = "dev.cgotchi.bridge.CONFIG"
        const val ACTION_ENROL = "dev.cgotchi.bridge.ENROL"
        const val ACTION_FORGET = "dev.cgotchi.bridge.FORGET"
        const val EXTRA_ADDRESS = "address"
        private const val CHANNEL = "bridge"
        private const val NOTIFICATION = 1
        private const val REARM_MS = 250L // not a backoff: only stops an instant failure loop
        private const val MIN_BATTERY = 10
        private const val IDLE_RETRY_MS = 10 * 60_000L
        private const val DAY_MS = 86_400_000L

        fun hasBluetooth(context: Context) =
            context.checkSelfPermission(Manifest.permission.BLUETOOTH_CONNECT) == PackageManager.PERMISSION_GRANTED

        fun start(context: Context, action: String? = null, address: String? = null) {
            if (!hasBluetooth(context)) return
            val intent = Intent(context, BridgeService::class.java).setAction(action).putExtra(EXTRA_ADDRESS, address)
            context.startForegroundService(intent)
        }
    }
}
