# Developing Out-of-Tree `libsigrok` Hardware Driver Plugins

`libsigrok` supports dynamically loadable hardware driver plugins (`.so` on Linux/BSD, `.dylib` on macOS, `.dll` on Windows). Writing new device support as an external plugin is the **recommended approach** for adding new hardware to `libsigrok`:

- **Standalone repository & build**: Compile your driver in milliseconds in its own repository without cloning, configuring, or rebuilding the monolithic `libsigrok` tree.
- **Stable opaque ABI**: Plugins compile against the public headers only (`<libsigrok/driver-plugin.h>` and `<libsigrok/driver-sdk.h>`, which includes `<libsigrok/libsigrok.h>`) with **zero dependency on private `libsigrok-internal.h`** and **zero link-time dependency on `libsigrok.so`**.
- **Seamless frontend support**: Runtime-loaded plugins appear as standard `struct sr_dev_driver` entries, working automatically with `sigrok-cli`, PulseView, `libsigrokcxx`, and language bindings, and can even override an older built-in driver of the same name during development.

For internal loader and ABI architecture details, see `PLUGIN_INTERNALS.md`.

---

## 1. Prerequisites & `pkg-config` (`libsigrok-driver`)

Installing `libsigrok` installs a dedicated `pkg-config` file named `libsigrok-driver.pc` alongside the public SDK headers:

```bash
# Compiler flags (includes <libsigrok/...> and glib-2.0 headers)
pkg-config --cflags libsigrok-driver

# Linker flags (links glib-2.0 only; plugins do NOT link -lsigrok)
pkg-config --libs libsigrok-driver

# System plugin installation directory (${libdir}/libsigrok/drivers/1)
pkg-config --variable=plugindir libsigrok-driver

# Active plugin ABI version
pkg-config --variable=plugin_abi_major libsigrok-driver
pkg-config --variable=plugin_abi_minor libsigrok-driver
```

If your driver communicates directly over `libusb-1.0`, `libserialport`, or `hidapi` in addition to `libsigrok`'s built-in transport helpers, add those packages to your plugin's `pkg-config` dependencies as needed.

> **Share the host's libraries:** A plugin that passes raw handles from `ctx_libusb_get()`, `usb_get_devhdl()`, or `serial_get_sp_port()` to `libusb` or `libserialport` must use the same loaded copy of that library as `libsigrok`. This normally holds when both link the system's shared library. It breaks when either side links the library statically, or when an application bundle ships its own copy.

### Using a `libsigrok` in a Private Prefix

To develop against a `libsigrok` that isn't installed system-wide, point both the build and the runtime at its prefix:

```bash
export PKG_CONFIG_PATH=$PREFIX/lib/pkgconfig   # when compiling the plugin
export LD_LIBRARY_PATH=$PREFIX/lib             # when running sigrok-cli (macOS: DYLD_LIBRARY_PATH)
```

An older `libsigrok` elsewhere on the system has no `driver-sdk.h`, and its `libsigrok.h` may not match. Put the flags of `libsigrok-driver` before those of other packages so that its headers are found first. `sigrok-cli --version` shows which `libsigrok` is used at runtime.

> **Licensing note:** `libsigrok` is licensed under the GNU General Public License version 3 or later (`GPL-3.0-or-later`). Driver plugins loaded into `libsigrok` must use a GPLv3+-compatible license.

---

## 2. Structure of a Driver Plugin

Every external driver plugin consists of four elements:

1. **Host vtable declaration (`SR_SDK_DECLARE_HOST()`)**:
   Declares the module-private `sr_sdk_host` pointer (`const struct sr_host_api *`) through which all host operations are invoked.
   - In a **single-file** plugin, place `SR_SDK_DECLARE_HOST();` near the top of the `.c` file.
   - In a **multi-file** plugin (for example `api.c`, `protocol.c`, and `protocol.h`), `#include <libsigrok/driver-sdk.h>` in `protocol.h` and place `SR_SDK_DECLARE_HOST();` in **one** `.c` file (`api.c`). `sr_sdk_host` carries hidden ELF/Mach-O symbol visibility (`SR_SDK_INTERNAL`), so all `.c` files inside your plugin share it while keeping it isolated from every other loaded plugin.
2. **`#define LOG_PREFIX "my-driver"`**:
   Define `LOG_PREFIX` (without a trailing colon) in your `.c` file or shared `protocol.h` before calling `sr_err()`, `sr_warn()`, `sr_info()`, `sr_dbg()`, or `sr_spew()`.
3. **`struct sr_dev_driver` & optional `struct sr_driver_capabilities`**:
   Standard `libsigrok` driver callback table plus a declarative capability and hardware-match descriptor (`USB VID:PID`, `SCPI *IDN?`, device classes, channel groups, transports, and features).
4. **Single exported symbol (`sr_plugin_query`)**:
   Marked with `SR_PLUGIN_EXPORT`, validates `host_abi_major == SR_PLUGIN_ABI_MAJOR`, and returns a `static const struct sr_plugin_descriptor` whose `.module_onload` hook is set to `sr_sdk_bind_host`.

---

## 3. Complete Minimal Plugin Example

Below is a complete, self-contained out-of-tree logic analyzer + analog oscilloscope driver (`acme-scope`) using `<libsigrok/driver-sdk.h>`:

