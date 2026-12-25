# `libsigrok` Runtime Driver Plugin System — Architecture & Internals

This document describes how `libsigrok`'s runtime hardware driver plugin subsystem is designed and implemented internally. For instructions on writing, building, and installing an out-of-tree driver plugin, see `README_PLUGIN.md`.

---

## 1. Design Goals & Architectural Invariants

Historically, all `libsigrok` hardware drivers were compiled into a single shared library using custom ELF/Mach-O linker sections (`__sr_driver_list`) and relied directly on private `SR_PRIV` helpers and struct definitions in `src/libsigrok-internal.h` (hidden via `-fvisibility=hidden`).

The runtime plugin architecture lifts those constraints while maintaining four strict invariants:

1. **100% Frontend & Binding Backward Compatibility**:
   Runtime-loaded plugins populate standard `struct sr_dev_driver` entries inside `ctx->driver_list`. Existing callers of `sr_driver_list(ctx)`, `sr_driver_init()`, `sr_driver_scan()`, `sr_config_get()`, `sr_config_set()`, and `sr_config_list()` interact with external plugins identically to compiled-in drivers without source or ABI changes.
2. **Strictly Opaque Host ABI & Zero `-lsigrok` Link Dependency**:
   External plugins never include `libsigrok-internal.h`, never dereference internal host structs (`sr_context`, `sr_dev_inst`, `sr_session`, `sr_serial_dev_inst`, `sr_usb_dev_inst`, `sr_scpi_dev_inst`), and never link against `libsigrok.so` / `libsigrok.dll.a`. Every host interaction flows through the versioned `const struct sr_host_api *` callback table passed at module load time.
3. **Zero-`dlopen` Startup Scalability with Zero-Config Drop-In Ergonomics**:
   A 3-tier hybrid loader indexes `.manifest` INI sidecars as lightweight lazy proxies at `sr_init()` without opening shared libraries, falls back to eager `GModule` loading for bare `.so`/`.dylib`/`.dll` binaries without sidecars, and supports direct file-path loading (`./my_drv.so` or `./bundle.so#subdriver`).
4. **Deterministic Precedence & Safe Lifecycle Teardown**:
   Search-path priority levels govern overrides deterministically; active devices/sessions block unsafe overrides or unloads; and `sr_exit()` tears down initialized driver instances *before* closing `GModule` handles so `cleanup()` never jumps into unmapped code pages.

---

## 2. Source & Header Layout

| File | Role |
|---|---|
| `include/libsigrok/driver-plugin.h` | Public plugin ABI handshake constants (`SR_PLUGIN_ABI_MAJOR` / `MINOR`), `SR_PLUGIN_EXPORT`, load flags, capability descriptors (`struct sr_driver_capabilities`, `struct sr_cg_capability`, `struct sr_hw_match`), and `struct sr_plugin_descriptor` (included automatically by `<libsigrok/libsigrok.h>`). |
| `include/libsigrok/driver-sdk.h` | Standalone out-of-tree plugin author SDK defining opaque transport/helper forward declarations, `struct sr_host_api`, `SR_SDK_DECLARE_HOST()`, `sr_sdk_bind_host()`, `sr_sdk_std_*` inline callbacks, and drop-in driver macros (`STD_CONFIG_LIST`, `NO_OPTS`, `sr_err`..`sr_spew`). Not included by `<libsigrok/libsigrok.h>` so frontend builds stay clean. |
| `include/libsigrok/proto.h` | Public `SR_API` prototypes for `sr_plugin_*`, `sr_driver_resolve()`, `sr_device_probe_with_driver()`, `sr_driver_get_capabilities()`, `sr_driver_query_option_domains()`, `sr_drivers_find_by_usb()`, `sr_drivers_find_by_scpi_idn()`, and `sr_drivers_scan_usb()`. |
| `libsigrok-driver.pc.in` | `pkg-config` definition for out-of-tree plugins (`Requires: glib-2.0`, empty `Libs:`, `plugindir=${libdir}/libsigrok/drivers/1`, `plugin_abi_major`, `plugin_abi_minor`). |
| `src/drivers.c` | Dynamic `ctx->drivers` (`GPtrArray`) initialization from `__sr_driver_list`, `sr_drivers_rebuild_list()` snapshot management, and `sr_drivers_cleanup()`. |
| `src/backend.c` | Shared `sr_driver_sanity_check()`, `sr_plugins_init()` invocation during `sr_init()`, and ordered `sr_hw_cleanup_all()` -> `sr_plugins_cleanup()` -> `sr_drivers_cleanup()` teardown in `sr_exit()`. |
| `src/plugin.c` | Core `GModule` loader, `.manifest` parser, lazy proxy slot engine, override/shadowing state machine, capability synthesis cache, and zero-`dlopen` USB/SCPI matchers. |
| `src/driver_sdk.c` | Null-safe C89 host wrapper functions implementing every slot in `static const struct sr_host_api sr_host_vtable` (`sr_plugin_host_api_get()`). |
| `src/hwdriver.c` & `src/device.c` | Lazy proxy hooks in `sr_config_get()`, `sr_config_list()`, and `sr_dev_options()` answering pre-scan queries from manifest metadata without `dlopen()`, and auto-loading lazy proxies on all other accesses. |

