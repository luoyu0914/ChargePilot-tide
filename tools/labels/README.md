# AppLabels

Standalone dex-only command for Android 8.0+ (API 26+). Run once per request in a context already permitted to read the APKs. Example on Android, with `moddir` set to the module directory and `user_id` set to the desired numeric Android user ID:

```sh
pm list packages -f --user "$user_id" |
  CLASSPATH="$moddir/bin/app-labels.jar" app_process /system/bin AppLabels
```

Input is UTF-8 `package:/absolute/path.apk=package.name`, split at the **last** `=`. Output is UTF-8 `package.name<TAB>label` in input order, with a final `.\n` after EOF. An unreadable, malformed, oversized or unsupported APK normally produces no record: callers should retain the package name as the fallback. Control and formatting characters in labels become spaces; labels are capped at 160 UTF-16 units. The helper uses only Java file/ZIP APIs. It does not enumerate installed packages, invoke a shell, use hidden APIs, extract files, change permissions, write caches or access the network.

## Build and verify

From the repository root:

```sh
sh tools/labels/build.sh
python3 tools/labels/test_labels.py
sha256sum module/bin/app-labels.jar
```

Requires JDK 9+ (`javac --release 8`), D8 on `PATH`, and Python 3. No SDK framework stubs, external dependencies or downloads are needed. The build uses D8 release mode with min API 26, then packages only `classes.dex` in a stored ZIP with a fixed timestamp. Use the same compiler versions for byte-identical results (built with javac 21.0.13.1 and D8 9.2.4-dev revision `084a89126ae0596c599143df57a654646af28313`). Tests run the same Java class on the JVM with generated fixtures, not on installed apps.

## Resolution and limits

- Reads the binary manifest's direct `application` element and `android:label`, not an activity's label. Handles typed string literals and references to simple string entries. Reads UTF-8 and UTF-16 string pools; ordinary, sparse and 16-bit type offsets; normal and compact entries.
- Deterministic preference: `zh-CN` (including `Hans-CN`), `zh-Hans`, generic `zh`, then unqualified default. Only configuration-neutral values other than language/script/region participate. This is a fixed Simplified Chinese preference, **not** Android's full runtime configuration matching.
- For `base.apk`, also tries four exact adjacent filenames: `split_config.zh.apk`, `split_config.zh_CN.apk`, `split_config.zh-rCN.apk`, and `split_config.zh_Hans.apk`. No directory scan. Unknown split names, resource aliases, dynamic references, framework resources, overlays and complex bags are not resolved.
- Single-disk ZIP32 only (up to 4 GiB minus one byte; no ZIP64). Checks the ZIP tail (at most 65,557 bytes), limits central-directory size to 8 MiB and entry count to 65,534, and reads only the named manifest (2 MiB max) and resource tables (32 MiB each). At most one language split is open at a time. Payload CRC is checked. Input lines longer than 8,192 UTF-16 units are discarded. These limits may intentionally omit a valid label.
