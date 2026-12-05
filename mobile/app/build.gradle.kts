plugins { id("com.android.application"); id("org.jetbrains.kotlin.android") }
android {
    namespace = "com.ecupro.nativeapp"
    compileSdk = 35
    defaultConfig { applicationId = "com.ecupro.nativeapp"; minSdk = 23; targetSdk = 34; versionCode = 2; versionName = "1.0.1" }
    buildFeatures { buildConfig = true }
    buildTypes { release { isMinifyEnabled = true; isShrinkResources = true; proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt")) } }
    compileOptions { sourceCompatibility = JavaVersion.VERSION_17; targetCompatibility = JavaVersion.VERSION_17 }
    kotlinOptions { jvmTarget = "17" }
}