---

## 3. Per-Context Dynamic Driver Registry (`src/drivers.c`)

`struct sr_context` (`src/libsigrok-internal.h`) maintains the driver registry and plugin state per context:

```c
struct sr_context {
	struct sr_dev_driver **driver_list;
	gboolean driver_list_exposed;
	GPtrArray *drivers;
	GSList *old_driver_lists;
	GList *plugin_handles;
	GList *plugin_slots;
	GList *retired_plugin_slots;
	GSList *plugin_search_paths;
	GList *synthesized_caps;
	...
};
```

### Snapshot Retention (`old_driver_lists` & `retired_plugin_slots`)
1. During `sr_drivers_init(ctx)`, all compiled-in drivers between `sr_driver_list__start` and `sr_driver_list__stop` are appended to `ctx->drivers`, and `sr_drivers_rebuild_list(ctx)` allocates the `NULL`-terminated `ctx->driver_list` array returned by `sr_driver_list(ctx)`.
2. Whenever a plugin is loaded, overrides an existing driver, or is unloaded at runtime, `ctx->drivers` is mutated and `sr_drivers_rebuild_list(ctx)` builds a fresh `NULL`-terminated `ctx->driver_list`.
3. If `ctx->driver_list` has already been handed out via `sr_driver_list(ctx)` (`driver_list_exposed == TRUE`), `sr_drivers_rebuild_list(ctx)` pushes the previous array onto `ctx->old_driver_lists` (otherwise freeing unexposed intermediate arrays immediately so batch discovery causes zero snapshot churn). Likewise, unloaded plugin slots have their callbacks replaced with inert unloaded stubs and are retained in `ctx->retired_plugin_slots` until `sr_exit(ctx)`, ensuring callers holding an older `struct sr_dev_driver **` snapshot or `struct sr_dev_driver *` never experience use-after-free bugs or jump into unmapped module code.

---

## 4. 3-Tier Hybrid Discovery & Precedence Model (`src/plugin.c`)

### Priority Levels (`enum sr_driver_prio`)
Every driver in `ctx->drivers` has an effective priority:

| Priority Constant | Value | Origin |
|---|---|---|
| `SR_DRV_PRIO_EXPLICIT` | `50` | Explicit path via `sr_plugin_load_file()` or `sr_driver_resolve("./drv.so")` |
| `SR_DRV_PRIO_API_PATH` | `40` | Programmatic directories added via `sr_plugin_add_search_path()` |
| `SR_DRV_PRIO_ENV` | `30` | Directories in `$SIGROK_DRIVER_PATH` |
| `SR_DRV_PRIO_USER` | `20` | `$XDG_DATA_HOME/libsigrok/drivers/1` |
| `SR_DRV_PRIO_SYSTEM` | `10` | `SR_SYSTEM_DRIVER_DIR` (`${libdir}/libsigrok/drivers/1`) and `$XDG_DATA_DIRS/libsigrok/drivers/1` |
| `SR_DRV_PRIO_BUILTIN` | `0` | Compiled-in `__sr_driver_list` drivers |

`sr_plugin_add_search_path()` prepends new directories to `ctx->plugin_search_paths`, so the most recently added programmatic search path is scanned first.

Setting `SIGROK_NO_PLUGINS` to any non-empty value other than `"0"`, `"false"`, or `"no"` disables automatic discovery (`sr_plugins_init()`, `sr_plugin_discover_all()`, and directory fallback in `sr_driver_resolve()`), while direct programmatic `sr_plugin_load_file()` calls remain available.

### Directory Scanning (`scan_plugin_directory`)
For each directory in the search path list, entries are sorted lexicographically for deterministic ordering across filesystems and processed in two passes:

