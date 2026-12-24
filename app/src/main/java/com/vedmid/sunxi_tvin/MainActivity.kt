package com.vedmid.sunxi_tvin

import android.Manifest
import android.content.pm.PackageManager
import android.graphics.Color
import android.os.Build
import android.os.Bundle
import android.os.Environment
import android.os.Handler
import android.os.Looper
import android.view.SurfaceHolder
import android.view.View
import android.widget.Toast
import androidx.appcompat.app.AppCompatActivity
import androidx.core.app.ActivityCompat
import androidx.core.content.ContextCompat
import androidx.core.widget.doAfterTextChanged
import com.vedmid.sunxi_tvin.databinding.ActivityMainBinding
import java.io.File
import java.io.FileNotFoundException
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

class MainActivity : AppCompatActivity(), SurfaceHolder.Callback {

    private lateinit var binding: ActivityMainBinding
    private lateinit var perfMonitor: PerfMonitor
    private var isStreaming = false
    private var isRecording = false
    private var currentChannel = 0
    private var currentFormat = TvdPlayer.FMT_NV12
    private var isUvSwap = true
    private var isPanelExpanded = true
    private var hasAutoCollapsedSignal = false

    companion object {
        private const val REQUEST_STORAGE_PERMISSION = 1001
        private const val PREFS_NAME = "tvin_settings"
        private const val KEY_DEVICE_PATH = "device_path"
        private const val KEY_CHANNEL = "channel"
        private const val KEY_FORMAT = "format"
        private const val KEY_UV_SWAP = "uv_swap"
        private const val KEY_DEINTERLACE = "deinterlace"
        private const val KEY_CROP_TOP = "crop_top"
        private const val KEY_COMB_FILTER = "comb_filter"
        private const val KEY_AGC = "agc"
        private const val KEY_COLOR_KILLER = "color_killer"
        private const val KEY_FAST_SYNC = "fast_sync"
    }

