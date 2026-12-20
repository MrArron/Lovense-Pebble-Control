package com.mrarron.lovensecompanion.core

import kotlin.math.roundToInt

/** One level held for [durationMs], or forever when it is null. */
data class Step(val level: Int, val durationMs: Long?)

/** Levels for motor 1 and motor 2, held for [durationMs], or forever when it is null. */
data class DualStep(val a: Int, val b: Int, val durationMs: Long?)

/**
 * The watch's patterns, matching what the PebbleKit JS side asks Game Mode for
 * (src/pkjs/index.js: startPatternTo / WAVE_SHAPE). Game Mode loops them inside Lovense Remote;
 * over Bluetooth the companion has to step through them itself.
 *
 * Every pattern plays on both motors of a dual-motor toy in step, each scaled to its own level.
 * ALTERNATE is only offered by the watch for dual-motor targets: it hands the vibration back and
 * forth between the two motors.
 */
object Patterns {
    const val STEADY = 0
    const val PULSE = 1
    const val WAVE = 2
    const val ALTERNATE = 3

    const val PULSE_ON_MS = 2000L
    const val PULSE_OFF_MS = 2000L
    const val WAVE_STEP_MS = 400L
    const val ALTERNATE_STEP_MS = 1000L
    val WAVE_SHAPE = listOf(0.2, 0.4, 0.7, 1.0, 0.7, 0.4)

    /** The steps to loop through for a single-motor target. A single step with a null duration is just held. */
    fun steps(pattern: Int, intensity: Int): List<Step> =
        dualSteps(pattern, intensity, intensity).map { Step(it.a, it.durationMs) }

    /** The steps to loop through for levels [a] (motor 1) and [b] (motor 2). */
    fun dualSteps(pattern: Int, a: Int, b: Int): List<DualStep> {
        val la = a.coerceIn(0, LovenseProtocol.MAX_LEVEL)
        val lb = b.coerceIn(0, LovenseProtocol.MAX_LEVEL)
        if (la == 0 && lb == 0) return listOf(DualStep(0, 0, null))
        return when (pattern) {
            PULSE -> listOf(DualStep(la, lb, PULSE_ON_MS), DualStep(0, 0, PULSE_OFF_MS))
            WAVE -> WAVE_SHAPE.map { f -> DualStep(scale(la, f), scale(lb, f), WAVE_STEP_MS) }
            // On a single-motor target only motor 1's half is felt: one second on, one off.
            ALTERNATE -> listOf(DualStep(la, 0, ALTERNATE_STEP_MS), DualStep(0, lb, ALTERNATE_STEP_MS))
            else -> listOf(DualStep(la, lb, null))
        }
    }

    private fun scale(level: Int, f: Double) = (level * f).roundToInt().coerceIn(0, LovenseProtocol.MAX_LEVEL)
}
