package com.vedmid.sunxi_tvin

import android.view.Surface

object TvdPlayer {

    init {
        System.loadLibrary("sunxi_tvin")
    }

    external fun nativeStart(surface: Surface, devPath: String, channel: Int): Boolean
    external fun nativeStop()
    external fun nativeGetSignalStatus(devPath: String, channel: Int): Int
    external fun nativeSetChannel(channel: Int): Boolean
    external fun nativeIsMockMode(): Boolean

    fun start(surface: Surface, devPath: String = "/dev/video1", channel: Int = 0): Boolean {
        return nativeStart(surface, devPath, channel)
    }

    fun stop() {
        nativeStop()
    }

    /** Во время стрима перезапускает захват на новом входе. false = захват остановлен из-за ошибки. */
    fun setChannel(channel: Int): Boolean {
        return nativeSetChannel(channel)
    }

    fun isMockMode(): Boolean {
        return nativeIsMockMode()
    }

    fun getSignalStatus(devPath: String = "/dev/video1", channel: Int = 0): SignalInfo {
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
