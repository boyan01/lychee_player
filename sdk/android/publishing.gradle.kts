// Publishing contract for the Android SDK. The only Gradle repository is
// local: `publish` must never upload to Central.
val repoRoot = rootDir.resolve("../..")
val sdkVersion = Regex("""(?m)^version: (\S+)""")
    .find(repoRoot.resolve("flutter/pubspec.yaml").readText())!!.groupValues[1]

// Kotlin sources plus the corresponding native implementation.
tasks.withType<Zip>().matching { it.name == "sourceReleaseJar" }.configureEach {
    from(repoRoot.resolve("core/include")) { into("native/include") }
    from(repoRoot.resolve("core/src")) {
        exclude("backends/platform/ffmpeg/**")
        into("native/src")
    }
    from(file("src/main/cpp")) { into("native/jni") }
    from(repoRoot.resolve("core/CMakeLists.txt")) { into("native") }
    from(repoRoot.resolve("LICENSE"))
    from(repoRoot.resolve("THIRD_PARTY_NOTICES"))
}

extensions.configure<PublishingExtension> {
    publications.withType<MavenPublication>().configureEach {
        pom {
            name.set("Lychee Android SDK")
            description.set("Android media player with Kotlin and C interfaces.")
            url.set("https://github.com/boyan01/lychee-player")
            licenses {
                license {
                    name.set("MIT License")
                    url.set("https://opensource.org/license/mit")
                    distribution.set("repo")
                }
                license {
                    name.set("BSD 3-Clause License")
                    url.set("https://opensource.org/license/bsd-3-clause")
                    distribution.set("repo")
                }
            }
            developers {
                developer {
                    id.set("boyan01")
                    name.set("bin")
                    url.set("https://github.com/boyan01")
                }
            }
            scm {
                url.set("https://github.com/boyan01/lychee-player")
                connection.set("scm:git:https://github.com/boyan01/lychee-player.git")
                developerConnection.set("scm:git:ssh://git@github.com/boyan01/lychee-player.git")
                tag.set("v$sdkVersion")
            }
        }
    }
}

