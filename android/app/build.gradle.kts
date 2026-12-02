plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

val lenscordVersion = (project.findProperty("lenscordVersion") as String?) ?: "1.0.0"
val lenscordBuild = (project.findProperty("lenscordBuild") as String?)?.toIntOrNull() ?: 1
val keystoreFile = System.getenv("ANDROID_KEYSTORE_FILE")?.takeIf { it.isNotBlank() && file(it).exists() }

android {
    namespace = "com.lenscord.app"
    compileSdk = 34

    defaultConfig {
        applicationId = "com.lenscord.app"
        minSdk = 26
        targetSdk = 34
        versionCode = lenscordBuild
        versionName = lenscordVersion
    }

    signingConfigs {
        if (keystoreFile != null) {
            create("release") {
                storeFile = file(keystoreFile)
                storeType = "pkcs12"
                storePassword = System.getenv("ANDROID_KEYSTORE_PASSWORD")
                keyAlias = System.getenv("ANDROID_KEY_ALIAS")
                keyPassword = System.getenv("ANDROID_KEY_PASSWORD")
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            signingConfig = signingConfigs.getByName(if (keystoreFile != null) "release" else "debug")
        }
    }
    lint {
        checkReleaseBuilds = false
        abortOnError = false
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }
}
