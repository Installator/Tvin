package com.vedmid.sunxi_tvin

import android.util.Log
import android.view.Surface

object TvdPlayer {

    const val FMT_NV12 = 0x3231564E
    const val FMT_NV16 = 0x3631564E

    /**
     * Ошибка загрузки libsunxi_tvin.so (null = загружена).
     */
    val loadError: Throwable? = try {
        System.loadLibrary("sunxi_tvin")
        null
    } catch (t: Throwable) {
        Log.e("TvdPlayer", "System.loadLibrary(sunxi_tvin) failed", t)
        t
    }

    private fun ensureLoaded() {
        loadError?.let { throw IllegalStateException("libsunxi_tvin.so не загружена: $it", it) }
    }

    const val COMB_3D = 0
    const val COMB_2D = 1
    const val COMB_NOTCH = 2

    const val SYNC_NORMAL = 0
    const val SYNC_FAST_VCR = 1

    external fun nativeStart(
        surface: Surface,
        devPath: String,
        channel: Int,
        pixelFormat: Int,
        uvSwap: Boolean,
    ): Boolean

    external fun nativeStop()
    external fun nativeGetSignalStatus(devPath: String, channel: Int): Int
    external fun nativeGetTelemetry(devPath: String, channel: Int): IntArray?
    external fun nativeGetFpsStats(): FloatArray?
    external fun nativeSetChannel(channel: Int): Boolean
    external fun nativeSetPixelFormat(pixelFormat: Int): Boolean
    external fun nativeSetUvSwap(uvSwap: Boolean): Boolean
    external fun nativeSetDeinterlace(enabled: Boolean): Boolean
    external fun nativeSetCropTop(cropPercent: Float): Boolean
    external fun nativeSetCombFilter(mode: Int): Boolean
    external fun nativeSetAgc(enabled: Boolean, colorKiller: Boolean): Boolean
    external fun nativeSetSyncMode(mode: Int): Boolean
    external fun nativeIsMockMode(): Boolean
    external fun nativeStartRecordingAvi(filepath: String): Boolean
    external fun nativeStopRecordingAvi()

    fun start(
        surface: Surface,
        devPath: String = "/dev/video1",
        channel: Int = 0,
        pixelFormat: Int = FMT_NV12,
        uvSwap: Boolean = true,
    ): Boolean {
        ensureLoaded()
        return nativeStart(surface, devPath, channel, pixelFormat, uvSwap)
    }

    fun stop() {
        if (loadError != null) return
        nativeStop()
    }

    fun startRecordingAvi(filepath: String): Boolean {
        ensureLoaded()
        return nativeStartRecordingAvi(filepath)
    }

    fun stopRecordingAvi() {
        if (loadError != null) return
        nativeStopRecordingAvi()
    }

    fun setChannel(channel: Int): Boolean {
        ensureLoaded()
        return nativeSetChannel(channel)
    }

    fun setPixelFormat(pixelFormat: Int): Boolean {
        ensureLoaded()
        return nativeSetPixelFormat(pixelFormat)
    }

    fun setUvSwap(uvSwap: Boolean): Boolean {
        ensureLoaded()
        return nativeSetUvSwap(uvSwap)
    }

    fun setDeinterlace(enabled: Boolean): Boolean {
        ensureLoaded()
        return nativeSetDeinterlace(enabled)
    }

    fun setCropTop(cropPercent: Float): Boolean {
        ensureLoaded()
        return nativeSetCropTop(cropPercent)
    }

    fun setCombFilter(mode: Int): Boolean {
        ensureLoaded()
        return nativeSetCombFilter(mode)
    }

    fun setAgc(enabled: Boolean, colorKiller: Boolean): Boolean {
        ensureLoaded()
        return nativeSetAgc(enabled, colorKiller)
    }

    fun setSyncMode(mode: Int): Boolean {
        ensureLoaded()
        return nativeSetSyncMode(mode)
    }

    fun isMockMode(): Boolean {
        if (loadError != null) return false
        return nativeIsMockMode()
    }

    fun getSignalStatus(devPath: String = "/dev/video1", channel: Int = 0): SignalInfo {
        ensureLoaded()
        val status = nativeGetSignalStatus(devPath, channel)
        if (status < 0) {
            return SignalInfo(hasSignal = false, formatName = "Ошибка устройства", isPal = false)
        }
        val hasSignal = (status and 1) != 0
        val isPal = (status and (1 shl 4)) != 0
        val fmt = if (!hasSignal) "Нет сигнала" else if (isPal) "PAL (720x576)" else "NTSC (720x480)"
        return SignalInfo(hasSignal = hasSignal, formatName = fmt, isPal = isPal)
    }

    fun getTelemetry(devPath: String = "/dev/video1", channel: Int = 0): DecoderTelemetry? {
        if (loadError != null) return null
        val arr = nativeGetTelemetry(devPath, channel) ?: return null
        if (arr.isEmpty() || (arr[0] < 0)) return null
        return DecoderTelemetry(
            hasSignal = arr[0] == 1,
            isPal = arr[1] == 1,
            combFilter = arr[2],
            agcEnabled = arr[3] == 1,
            colorKiller = arr[4] == 1,
            syncMode = arr[5],
            uvSwap = arr[6] == 1,
            underruns = arr[7],
            rawStatus = arr[8],
        )
    }

    fun getFpsStats(): FpsStats {
        if (loadError != null) return FpsStats()
        val arr = nativeGetFpsStats() ?: return FpsStats()
        if (arr.size < 3) return FpsStats()
        return FpsStats(
            currentFps = arr[0],
            avgFps = arr[1],
            low01Fps = arr[2],
        )
    }

    data class FpsStats(
        val currentFps: Float = 0.0f,
        val avgFps: Float = 0.0f,
        val low01Fps: Float = 0.0f,
    )

    data class SignalInfo(
        val hasSignal: Boolean,
        val formatName: String,
        val isPal: Boolean,
    )

    data class DecoderTelemetry(
        val hasSignal: Boolean,
        val isPal: Boolean,
        val combFilter: Int,
        val agcEnabled: Boolean,
        val colorKiller: Boolean,
        val syncMode: Int,
        val uvSwap: Boolean,
        val underruns: Int,
        val rawStatus: Int,
    ) {
        val combFilterName: String
            get() = when (combFilter) {
                COMB_2D -> "2D COMB"
                COMB_NOTCH -> "NOTCH"
                else -> "3D COMB"
            }

        @Suppress("unused")
        val syncModeName: String
            get() = if (syncMode == SYNC_FAST_VCR) "FAST VCR" else "NORMAL"
    }
}