```c
#include <string.h>
#include <libsigrok/driver-plugin.h>
#include <libsigrok/driver-sdk.h>

#define LOG_PREFIX "acme-scope"

SR_SDK_DECLARE_HOST();

struct dev_context {
	struct sr_sw_limits *limits;
	struct sr_channel_group *cg_la;
	struct sr_channel_group *cg_dso;
	struct sr_channel *analog_ch;
	struct sr_channel_group *cgs[2];
	uint64_t samplerate;
	gboolean running;
	uint64_t sample_idx;
};

static const uint32_t scanopts[] = {
	SR_CONF_CONN,
};

static const uint32_t drvopts[] = {
	SR_CONF_OSCILLOSCOPE,
	SR_CONF_LOGIC_ANALYZER,
};

static const uint32_t devopts[] = {
	SR_CONF_CONTINUOUS,
	SR_CONF_SAMPLERATE | SR_CONF_GET | SR_CONF_SET | SR_CONF_LIST,
	SR_CONF_LIMIT_SAMPLES | SR_CONF_GET | SR_CONF_SET,
};

static const uint32_t devopts_cg_analog[] = {
	SR_CONF_VDIV | SR_CONF_GET | SR_CONF_LIST,
};

static const uint64_t samplerates[] = {
	SR_KHZ(100),
	SR_MHZ(1),
	SR_MHZ(10),
};

static const uint64_t vdivs[][2] = {
	{ 500, 1000 },
	{ 1, 1 },
};

static void clear_dev_context(void *priv)
{
	struct dev_context *devc;

	devc = priv;
	if (!devc)
		return;

	/* Free nested allocations; std_dev_clear_with_cb() frees devc itself. */
	sr_sdk_host->sw_limits_free(devc->limits);
}

static GSList *scan(struct sr_dev_driver *di, GSList *options)
{
	struct sr_dev_inst *sdi;
	struct dev_context *devc;
	struct sr_channel *ch;
	const char *conn;
	GSList *l;
	struct sr_config *src;
	unsigned int i;
	char ch_name[8];

	conn = "usb/acme0";
	for (l = options; l; l = l->next) {
		src = l->data;
		if (src->key == SR_CONF_CONN)
			conn = g_variant_get_string(src->data, NULL);
	}

	devc = g_malloc0(sizeof(*devc));
	devc->limits = sr_sdk_host->sw_limits_new();
	devc->samplerate = SR_MHZ(1);

	sdi = sr_sdk_host->dev_inst_new();
	sr_sdk_host->dev_inst_set_meta(sdi, "Acme", "Scope-8", "1.0",
		"0001", conn);
	sr_sdk_host->dev_inst_set_type(sdi, SR_INST_USER, NULL);
	sr_sdk_host->dev_inst_set_status(sdi, SR_ST_INACTIVE);
	sr_sdk_host->dev_inst_set_priv(sdi, devc);

	devc->cg_la = sr_sdk_host->cg_new(sdi, "LA", NULL);
	for (i = 0; i < 8; i++) {
		g_snprintf(ch_name, sizeof(ch_name), "D%u", i);
		ch = sr_sdk_host->channel_new(sdi, (int)i, SR_CHANNEL_LOGIC,
			TRUE, ch_name);
		sr_sdk_host->cg_add_channel(devc->cg_la, ch);
	}
	devc->cgs[0] = devc->cg_la;

	devc->cg_dso = sr_sdk_host->cg_new(sdi, "DSO", NULL);
	devc->analog_ch = sr_sdk_host->channel_new(sdi, 8, SR_CHANNEL_ANALOG,
		TRUE, "A0");
	sr_sdk_host->cg_add_channel(devc->cg_dso, devc->analog_ch);
	devc->cgs[1] = devc->cg_dso;

	sr_info("Detected Acme Scope-8 on %s.", conn);

	return sr_sdk_std_scan_complete(di, g_slist_append(NULL, sdi));
}

static int dev_clear(const struct sr_dev_driver *di)
{
	return sr_sdk_host->std_dev_clear_with_cb(di, clear_dev_context);
}

static int config_get(uint32_t key, GVariant **data,
		const struct sr_dev_inst *sdi,
		const struct sr_channel_group *cg)
{
	struct dev_context *devc;

	if (!sdi)
		return SR_ERR_ARG;
	devc = sr_sdk_host->dev_inst_get_priv(sdi);

	if (!cg) {
		if (key == SR_CONF_SAMPLERATE) {
			*data = g_variant_new_uint64(devc->samplerate);
			return SR_OK;
		}
		return sr_sdk_host->sw_limits_config_get(devc->limits,
			key, data);
	}

	if (sr_sdk_host->std_cg_idx(cg, devc->cgs, 2) == 1 &&
	    key == SR_CONF_VDIV) {
		*data = sr_sdk_host->gvar_tuple_u64(vdivs[0][0], vdivs[0][1]);
		return SR_OK;
	}

	return SR_ERR_NA;
}

static int config_set(uint32_t key, GVariant *data,
		const struct sr_dev_inst *sdi,
		const struct sr_channel_group *cg)
{
	struct dev_context *devc;
	int idx;

	if (!sdi || cg)
		return SR_ERR_NA;
	devc = sr_sdk_host->dev_inst_get_priv(sdi);

	if (key == SR_CONF_SAMPLERATE) {
		idx = sr_sdk_host->std_u64_idx(data,
			ARRAY_AND_SIZE(samplerates));
		if (idx < 0)
			return SR_ERR_ARG;
		devc->samplerate = samplerates[idx];
		return SR_OK;
	}

	return sr_sdk_host->sw_limits_config_set(devc->limits, key, data);
}

static int config_list(uint32_t key, GVariant **data,
		const struct sr_dev_inst *sdi,
		const struct sr_channel_group *cg)
{
	struct dev_context *devc;

	if (!cg) {
		switch (key) {
		case SR_CONF_SCAN_OPTIONS:
		case SR_CONF_DEVICE_OPTIONS:
			return STD_CONFIG_LIST(key, data, sdi, cg,
				scanopts, drvopts, devopts);
		case SR_CONF_SAMPLERATE:
			*data = sr_sdk_host->gvar_samplerates(
				ARRAY_AND_SIZE(samplerates));
			return SR_OK;
		default:
			return SR_ERR_NA;
		}
	}

	devc = sdi ? sr_sdk_host->dev_inst_get_priv(sdi) : NULL;
	if (!devc)
		return SR_ERR_ARG;

	if (sr_sdk_host->std_cg_idx(cg, devc->cgs, 2) == 1) {
		if (key == SR_CONF_DEVICE_OPTIONS) {
			*data = sr_sdk_host->gvar_array_u32(
				ARRAY_AND_SIZE(devopts_cg_analog));
			return SR_OK;
		}
		if (key == SR_CONF_VDIV) {
			*data = sr_sdk_host->gvar_tuple_array(
				ARRAY_AND_SIZE(vdivs));
			return SR_OK;
		}
	}

	return SR_ERR_NA;
}

static int stop_capture(struct sr_dev_inst *sdi)
{
	struct dev_context *devc;
	struct sr_session *session;

	devc = sr_sdk_host->dev_inst_get_priv(sdi);
	if (!devc || !devc->running)
		return SR_OK;

	devc->running = FALSE;
	session = sr_sdk_host->dev_inst_get_session(sdi);
	if (session)
		sr_sdk_host->source_remove(session, devc);
	sr_sdk_host->send_df_end(sdi);

	return SR_OK;
}

/* Get the size of the next chunk, without exceeding the sample limit. */
static size_t next_chunk_size(const struct dev_context *devc, size_t max)
{
	GVariant *gvar;
	uint64_t limit;

	if (sr_sdk_host->sw_limits_config_get(devc->limits,
			SR_CONF_LIMIT_SAMPLES, &gvar) != SR_OK)
		return max;
	limit = g_variant_get_uint64(gvar);
	g_variant_unref(gvar);

	/* A limit of 0 means unlimited. */
	if (limit == 0)
		return max;
	if (limit <= devc->sample_idx)
		return 0;

	return (size_t)MIN((uint64_t)max, limit - devc->sample_idx);
}

static int receive_data(int fd, int revents, void *cb_data)
{
	struct sr_dev_inst *sdi;
	struct dev_context *devc;
	uint8_t logic_buf[16];
	float analog_buf[16];
	struct sr_datafeed_packet packet;
	struct sr_datafeed_logic logic;
	struct sr_datafeed_analog analog;
	struct sr_analog_encoding encoding;
	struct sr_analog_meaning meaning;
	struct sr_analog_spec spec;
	size_t i, count;

	(void)fd;
	(void)revents;

	sdi = cb_data;
	devc = sr_sdk_host->dev_inst_get_priv(sdi);
	if (!devc || !devc->running)
		return G_SOURCE_REMOVE;

	count = next_chunk_size(devc, ARRAY_SIZE(logic_buf));
	for (i = 0; i < count; i++) {
		logic_buf[i] = (uint8_t)(devc->sample_idx + i);
		analog_buf[i] = 1.65f;
	}

	logic.length = count;
	logic.unitsize = 1;
	logic.data = logic_buf;
	packet.type = SR_DF_LOGIC;
	packet.payload = &logic;
	sr_sdk_host->session_send(sdi, &packet);

	if (sr_sdk_host->channel_is_enabled(devc->analog_ch)) {
		sr_sdk_host->analog_init(&analog, &encoding, &meaning,
			&spec, 3);
		meaning.channels = g_slist_append(NULL, devc->analog_ch);
		meaning.mq = SR_MQ_VOLTAGE;
		meaning.mqflags = SR_MQFLAG_DC;
		meaning.unit = SR_UNIT_VOLT;
		analog.num_samples = count;
		analog.data = analog_buf;
		packet.type = SR_DF_ANALOG;
		packet.payload = &analog;
		sr_sdk_host->session_send(sdi, &packet);
		g_slist_free(meaning.channels);
	}

	devc->sample_idx += count;
	sr_sdk_host->sw_limits_update_samples_read(devc->limits, count);

	if (sr_sdk_host->sw_limits_check(devc->limits)) {
		stop_capture(sdi);
		return G_SOURCE_REMOVE;
	}

	return G_SOURCE_CONTINUE;
}

static int dev_acquisition_start(const struct sr_dev_inst *sdi)
{
	struct dev_context *devc;
	struct sr_session *session;
	int ret;

	devc = sr_sdk_host->dev_inst_get_priv(sdi);
	session = sr_sdk_host->dev_inst_get_session(sdi);
	devc->sample_idx = 0;
	devc->running = TRUE;
	sr_sdk_host->sw_limits_acquisition_start(devc->limits);

	ret = sr_sdk_host->source_add_fd(session, devc, -1, 0, 5,
		SR_RECEIVE_DATA_CALLBACK(receive_data), (void *)sdi);
	if (ret != SR_OK) {
		devc->running = FALSE;
		return ret;
	}

	sr_sdk_host->send_df_header(sdi);
	sr_sdk_host->session_send_meta(sdi, SR_CONF_SAMPLERATE,
		g_variant_new_uint64(devc->samplerate));

	return SR_OK;
}

static int dev_acquisition_stop(struct sr_dev_inst *sdi)
{
	return stop_capture(sdi);
}

static const struct sr_hw_match acme_matches[] = {
	{ SR_HW_MATCH_USB_VID_PID, 0x1234, 0x5678, NULL, "Acme Scope-8" },
};

static const struct sr_cg_capability acme_cgs[] = {
	{ "LA",  SR_CHANNEL_LOGIC,  8, NULL, 0 },
	{ "DSO", SR_CHANNEL_ANALOG, 1, ARRAY_AND_SIZE(devopts_cg_analog) },
};

static const struct sr_driver_capabilities acme_caps = {
	.struct_size        = sizeof(struct sr_driver_capabilities),
	.driver_name        = "acme-scope",
	.longname           = "Acme Instruments Scope-8",
	.driver_version     = "1.0.0",
	.author             = "Acme Contributors",
	.license            = "GPL-3.0-or-later",
	.transport_flags    = SR_TRANSPORT_USB,
	.feature_flags      = SR_DRV_FEAT_CONTINUOUS,
	.device_classes     = drvopts,
	.device_classes_len = ARRAY_SIZE(drvopts),
	.scan_options       = scanopts,
	.scan_options_len   = ARRAY_SIZE(scanopts),
	.device_options     = devopts,
	.device_options_len = ARRAY_SIZE(devopts),
	.channel_groups     = acme_cgs,
	.channel_groups_len = ARRAY_SIZE(acme_cgs),
	.hw_matches         = acme_matches,
	.hw_matches_len     = ARRAY_SIZE(acme_matches),
};

static struct sr_dev_driver acme_driver_info = {
	.name                  = "acme-scope",
	.longname              = "Acme Instruments Scope-8",
	.api_version           = 1,
	.init                  = sr_sdk_std_init,
	.cleanup               = sr_sdk_std_cleanup,
	.scan                  = scan,
	.dev_list              = sr_sdk_std_dev_list,
	.dev_clear             = dev_clear,
	.config_get            = config_get,
	.config_set            = config_set,
	.config_list           = config_list,
	.dev_open              = sr_sdk_std_dummy_dev_open,
	.dev_close             = sr_sdk_std_dummy_dev_close,
	.dev_acquisition_start = dev_acquisition_start,
	.dev_acquisition_stop  = dev_acquisition_stop,
};

static struct sr_dev_driver *const plugin_drivers[] = { &acme_driver_info };
static const struct sr_driver_capabilities *const plugin_caps[] = { &acme_caps };

static const struct sr_plugin_descriptor acme_plugin_desc = {
	.struct_size   = sizeof(struct sr_plugin_descriptor),
	.abi_major     = SR_PLUGIN_ABI_MAJOR,
	.abi_minor     = SR_PLUGIN_ABI_MINOR,
	.plugin_id     = "acme-scope",
	.drivers       = plugin_drivers,
	.num_drivers   = 1,
	.capabilities  = plugin_caps,
	.module_onload = sr_sdk_bind_host,
};

SR_PLUGIN_EXPORT const struct sr_plugin_descriptor *
sr_plugin_query(uint16_t host_abi_major, uint16_t host_abi_minor,
		const struct sr_host_api *host)
{
	(void)host_abi_minor;
	(void)host;

	if (host_abi_major != SR_PLUGIN_ABI_MAJOR)
		return NULL;

	return &acme_plugin_desc;
}
```

