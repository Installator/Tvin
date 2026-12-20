# AV Monitor/recording Android app for Allwinner A20 SoC
## **Capabilities**

- Display AV signal
- Capture avi video
- Switch 1-4 AV in channels
- Switch between NV12/NV16 format
- UV swap

## Requirements

Allwinner A20 SoC, Linux 3.4.39 kernel, Android 4.2.2; device with CVBS input  
This TVD driver - https://github.com/ihuguet/sunxi-tv-decoder.git

## Build Environment & Tooling (SDK & NDK)

- **Android SDK**:
  - **Compile SDK**: 34
  - **Target SDK**: 17 (Android 4.2.2 Jelly Bean)
  - **Min SDK**: 17 (Android 4.2.2 Jelly Bean)
  - **Build Tools**: 36.0.0
- **NDK & Native Build**:
  - **NDK Version**: `23.2.8568313` (NDK r23c — last release supporting API 16–18 / Android 4.2)
  - **CMake**: `3.22.1` (C++17, static STL `c++_static`)
  - **ABIs**: `armeabi-v7a` (Allwinner A20 SoC target), `x86` (emulator support)
- **Build System & Runtime**:
  - **Gradle**: 9.3.0
  - **Android Gradle Plugin (AGP)**: 8.9.0
  - **Kotlin**: 1.9.23
  - **Java / JVM Target**: 1.8 (Java 8)
  - **Packaging**: `useLegacyPackaging = true` (native libs unpacked for Android 4.x compatibility)

`Wibecoded in Android Studio with my fellas: Gemini 3.6 flash (app basis), Claude Sonnet5.5/Opus5.5 (tvd driver support)`

