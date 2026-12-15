package com.px4.hawkeye.buildlogic

import com.android.build.api.dsl.CommonExtension
import org.gradle.api.JavaVersion
import org.gradle.api.Project

// The single source of truth for every module's SDK levels, :app included — nothing
// overrides these in a module build script. Raising the target means re-reading the
// "apps targeting Android <n>" behavior changes; the ones that reach this app are
// recorded in README.md under "Android SDK levels".
internal const val PROJECT_COMPILE_SDK = 37
// Compose 1.13 requires compiling against 37.1 or later. Only the compile SDK carries a
// minor level; targetSdk stays a major level.
internal const val PROJECT_COMPILE_SDK_MINOR = 2
// Raising this means updating the "Android 10 (API 29)" claim in docs/installation.md,
// docs/developer/releasing.md, and README.md.
internal const val PROJECT_MIN_SDK = 29
internal const val PROJECT_TARGET_SDK = 37

internal fun Project.configureAndroidCommon(extension: CommonExtension) {
    extension.compileSdk {
        version = release(PROJECT_COMPILE_SDK) {
            minorApiLevel = PROJECT_COMPILE_SDK_MINOR
        }
    }
    extension.defaultConfig.minSdk = PROJECT_MIN_SDK
    extension.compileOptions.sourceCompatibility = JavaVersion.VERSION_17
    extension.compileOptions.targetCompatibility = JavaVersion.VERSION_17
}