Only advertise what the driver implements. If you offer `SR_CONF_LIMIT_FRAMES`, wrap each frame in `send_df_frame_begin()` / `send_df_frame_end()` and call `sw_limits_update_frames_read()`. Otherwise a frame-limited acquisition never ends.

---

## 4. Opaque Host SDK Reference (`<libsigrok/driver-sdk.h>`)

All host objects (`struct sr_context`, `struct sr_dev_inst`, `struct sr_session`, `struct sr_serial_dev_inst`, `struct sr_usb_dev_inst`, `struct sr_scpi_dev_inst`, `struct sr_tcp_dev_inst`, `struct soft_trigger_logic`, `struct sr_sw_limits`, `struct feed_queue_logic`, `struct feed_queue_analog`) are opaque handles manipulated exclusively via `sr_sdk_host`:

| Category | Key `sr_sdk_host` Callbacks & Inline Helpers |
|---|---|
| **Driver Lifecycle** | `sr_sdk_std_init`, `sr_sdk_std_cleanup`, `sr_sdk_std_scan_complete`, `sr_sdk_std_dev_list`, `sr_sdk_std_dev_clear`, `std_dev_clear_with_cb`, `sr_sdk_std_dummy_dev_*`, `drv_sr_ctx_get`, `opts_config_list` (`STD_CONFIG_LIST` / `NO_OPTS`) |
| **Device Instances (`sr_dev_inst`)** | `dev_inst_new`, `dev_inst_free`, `dev_inst_set_meta`, `dev_inst_get_{vendor,model,version,sernum,connid}`, `dev_inst_set_type` / `dev_inst_get_type` / `dev_inst_get_conn`, `dev_inst_set_status` / `dev_inst_get_status`, `dev_inst_set_priv` / `dev_inst_get_priv`, `dev_inst_get_{driver,session,channels,channel_groups}` |
| **Channels & Channel Groups** | `cg_new`, `cg_add_channel`, `cg_get_{name,channels,priv}`, `cg_set_priv`, `std_cg_idx`, `channel_new`, `channel_get_{name,index,type,priv,sdi}`, `channel_set_{name,enabled,priv}`, `channel_is_enabled`, `next_enabled_channel` |
| **Session, Datafeed & Triggers** | `session_send`, `session_send_meta`, `send_df_{header,end,trigger,frame_begin,frame_end}`, `analog_init`, `session_trigger_get`, `source_add_fd`, `source_remove`, `source_add_channel`, `source_remove_channel` |
| **Soft-Trigger, Limits & Queues** | `logic_channel_unitsize`, `soft_trigger_logic_{new,check,free}`, `sw_limits_{new,free,init,config_get,config_set,acquisition_start,check,update_samples_read,update_frames_read}`, `feed_queue_logic_*`, `feed_queue_analog_*` |
| **Serial Transport** | `serial_new`, `serial_free`, `serial_get_{port,serialcomm,sp_port}`, `sr_sdk_std_serial_dev_{open,close,acquisition_stop}`, `serial_{open,close,flush,drain}`, `serial_{write,read}_{blocking,nonblocking}`, `serial_set_{params,paramstr,handshake}`, `serial_readline`, `serial_timeout`, `serial_extract_options`, `serial_source_{add,remove}`, `serial_find_usb` |
| **USB, EZ-USB & Firmware** | `ctx_libusb_get`, `usb_{new,find,open,close,free}`, `usb_{get,set}_devhdl`, `usb_get_bus_addr`, `usb_split_conn`, `usb_source_{add,remove}`, `ezusb_{reset,install_firmware,upload_firmware}`, `resource_{load,open,close,read}` |
| **SCPI & Raw TCP** | `scpi_{scan,new,open,close,free,connection_id}`, `scpi_source_{add,remove}`, `scpi_{send,send_variadic}`, `scpi_{read_begin,read_data,write_data,read_complete}`, `scpi_get_{string,bool,int,float,double,opc,data,block}`, `scpi_read_hw_id`, `tcp_{new,free,connect,disconnect,write_bytes,read_bytes,source_add,source_remove}` |
| **Logging, `GVariant` & Utils** | `log` / `logv` (`sr_err`, `sr_warn`, `sr_info`, `sr_dbg`, `sr_spew`), `gvar_{samplerates,samplerates_steps,min_max_step,min_max_step_array,min_max_step_thresholds,tuple_u64,tuple_double,tuple_array,tuple_rational,thresholds,array_i32,array_u32,array_u64,array_str}`, `std_{str_idx,str_idx_s,u64_idx,u8_idx,u64_tuple_idx,double_tuple_idx}`, `rational_set`, `crc16`, `strerror`, `strerror_name` |

