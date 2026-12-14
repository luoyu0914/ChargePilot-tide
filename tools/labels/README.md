# AppLabels

Read-only dex helper for Android 8.0+ (API 26+). The module runs it under the existing manager shell. It does not request a permission, elevate privileges, launch target apps, or send data off-device.

- `--system USER_ID`: read launcher titles via `PackageManager.queryIntentActivities` / `ResolveInfo.loadLabel`, then `getApplicationLabel`. Android framework bootstrapping uses `ActivityThread` reflection in `app_process`; OEM restrictions may make this unavailable. Scope is the current Android user, never all profiles. The shell supplies a package allowlist and the UI filters responses against the installed set.
- `--apk`: skip framework initialization. The system path also falls back per package when no name is available. The shell retries in a separate offline process on startup failure. The installed dex JAR must be **read-only (0444)**; a post-install writable copy may be rejected by ART.
- Input is UTF-8 `package:/absolute/path.apk=package.name` (last `=`) or `package:package.name` without a path. Output is `package.name<TAB>label` in input order; more than one row may match a package. Launcher labels precede application names. The tagged modes append `#counts<TAB>system<TAB>apk`, in unique packages. A single `.` line terminates the stream. With no arguments the legacy APK-only protocol omits counts.
- The module stores a private cache keyed by user, locale, and package/path digest. `index [refresh]` returns a content digest and record count; `page DIGEST OFFSET` serves up to 64 rows from that exact snapshot. Empty, truncated and mismatched pages are rejected. WebUI searches aliases without changing app rules; it exports aggregate counts and error codes, not the catalog.

## Build and verify

From the repository root:

```sh
sh tools/labels/build.sh
python3 tools/labels/test_labels.py
sha256sum module/bin/app-labels.jar
```

Requires JDK 9+ (`javac --release 8`), D8 on `PATH`, and Python 3. No SDK framework stubs, external dependencies or downloads are needed. The build uses D8 release mode with min API 26, then packages only `classes.dex` in a stored ZIP with a fixed timestamp. Use the same compiler versions for byte-identical results (built with javac 21.0.13.1 and D8 9.2.4-dev revision `084a89126ae0596c599143df57a654646af28313`). Tests run the same Java class on the JVM with generated fixtures, not on installed apps.

## Offline APK fallback and limits

- Reads the binary manifest's direct `application` element and `android:label`, not an activity's label. Handles typed string literals and references to simple string entries. Reads UTF-8 and UTF-16 string pools; ordinary, sparse and 16-bit type offsets; normal and compact entries.
- Deterministic preference: `zh-CN` (including `Hans-CN`), `zh-Hans`, generic `zh`, then unqualified default. Only configuration-neutral values other than language/script/region participate. This is a fixed Simplified Chinese preference, **not** Android's full runtime configuration matching.
- For `base.apk`, also tries four exact adjacent filenames: `split_config.zh.apk`, `split_config.zh_CN.apk`, `split_config.zh-rCN.apk`, and `split_config.zh_Hans.apk`. No directory scan. Unknown split names, resource aliases, dynamic references, framework resources, overlays and complex bags are not resolved.
- Single-disk ZIP32 only (up to 4 GiB minus one byte; no ZIP64). Checks the ZIP tail (at most 65,557 bytes), limits central-directory size to 8 MiB and entry count to 65,534, and reads only the named manifest (2 MiB max) and resource tables (32 MiB each). At most one language split is open at a time. Payload CRC is checked. Input lines longer than 8,192 UTF-16 units are discarded. These limits may intentionally omit a valid label.
