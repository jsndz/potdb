plugins {
    id("com.android.library") version "8.7.3"
    id("org.jetbrains.kotlin.android") version "2.0.21"
    id("com.vanniktech.maven.publish") version "0.34.0"
}

val potdbVersion: String = (project.findProperty("potdbVersion") as String?) ?: "0.1.0"

group = "io.github.jsndz"
version = potdbVersion

android {
    namespace = "com.potdb"
    compileSdk = 35
    ndkVersion = "27.2.12479018"

    defaultConfig {
        minSdk = 21

        ndk {
            abiFilters += listOf("arm64-v8a", "armeabi-v7a", "x86_64")
        }

        consumerProguardFiles("consumer-rules.pro")
    }

    buildTypes {
        release {
            isMinifyEnabled = false
        }
    }

    externalNativeBuild {
        cmake {
            path = file("../../CMakeLists.txt")
            version = "3.22.1"
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_11
        targetCompatibility = JavaVersion.VERSION_11
    }

    kotlinOptions {
        jvmTarget = "11"
    }
}

mavenPublishing {
    publishToMavenCentral(automaticRelease = true)
    signAllPublications()

    coordinates(
        groupId = "io.github.jsndz",
        artifactId = "potdb-android",
        version = potdbVersion,
    )

    pom {
        name.set("potDB Android")
        description.set("Embedded time-series and spatial database for Android (JNI + Kotlin)")
        inceptionYear.set("2026")
        url.set("https://github.com/jsndz/potdb")

        licenses {
            license {
                name.set("MIT License")
                url.set("https://opensource.org/licenses/MIT")
                distribution.set("repo")
            }
        }

        developers {
            developer {
                id.set("jsndz")
                name.set("Jaison")
                url.set("https://github.com/jsndz")
            }
        }

        scm {
            url.set("https://github.com/jsndz/potdb")
            connection.set("scm:git:git://github.com/jsndz/potdb.git")
            developerConnection.set("scm:git:ssh://git@github.com/jsndz/potdb.git")
        }
    }
}
