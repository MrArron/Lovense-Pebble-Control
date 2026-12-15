package com.mrarron.lovensecompanion.ble

import android.annotation.SuppressLint
import android.bluetooth.BluetoothManager
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.Context
import com.mrarron.lovensecompanion.core.LovenseProtocol
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.launch

/** [lovense] is false for devices only listed because "show all Bluetooth devices" is on. */
data class FoundToy(val address: String, val name: String, val lovense: Boolean = true)

/**
 * Looks for advertising Lovense toys for a short while, for the "Add a toy" list. A toy only
 * advertises while nothing is connected to it, so Lovense Remote must have let go of it.
 * A toy is recognised by its LVS-/LOVE- name, Lovense manufacturer data or a Lovense service UUID
 * (see [LovenseProtocol.isLovenseAdvert]). With [showAll] on, every named device is listed too, as
 * a way out for a toy that advertises in a way we don't know yet.
 *
 * Callers must hold BLUETOOTH_SCAN (Android 12+) or location (Android 10-11).
 */
@SuppressLint("MissingPermission")
class ToyScanner(private val context: Context, private val scope: CoroutineScope) {
    companion object {
        const val SCAN_MS = 15_000L
    }

    private val _found = MutableStateFlow<List<FoundToy>>(emptyList())
    val found: StateFlow<List<FoundToy>> = _found
    private val _scanning = MutableStateFlow(false)
    val scanning: StateFlow<Boolean> = _scanning
    private var stopJob: Job? = null

    /** Also list Bluetooth devices that don't look like a Lovense toy. */
    var showAll = false

    private val callback = object : ScanCallback() {
        override fun onScanResult(callbackType: Int, result: ScanResult) {
            val record = result.scanRecord
            // The name can come only from the scan response, or only from Android's cache.
            val name = record?.deviceName ?: runCatching { result.device.name }.getOrNull()
            val makers = buildMap {
                val sparse = record?.manufacturerSpecificData ?: return@buildMap
                for (i in 0 until sparse.size()) put(sparse.keyAt(i), sparse.valueAt(i))
            }
            val services = record?.serviceUuids.orEmpty().map { it.uuid }
            val lovense = LovenseProtocol.isLovenseAdvert(name, makers, services)
            if (!lovense && (!showAll || name.isNullOrBlank())) return
            val found = FoundToy(result.device.address, LovenseProtocol.scanDisplayName(name, services), lovense)
            scope.launch {
                val list = _found.value
                val old = list.firstOrNull { it.address == found.address }
                _found.value = when {
                    old == null -> list + found
                    // A later packet (the scan response) can carry a better name or the Lovense marks.
                    old.name == LovenseProtocol.UNNAMED || (!old.lovense && found.lovense) ->
                        list.map { if (it.address == found.address) found else it }
                    else -> list
                }
            }
        }
    }

    /** Returns false when Bluetooth is off or unavailable. */
    fun start(): Boolean {
        val scanner = context.getSystemService(BluetoothManager::class.java)?.adapter
            ?.takeIf { it.isEnabled }?.bluetoothLeScanner ?: return false
        stop()
        _found.value = emptyList()
        scanner.startScan(null, ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build(), callback)
        _scanning.value = true
        stopJob = scope.launch {
            delay(SCAN_MS)
            stop()
        }
        return true
    }

    fun stop() {
        stopJob?.cancel()
        stopJob = null
        if (!_scanning.value) return
        _scanning.value = false
        context.getSystemService(BluetoothManager::class.java)?.adapter?.bluetoothLeScanner?.stopScan(callback)
    }
}