### Do Not Call `sr_*` Functions Directly

`<libsigrok/libsigrok.h>` declares the frontend API (`sr_session_send()`, `sr_strerror()`, ...), so a direct call compiles. Plugins don't link against `libsigrok` though, so the symbol stays undefined. On Linux the plugin may still load when the application itself links `libsigrok`, and then fail in another application. Always go through `sr_sdk_host`, and link with `-Wl,-z,defs` on Linux to turn such mistakes into build errors (the macOS and Windows linkers reject undefined symbols by default). The `sr_err()`..`sr_spew()` log macros and the `sr_sdk_*` inline helpers are fine.

### Which Structs Are Public

Types defined in `<libsigrok/libsigrok.h>` may be accessed directly. This includes `struct sr_channel`, `struct sr_channel_group`, `struct sr_trigger`, `struct sr_trigger_stage`, `struct sr_trigger_match`, `struct sr_config`, and the `struct sr_datafeed_*` / `struct sr_analog_*` types. For example, a driver with hardware triggers walks `trigger->stages` and `stage->matches` itself after calling `session_trigger_get()`. The types listed as opaque above have no public definition, so accessing their fields is a compile error.

### Important Ownership & Pointer Rules
1. **Mandatory `sr_dev_driver` callbacks**: `libsigrok` validates every plugin driver with `sr_driver_sanity_check()`. You must provide non-NULL `name`, `longname`, `api_version >= 1`, `init`, `cleanup`, `scan`, `dev_list`, `dev_clear`, `config_set`, `config_list`, `dev_open`, `dev_close`, `dev_acquisition_start`, and `dev_acquisition_stop` (`config_get`, `config_channel_set`, and `config_commit` are optional).
2. **`sdi->priv` (`dev_inst_set_priv`)**: `std_dev_clear()` and `std_dev_clear_with_cb()` automatically `g_free()` the `priv` struct attached to `sdi` (and free `sdi->conn` when `inst_type` is `SR_INST_SERIAL`, `SR_INST_USB`, `SR_INST_SCPI`, or `SR_INST_MODBUS`). Your `clear_priv` callback should free only nested fields inside `devc`, never `devc` itself.
3. **`cg->priv` and `ch->priv`**: `dev_inst_free()` calls `g_free()` on `cg->priv` and `ch->priv`. Only store `NULL` or `g_malloc()`/`g_strdup()`-allocated memory in `cg->priv` and `ch->priv` — never string literals or stack pointers.
4. **Per-context driver pointer**: `libsigrok` copies `struct sr_dev_driver` callbacks into a per-`sr_context` slot so multiple `sr_context` instances remain isolated. Always use the `struct sr_dev_driver *di` passed into `init()`/`scan()` rather than comparing `dev_inst_get_driver(sdi)` against `&acme_driver_info`.
5. **Failed probes**: `dev_inst_free()` frees neither `sdi->priv` nor `sdi->conn`; only `std_dev_clear()` and `std_dev_clear_with_cb()` do. When `scan()` discards a device it has already set up, free those yourself:
   ```c
   sr_sdk_host->serial_free(serial);
   g_free(devc);	/* After freeing any nested fields. */
   sr_sdk_host->dev_inst_set_type(sdi, SR_INST_USER, NULL);
   sr_sdk_host->dev_inst_set_priv(sdi, NULL);
   sr_sdk_host->dev_inst_free(sdi);
   ```
