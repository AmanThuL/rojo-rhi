// Builds ../../CMakeLists.txt, the starter's own, into a NativeActivity app. There is no Java or Kotlin source.
plugins {
    id("com.android.application")
}

// -PROJORHI_BACKEND=vulkan (the default) or null, and -PROJORHI_DIR=<tree> for a RojoRHI elsewhere than the starter's
// RojoRHI/. A relative path is taken from the Android/ directory.
val backend = providers.gradleProperty("ROJORHI_BACKEND").getOrElse("vulkan")
require(backend == "vulkan" || backend == "null") { "ROJORHI_BACKEND is '$backend'; Android builds vulkan or null" }
val rojorhiDir = rootProject.file(providers.gradleProperty("ROJORHI_DIR").getOrElse("../RojoRHI"))
val abis = listOf("arm64-v8a", "x86_64")

// A Debug vulkan build asks for the Khronos validation layer, which Android's loader finds in the APK.
// `xmake setup --android` places it in RojoRHI/ThirdParty. Without it for every ABI, the Debug build asks for none.
val layers = rojorhiDir.resolve("ThirdParty/android-layers")
val hasLayers = abis.all { layers.resolve("$it/libVkLayer_khronos_validation.so").isFile }

android {
    namespace = "org.rojorhi.starter"
    compileSdk {
        version = release(37) { minorApiLevel = 2 }
    }
    // The plugin's default is an older one; name the one that is installed.
    buildToolsVersion = "37.0.0"
    // RojoRHI is built with NDK r30, by default the one `xmake setup --android` fetches.
    ndkVersion = "30.0.16248370"
    val fetchedNdk = rojorhiDir.resolve("ThirdParty/android-ndk")
    if (fetchedNdk.isDirectory) {
        ndkPath = fetchedNdk.canonicalPath
    }
    enableKotlin = false

    defaultConfig {
        applicationId = "org.rojorhi.starter"
        minSdk = 34
        targetSdk = 36
        versionCode = 1
        versionName = "1.0"
        ndk {
            abiFilters += abis
        }
        externalNativeBuild {
            cmake {
                arguments += listOf(
                    "-DSTARTER_ANDROID_APP=ON",
                    "-DROJORHI_BACKEND=$backend",
                    "-DROJORHI_DIR=${rojorhiDir.canonicalPath}",
                )
                targets += "Starter"
            }
        }
    }
    buildTypes {
        debug {
            externalNativeBuild {
                cmake {
                    arguments += "-DROJORHI_VULKAN_DEBUG=${if (hasLayers) "mode" else "off"}"
                }
            }
        }
        release {
            // The plugin's own choice is RelWithDebInfo; RojoRHI and the starter link with LTO in Release.
            externalNativeBuild {
                cmake {
                    arguments += "-DCMAKE_BUILD_TYPE=Release"
                }
            }
        }
    }
    externalNativeBuild {
        cmake {
            path = file("../../CMakeLists.txt")
            // Name one: the plugin's default is older. 3.22.4 with NDK r30 builds without link-time optimization.
            version = "4.4.0"
        }
    }
}

if (backend == "vulkan") {
    androidComponents {
        onVariants(selector().withBuildType("debug")) { variant ->
            if (hasLayers) {
                variant.sources.jniLibs?.addStaticSourceDirectory(layers.canonicalPath)
                logger.lifecycle("Starter: the debug APK packages the validation layer of $layers")
            } else {
                logger.lifecycle("Starter: no validation layer under $layers, so the debug build asks for none")
            }
        }
    }
}
