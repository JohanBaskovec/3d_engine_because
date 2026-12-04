import javax.inject.Inject
import org.gradle.process.ExecOperations

plugins {
    id("com.android.application")
}

// Release signing. With these environment variables set (GitHub Actions sets
// them from the repository's secrets), release APKs are signed with your own
// key, so each new APK installs over the previous one. Without them they are
// signed with the debug key of the machine that built them.
val releaseKeystore: String? = System.getenv("ENGINE_KEYSTORE")

android {
    namespace = "dev.because.engine"
    compileSdk = 37
    ndkVersion = "30.0.16248370"

    defaultConfig {
        applicationId = "dev.because.engine"
        minSdk = 28 // Android 9, the first release with Vulkan 1.1
        targetSdk = 37
        versionCode = (System.getenv("ENGINE_VERSION_CODE") ?: "1").toInt()
        versionName = System.getenv("ENGINE_VERSION_NAME") ?: "dev"
        // 64-bit ARM: practically every phone with Vulkan 1.1. Add
        // "x86_64" here to run in the Android emulator.
        ndk { abiFilters += listOf("arm64-v8a") }
        // On CI (GitHub Actions sets CI=true), any compiler warning fails the
        // build, as the desktop builds there do.
        if (System.getenv("CI") != null) {
            externalNativeBuild { cmake { cFlags += "-Werror" } }
        }
    }

    // The engine's own CMakeLists.txt, which builds libengine.so when the
    // NDK's toolchain is in use.
    externalNativeBuild {
        cmake {
            path = file("../../CMakeLists.txt")
            version = "4.1.2"
        }
    }

    signingConfigs {
        if (releaseKeystore != null) {
            create("release") {
                storeFile = file(releaseKeystore)
                storePassword = System.getenv("ENGINE_KEYSTORE_PASSWORD")
                keyAlias = System.getenv("ENGINE_KEY_ALIAS")
                keyPassword = System.getenv("ENGINE_KEY_PASSWORD")
            }
        }
    }
    buildTypes {
        release {
            signingConfig = signingConfigs.getByName(if (releaseKeystore != null) "release" else "debug")
        }
    }
}

// The app is all native code (a NativeActivity, hasCode="false" in the
// manifest), but AGP adds the Kotlin standard library to every app: 2 MB of
// bytecode nothing would ever load. Only the APK's classpaths: the build's
// own tools (lint) need it.
configurations.matching { it.name.endsWith("RuntimeClasspath") }.configureEach {
    exclude(group = "org.jetbrains.kotlin", module = "kotlin-stdlib")
}

// Shaders: GLSL -> SPIR-V with the NDK's glslc, into the APK's assets/shaders,
// where the engine reads them (SHADER_DIR is "shaders" on Android).
abstract class CompileShaders : DefaultTask() {
    @get:InputDirectory
    abstract val sourceDir: DirectoryProperty

    @get:InputFile
    abstract val glslc: RegularFileProperty

    @get:OutputDirectory
    abstract val outputDir: DirectoryProperty

    @get:Inject
    abstract val exec: ExecOperations

    @TaskAction
    fun compile() {
        val source = sourceDir.get().asFile
        val out = outputDir.get().asFile.resolve("shaders")
        out.deleteRecursively()
        out.mkdirs()
        val shaders = source.listFiles { f -> f.extension in setOf("vert", "frag", "comp") }!!.sorted()
        for (shader in shaders) {
            exec.exec {
                commandLine(
                    glslc.get().asFile.absolutePath, "--target-env=vulkan1.1", "-I", source.absolutePath,
                    "-o", out.resolve(shader.name + ".spv").absolutePath, shader.absolutePath,
                )
            }
        }
    }
}

val hostTag = System.getProperty("os.name").lowercase().let {
    when {
        it.startsWith("windows") -> "windows-x86_64"
        it.startsWith("mac") -> "darwin-x86_64"
        else -> "linux-x86_64"
    }
}
val glslcName = if (hostTag.startsWith("windows")) "glslc.exe" else "glslc"

val compileShaders = tasks.register<CompileShaders>("compileShaders") {
    sourceDir.set(layout.projectDirectory.dir("../../shaders"))
    glslc.set(androidComponents.sdkComponents.ndkDirectory.map { it.file("shader-tools/$hostTag/$glslcName") })
}

androidComponents {
    onVariants { variant ->
        variant.sources.assets?.addGeneratedSourceDirectory(compileShaders, CompileShaders::outputDir)
    }
}