6. **Returned lists**: The caller owns the results of `serial_find_usb()` (free with `g_slist_free_full(list, g_free)`) and `usb_find()` (pass each `struct sr_usb_dev_inst *` to a device instance or to `usb_free()`, then call `g_slist_free()`). Lists from `dev_inst_get_channels()`, `dev_inst_get_channel_groups()`, and `cg_get_channels()` belong to the host and must not be freed.
7. **Missing transports**: The host may be built without serial or USB support. The affected callbacks then return `NULL` or `SR_ERR_NA`, so check the results of calls like `ctx_libusb_get()` and `serial_new()`.
8. **Disabling short compatibility macros**: `<libsigrok/driver-sdk.h>` defines drop-in macros (`sr_err`..`sr_spew`, `STD_CONFIG_LIST`, `NO_OPTS`, `SERIAL_RDWR`, `SERIAL_RDONLY`, `SR_CHANNEL_SET_ENABLED`) by default. Define `SR_SDK_NO_COMPAT_MACROS` before including `<libsigrok/driver-sdk.h>` if you prefer using only `SR_SDK_*` / `sr_sdk_host->*` identifiers.

---

## 5. Optional `.manifest` Sidecar for Zero-`dlopen` Discovery

Drop-in `.so`/`.dylib`/`.dll` binaries work without any extra files (Tier 2 eager discovery). However, installing a lightweight `<driver-name>.manifest` INI sidecar alongside your shared library enables **Tier 1 zero-`dlopen` lazy discovery**: `libsigrok` indexes the driver in microseconds during `sr_init()` and only opens the shared library when the user selects the driver, queries its full capabilities, or attaches matching USB/SCPI hardware.

