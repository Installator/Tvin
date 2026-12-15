package com.vedmid.sunxi_tvin

import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.SurfaceHolder
import android.widget.Toast
import androidx.appcompat.app.AppCompatActivity
import com.vedmid.sunxi_tvin.databinding.ActivityMainBinding

class MainActivity : AppCompatActivity(), SurfaceHolder.Callback {

    private lateinit var binding: ActivityMainBinding
    private var isStreaming = false
    private var currentChannel = 0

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

        binding.surfaceView.holder.addCallback(this)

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
                TvdPlayer.setChannel(currentChannel)
            }
            updateSignalStatus()
        }
    }

    private fun startStream() {
        val devPath = binding.etDevicePath.text.toString().trim().ifEmpty { "/dev/video1" }
        val surface = binding.surfaceView.holder.surface

        if (!surface.isValid) {
            Toast.makeText(this, "Поверхность отображения не готова", Toast.LENGTH_SHORT).show()
            return
        }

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
            Toast.makeText(this, "Ошибка открытия $devPath", Toast.LENGTH_LONG).show()
        }
    }

    private fun stopStream() {
        isStreaming = false
        handler.removeCallbacks(statusRunnable)
        TvdPlayer.stop()
        binding.btnStartStop.text = "Старт"
        binding.tvStatus.text = "Статус: Остановлен"
    }

    private fun updateSignalStatus() {
        val devPath = binding.etDevicePath.text.toString().trim().ifEmpty { "/dev/video1" }
        val info = TvdPlayer.getSignalStatus(devPath, currentChannel)
        if (TvdPlayer.isMockMode()) {
            binding.tvStatus.text = "Статус: Эмулятор (Тест PAL 720x576)"
        } else {
            binding.tvStatus.text = "Статус: ${info.formatName}"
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
