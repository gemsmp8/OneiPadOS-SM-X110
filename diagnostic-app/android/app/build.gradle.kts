plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

android {
    namespace = "org.oneipados.diagnostics"
    compileSdk = 35
    defaultConfig {
        applicationId = "org.oneipados.diagnostics"
        minSdk = 29
        targetSdk = 35
        versionCode = 1
        versionName = "0.1.0"
        ndk { abiFilters += "arm64-v8a" }
        externalNativeBuild { cmake { cppFlags += listOf("-std=c++20", "-Wall", "-Wextra") } }
    }
    externalNativeBuild { cmake { path = file("src/main/cpp/CMakeLists.txt"); version = "3.22.1" } }
    buildTypes { getByName("debug") { isDebuggable = true } }
}

dependencies { implementation("androidx.core:core-ktx:1.15.0") }
