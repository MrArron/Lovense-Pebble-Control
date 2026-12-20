package com.mrarron.lovensecompanion.core

import java.util.UUID

/**
 * Lovense's Bluetooth LE protocol: plain ASCII commands ending in ';', written to a TX characteristic,
 * replies arrive as notifications on an RX characteristic. Documented by the Buttplug project:
 * https://buttplug.io/stpihkal/protocols/lovense/ (and its device config, protocols/lovense.yml).
 */
object LovenseProtocol {
    const val MAX_LEVEL = 20

    const val DEVICE_TYPE = "DeviceType;"
    const val BATTERY = "Battery;"

    fun vibrate(level: Int) = "Vibrate:${level.coerceIn(0, MAX_LEVEL)};"

    /** One motor of a multi-motor toy, numbered from 1 ("Vibrate1:N;", "Vibrate2:N;"). */
    fun vibrateMotor(motor: Int, level: Int) = "Vibrate$motor:${level.coerceIn(0, MAX_LEVEL)};"

    /**
     * Models with two separately driven vibrators, from Buttplug's device config (v3): Dolce (J),
     * Edge (P), Gemini (N) and Hyphy (EB). Toys with three or more motors (Lapis, Flexer) use the
     * Mply command instead and are treated as single-motor (linked) for now.
     */
    private val DUAL_MOTOR_MODELS = setOf("Dolce", "Edge", "Gemini", "Hyphy")

    /** How many motors the watch can drive separately on a toy with this display name: 2 or 1. */
    fun motorCount(name: String?): Int = if (name != null && DUAL_MOTOR_MODELS.any { name.startsWith(it, ignoreCase = true) }) 2 else 1

    /**
     * The commands that set motor 1 to [a] and motor 2 to [b]. Matching levels (and single-motor
     * toys) use the plain "Vibrate:N;", which moves every motor, as Buttplug does.
     */
    fun levelCommands(motors: Int, a: Int, b: Int): List<String> =
        if (motors >= 2 && a != b) listOf(vibrateMotor(1, a), vibrateMotor(2, b)) else listOf(vibrate(a))

    /** Most Lovense toys advertise a name starting with one of these. */
    fun isLovenseName(name: String?) = name != null && (name.startsWith("LVS-") || name.startsWith("LOVE-"))

    /** Lovense's Bluetooth SIG company ID (0x026C), as listed in Buttplug's device config. */
    const val MANUFACTURER_ID = 620
    private val MANUFACTURER_MARK = byteArrayOf(0xFF.toByte(), 0x21)

    /**
     * Whether a scan result looks like a Lovense toy. Some toys don't advertise an LVS-/LOVE- name
     * (or Android only sees the name later, from the scan response), so like Buttplug this also
     * accepts Lovense manufacturer data (company 620 with FF 21 in it) or an advertised Lovense
     * command service. The generic Nordic UART service is left out: lots of other gadgets use it.
     */
    fun isLovenseAdvert(name: String?, manufacturerData: Map<Int, ByteArray>, serviceUuids: Collection<UUID>): Boolean =
        isLovenseName(name) ||
            manufacturerData[MANUFACTURER_ID]?.let { containsMark(it) } == true ||
            serviceUuids.any { isGen3Service(it) }

    private fun containsMark(data: ByteArray): Boolean =
        (0..data.size - MANUFACTURER_MARK.size).any { i -> MANUFACTURER_MARK.indices.all { data[i + it] == MANUFACTURER_MARK[it] } }

    private fun isGen3Service(uuid: UUID) = uuid.toString().lowercase().endsWith(GEN3_SUFFIX)

    /**
     * Newer toys put their model code in the first two bytes of the service UUID, as ASCII:
     * 4a300001-... is "J0", the Dolce; 53300001-... is "S0", the Lush; 45440001-... is "ED", the Gush.
     * Returns the model name when we know it.
     */
    fun modelFromService(uuid: UUID): String? {
        if (!isGen3Service(uuid)) return null
        val hex = uuid.toString().take(4)
        val code = String(charArrayOf(hex.substring(0, 2).toInt(16).toChar(), hex.substring(2, 4).toInt(16).toChar()))
            .removeSuffix("0")
        return MODELS[code]
    }

