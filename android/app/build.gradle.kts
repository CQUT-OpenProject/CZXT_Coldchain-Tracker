plugins {
    id("com.android.application") version "9.5.3"
}

android {
    namespace = "dev.coldchain.tracker"
    compileSdk = 37
    defaultConfig {
        applicationId = "dev.coldchain.tracker"
        minSdk = 26
        targetSdk = 37
        versionCode = 1
        versionName = "0.1.0"
        resValue("string", "web_url", providers.gradleProperty("webUrl").orElse("").get())
    }
    buildFeatures {
        resValues = true
    }
}

dependencies {
    implementation("androidx.activity:activity:1.13.1")
    implementation("androidx.core:core-ktx:1.20.0")
    testImplementation("junit:junit:4.13.2")
}
