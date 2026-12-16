# Walkthrough - Функция записи видео CVBS

Реализована функция аппаратного кодирования и записи видеосигнала CVBS (H.264 / MP4) с одновременным выводом превью на экран для устройств Allwinner (Sunxi).

## Изменения

### Нативный C++ слой
- [tvd_player.h](file:///C:/Users/Vedmid/AndroidStudioProjects/Tvin/app/src/main/cpp/tvd_player.h): добавлены методы `startRecording` / `stopRecording` и поддержка второго EGL Surface кодера.
- [tvd_player.cpp](file:///C:/Users/Vedmid/AndroidStudioProjects/Tvin/app/src/main/cpp/tvd_player.cpp): реализован двойной рендеринг в `captureLoop` (на экран и в поверхность `MediaCodec`), автоматическая конвертация NV12/NV16 в RGB через GPU шейдеры и простановка меток времени `eglPresentationTimeANDROID`.
- [jni_bridge.cpp](file:///C:/Users/Vedmid/AndroidStudioProjects/Tvin/app/src/main/cpp/jni_bridge.cpp): добавлены JNI-мосты `nativeStartRecording` и `nativeStopRecording`.

### Kotlin слой
- [TvdPlayer.kt](file:///C:/Users/Vedmid/AndroidStudioProjects/Tvin/app/src/main/java/com/vedmid/sunxi_tvin/TvdPlayer.kt): добавлены обёртки для нативных методов записи.
- [CvbsRecorder.kt](file:///C:/Users/Vedmid/AndroidStudioProjects/Tvin/app/src/main/java/com/vedmid/sunxi_tvin/CvbsRecorder.kt): новый менеджер аппаратного кодирования H.264 (`MediaCodec` + `MediaMuxer`) с сохранением файлов в `/mnt/sdcard/DCIM/`.
- [MainActivity.kt](file:///C:/Users/Vedmid/AndroidStudioProjects/Tvin/app/src/main/java/com/vedmid/sunxi_tvin/MainActivity.kt): добавлена логика запуска/остановки записи, обработка разрешений хранилища и автоматическая остановка записи при остановке стрима.

### UI и Манифест
- [activity_main.xml](file:///C:/Users/Vedmid/AndroidStudioProjects/Tvin/app/src/main/res/layout/activity_main.xml): кнопка **«Запись»** (`btnRecord`) расположена вертикально прямо под кнопкой **«Старт»** (`btnStartStop`).
- [AndroidManifest.xml](file:///C:/Users/Vedmid/AndroidStudioProjects/Tvin/app/src/main/AndroidManifest.xml): добавлены разрешения `WRITE_EXTERNAL_STORAGE` и `READ_EXTERNAL_STORAGE`.

---

## Результаты верификации

- Успешно выполнена сборка проекта через Gradle (`app:assembleDebug`).
- Ошибки компиляции отсутствуют.