    /** The name to show in the "Find toys" list: the LVS- name, else the model from the service, else any name. */
    fun scanDisplayName(name: String?, serviceUuids: Collection<UUID>): String =
        name?.takeIf { isLovenseName(it) }
            ?: serviceUuids.firstNotNullOfOrNull { modelFromService(it) }
            ?: name?.takeIf { it.isNotBlank() }
            ?: UNNAMED

    const val UNNAMED = "Lovense toy"

    private const val GEN3_SUFFIX = "-4bd4-bbd5-a6920e4c5653"
    private val GEN2_SERVICE: UUID = UUID.fromString("6e400001-b5a3-f393-e0a9-e50e24dcca9e")
    private val GEN1_SERVICE: UUID = UUID.fromString("0000fff0-0000-1000-8000-00805f9b34fb")

    /**
     * Whether a GATT service is the Lovense command service. Newer toys use a family of UUIDs
     * (XY300001-002Z-4bd4-bbd5-a6920e4c5653) that differ per model, so match on the shared suffix.
     */
    fun isCommandService(uuid: UUID): Boolean =
        uuid == GEN2_SERVICE || uuid == GEN1_SERVICE || uuid.toString().lowercase().endsWith(GEN3_SUFFIX)

    /** "85;" or "s85;" -> 85. Anything else (OK;, ERR;, DeviceType replies) -> null. */
    fun parseBattery(reply: String): Int? {
        val body = reply.trim().removeSuffix(";").removePrefix("s")
        if (body.isEmpty() || body.length > 3 || !body.all { it.isDigit() }) return null
        return body.toInt().takeIf { it in 0..100 }
    }

    /** "S:11:0082059AD3BD;" -> "S". The first field is the model letter code. */
    fun parseDeviceType(reply: String): String? {
        val parts = reply.trim().removeSuffix(";").split(':')
        if (parts.size < 2) return null
        val type = parts[0]
        return type.takeIf { it.isNotEmpty() && it.length <= 6 && it.all { c -> c.isLetter() || c == '-' } }
    }

    // Model codes from the Buttplug device config. Lush reports "S" (assumed the same for Lush 4).
    private val MODELS = mapOf(
        "S" to "Lush", "AN" to "Lush Anal", "Z" to "Hush", "W" to "Domi", "O" to "Osci",
        "OC" to "Osci 3", "V" to "Mission", "CA" to "Mission 2", "X" to "Ferri", "R" to "Diamo",
        "L" to "Ambi", "Q" to "Tenera", "T" to "Calor", "J" to "Dolce", "P" to "Edge",
        "A" to "Nora", "C" to "Nora", "B" to "Max", "ED" to "Gush", "EZ" to "Gush 2",
        "EB" to "Hyphy", "EA" to "Gravity", "EL" to "Ridge", "U" to "Lapis", "SD" to "Vulse",
        "H" to "Solace", "BA" to "Solace Pro", "WD" to "Spinel", "CB" to "Velvo", "EI" to "Flexer",
    )

    /** A short display name: the model if the toy told us, else the advertised name without "LVS-". */
    fun displayName(deviceType: String?, advertisedName: String?): String {
        deviceType?.let { MODELS[it] }?.let { return it }
        val bare = advertisedName?.removePrefix("LVS-")?.removePrefix("LOVE-")?.trim()
        return if (bare.isNullOrEmpty()) "Toy" else bare
    }

    /**
     * Splits a notification stream into complete replies. Toys normally send one reply per
     * notification, but this also copes with replies split across or joined within notifications.
     */
    class ReplyBuffer {
        private val sb = StringBuilder()

        fun feed(chunk: String): List<String> {
            sb.append(chunk)
            val out = mutableListOf<String>()
            while (true) {
                val i = sb.indexOf(";")
                if (i < 0) break
                out += sb.substring(0, i + 1)
                sb.delete(0, i + 1)
            }
            if (sb.length > 64) sb.setLength(0) // garbage without a terminator
            return out
        }
    }
}
