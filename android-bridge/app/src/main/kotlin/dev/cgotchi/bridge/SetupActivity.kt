package dev.cgotchi.bridge

import android.Manifest
import android.annotation.SuppressLint
import android.app.Activity
import android.bluetooth.BluetoothManager
import android.companion.AssociationInfo
import android.companion.AssociationRequest
import android.companion.BluetoothLeDeviceFilter
import android.companion.CompanionDeviceManager
import android.content.ClipboardManager
import android.content.Intent
import android.content.IntentSender
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Bundle
import android.os.PowerManager
import android.provider.DocumentsContract
import android.provider.Settings
import android.text.InputType
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.Toast
import dev.cgotchi.bridge.core.ReceiverConfig
import java.util.regex.Pattern

/** Permissions, battery exemptions, enrolment and the pasted receiver configuration. */
class SetupActivity : Activity() {
    private val app get() = application as BridgeApp
    private lateinit var column: LinearLayout

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        column = screen()
    }

    override fun onResume() {
        super.onResume()
        render()
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, grantResults: IntArray) {
        BridgeService.start(this)
        render()
    }

    @SuppressLint("BatteryLife") // sideloaded personal app; §4.3 requires the exemption
    private fun render() {
        column.removeAllViews()
        val power = getSystemService(PowerManager::class.java)
        fun mark(ok: Boolean) = if (ok) "✓" else "✗"

        column.text("1. Permissions", 20f)
        val missing = PERMISSIONS.filter { checkSelfPermission(it) != PackageManager.PERMISSION_GRANTED }
        column.text("${mark(missing.isEmpty())} Bluetooth and notifications")
        if (missing.isNotEmpty()) column.button("Grant") { requestPermissions(missing.toTypedArray(), 1) }

        column.text("2. Background", 20f)
        val exempt = power.isIgnoringBatteryOptimizations(packageName)
        column.text("${mark(exempt)} This app is exempt from battery optimisation")
        if (!exempt) column.button("Allow") {
            open(Intent(Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS, Uri.parse("package:$packageName")))
        }
        column.text("${mark(power.isIgnoringBatteryOptimizations(TAILSCALE))} Tailscale is exempt too")
        column.button("Tailscale app settings (set battery to Unrestricted)") {
            open(Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.parse("package:$TAILSCALE")))
        }
        column.button("VPN settings (turn on Always-on for Tailscale)") { open(Intent(Settings.ACTION_VPN_SETTINGS)) }

        column.text("3. Gotchi", 20f)
        val enrolled = app.settings.enrolledAddress
        column.text(if (enrolled == null) "Not enrolled" else "Enrolled: $enrolled\n${app.link}")
        column.text("To enrol: forget any old pairing in Bluetooth settings, turn phone setup on at the Gotchi, then:")
        column.button(if (enrolled == null) "Enrol Gotchi" else "Enrol again / replace") { associate() }
        if (enrolled != null) column.button("Forget Gotchi") {
            confirm("Forget Gotchi?", "Notes already on this phone are kept.", "Forget") {
                BridgeService.start(this, BridgeService.ACTION_FORGET)
                column.postDelayed(::render, 500)
            }
        }

        column.text("4. Mac receiver", 20f)
        column.text(app.settings.receiverUrl?.let { "Configured: $it" } ?: "Not configured")
        val paste = EditText(this).apply {
            hint = "Paste the configuration line from the Mac"
            // No suggestions or learning: this line holds the token.
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD or
                InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
            isSaveEnabled = false
            importantForAutofill = EditText.IMPORTANT_FOR_AUTOFILL_NO
        }
        column.addView(paste)
        column.button("Use pasted line") {
            val line = paste.text.toString()
            offer(line) {
                paste.setText("")
                getSystemService(ClipboardManager::class.java).clearPrimaryClip()
            }
        }
        column.button("Import Taildrop file (deleted after import)") {
            val pick = Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")
            startActivityForResult(pick, PICK_FILE)
        }
    }

    private fun offer(line: String, after: () -> Unit) {
        val config = try {
            ReceiverConfig.parse(line)
        } catch (e: IllegalArgumentException) {
            return toast(e.message.orEmpty())
        }
        confirm(
            "Check the certificate",
            "${config.url}\n\nSHA-256 (must match the Mac):\n${config.fingerprint}",
            "Matches, save",
        ) {
            app.settings.saveReceiver(config)
            BridgeService.start(this, BridgeService.ACTION_CONFIG)
            after()
            render()
        }
    }

    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        val uri = data?.data
        if (requestCode != PICK_FILE || resultCode != RESULT_OK || uri == null) return
        val line = runCatching {
            contentResolver.openInputStream(uri)!!.use { String(it.readNBytes(64 * 1024)) }
        }.getOrElse { return toast("Could not read that file") }
        offer(line) {
            val deleted = runCatching { DocumentsContract.deleteDocument(contentResolver, uri) }.getOrDefault(false)
            if (!deleted) toast("Imported. Delete the file yourself: it contains the token")
        }
    }

    /** Companion association (§4.3); the picker lists named BLE devices and the user chooses. */
    private fun associate() {
        if (!BridgeService.hasBluetooth(this)) return toast("Grant permissions first")
        if (!getSystemService(BluetoothManager::class.java).adapter.isEnabled) return toast("Turn Bluetooth on first")
        val request = AssociationRequest.Builder()
            // By name, because the content of the setup-mode advertisement is not specified.
            .addDeviceFilter(BluetoothLeDeviceFilter.Builder().setNamePattern(Pattern.compile(".+")).build())
            .build()
        getSystemService(CompanionDeviceManager::class.java).associate(
            request,
            mainExecutor,
            object : CompanionDeviceManager.Callback() {
                override fun onAssociationPending(intentSender: IntentSender) {
                    startIntentSenderForResult(intentSender, ASSOCIATE, null, 0, 0, 0)
                }

                override fun onAssociationCreated(associationInfo: AssociationInfo) {
                    val address = associationInfo.deviceMacAddress?.toString()?.uppercase() ?: return
                    BridgeService.start(this@SetupActivity, BridgeService.ACTION_ENROL, address)
                    toast("Enrolling. Enter the passkey shown on the Gotchi if asked")
                }

                override fun onFailure(error: CharSequence?) = toast("No device chosen: ${error ?: "cancelled"}")
            },
        )
    }

    private fun open(intent: Intent) {
        runCatching { startActivity(intent) }.onFailure { toast("Open this in system Settings") }
    }

    private fun toast(message: String) = Toast.makeText(this, message, Toast.LENGTH_LONG).show()

    private companion object {
        const val PICK_FILE = 2
        const val ASSOCIATE = 3
        const val TAILSCALE = "com.tailscale.ipn"
        val PERMISSIONS = arrayOf(
            Manifest.permission.BLUETOOTH_CONNECT,
            Manifest.permission.BLUETOOTH_SCAN,
            Manifest.permission.POST_NOTIFICATIONS,
        )
    }
}