1. **Tier 1 — `.manifest` Sidecars (Zero-`dlopen` Lazy Proxies)**:
   - Parses `[Driver]` via `GKeyFile`, validates `ABIMajor == SR_PLUGIN_ABI_MAJOR`, `Name`, `LongName`, and existence of `Library`.
   - Records the canonicalized (`realpath` / `_fullpath`) library path in `claimed_libs` so Tier 2 will not eagerly open it.
   - Allocates a `struct sr_plugin_driver_slot` with `is_lazy = TRUE` and registers `&slot->drv` in `ctx->drivers`. No `g_module_open()` call occurs.
2. **Tier 2 — Unclaimed Shared Libraries (Eager Fallback)**:
   - Any `.so` (Linux/BSD), `.dylib`/`.so` (macOS), or `.dll` (Windows) not claimed by a `.manifest` in that directory and not already loaded in `ctx->plugin_handles` is opened via `plugin_load_file_internal()` (`G_MODULE_BIND_LOCAL`).
   - Non-plugin helper `.so` files missing `sr_plugin_query` or targeting an incompatible ABI are logged at `SR_LOG_WARN` and skipped gracefully without aborting directory discovery.
3. **Tier 3 — Explicit Path & On-Demand Name Resolution (`sr_driver_resolve`)**:
   - If `driver_spec` contains `/`, `\`, or `#`, or ends with `.so`/`.dylib`/`.dll`, `sr_driver_resolve()` splits any `#subdriver` suffix (at the last `#`, unless the whole spec names an existing file), loads the file directly at `SR_DRV_PRIO_EXPLICIT`, and selects the requested driver.
   - Otherwise, if `driver_spec` is not yet in `ctx->drivers`, `find_and_load_in_search_paths()` probes each search directory for `<name>.manifest`, `libsr_drv_<name>.<ext>`, `libsr_drv_<underscored>.<ext>`, and `<name>.<ext>`.

---

## 5. Slot Architecture & In-Place Lazy Proxy Upgrade

```
sr_context
 ├── plugin_handles ──► sr_plugin_handle (1 per loaded GModule .so/.dylib/.dll)
 │                       ├── GModule *module
 │                       ├── const struct sr_plugin_descriptor *desc
 │                       └── GList *slots ──┐
 │                                          ▼
 └── plugin_slots   ──► sr_plugin_driver_slot (1 per driver in context)
                         ├── struct sr_dev_driver drv   ◄── pointer stored in ctx->drivers[]
                         ├── gboolean is_lazy
                         ├── const struct sr_dev_driver *real_drv
                         ├── const struct sr_driver_capabilities *real_caps
                         ├── struct sr_driver_capabilities effective_caps
                         └── struct sr_dev_driver *shadowed_drv
```

### Why `struct sr_dev_driver drv` Lives Inside `sr_plugin_driver_slot`
Embedding a mutable `struct sr_dev_driver drv` copy inside each `sr_plugin_driver_slot` solves two fundamental problems:

1. **Per-Context State Isolation**:
   `libsigrok` stores per-driver runtime state (`struct drv_context *`) in `driver->context`. Because each `sr_context` owns its own `sr_plugin_driver_slot` instances, loading the same `.so` into two independent `sr_context` objects never aliases `driver->context`.
2. **Pointer Identity Stability Across Lazy Loading**:
   Frontends call `sr_driver_list(ctx)` at startup and cache `struct sr_dev_driver *` pointers before calling `sr_driver_init()`.
   - Initially, a manifest-backed slot has `slot->is_lazy = TRUE` and `slot->drv.init = lazy_driver_init` (giving `O(1)` lazy detection via `sr_plugin_driver_is_lazy(drv)`).
   - Pre-scan queries in `sr_config_list()` (`src/hwdriver.c`) and `sr_dev_options()` (`src/device.c`) check `sr_plugin_lazy_config_list()` first: if the manifest declared `Classes=` or `ScanOptions=`, `SR_CONF_DEVICE_OPTIONS` and `SR_CONF_SCAN_OPTIONS` (with `sdi == NULL && cg == NULL`) are answered directly from `slot->manifest_classes` / `slot->manifest_scan_opts` with **zero `dlopen()`**.
   - When the driver is actually initialized (`lazy_driver_init`), scanned, queried for full capabilities, or resolved via `sr_driver_resolve()`, `sr_plugin_driver_ensure_loaded()` loads `slot->library_path`.
   - Inside `plugin_load_file_internal()`, `libsigrok` detects the matching lazy slot (`existing_slot->is_lazy && existing_slot->library_path == canon_path`) and calls `slot_bind_real_driver()`, overwriting `slot->drv`'s callback pointers **in place** and flipping `slot->is_lazy = FALSE`. Every `struct sr_dev_driver *` pointer previously handed to the application remains valid and now dispatches directly into the loaded plugin.

---

## 6. Override Rules, Busy Locks, Rollback & `sr_exit()` Teardown

