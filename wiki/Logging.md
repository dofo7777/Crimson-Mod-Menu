# Managed Logging

Crimson Mod Menu provides a host-managed logging directory for every mod, matching the host's own timestamped log format and automatic file rotation. A mod calls a single logging function and lets the host create directories, format lines, rotate old files, write asynchronously off the game thread, and close handles cleanly on unregister or shutdown.

## Storage location & format

Managed mod logs sit inside Bin64\CrimsonModMenu\<mod_id>\<mod_id>-YYYYMMDD-HHMMSS-mmm.log using UTC timestamps and optional categories:

```text
[2026-12-04T14:30:12.418Z] [INFO] Mod initialized
[2026-12-04T14:30:12.420Z] [WARN] [scanner] Optional target skipped
```

## Customizing retention & writing log entries

Calling log_mod_message works immediately with default settings (5 rotated files, trace level and up). Call configure_mod_log (or EnableLogging in crimson::App) to customize file count, minimum level, and mirror or immediate-flush flags.

| Setting or enum | Value or default | Purpose |
| --- | --- | --- |
| max_files | 5 (1 to 100) | Number of rotated session logs retained per mod |
| min_level | CRIMSON_LOG_TRACE | Minimum log level written |
| CRIMSON_LOG_TRACE to CRIMSON_LOG_ERROR | 0 to 4 | Severity levels |
| CRIMSON_MOD_LOG_MIRROR_HOST | Flag | Also echo entries into the host log |
| CRIMSON_MOD_LOG_FLUSH_IMMEDIATELY | Flag | Flush OS buffers on every line |

| Operation | Purpose |
| --- | --- |
| configure_mod_log | Set retention count, minimum log level, and flags for mod_id |
| log_mod_message | Enqueue a formatted log line for mod_id asynchronously |
| flush_mod_log | Synchronously flush queued lines for mod_id to disk |
| copy_mod_log_path | Copy active UTF-8 log file path into a caller buffer |

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Configure 5-file rotation automatically during Start() and write categorized log entries.
void InitAndLog(crimson::App& app) {
    app.EnableLogging(5, CRIMSON_LOG_INFO);
    if (!app.Start()) return;

    app.LogInfo("Initialized mod services", "lifecycle");
    app.LogWarn("Optional target not found, running in safe mode", "scanner");

    // Stop() flushes buffered lines and closes the managed log cleanly.
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
void InitAndFlushLoggingLegacy(const crimson::Mod& mod) {
    mod.ConfigureLog(5, CRIMSON_LOG_INFO);
    mod.LogInfo("Initialized mod services", "lifecycle");
    mod.LogWarn("Optional target not found, running in safe mode", "scanner");
    mod.FlushLog();
}
```

#### C API

```c
void InitAndFlushLoggingC(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, configure_mod_log) || !CRIMSON_API_HAS(*api, log_mod_message)) return;
    CrimsonModLogConfig cfg = { sizeof(cfg), 5, CRIMSON_LOG_INFO, CRIMSON_MOD_LOG_DEFAULT };
    api->configure_mod_log("example_mod", &cfg);
    api->log_mod_message("example_mod", CRIMSON_LOG_INFO, "lifecycle", "Initialized mod services");
    if (CRIMSON_API_HAS(*api, flush_mod_log)) {
        api->flush_mod_log("example_mod");
    }
}
```

<!-- sdk-tabs:end -->

## Safety & threading

log_mod_message enqueues formatted lines onto a bounded background writer so render, input, and gameplay callbacks never block on disk I O. Reserve flush_mod_log for initialization milestones, crash boundaries, or shutdown.

## Performance diagnostics & crash capture

With [Diagnostics Performance](Configuration.md) enabled, the host appends diag_window, diag_usage, and diag_overlay metrics to its session log in Bin64\CrimsonModMenu\CrimsonModMenu, alongside CrimsonModMenu-crash.log when an unhandled fault occurs.

## Session module inventory

Every session records the loaded module inventory directly in its session log, as ModuleInventory and LoadedModule entries. The snapshot row names the game executable, the install path, the game file version, the process identifier, and the module count. One LoadedModule row follows for each loaded DLL, ASI, and EXE with its name, full path, kind, image base, and image size. Windows loader notifications then append later module loads and reloads with UTC timestamps and loader flags. No separate inventory file exists, so the managed folder holds only the session logs, the crash reports, and the configuration.

The Diagnostics tab no longer lists a separate inventory path because the records live in the session log shown there. Export support logs includes that log with the host and mod session logs. The inventory writer uses its own background thread, so a loader notification never calls the asynchronous logger from inside the loader callback.