Example `acme-scope.manifest`:

```ini
[Driver]
Name=acme-scope
LongName=Acme Instruments Scope-8
Library=libsr_drv_acme_scope.so
ABIMajor=1
Version=1.0.0
Author=Acme Contributors
License=GPL-3.0-or-later
Classes=oscilloscope;logic-analyzer
ScanOptions=conn
Transports=usb
Features=continuous
USBMatches=1234:5678
```

Keep the manifest consistent with the driver's C code. Frontends see the manifest's `LongName`, `Classes`, and `ScanOptions` until the library gets loaded, and the driver's own values afterwards. A scan option that is only listed in the manifest is rejected once the driver is in use.

The library's file extension depends on the platform, so generate the manifest at build time if you support more than one (see the `CMakeLists.txt` in section 6).

### Supported `[Driver]` Manifest Keys
List values use `;` as separator (`GKeyFile` string lists):

- **Required**:
  - `Name`: Driver ID (`[a-z0-9-_]+`), matching `sr_dev_driver.name`.
  - `LongName`: Human-readable name shown in `sigrok-cli -L` and PulseView.
  - `Library`: Shared library filename (relative to the manifest directory) or absolute path. On Windows use `/` as the separator, since backslashes are escape characters in manifests.
  - `ABIMajor`: Must match `SR_PLUGIN_ABI_MAJOR` (`1`).