### Overrides & Shadowing (`register_slot_in_context`)
When a plugin registers a driver whose `name` already exists in `ctx->drivers`:
1. If `SR_PLUGIN_LOAD_NO_OVERRIDE` was passed, registration fails with `SR_ERR`.
2. For directory discovery (`prio < SR_DRV_PRIO_EXPLICIT`), if `slot->prio <= existing_prio`, the new candidate is skipped (`first/highest-precedence wins`). Explicit file loads (`SR_DRV_PRIO_EXPLICIT`) always override unless `SR_PLUGIN_LOAD_NO_OVERRIDE` is set or the target driver is busy.
3. `driver_is_busy(existing_drv)` inspects `existing_drv->dev_list()`: if any `sr_dev_inst` instances exist (whether active, attached to a session, or inactive after `sr_driver_scan()` before `sr_dev_clear()`), the override is rejected so live device instances held by the caller cannot be freed prematurely.
4. Otherwise, any cached synthesized capabilities on `existing_drv` are invalidated, `existing_drv->cleanup()` is called if it was initialized (preserving initialization state onto the overriding driver, which loads the library if that is a lazy proxy), `slot->shadowed_drv` records `existing_drv`, and `ctx->drivers[idx]` is replaced in-place with `&slot->drv` (logging `sr_info("Driver '%s' overridden by plugin %s.", ...)`).

When `sr_plugin_unload(ctx, handle)` is called:
- It first verifies none of `handle->slots` own live device instances via `driver_is_busy()`.
- Each active slot cleans up its driver context and restores `slot->shadowed_drv` into `ctx->drivers` (re-initializing it if the driver was initialized prior to or during the override, or removing the entry if no driver was shadowed), then retires the slot with inert stubs into `ctx->retired_plugin_slots`.
- Loaded `GModule`s are reference-counted across `sr_context` instances: `desc->module_onload()` runs once when the shared object is first mapped into the process, and `desc->module_onunload()` + `g_module_close()` run when the last `sr_context` releases it.

### Multi-Driver Bundle Atomicity
A single `.so` may export `num_drivers > 1`. `plugin_load_file_internal()` sanity-checks *all* drivers in `desc->drivers[]` before calling `module_onload()`. If slot registration fails mid-way (for instance, driver 2 collides with a busy driver), any pre-existing lazy manifest slots upgraded during the attempt are reverted to their lazy proxy state and any newly registered slots are rolled back via `sr_plugin_unload()`.

### `sr_exit()` Shutdown Sequence (`src/backend.c`)
Teardown order during `sr_exit(ctx)` is critical:
1. **`sr_hw_cleanup_all(ctx)`** runs first while all `GModule`s are still mapped in memory, calling `driver->cleanup()` on every active initialized driver. Note that `lazy_driver_cleanup()` is a deliberate no-op so uninitialized lazy proxies are never `dlopen()`ed just to shut down.
2. **`sr_plugins_cleanup(ctx)`** cleans up any initialized shadowed drivers, then iterates `ctx->plugin_handles` in **reverse load order** (`g_list_last` -> `prev`), calling `module_onunload()` and `g_module_close()`, and frees all slots, handles, search paths, and synthesized capability caches.
3. **`sr_drivers_cleanup(ctx)`** frees `ctx->driver_list`, `ctx->old_driver_lists`, and `ctx->drivers`.

---

## 7. Host SDK VTable & ABI Stability Rules (`driver-sdk.h`, `driver_sdk.c`)

### Fixed-Offset VTable Invariant
`struct sr_host_api` (`include/libsigrok/driver-sdk.h`) intentionally contains **zero `#ifdef` conditional compilation blocks**. Optional `libsigrok` build features (`HAVE_SERIAL_COMM`, `HAVE_LIBSERIALPORT`, `HAVE_LIBUSB_1_0`) are handled strictly inside `src/driver_sdk.c`'s static wrapper functions:
- When a transport is enabled at `libsigrok` configure time, the wrapper delegates to the internal `SR_PRIV` routine (with defensive `NULL`-argument checks).
- When a transport is disabled at `libsigrok` configure time, the `#else` branch compiles a safe fallback stub returning `SR_ERR_NA`, `NULL`, or a no-op.

Consequently:
- Every slot in `sr_host_vtable` is guaranteed non-`NULL`.
- Byte offsets of all function pointers in `struct sr_host_api` are identical across minimal and full `libsigrok` builds on Linux, macOS, BSD, and Windows.

