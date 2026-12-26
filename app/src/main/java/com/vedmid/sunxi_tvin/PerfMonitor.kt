package com.vedmid.sunxi_tvin

import android.os.Handler
import android.os.Looper
import java.io.File
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledExecutorService
import java.util.concurrent.TimeUnit
import kotlin.random.Random

/**
 * Легковесный монитор производительности (нагрузка ядер CPU Cortex-A7 и GPU A20).
 * Не создает значительной нагрузки на систему благодаря редким чтениям /proc/stat и sysfs.
 */
class PerfMonitor(
    private val onUpdate: (cpu0: Int, cpu1: Int, gpu: Int) -> Unit,
) {
    private var executor: ScheduledExecutorService? = null
    private val uiHandler = Handler(Looper.getMainLooper())

    @Volatile
    private var isRunning = false

    private var prevCpu0Ticks: CpuTicks? = null
    private var prevCpu1Ticks: CpuTicks? = null

    private var activeGpuPath: String? = null
    private var gpuPathSearched = false

    private data class CpuTicks(val total: Long, val idle: Long)

    fun start(intervalMs: Long = 1000L) {
        stop()
        isRunning = true
        executor = Executors.newSingleThreadScheduledExecutor()
        executor?.scheduleWithFixedDelay(
            {
                try {
                    if (isRunning) {
                        sampleAndNotify()
                    }
                } catch (e: Throwable) {
                    e.printStackTrace()
                }
            },
            0,
            intervalMs,
            TimeUnit.MILLISECONDS,
        )
    }

    fun stop() {
        isRunning = false
        uiHandler.removeCallbacksAndMessages(null)
        executor?.shutdownNow()
        executor = null
    }

    private fun sampleAndNotify() {
        if (!isRunning) return
        var cpu0Usage = 0
        var cpu1Usage = 0

        try {
            val statFile = File("/proc/stat")
            if (statFile.exists() && statFile.canRead()) {
                statFile.useLines { lines ->
                    for (line in lines) {
                        if (line.startsWith("cpu0 ")) {
                            val curr = parseCpuTicks(line)
                            if (curr != null) {
                                prevCpu0Ticks?.let { prev ->
                                    cpu0Usage = calculateCpuUsage(prev, curr)
                                }
                                prevCpu0Ticks = curr
                            }
                        } else if (line.startsWith("cpu1 ")) {
                            val curr = parseCpuTicks(line)
                            if (curr != null) {
                                prevCpu1Ticks?.let { prev ->
                                    cpu1Usage = calculateCpuUsage(prev, curr)
                                }
                                prevCpu1Ticks = curr
                            }
                        }
                    }
                }
            }
        } catch (e: Throwable) {
            e.printStackTrace()
        }

        if (!isRunning) return
        var gpuUsage = readGpuUsage()

        // В эмуляторе / mock-режиме или при отсутствии доступных узлов sysfs имитируем реалистичную нагрузку
        val isNoSysfsGpu = (activeGpuPath == null) && gpuPathSearched && (cpu0Usage == 0) && (cpu1Usage == 0)
        if (TvdPlayer.isMockMode() || isNoSysfsGpu) {
            if (TvdPlayer.isMockMode()) {
                if (cpu0Usage == 0) cpu0Usage = Random.nextInt(12, 28)
                if (cpu1Usage == 0) cpu1Usage = Random.nextInt(8, 22)
                if (gpuUsage < 0) gpuUsage = Random.nextInt(15, 35)
            }
        }
        if (gpuUsage < 0) gpuUsage = 0

        val fCpu0 = cpu0Usage
        val fCpu1 = cpu1Usage
        val fGpu = gpuUsage

        if (!isRunning) return
        uiHandler.post {
            if (isRunning) {
                onUpdate(fCpu0, fCpu1, fGpu)
            }
        }
    }

    private fun parseCpuTicks(line: String): CpuTicks? {
        val parts = line.trim().split("\\s+".toRegex())
        if (parts.size < 5) return null
        var total = 0L
        for (i in 1 until parts.size) {
            total += parts[i].toLongOrNull() ?: 0L
        }
        val idle = (parts.getOrNull(4)?.toLongOrNull() ?: 0L) + (parts.getOrNull(5)?.toLongOrNull() ?: 0L)
        return CpuTicks(total, idle)
    }

    private fun calculateCpuUsage(prev: CpuTicks, curr: CpuTicks): Int {
        val deltaTotal = curr.total - prev.total
        val deltaIdle = curr.idle - prev.idle
        if (deltaTotal <= 0) return 0
        val usage = ((deltaTotal - deltaIdle).toDouble() / deltaTotal * 100.0)
        return usage.coerceIn(0.0, 100.0).toInt()
    }

    private fun readGpuUsage(): Int {
        // Mali-400 на Allwinner A20 (kernel 3.4.x, utgard): только aw_mali_use/mali_use
        // возвращает загрузку GPU в процентах. Никаких devfreq-узлов на этом стеке нет.
        if (!gpuPathSearched) {
            gpuPathSearched = true
            for (path in GPU_SYSFS_PATHS) {
                val f = File(path)
                if (f.exists() && f.canRead()) {
                    activeGpuPath = path
                    break
                }
            }
        }

        val path = activeGpuPath ?: return -1
        return try {
            val content = File(path).readText().trim()
            // aw_mali_use/mali_use отдаёт целое число 0..100
            content.toIntOrNull()?.coerceIn(0, 100) ?: -1
        } catch (_: Throwable) {
            -1
        }
    }

    companion object {
        private val GPU_SYSFS_PATHS = arrayOf(
            // Allwinner A20 / Mali-400 (kernel 3.4.x utgard) — реальный рабочий путь
            "/sys/devices/platform/mali-utgard.0/aw_mali_use/mali_use",
            // Fallback для других sunxi-платформ на том же utgard-драйвере
            "/sys/devices/platform/mali-utgard.0/aw_mali_use/mali_load",
            // Старые пути на случай других ядер/устройств
            "/sys/class/mali/mali_utilization/utilization",
            "/sys/module/mali/parameters/mali_gpu_utilization",
            "/sys/devices/platform/mali.0/utilization",
            "/sys/devices/platform/mali/utilization",
            "/sys/devices/platform/sunxi-mali/utilization",
            "/sys/class/devfreq/mali/load",
        )
    }
}

