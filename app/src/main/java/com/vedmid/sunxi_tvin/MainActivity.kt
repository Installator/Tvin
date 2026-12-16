package com.vedmid.sunxi_tvin

import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.SurfaceHolder
import android.widget.Toast
import androidx.appcompat.app.AppCompatActivity
import com.vedmid.sunxi_tvin.databinding.ActivityMainBinding
import java.io.File
import java.io.FileNotFoundException

class MainActivity : AppCompatActivity(), SurfaceHolder.Callback {

    private lateinit var binding: ActivityMainBinding
    private var isStreaming = false
    private var currentChannel = 0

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

        binding.rgChannels.setOnCheckedChangeListener { _, checkedId ->
            currentChannel = when (checkedId) {
                R.id.rbCh0 -> 0
                R.id.rbCh1 -> 1
                R.id.rbCh2 -> 2
                R.id.rbCh3 -> 3
                else -> 0
            }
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
            val success = TvdPlayer.start(surface, devPath, currentChannel)
            if (success) {
                isStreaming = true
                binding.btnStartStop.text = "Стоп"
                handler.post(statusRunnable)

                if (TvdPlayer.isMockMode()) {
                    Toast.makeText(this, "Эмулятор: Запущен тестовый ТВ-сигнал (Mock Mode)", Toast.LENGTH_LONG).show()
                } else {
                    Toast.makeText(this, "Запуск захвата $devPath (Канал $currentChannel)", Toast.LENGTH_SHORT).show()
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
        handler.removeCallbacks(statusRunnable)
        try {
            TvdPlayer.stop()
        } catch (e: Throwable) {
            Toast.makeText(this, "Ошибка остановки:\n${e.stackTraceToString()}", Toast.LENGTH_LONG).show()
        }
        binding.btnStartStop.text = "Старт"
        binding.tvStatus.text = "Статус: Остановлен"
    }

    private fun updateSignalStatus() {
        try {
            val devPath = binding.etDevicePath.text.toString().trim().ifEmpty { "/dev/video1" }
            val info = TvdPlayer.getSignalStatus(devPath, currentChannel)
            if (TvdPlayer.isMockMode()) {
                binding.tvStatus.text = "Статус: Эмулятор (Тест PAL 720x576)"
            } else {
                binding.tvStatus.text = "Статус: ${info.formatName}"
            }
        } catch (e: Throwable) {
            e.printStackTrace()
            binding.tvStatus.text = "Статус: Ошибка опроса"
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
        if (isStreaming) {
            stopStream()
        }
    }
}
