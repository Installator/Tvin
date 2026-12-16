package com.vedmid.sunxi_tvin

import android.util.Log
import android.view.Surface

object TvdPlayer {

    /**
     * Ошибка загрузки libsunxi_tvin.so (null = загружена).
     * Ловим её здесь, иначе Dalvik при первом сбое бросает ExceptionInInitializerError,
     * а на всех следующих обращениях — безликий NoClassDefFoundError без причины.
     */
    val loadError: Throwable?

    init {
        loadError = try {
            System.loadLibrary("sunxi_tvin")
            null
        } catch (t: Throwable) {
            Log.e("TvdPlayer", "System.loadLibrary(sunxi_tvin) failed", t)
            t
        }
    }

    private fun ensureLoaded() {
        loadError?.let { throw IllegalStateException("libsunxi_tvin.so не загружена: $it", it) }
    }

    external fun nativeStart(surface: Surface, devPath: String, channel: Int): Boolean
    external fun nativeStop()
    external fun nativeGetSignalStatus(devPath: String, channel: Int): Int
    external fun nativeSetChannel(channel: Int): Boolean
    external fun nativeIsMockMode(): Boolean

    fun start(surface: Surface, devPath: String = "/dev/video1", channel: Int = 0): Boolean {
        ensureLoaded()
        return nativeStart(surface, devPath, channel)
    }

    fun stop() {
        if (loadError != null) return
        nativeStop()
    }

    /** Во время стрима перезапускает захват на новом входе. false = захват остановлен из-за ошибки. */
    fun setChannel(channel: Int): Boolean {
        ensureLoaded()
        return nativeSetChannel(channel)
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

    data class SignalInfo(
        val hasSignal: Boolean,
        val formatName: String,
        val isPal: Boolean
    )
}
