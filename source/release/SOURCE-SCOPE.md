# SZNS RDR preview r2 source scope

The combined Android application is GPL-3.0-or-later. Component terms and historical attribution are in android/NOTICE.md, THIRD-PARTY-NOTICES.md and the preserved component notices.

The archive begins with the cleaned final candidate. It contains the Android and native-stage scripts, native host, on-device preparation tools, managed translator, vendored Ryujinx code, pinned dependency sources and sanitized PGO input. It retains the 186 qualified runtime profiles. The RDR runtime profile is the byte-identical qualified file. Two unrelated profiles previously had optional bundled cheat references removed.

The archive excludes game dumps, game updates, prepared game assets, private signing material, Git metadata, build caches, private logs, local fork agent instructions and obsolete tools. The earlier candidate also excluded unrelated generated shader inventories, screenshots, optional cheat data and ACNH SpeedFix data. Historical upstream notices remain intact. Generated source headers used by the build, the Gradle wrapper JAR and sanitized PGO are kept as build inputs. Unmodified third-party source releases can contain upstream public fixtures. Repacked managed sources omit compiled files and test key containers listed in the manifest.

Frozen translator bytes match a clean translator rebuild from the packaged project source. Its embedded ILC revision identifies the public .NET release tree. The archive includes the release revision's runtime subtree and separately records the package hashes used by the successful rebuild. The exact original restore record remains unavailable. The included runtime source and archive references cover the code brought in by the observed NativeAOT build.

The native-stage qualification rebuild used the archived CPython and BeeWare sources with the documented Android compiler, and the supplied NativeAOT project and versioned runtime packs. See release/dependencies/qualification-native-stage.json for the component-by-component comparison. The frozen APK and the disposable Clean Android build are distinct signing artifacts.