- **Optional**:
  - `Version`, `Author`, `License`: Metadata surfaced in `struct sr_driver_capabilities` if the C descriptor omits them.
  - `Classes`: Semicolon-separated device class slugs (`logic-analyzer`, `oscilloscope`, `multimeter`, `demo`, `sound-level-meter`, `thermometer`, `hygrometer`, `energy-meter`, `demodulator`, `power-supply`, `lcr-meter`, `electronic-load`, `scale`, `signal-generator`, `power-meter`, `multiplexer`, `delay-generator`, `frequency-counter`).
  - `ScanOptions`: Semicolon-separated `sr_key_info` config IDs (e.g. `conn`, `serialcomm`, `modbusaddr`, `force_detect`, `probe_names`).
  - `Transports`: `serial`, `usb`, `hid`, `scpi`, `tcp`, `modbus`, `bt` (or `bluetooth`).
  - `Features`: `continuous`, `frame-limit`, `hw-trigger`, `sw-trigger`, `firmware-req`, `hotplug`.
  - `USBMatches`: Hex `VID:PID` pairs (e.g. `3195:f190`), queried without `dlopen()` by `sr_drivers_find_by_usb()` and `sr_drivers_scan_usb()`.
  - `SCPIMatches`: Case-insensitive PCRE regex patterns (anchor prefixes with `^`, e.g. `^ACME,SCOPE-8,`) matched against `*IDN?` responses by `sr_drivers_find_by_scpi_idn()`. `GKeyFile` processes backslash escapes, so double every backslash of the regex: write `^ACME,DS\\d+` to match `^ACME,DS\d+`.

---

## 6. Building, Installing & Testing

### Recommended File Naming
Name your shared library `libsr_drv_<name>.so` (or `.dylib` / `.dll`), replacing hyphens with underscores if desired (both `libsr_drv_acme-scope.so` and `libsr_drv_acme_scope.so` are recognized by `sr_driver_resolve()`). Pass `-fvisibility=hidden` when compiling on GCC/Clang so `sr_plugin_query` is the sole exported symbol.

### Single-Command Build (Linux / macOS)

```bash
cc -shared -fPIC -O2 -Wall -Wextra -fvisibility=hidden \
   $(pkg-config --cflags libsigrok-driver) \
   acme_scope.c -o libsr_drv_acme_scope.so \
   $(pkg-config --libs libsigrok-driver)
```

On Linux add `-Wl,-z,defs` to reject undefined symbols (see section 4).

### Minimal `CMakeLists.txt`

```cmake
cmake_minimum_required(VERSION 3.16)
project(sr-drv-acme-scope C)

find_package(PkgConfig REQUIRED)
pkg_check_modules(SR_SDK REQUIRED IMPORTED_TARGET libsigrok-driver)
pkg_get_variable(SR_PLUGIN_DIR libsigrok-driver plugindir)

add_library(sr_drv_acme_scope MODULE acme_scope.c)
target_link_libraries(sr_drv_acme_scope PRIVATE PkgConfig::SR_SDK)
set_target_properties(sr_drv_acme_scope PROPERTIES
    C_VISIBILITY_PRESET hidden
    PREFIX "lib")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # Reject direct calls to libsigrok functions.
    target_link_options(sr_drv_acme_scope PRIVATE -Wl,-z,defs)
endif()

# Fill in the platform's library name, next to the built library.
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/acme-scope.manifest"
    INPUT "${CMAKE_CURRENT_SOURCE_DIR}/acme-scope.manifest.in")

install(TARGETS sr_drv_acme_scope LIBRARY DESTINATION "${SR_PLUGIN_DIR}")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/acme-scope.manifest"
    DESTINATION "${SR_PLUGIN_DIR}")
```

`acme-scope.manifest.in` is the manifest from section 5 with this `Library` line:

```ini
Library=$<TARGET_FILE_NAME:sr_drv_acme_scope>
```

### Plugin Search Paths & Precedence
`libsigrok` searches plugin locations in highest-to-lowest precedence order (higher-priority plugins override built-in or lower-priority drivers of the same name by default):

1. Explicit file path passed to `sr_plugin_load_file()` / `sr_driver_resolve()` (including `/path/to/bundle.so#subdriver-name` for multi-driver bundles). This also re-activates the drivers of a plugin that is already loaded but overridden
2. Programmatic directories added via `sr_plugin_add_search_path()`
3. `$SIGROK_DRIVER_PATH` (`:`-separated on Unix, `;`-separated on Windows)
4. User data directory: `$XDG_DATA_HOME/libsigrok/drivers/1/` (typically `~/.local/share/libsigrok/drivers/1/`)
5. System plugin directories: `${libdir}/libsigrok/drivers/1/` (on Windows `lib\libsigrok\drivers\1` below the directory that libsigrok is installed in) and `$XDG_DATA_DIRS/libsigrok/drivers/1/`
6. Built-in drivers compiled directly into `libsigrok`

Loading by file path is an API feature for frontends. `sigrok-cli -d` only accepts driver names, so use `SIGROK_DRIVER_PATH` there.

### USB Permissions (Linux)

`libsigrok`'s udev rules only cover the devices it knows. For other USB devices, ship a rule with your plugin that sets the same flag, and install it with a name that sorts before `61-libsigrok-*.rules`, for example `/etc/udev/rules.d/60-acme-scope.rules`:

```
ACTION=="add|change", ATTRS{idVendor}=="1234", ATTRS{idProduct}=="5678", ENV{ID_SIGROK}="1"
```

The access itself is granted by `61-libsigrok-uaccess.rules` or `61-libsigrok-plugdev.rules`, so one of these must be installed, too. Run `sudo udevadm control --reload` and reconnect the device to apply the rules.

### Testing Your Plugin