### ABI Versioning Protocol
`struct sr_plugin_descriptor`, `struct sr_driver_capabilities`, and `struct sr_host_api` all begin with `uint32_t struct_size` (plus `uint16_t abi_major, abi_minor` on `sr_plugin_descriptor` and `sr_host_api`, matching `struct sr_host_api_header`):

- **Backward-compatible additions (minor bump)**:
  Append new fields *only* at the end of `struct sr_host_api`, `struct sr_driver_capabilities`, or `struct sr_plugin_descriptor`, and increment `SR_PLUGIN_ABI_MINOR`.
  - Older plugins compiled against ABI `1.0` have a smaller `sizeof(struct sr_host_api)` than a `1.1` host, so `sr_sdk_bind_host()` (`host->struct_size >= sizeof(struct sr_host_api)`) succeeds seamlessly.
  - Conversely, when `sr_driver_get_capabilities()` reads an older plugin's `struct sr_driver_capabilities`, it copies `MIN(real_caps->struct_size, sizeof(struct sr_driver_capabilities))` bytes into `slot->effective_caps`, zero-initializing any newer trailing fields automatically.
- **Breaking changes (major bump)**:
  Reordering, removing, or changing the signature of any existing field or callback requires incrementing `SR_PLUGIN_ABI_MAJOR` (and the plugin directory suffix `${libdir}/libsigrok/drivers/<major>`).

### Multi-File Symbol Isolation
In `<libsigrok/driver-sdk.h>`, `sr_sdk_host` is declared `extern SR_SDK_INTERNAL const struct sr_host_api *sr_sdk_host;` where `SR_SDK_INTERNAL` expands to `__attribute__((visibility("hidden")))` on GCC/Clang ELF/Mach-O targets (and Windows DLL globals are module-local by default unless `__declspec(dllexport)`). Combined with `G_MODULE_BIND_LOCAL` in `g_module_open()`, multiple multi-file SDK plugins loaded into the same process never interpose each other's `sr_sdk_host` symbol even if a plugin author omits `-fvisibility=hidden`.

---

## 8. Capability Introspection & Zero-`dlopen` Hardware Matching

### Capability Resolution (`sr_driver_get_capabilities`)
1. **Explicit Plugin Capabilities**: If a plugin provides `desc->capabilities[i]`, `libsigrok` copies `MIN(struct_size, sizeof(struct sr_driver_capabilities))` into `slot->effective_caps`, fills `plugin_path = slot->library_path`, and backfills any omitted metadata (`driver_version`, `author`, `license`, `transport_flags`, `feature_flags`, `device_classes`, `scan_options`, `hw_matches`) from `.manifest` fields if a sidecar was present.
2. **Automatic Synthesis (`struct sr_synthesized_caps`)**: For compiled-in legacy drivers (and plugins with `capabilities == NULL`), `libsigrok` synthesizes and caches a `struct sr_driver_capabilities` on `ctx->synthesized_caps`:
   - Queries `config_list(SR_CONF_SCAN_OPTIONS)` and `config_list(SR_CONF_DEVICE_OPTIONS)` with `sdi = NULL` to populate `scan_options`, `device_classes`, and inferred `transport_flags` (`SR_CONF_SERIALCOMM` -> `SR_TRANSPORT_SERIAL`, `SR_CONF_MODBUSADDR` -> `SR_TRANSPORT_MODBUS`).
   - Once at least one scanned `sr_dev_inst` exists in `driver->dev_list()`, re-enriches `device_options`, `trigger_matches`, `channel_groups` (`name`, `channel_type`, channel count, per-group `SR_CONF_DEVICE_OPTIONS`), `feature_flags`, and concrete `sdi->inst_type` transport flags.

### Zero-`dlopen` Bus Matching (`sr_drivers_find_by_usb`, `sr_drivers_find_by_scpi_idn`, `sr_drivers_scan_usb`)
To avoid probing all drivers during plugin hardware auto-discovery (note: matching applies to drivers providing declarative `struct sr_hw_match` rules via plugin capabilities or `.manifest` sidecars; legacy compiled-in drivers without declarative match tables are not included):
- For **lazy manifest slots** (`slot->is_lazy == TRUE`), `drivers_find_matching()` checks `slot->manifest_hw_matches` (`USBMatches=` / `SCPIMatches=`) **in memory** without opening the shared library. Only slots whose manifest rule matches the target `VID:PID` or `*IDN?` string are upgraded via `sr_plugin_driver_ensure_loaded()` and returned.
- `sr_drivers_scan_usb(ctx, &devices)` enumerates attached USB `VID:PID` pairs once via `libusb_get_device_list()`, deduplicates matching drivers via `sr_drivers_find_by_usb()`, initializes them if needed, and runs `sr_driver_scan()` exclusively on those drivers.
