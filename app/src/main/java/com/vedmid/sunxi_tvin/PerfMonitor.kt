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
    private val onUpdate: (cpu0: Int, cpu1: Int, gpu: Int) -> Unit
) {
    private var executor: ScheduledExecutorService? = null
    private val uiHandler = Handler(Looper.getMainLooper())

    private var prevCpu0Ticks: CpuTicks? = null
    private var prevCpu1Ticks: CpuTicks? = null

    private var activeGpuPath: String? = null
    private var gpuPathSearched = false

    private data class CpuTicks(val total: Long, val idle: Long)

    fun start(intervalMs: Long = 1000L) {
        stop()
        executor = Executors.newSingleThreadScheduledExecutor()
        executor?.scheduleWithFixedDelay({
            try {
                sampleAndNotify()
            } catch (e: Throwable) {
                e.printStackTrace()
            }
        }, 0, intervalMs, TimeUnit.MILLISECONDS)
    }

    fun stop() {
        executor?.shutdownNow()
        executor = null
    }

    private fun sampleAndNotify() {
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

        var gpuUsage = readGpuUsage()

        // В эмуляторе / mock-режиме или при отсутствии доступных узлов sysfs имитируем реалистичную нагрузку
        if (TvdPlayer.isMockMode() || (activeGpuPath == null && gpuPathSearched && cpu0Usage == 0 && cpu1Usage == 0)) {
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

        uiHandler.post {
            onUpdate(fCpu0, fCpu1, fGpu)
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
            parseGpuValue(content)
        } catch (_: Throwable) {
            -1
        }
    }

    private fun parseGpuValue(content: String): Int {
        if (content.isBlank()) return -1

        val slashMatch = Regex("(\\d+)\\s*/\\s*255").find(content)
        if (slashMatch != null) {
            val num = slashMatch.groupValues[1].toIntOrNull() ?: 0
            return (num * 100 / 255).coerceIn(0, 100)
        }

        val numMatch = Regex("(\\d+)").find(content)
        if (numMatch != null) {
            val val1 = numMatch.groupValues[1].toIntOrNull() ?: return -1
            if (val1 in 0..100) return val1
            if (val1 in 101..255) return (val1 * 100 / 255).coerceIn(0, 100)
        }
        return -1
    }

    companion object {
        private val GPU_SYSFS_PATHS = arrayOf(
            "/sys/class/mali/mali_utilization/utilization",
            "/sys/module/mali/parameters/mali_gpu_utilization",
            "/sys/devices/platform/mali.0/utilization",
            "/sys/devices/platform/mali/utilization",
            "/sys/devices/platform/sunxi-mali/utilization",
            "/sys/devices/virtual/mali/mali/utilization",
            "/sys/class/misc/mali0/device/utilization",
            "/sys/kernel/debug/mali/utilization",
            "/sys/devices/platform/1c40000.gpu/devfreq/1c40000.gpu/load",
            "/sys/class/devfreq/1c40000.gpu/load",
            "/sys/class/devfreq/mali/load"
        )
    }
}
