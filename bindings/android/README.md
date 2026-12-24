# Using potDB in Android (Kotlin + JNI)

## Option 1: GitHub Packages (Gradle Dependency)

Add the GitHub Packages repository to your app's `settings.gradle.kts` (requires a GitHub PAT with `read:packages` scope):

```kotlin
dependencyResolutionManagement {
    repositories {
        google()
        mavenCentral()
        maven {
            url = uri("https://maven.pkg.github.com/jsndz/potdb")
            credentials {
                username = System.getenv("GITHUB_ACTOR")
                    ?: providers.gradleProperty("gpr.user").orNull
                password = System.getenv("GITHUB_TOKEN")
                    ?: providers.gradleProperty("gpr.key").orNull
            }
        }
    }
}
```

Then add the dependency in `app/build.gradle.kts`:

```kotlin
dependencies {
    implementation("com.potdb:potdb-android:0.2.0")
}
```

## Option 2: Prebuilt `.aar` from GitHub Releases

Users do **not** need the Android NDK, CMake, or the potDB C source code.

1. Download `potdb-android-<version>.aar` from the repository's **GitHub Releases** page.
2. Place it in your Android app's `app/libs/` directory.
3. Add it to `app/build.gradle.kts`:

```kotlin
dependencies {
    implementation(files("libs/potdb-android-0.2.0.aar"))
}
```

## Option 3: Build from Source (NDK + CMake)

Requires Android NDK (`27.2.12479018`+) and CMake (`3.22.1`+):

```kotlin
android {
    defaultConfig {
        ndk {
            abiFilters += listOf("arm64-v8a", "armeabi-v7a", "x86_64")
        }
    }
    externalNativeBuild {
        cmake {
            path = file("path/to/potdb/CMakeLists.txt")
        }
    }
}
```

Copy [`src/main/java/com/potdb/PotDB.kt`](src/main/java/com/potdb/PotDB.kt) into your app's `src/main/java/com/potdb/PotDB.kt`.

---

## Usage Example (Run on `Dispatchers.IO`)

```kotlin
import com.potdb.*
import java.io.File

val dbPath = File(context.filesDir, "trace.db").absolutePath
if (!File(dbPath).exists()) {
    PotDB.init(dbPath, dim = 2, timeUnit = PotDBConst.TIME_UNIT_SEC, compression = PotDBConst.COMPRESS_DOD)
}

PotDBWriter(dbPath, maxPoints = 500, syncMode = PotDBConst.SYNC_PERIODIC, enableSpatialIndex = true).use { w ->
    w.insertBatch2D(
        longArrayOf(1700000000L, 1700000001L),
        floatArrayOf(12.9716f, 12.9720f),
        floatArrayOf(77.5946f, 77.5950f),
    )
}

PotDBReader(dbPath).use { r ->
    val res = r.query2D(
        QueryRange2D(
            minTime = 1699999999L, maxTime = 1700000010L,
            minX = 12.95f, maxX = 13.00f,
            minY = 77.55f, maxY = 77.65f,
        )
    )
    // Read res.timestamps[i], res.xs[i], res.ys[i] for i in 0 until res.count
}
```

---

## Releasing a New `.aar`

Push a version tag to trigger `.github/workflows/release-android.yml`:

```bash
git tag v0.2.0
git push origin v0.2.0
```

GitHub Actions builds `potdb-android-0.2.0.aar` (with `arm64-v8a`, `armeabi-v7a`, and `x86_64` prebuilt `.so` libraries), attaches it to the GitHub Release, and publishes `com.potdb:potdb-android:0.2.0` to GitHub Packages.

## Notes
- Always store `.db`, `.db.idx`, and `.db.sidx` inside **`context.filesDir`** (full POSIX support for `flock`, `fsync`, `ftruncate`, `lseek`).
- `CMakeLists.txt` enables `-D_FILE_OFFSET_BITS=64` (32-bit `armeabi-v7a` large-file safety) and `-Wl,-z,max-page-size=16384` (Android 15+ 16 KB page-size alignment).
- Keep a single `PotDBWriter` owned by your logging service/worker; `PotDBReader` can read concurrently (uses `.db.sidx` + `indexed_db_end` tail scan).
- Consumer ProGuard rules (`consumer-rules.pro`) are bundled in the `.aar` to keep JNI symbols intact under R8.
