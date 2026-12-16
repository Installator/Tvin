# План выполнения задачи: Запись видео CVBS

- [x] 1. C++ Нативный слой (EGL Dual Rendering + JNI)
  - [x] Обновить `tvd_player.h`: добавить поля и декларации EGL записи
  - [x] Обновить `tvd_player.cpp`: добавить работу с `mRecordEglSurface`, временные метки `eglPresentationTimeANDROID` и вызов в `captureLoop`
  - [x] Обновить `jni_bridge.cpp`: добавить JNI экспорты `nativeStartRecording` and `nativeStopRecording`
- [x] 2. Kotlin и Java слой
  - [x] Обновить `TvdPlayer.kt`: добавить методы `startRecording` / `stopRecording`
  - [x] Создать `CvbsRecorder.kt`: настройка H.264 `MediaCodec` + `MediaMuxer` для записи в `/mnt/sdcard/DCIM/`
  - [x] Обновить `MainActivity.kt`: обработка кнопки записи, разрешения, индикация
- [x] 3. Макет и Манифест
  - [x] Обновить `activity_main.xml`: добавить кнопку «Запись» под кнопкой «Старт»
  - [x] Обновить `AndroidManifest.xml`: добавить разрешения на внешнее хранилище
- [x] 4. Сборка и Проверка
  - [x] Выполнить Gradle сборку (`app:assembleDebug`) — Сборка прошла успешно!
