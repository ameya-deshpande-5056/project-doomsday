plugins {
    alias(libs.plugins.android.application)
    alias(libs.plugins.jetbrains.kotlin.android)
    alias(libs.plugins.jetbrains.kotlin.compose)
}

android {
    namespace = "com.doomsday.app"
    compileSdk = 36

    defaultConfig {
        applicationId = "com.doomsday.app"

        buildConfigField("String", "BUILD_PROFILE", "\"debug\"")
        minSdk = 29
        targetSdk = 36

        versionCode = 1
        versionName = "1.0"

        testInstrumentationRunner = "androidx.test.runner.AndroidJUnitRunner"
        vectorDrawables {
            useSupportLibrary = true
        }
    }

    signingConfigs {
        create("release") {
            val storeFilePath = (project.findProperty("DOOMSDAY_STORE_FILE") as String?)
                ?: System.getenv("DOOMSDAY_STORE_FILE")
            val storePass = (project.findProperty("DOOMSDAY_STORE_PASSWORD") as String?)
                ?: System.getenv("DOOMSDAY_STORE_PASSWORD")
            val alias = (project.findProperty("DOOMSDAY_KEY_ALIAS") as String?)
                ?: System.getenv("DOOMSDAY_KEY_ALIAS")
            val keyPass = (project.findProperty("DOOMSDAY_KEY_PASSWORD") as String?)
                ?: System.getenv("DOOMSDAY_KEY_PASSWORD")
            if (storeFilePath != null) {
                storeFile = file(storeFilePath)
                storePassword = storePass
                keyAlias = alias
                keyPassword = keyPass
            }
        }
    }

    buildTypes {
        debug {
            buildConfigField("String", "BUILD_PROFILE", "\"debug\"")
            isMinifyEnabled = true
            isShrinkResources = true
            proguardFiles(
                getDefaultProguardFile("proguard-android.txt"),
                "proguard-rules.pro"
            )
        }
        release {
            buildConfigField("String", "BUILD_PROFILE", "\"release\"")
            isMinifyEnabled = true
            isShrinkResources = true
            signingConfig = signingConfigs.getByName("release")
            proguardFiles(
                getDefaultProguardFile("proguard-android-optimize.txt"),
                "proguard-rules.pro"
            )
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }
    buildFeatures {
        compose = true
        buildConfig = true
    }
    configurations.all {
        resolutionStrategy.force("androidx.collection:collection-jvm:1.4.2")
        resolutionStrategy.force("androidx.core:core-ktx:1.13.1")
        resolutionStrategy.force("androidx.core:core:1.13.1")
    }
    ndkVersion = "29.0.14206865"
    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }
    defaultConfig {
        ndk {
            abiFilters += listOf("arm64-v8a", "x86_64")
        }
    }
}

dependencies {
    implementation(platform(libs.androidx.compose.bom))
    implementation(libs.androidx.activity.compose)
    implementation(libs.androidx.compose.ui)
    implementation(libs.androidx.compose.material3)
    implementation(libs.kotlinx.coroutines.android)

    testImplementation("junit:junit:4.12")
    androidTestImplementation("androidx.test:runner:1.2.0")
    androidTestImplementation("androidx.test:rules:1.2.0")
}
