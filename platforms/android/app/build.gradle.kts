plugins {
    id("com.android.application") version "8.5.1"
    id("org.jetbrains.kotlin.android") version "1.9.24"
}

android {
    namespace = "com.oaiof.app"
    compileSdk = 34
    buildToolsVersion = "35.0.0"
    ndkVersion = "28.2.13676358"

    defaultConfig {
        applicationId = "com.oaiof.app"
        minSdk = 24
        targetSdk = 34
        versionCode = 6
        versionName = "0.3.3"

        externalNativeBuild {
            cmake {
                cppFlags += "-std=c++20"
            }
        }
        ndk {
            abiFilters += listOf("arm64-v8a", "armeabi-v7a", "x86_64")
        }
    }

    val keystorePath = System.getenv("OAIOF_KEYSTORE_PATH")?.takeIf { it.isNotBlank() }
    val keystoreFile = keystorePath?.let { p ->
        val f = file(p)
        if (f.exists()) f else rootProject.file(p)
    }?.takeIf { it.exists() }

    signingConfigs {
        if (keystoreFile != null) {
            create("release") {
                storeFile = keystoreFile
                storePassword = System.getenv("OAIOF_KEYSTORE_PASS") ?: ""
                keyAlias = System.getenv("OAIOF_KEY_ALIAS") ?: ""
                keyPassword = System.getenv("OAIOF_KEY_PASS")?.takeIf { it.isNotEmpty() }
                    ?: (System.getenv("OAIOF_KEYSTORE_PASS") ?: "")
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            if (keystoreFile != null) {
                signingConfig = signingConfigs.getByName("release")
            }
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }
}

dependencies {
    implementation("androidx.appcompat:appcompat:1.7.0")
}

android.sourceSets.getByName("main").assets.srcDir(layout.buildDirectory.dir("generated/oaiof-notices"))
tasks.configureEach {
    if (name == "mergeDebugAssets" || name == "mergeReleaseAssets") {
        val variantName = name.removePrefix("merge").removeSuffix("Assets")
        dependsOn(tasks.matching {
            it.name == "configureCMake${variantName}[arm64-v8a]" ||
                (variantName == "Release" && it.name == "configureCMakeRelWithDebInfo[arm64-v8a]")
        })
    }
}