```bash
# Test directly from your build directory without installing
SIGROK_DRIVER_PATH="$PWD" sigrok-cli -d acme-scope --show
SIGROK_DRIVER_PATH="$PWD" sigrok-cli -d acme-scope -C D0,D1,D2,D3 --samples 16 -O bits

# Verify zero memory errors or leaks under Valgrind
G_SLICE=always-malloc SIGROK_DRIVER_PATH="$PWD" \
  valgrind --leak-check=full --show-leak-kinds=definite,indirect \
  sigrok-cli -d acme-scope --samples 32 -O null

# Temporarily bypass all external plugins for A/B comparison with a built-in driver
SIGROK_NO_PLUGINS=1 sigrok-cli -L
```

### Testing Without Hardware

Drivers which use the serial transport can be tested against a simulated device. Let a script listen on a TCP port and implement the device's protocol, then connect with the `tcp-raw` transport:

```bash
SIGROK_DRIVER_PATH="$PWD" sigrok-cli -d my-driver:conn=tcp-raw/127.0.0.1/5000 --scan
```

`scan()` has to accept a `conn` that isn't a local serial port for this to work. `tcp-raw` differs from a real port in some ways: blocking reads don't time out while the peer stays silent, `serial_flush()` doesn't discard received data, and line parameters are ignored.

---

## 7. Porting an In-Tree Driver

Most drivers can be ported without touching their protocol code. Since the host structs are opaque, the compiler finds the places that need changes.

| In-tree code | Plugin code |
|---|---|
| `#include <config.h>`, `#include "libsigrok-internal.h"` | `#include <libsigrok/driver-plugin.h>`, `#include <libsigrok/driver-sdk.h>` |
| `SR_REGISTER_DEV_DRIVER(info)` | `sr_plugin_query()` and `struct sr_plugin_descriptor` |
| `std_init`, `std_cleanup`, `std_dev_list`, ... | `sr_sdk_std_init`, `sr_sdk_std_cleanup`, `sr_sdk_std_dev_list`, ... |
| `std_dev_clear_with_callback()` | `sr_sdk_host->std_dev_clear_with_cb()` |
| `di->context`, `drvc->sr_ctx` | `drv_sr_ctx_get(di)` |
| `sdi = g_malloc0(...)`, `sdi->vendor = ...` | `dev_inst_new()`, `dev_inst_set_meta()` (copies its strings) |
| `sdi->inst_type = ...`, `sdi->conn = ...` | `dev_inst_set_type(sdi, type, conn)` |
| `sdi->priv`, `sdi->session`, `sdi->channels`, `sdi->connection_id` | `dev_inst_get_priv()`, `dev_inst_get_session()`, `dev_inst_get_channels()`, `dev_inst_get_connid()` |
| `sr_channel_new()`, `sr_channel_group_new()` | `channel_new()`, `cg_new()` |
| `sr_session_send()`, `std_session_send_df_*()` | `session_send()`, `send_df_*()` |
| `sr_session_fd_source_add()`, `sr_session_source_remove_internal()` | `source_add_fd()`, `source_remove()` |
| `sr_serial_dev_inst_new()`, `sr_serial_find_usb()` | `serial_new()`, `serial_find_usb()` |
| `serial_*()`, `sr_scpi_*()` | Same name without `sr_`, called through `sr_sdk_host` (but `sr_scpi_get_hw_id()` becomes `scpi_read_hw_id()`) |
| `ctx->libusb_ctx`, `usb->devhdl`, `usb->bus`, `usb->address` | `ctx_libusb_get()`, `usb_get_devhdl()`, `usb_get_bus_addr()` |
| `std_gvar_*()` | `gvar_*()` |
| Embedded `struct sr_sw_limits limits` | `struct sr_sw_limits *limits` from `sw_limits_new()`, freed in the `clear_priv` callback |

`HAVE_LIBUSB_1_0`, `HAVE_LIBSERIALPORT`, and other `config.h` macros aren't available. Make such libraries a requirement of your plugin's build, and handle hosts without them at runtime (see section 4).

If the built-in driver remains in `libsigrok`, the plugin can keep its name and override it. Use a different `longname` so that users can tell which one is active.

---

## 8. Troubleshooting

`sigrok-cli -l 4 -L` logs which plugins were skipped, and which ones override another driver. A plugin that adds a new driver isn't logged at this point. Use `sigrok-cli -l 4 -d <name> --scan` to see which library a driver with a manifest is loaded from.

| Symptom | Likely cause |
|---|---|
| The driver isn't listed by `sigrok-cli -L` | The directory isn't searched, `SIGROK_NO_PLUGINS` is set, or the application uses a `libsigrok` without plugin support (check `sigrok-cli --version`). |
| The built-in driver of the same name is used instead | The plugin was skipped, for example because the manifest's `Library` doesn't exist or `ABIMajor` doesn't match. This is only logged as a warning, so compare the `longname` in `-L`. |
| `Failed to initialize driver` | The manifest is valid, but the library failed to load. The preceding log message has the reason. There's no fallback to the built-in driver in this case. |
| `undefined symbol: sr_...` when loading | The plugin calls `libsigrok` directly (see section 4). |
| `Invalid option '...'` during a scan | The option isn't in the driver's `scanopts`, even if the manifest lists it. |
| `LIBUSB_ERROR_ACCESS` | Missing udev rule (see section 6). |
