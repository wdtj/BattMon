pluginManagement {
    // Validated Flutter SDK root used to locate the Gradle plugins.
    val flutterSdkPath =
        run {
            // Machine-specific settings read from the local.properties stream (`it`).
            val properties = java.util.Properties()
            file("local.properties").inputStream().use { properties.load(it) }
            // Raw SDK path, null when the local Flutter installation is unspecified.
            val flutterSdkPath = properties.getProperty("flutter.sdk")
            require(flutterSdkPath != null) { "flutter.sdk not set in local.properties" }
            flutterSdkPath
        }

    includeBuild("$flutterSdkPath/packages/flutter_tools/gradle")

    repositories {
        google()
        mavenCentral()
        gradlePluginPortal()
    }
}

plugins {
    id("dev.flutter.flutter-plugin-loader") version "1.0.0"
    id("com.android.application") version "9.3.1" apply false
    id("org.jetbrains.kotlin.android") version "2.4.20" apply false
}

include(":app")
