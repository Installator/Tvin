package com.vedmid.sunxi_tvin

import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.SurfaceHolder
import android.view.View
import android.widget.Toast
import androidx.appcompat.app.AppCompatActivity
import com.vedmid.sunxi_tvin.databinding.ActivityMainBinding
import java.io.File
import java.io.FileNotFoundException

class MainActivity : AppCompatActivity(), SurfaceHolder.Callback {

    private lateinit var binding: ActivityMainBinding
    private var isStreaming = false
    private var currentChannel = 0
    private var currentFormat = TvdPlayer.FMT_NV12
    private var isUvSwap = true
    private var isPanelExpanded = true
    private var hasAutoCollapsedSignal = false

    private val handler = Handler(Looper.getMainLooper())
    private val statusRunnable = object : Runnable {
        override fun run() {
            updateSignalStatus()
            if (isStreaming) {
                handler.postDelayed(this, 5000)
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        binding = ActivityMainBinding.inflate(layoutInflater)
        setContentView(binding.root)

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

        binding.btnTogglePanel.setOnClickListener {
            togglePanel()
        }

        binding.rgChannels.setOnCheckedChangeListener { _, checkedId ->
            currentChannel = when (checkedId) {
                R.id.rbCh0 -> 0
                R.id.rbCh1 -> 1
                R.id.rbCh2 -> 2
                R.id.rbCh3 -> 3
                else -> 0
            }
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
            if (isStreaming) {
                try {
                    TvdPlayer.setUvSwap(isUvSwap)
                } catch (e: Throwable) {
                    Toast.makeText(this, "Ошибка переключения UV swap:\n${e.stackTraceToString()}", Toast.LENGTH_LONG).show()
                }
            }
        }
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

    private fun updateSignalStatus() {
        var hasSignal = false
        try {
            val devPath = binding.etDevicePath.text.toString().trim().ifEmpty { "/dev/video1" }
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

    override fun onDestroy() {
        super.onDestroy()
        stopBlinking()
        if (isStreaming) {
            stopStream()
        }
    }
}
