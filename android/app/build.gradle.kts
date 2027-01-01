import java.util.Properties

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

val generatedUiAssetsDir = layout.buildDirectory.dir("generated/ui_assets")

val syncUiAssets by tasks.registering(Sync::class) {
    description = "Copies the shared desktop UI resources and overlays the Android mobile layer"
    from(rootProject.file("../resources/ui"))
    from(file("src/main/mobile"))
    into(generatedUiAssetsDir)
    doLast {
        val index = generatedUiAssetsDir.get().file("index.html").asFile
        var html = index.readText(Charsets.UTF_8)
        val styleAnchor = "<link rel=\"stylesheet\" href=\"https://app.aswain.local/styles.css\" />"
        if (html.contains(styleAnchor) && !html.contains("https://app.aswain.local/bridge.js")) {
            html = html.replace(
                styleAnchor,
                "<script src=\"https://app.aswain.local/bridge.js\"></script>\n  " + styleAnchor
            )
        }
        html = html.replace(
            styleAnchor,
            styleAnchor + "\n  <link rel=\"stylesheet\" href=\"https://app.aswain.local/mobile.css\" />"
        )
        val scriptAnchor = "<script src=\"https://app.aswain.local/app.js\"></script>"
        html = html.replace(
            scriptAnchor,
            scriptAnchor + "\n  <script src=\"https://app.aswain.local/mobile.js\"></script>"
        )
        index.writeText(html, Charsets.UTF_8)
    }
}

val releaseKeystorePropsFile = rootProject.file("keystore.properties")
val releaseKeystoreProps = Properties().apply {
    if (releaseKeystorePropsFile.exists()) {
        releaseKeystorePropsFile.inputStream().use { load(it) }
    }
}

android {
    namespace = "com.aswain.mobile"
    compileSdk = 35
    buildToolsVersion = "35.0.0"

    defaultConfig {
        applicationId = "com.aswain.mobile"
        minSdk = 26
        targetSdk = 35
        versionCode = 7
        versionName = "1.0.0.0.0.0"
    }

    signingConfigs {
        create("release") {
            if (releaseKeystorePropsFile.exists()) {
                storeFile = rootProject.file(releaseKeystoreProps.getProperty("storeFile"))
                storePassword = releaseKeystoreProps.getProperty("storePassword")
                keyAlias = releaseKeystoreProps.getProperty("keyAlias")
                keyPassword = releaseKeystoreProps.getProperty("keyPassword")
            }
        }
    }

    buildTypes {
        debug {
            if (releaseKeystorePropsFile.exists()) {
                signingConfig = signingConfigs.getByName("release")
            }
        }
        release {
            isMinifyEnabled = false
            if (releaseKeystorePropsFile.exists()) {
                signingConfig = signingConfigs.getByName("release")
            }
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }

    sourceSets["main"].assets.srcDir(generatedUiAssetsDir)

    packaging {
        resources.excludes += setOf("META-INF/{AL2.0,LGPL2.1}")
    }
}

tasks.named("preBuild") {
    dependsOn(syncUiAssets)
}

dependencies {
    implementation("androidx.core:core-ktx:1.13.1")
    implementation("androidx.appcompat:appcompat:1.7.0")
    implementation("androidx.webkit:webkit:1.12.1")
    implementation("androidx.media3:media3-exoplayer:1.4.1")
    implementation("androidx.media3:media3-exoplayer-hls:1.4.1")
    implementation("androidx.media3:media3-datasource:1.4.1")
    implementation("androidx.media3:media3-session:1.4.1")
    implementation("androidx.media3:media3-common:1.4.1")
    implementation("com.squareup.okhttp3:okhttp:4.12.0")
    implementation("org.jetbrains.kotlinx:kotlinx-coroutines-android:1.8.1")
}