    private val handler = Handler(Looper.getMainLooper())
    private val statusRunnable = object : Runnable {
        override fun run() {
            updateSignalStatus()
            if (isStreaming) {
                handler.postDelayed(this, 1000)
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        binding = ActivityMainBinding.inflate(layoutInflater)
        setContentView(binding.root)

        loadSettings()

        binding.surfaceView.holder.addCallback(this)

        TvdPlayer.loadError?.let { err ->
            binding.tvStatus.text = "Статус: нативная библиотека не загружена"
            Toast.makeText(this, "Не загрузилась libsunxi_tvin.so:\n$err", Toast.LENGTH_LONG).show()
        }

        val devPath = binding.etDevicePath.text.toString().trim().ifEmpty { "/dev/video1" }
        checkDeviceAccess(devPath)

        binding.btnStartStop.setOnClickListener {
            if (isStreaming) {
                stopStream()
            } else {
                startStream()
            }
        }

        binding.btnRecord.setOnClickListener {
            if (isRecording) {
                stopRecording()
            } else {
                checkAndStartRecording()
            }
        }

        binding.btnTogglePanel.setOnClickListener {
            togglePanel()
        }

        binding.etDevicePath.doAfterTextChanged {
            saveSettings()
        }

        binding.rgChannels.setOnCheckedChangeListener { _, checkedId ->
            currentChannel = when (checkedId) {
                R.id.rbCh0 -> 0
                R.id.rbCh1 -> 1
                R.id.rbCh2 -> 2
                R.id.rbCh3 -> 3
                else -> 0
            }
            saveSettings()
            hasAutoCollapsedSignal = false
            if (isStreaming) {
                try {
                    if (!TvdPlayer.setChannel(currentChannel)) {
                        stopStream()
                        Toast.makeText(this, "Не удалось переключиться на канал $currentChannel, захват остановлен", Toast.LENGTH_LONG).show()
                    }
                } catch (e: Throwable) {
                    Toast.makeText(this, "Ошибка смены канала:\n${e.stackTraceToString()}", Toast.LENGTH_LONG).show()
                }
            }
            updateSignalStatus()
        }

        binding.rgFormat.setOnCheckedChangeListener { _, checkedId ->
            currentFormat = when (checkedId) {
                R.id.rbNv16 -> TvdPlayer.FMT_NV16
                else -> TvdPlayer.FMT_NV12
            }
            saveSettings()
            if (isStreaming) {
                try {
                    if (!TvdPlayer.setPixelFormat(currentFormat)) {
                        stopStream()
                        Toast.makeText(this, "Не удалось переключить формат, захват остановлен", Toast.LENGTH_LONG).show()
                    }
                } catch (e: Throwable) {
                    Toast.makeText(this, "Ошибка смены формата:\n${e.stackTraceToString()}", Toast.LENGTH_LONG).show()
                }
            }
        }

        binding.cbUvSwap.setOnCheckedChangeListener { _, isChecked ->
            isUvSwap = isChecked
            saveSettings()
            if (isStreaming) {
                try {
                    TvdPlayer.setUvSwap(isUvSwap)
                } catch (e: Throwable) {
                    Toast.makeText(this, "Ошибка переключения UV swap:\n${e.stackTraceToString()}", Toast.LENGTH_LONG).show()
                }
            }
        }

        binding.cbDeinterlace.setOnCheckedChangeListener { _, isChecked ->
            saveSettings()
            if (isStreaming) {
                try {
                    TvdPlayer.setDeinterlace(isChecked)
                } catch (e: Throwable) {
                    Toast.makeText(this, "Ошибка переключения деинтерлейсинга:\n${e.stackTraceToString()}", Toast.LENGTH_LONG).show()
                }
            }
        }

        binding.cbCropTop.setOnCheckedChangeListener { _, isChecked ->
            saveSettings()
            if (isStreaming) {
                try {
                    TvdPlayer.setCropTop(if (isChecked) 0.05f else 0.0f)
                } catch (e: Throwable) {
                    Toast.makeText(this, "Ошибка настройки обрезки VBI:\n${e.stackTraceToString()}", Toast.LENGTH_LONG).show()
                }
            }
        }

        binding.rgCombFilter.setOnCheckedChangeListener { _, checkedId ->
            saveSettings()
            if (isStreaming) {
                try {
                    val mode = when (checkedId) {
                        R.id.rbComb2D -> TvdPlayer.COMB_2D
                        R.id.rbCombNotch -> TvdPlayer.COMB_NOTCH
                        else -> TvdPlayer.COMB_3D
                    }
                    TvdPlayer.setCombFilter(mode)
                } catch (e: Throwable) {
                    Toast.makeText(this, "Ошибка переключения фильтра Y/C:\n${e.stackTraceToString()}", Toast.LENGTH_LONG).show()
                }
            }
        }

        binding.cbAgc.setOnCheckedChangeListener { _, _ ->
            saveSettings()
            if (isStreaming) {
                try {
                    TvdPlayer.setAgc(binding.cbAgc.isChecked, binding.cbColorKiller.isChecked)
                } catch (e: Throwable) {
                    Toast.makeText(this, "Ошибка переключения АВУ:\n${e.stackTraceToString()}", Toast.LENGTH_LONG).show()
                }
            }
        }

        binding.cbColorKiller.setOnCheckedChangeListener { _, _ ->
            saveSettings()
            if (isStreaming) {
                try {
                    TvdPlayer.setAgc(binding.cbAgc.isChecked, binding.cbColorKiller.isChecked)
                } catch (e: Throwable) {
                    Toast.makeText(this, "Ошибка переключения Color Killer:\n${e.stackTraceToString()}", Toast.LENGTH_LONG).show()
                }
            }
        }

        binding.cbFastSync.setOnCheckedChangeListener { _, isChecked ->
            saveSettings()
            if (isStreaming) {
                try {
                    TvdPlayer.setSyncMode(if (isChecked) TvdPlayer.SYNC_FAST_VCR else TvdPlayer.SYNC_NORMAL)
                } catch (e: Throwable) {
                    Toast.makeText(this, "Ошибка переключения режима синхронизации:\n${e.stackTraceToString()}", Toast.LENGTH_LONG).show()
                }
            }
        }

        perfMonitor = PerfMonitor { cpu0, cpu1, gpu ->
            binding.tvPerfCpu0.text = String.format(Locale.US, "CPU0: %3d%%", cpu0)
            binding.tvPerfCpu0.setTextColor(getPerfColor(cpu0))

            binding.tvPerfCpu1.text = String.format(Locale.US, "CPU1: %3d%%", cpu1)
            binding.tvPerfCpu1.setTextColor(getPerfColor(cpu1))

            binding.tvPerfGpu.text  = String.format(Locale.US, "GPU:  %3d%%", gpu)
            binding.tvPerfGpu.setTextColor(getPerfColor(gpu))
        }
    }

    private fun loadSettings() {
        val prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE)

        val savedDevicePath = prefs.getString(KEY_DEVICE_PATH, "/dev/video1") ?: "/dev/video1"
        currentChannel = prefs.getInt(KEY_CHANNEL, 0)
        currentFormat = prefs.getInt(KEY_FORMAT, TvdPlayer.FMT_NV12)
        isUvSwap = prefs.getBoolean(KEY_UV_SWAP, true)
        val isDeinterlace = prefs.getBoolean(KEY_DEINTERLACE, true)
        val isCropTop = prefs.getBoolean(KEY_CROP_TOP, true)
        val combMode = prefs.getInt(KEY_COMB_FILTER, TvdPlayer.COMB_3D)
        val isAgc = prefs.getBoolean(KEY_AGC, true)
        val isColorKiller = prefs.getBoolean(KEY_COLOR_KILLER, true)
        val isFastSync = prefs.getBoolean(KEY_FAST_SYNC, false)

        binding.etDevicePath.setText(savedDevicePath)

        val channelRbId = when (currentChannel) {
            0 -> R.id.rbCh0
            1 -> R.id.rbCh1
            2 -> R.id.rbCh2
            3 -> R.id.rbCh3
            else -> R.id.rbCh0
        }
        binding.rgChannels.check(channelRbId)

        val formatRbId = when (currentFormat) {
            TvdPlayer.FMT_NV16 -> R.id.rbNv16
            else -> R.id.rbNv12
        }
        binding.rgFormat.check(formatRbId)

        binding.cbUvSwap.isChecked = isUvSwap
        binding.cbDeinterlace.isChecked = isDeinterlace
        binding.cbCropTop.isChecked = isCropTop

        val combRbId = when (combMode) {
            TvdPlayer.COMB_2D -> R.id.rbComb2D
            TvdPlayer.COMB_NOTCH -> R.id.rbCombNotch
            else -> R.id.rbComb3D
        }
        binding.rgCombFilter.check(combRbId)
        binding.cbAgc.isChecked = isAgc
        binding.cbColorKiller.isChecked = isColorKiller
        binding.cbFastSync.isChecked = isFastSync
    }

    private fun saveSettings() {
        val devPath = binding.etDevicePath.text.toString().trim().ifEmpty { "/dev/video1" }
        val combMode = when (binding.rgCombFilter.checkedRadioButtonId) {
            R.id.rbComb2D -> TvdPlayer.COMB_2D
            R.id.rbCombNotch -> TvdPlayer.COMB_NOTCH
            else -> TvdPlayer.COMB_3D
        }
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
            .putString(KEY_DEVICE_PATH, devPath)
            .putInt(KEY_CHANNEL, currentChannel)
            .putInt(KEY_FORMAT, currentFormat)
            .putBoolean(KEY_UV_SWAP, isUvSwap)
            .putBoolean(KEY_DEINTERLACE, binding.cbDeinterlace.isChecked)
            .putBoolean(KEY_CROP_TOP, binding.cbCropTop.isChecked)
            .putInt(KEY_COMB_FILTER, combMode)
            .putBoolean(KEY_AGC, binding.cbAgc.isChecked)
            .putBoolean(KEY_COLOR_KILLER, binding.cbColorKiller.isChecked)
            .putBoolean(KEY_FAST_SYNC, binding.cbFastSync.isChecked)
            .apply()
    }

    private fun getPerfColor(percent: Int): Int {
        val p = percent.coerceIn(0, 100)
        val red: Int
        val green: Int
        if (p <= 50) {
            val f = p / 50.0f
            red = (255 * f).toInt()
            green = 255
        } else {
            val f = (p - 50) / 50.0f
            red = 255
            green = (255 * (1.0f - f)).toInt()
        }
        return Color.rgb(red, green, 0)
    }

    private fun checkDeviceAccess(devPath: String) {
        try {
            val file = File(devPath)
            if (!file.exists()) {
                throw FileNotFoundException("Устройство $devPath не найдено (на эмуляторе это ожидаемо)")
            }
            if (!file.canRead() || !file.canWrite()) {
                throw SecurityException("Нет прав чтения/записи для устройства $devPath")
            }
            Toast.makeText(this, "Доступ к $devPath успешен", Toast.LENGTH_SHORT).show()
        } catch (e: Throwable) {
            Toast.makeText(this, "Проверка доступа к $devPath:\n${e.stackTraceToString()}", Toast.LENGTH_LONG).show()
        }
    }

    private fun startStream() {
        val devPath = binding.etDevicePath.text.toString().trim().ifEmpty { "/dev/video1" }
        val surface = binding.surfaceView.holder.surface

        if (!surface.isValid) {
            Toast.makeText(this, "Поверхность отображения не готова", Toast.LENGTH_SHORT).show()
            return
        }

        try {
            val success = TvdPlayer.start(surface, devPath, currentChannel, currentFormat, isUvSwap)
            if (success) {
                TvdPlayer.setDeinterlace(binding.cbDeinterlace.isChecked)
                TvdPlayer.setCropTop(if (binding.cbCropTop.isChecked) 0.05f else 0.0f)
                val combMode = when (binding.rgCombFilter.checkedRadioButtonId) {
                    R.id.rbComb2D -> TvdPlayer.COMB_2D
                    R.id.rbCombNotch -> TvdPlayer.COMB_NOTCH
                    else -> TvdPlayer.COMB_3D
                }
                TvdPlayer.setCombFilter(combMode)
                TvdPlayer.setAgc(binding.cbAgc.isChecked, binding.cbColorKiller.isChecked)
                TvdPlayer.setSyncMode(if (binding.cbFastSync.isChecked) TvdPlayer.SYNC_FAST_VCR else TvdPlayer.SYNC_NORMAL)
                isStreaming = true
                binding.btnStartStop.text = "Стоп"
                handler.post(statusRunnable)

                val fmtStr = if (currentFormat == TvdPlayer.FMT_NV16) "NV16" else "NV12"
                if (TvdPlayer.isMockMode()) {
                    Toast.makeText(this, "Эмулятор: Запущен тестовый ТВ-сигнал (Mock Mode, $fmtStr)", Toast.LENGTH_LONG).show()
                } else {
                    Toast.makeText(this, "Запуск захвата $devPath ($fmtStr, Канал $currentChannel)", Toast.LENGTH_SHORT).show()
                }
            } else {
                Toast.makeText(this, "Ошибка открытия $devPath (нативный метод вернул false)", Toast.LENGTH_LONG).show()
            }
        } catch (e: Throwable) {
            Toast.makeText(this, "Ошибка запуска стрима:\n${e.stackTraceToString()}", Toast.LENGTH_LONG).show()
        }
    }

    private fun stopStream() {
        if (isRecording) {
            stopRecording()
        }
        isStreaming = false
        hasAutoCollapsedSignal = false
        handler.removeCallbacks(statusRunnable)
        try {
            TvdPlayer.stop()
        } catch (e: Throwable) {
            Toast.makeText(this, "Ошибка остановки:\n${e.stackTraceToString()}", Toast.LENGTH_LONG).show()
        }
        binding.btnStartStop.text = "Старт"
        binding.tvStatus.text = "Статус: Остановлен"
        updateStatusCircle(hasSignal = false)
        expandPanel()
    }

    private fun checkAndStartRecording() {
        if (!isStreaming) {
            Toast.makeText(this, "Сначала нажмите Старт (видеопоток не запущен)", Toast.LENGTH_SHORT).show()
            return
        }

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
            val writePerm = ContextCompat.checkSelfPermission(this, Manifest.permission.WRITE_EXTERNAL_STORAGE)
            if (writePerm != PackageManager.PERMISSION_GRANTED) {
                ActivityCompat.requestPermissions(
                    this,
                    arrayOf(Manifest.permission.WRITE_EXTERNAL_STORAGE, Manifest.permission.READ_EXTERNAL_STORAGE),
                    REQUEST_STORAGE_PERMISSION
                )
                return
            }
        }

        startRecordingInternal()
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, grantResults: IntArray) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
        if (requestCode == REQUEST_STORAGE_PERMISSION) {
            if (grantResults.isNotEmpty() && grantResults[0] == PackageManager.PERMISSION_GRANTED) {
                startRecordingInternal()
            } else {
                Toast.makeText(this, "Нет прав на запись в /mnt/sdcard/DCIM", Toast.LENGTH_LONG).show()
            }
        }
    }

    private fun startRecordingInternal() {
        try {
            val timeStamp = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.getDefault()).format(Date())
            val fileName = "CVBS_$timeStamp.avi"

            var dcimDir = File("/mnt/sdcard/DCIM")
            try {
                if (!dcimDir.exists()) {
                    dcimDir.mkdirs()
                }
            } catch (e: Throwable) {
                e.printStackTrace()
            }
            if (!dcimDir.exists() || !dcimDir.canWrite()) {
                dcimDir = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DCIM)
            }
            val outputFile = File(dcimDir, fileName)

            if (TvdPlayer.startRecordingAvi(outputFile.absolutePath)) {
                isRecording = true
                binding.btnRecord.text = "Стоп запись"
                Toast.makeText(this, "Запись AVI начата: ${outputFile.absolutePath}", Toast.LENGTH_LONG).show()
            } else {
                Toast.makeText(this, "Не удалось запустить запись AVI", Toast.LENGTH_SHORT).show()
            }
        } catch (e: Throwable) {
            Toast.makeText(this, "Ошибка запуска записи:\n${e.stackTraceToString()}", Toast.LENGTH_LONG).show()
        }
    }

    private fun stopRecording() {
        if (!isRecording) return
        try {
            TvdPlayer.stopRecordingAvi()
        } catch (e: Throwable) {
            e.printStackTrace()
        }
        isRecording = false
        binding.btnRecord.text = "Запись"
        Toast.makeText(this, "Запись AVI сохранена в /mnt/sdcard/DCIM", Toast.LENGTH_SHORT).show()
    }

    private fun updateSignalStatus() {
        var hasSignal = false
        val devPath = binding.etDevicePath.text.toString().trim().ifEmpty { "/dev/video1" }
        try {
            val info = TvdPlayer.getSignalStatus(devPath, currentChannel)
            val fmtStr = if (currentFormat == TvdPlayer.FMT_NV16) "NV16" else "NV12"
            if (TvdPlayer.isMockMode()) {
                binding.tvStatus.text = "Статус: Эмулятор (Тест PAL 720x576, $fmtStr)"
                hasSignal = true
            } else {
                binding.tvStatus.text = "Статус: ${info.formatName} [$fmtStr]"
                hasSignal = info.hasSignal
            }
        } catch (e: Throwable) {
            e.printStackTrace()
            binding.tvStatus.text = "Статус: Ошибка опроса"
            hasSignal = false
        }
        updateStatusCircle(hasSignal)
        updateTelemetryOsd(devPath)

        if (isStreaming && hasSignal) {
            if (!hasAutoCollapsedSignal) {
                hasAutoCollapsedSignal = true
                if (isPanelExpanded) {
                    collapsePanel()
                }
            }
        } else {
            hasAutoCollapsedSignal = false
        }
    }

    private fun updateTelemetryOsd(devPath: String) {
        if (!isStreaming) {
            binding.tvTelemLock.text = "SIGNAL: STOPPED"
            binding.tvTelemLock.setTextColor(Color.parseColor("#FF5555"))
            binding.tvTelemFilter.text = "DSP: OFF  AGC: OFF"
            binding.tvTelemSync.text = "SYNC: OFF  DROPS: 0"
            return
        }

        try {
            val telem = TvdPlayer.getTelemetry(devPath, currentChannel)
            if (telem == null) {
                binding.tvTelemLock.text = "SIGNAL: ERROR"
                binding.tvTelemLock.setTextColor(Color.parseColor("#FF5555"))
                return
            }

            val sigText = if (telem.hasSignal) {
                val sysStr = if (telem.isPal) "PAL 576i" else "NTSC 480i"
                "SIGNAL: LOCKED [$sysStr]"
            } else {
                "SIGNAL: SEARCHING..."
            }
            binding.tvTelemLock.text = sigText
            binding.tvTelemLock.setTextColor(if (telem.hasSignal) Color.parseColor("#00FF00") else Color.parseColor("#FFA500"))

            val agcStr = if (binding.cbAgc.isChecked) "ON" else "OFF"
            val ckStr = if (binding.cbColorKiller.isChecked) "ON" else "OFF"
            binding.tvTelemFilter.text = String.format(Locale.US, "DSP: %-8s AGC:%s CK:%s", telem.combFilterName, agcStr, ckStr)

            val syncStr = if (binding.cbFastSync.isChecked) "FAST VCR" else "NORMAL"
            val uvStr = if (isUvSwap) "SWAP" else "NORM"
            binding.tvTelemSync.text = String.format(Locale.US, "SYNC: %-8s UV:%s DROP:%d", syncStr, uvStr, telem.underruns)
        } catch (e: Throwable) {
            e.printStackTrace()
        }
    }

    private fun togglePanel() {
        if (isPanelExpanded) {
            collapsePanel()
        } else {
            expandPanel()
        }
    }

    private fun collapsePanel(animated: Boolean = true) {
        if (!isPanelExpanded && animated) return
        isPanelExpanded = false

        val panelHeight = binding.controlPanel.height
        val targetY = if (panelHeight > 0) {
            -panelHeight.toFloat()
        } else {
            binding.controlPanel.measure(
                View.MeasureSpec.makeMeasureSpec(binding.root.width, View.MeasureSpec.EXACTLY),
                View.MeasureSpec.makeMeasureSpec(0, View.MeasureSpec.UNSPECIFIED)
            )
            -binding.controlPanel.measuredHeight.toFloat()
        }

        if (animated) {
            binding.panelContainer.animate()
                .translationY(targetY)
                .setDuration(300)
                .start()
            binding.ivToggleArrow.animate()
                .rotation(180f)
                .setDuration(300)
                .start()
        } else {
            binding.panelContainer.translationY = targetY
            binding.ivToggleArrow.rotation = 180f
        }
    }

    private fun expandPanel(animated: Boolean = true) {
        if (isPanelExpanded && animated) return
        isPanelExpanded = true

        if (animated) {
            binding.panelContainer.animate()
                .translationY(0f)
                .setDuration(300)
                .start()
            binding.ivToggleArrow.animate()
                .rotation(0f)
                .setDuration(300)
                .start()
        } else {
            binding.panelContainer.translationY = 0f
            binding.ivToggleArrow.rotation = 0f
        }
    }

    private var isBlinking = false
    private val blinkRunnable = object : Runnable {
        override fun run() {
            if (!isBlinking) return
            binding.ivStatusCircle.visibility =
                if (binding.ivStatusCircle.visibility == View.VISIBLE) View.INVISIBLE else View.VISIBLE
            handler.postDelayed(this, 1000)
        }
    }

    private fun startBlinking() {
        if (!isBlinking) {
            isBlinking = true
            binding.ivStatusCircle.visibility = View.VISIBLE
            handler.removeCallbacks(blinkRunnable)
            handler.postDelayed(blinkRunnable, 1000)
        }
    }

    private fun stopBlinking() {
        if (isBlinking) {
            isBlinking = false
            handler.removeCallbacks(blinkRunnable)
        }
        binding.ivStatusCircle.visibility = View.VISIBLE
    }

    private fun updateStatusCircle(hasSignal: Boolean) {
        if (isStreaming) {
            if (hasSignal) {
                stopBlinking()
                binding.ivStatusCircle.setImageResource(R.drawable.ic_status_running)
            } else {
                binding.ivStatusCircle.setImageResource(R.drawable.ic_status_stopped)
                startBlinking()
            }
        } else {
            stopBlinking()
            binding.ivStatusCircle.setImageResource(R.drawable.ic_status_stopped)
        }
    }

    override fun surfaceCreated(holder: SurfaceHolder) {}

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {}

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        if (isStreaming) {
            stopStream()
        }
    }

    override fun onResume() {
        super.onResume()
        perfMonitor.start(1000L)
    }

    override fun onPause() {
        super.onPause()
        perfMonitor.stop()
        saveSettings()
    }

    override fun onDestroy() {
        super.onDestroy()
        perfMonitor.stop()
        stopBlinking()
        if (isStreaming) {
            stopStream()
        }
    }
}
