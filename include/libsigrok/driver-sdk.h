/*
 * This file is part of the libsigrok project.
 *
 * Copyright (C) 2026 libsigrok contributors
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef LIBSIGROK_DRIVER_SDK_H
#define LIBSIGROK_DRIVER_SDK_H

#include <stdarg.h>
#include <stdint.h>
#include <stddef.h>
#include <glib.h>
#include <libsigrok/libsigrok.h>
#include <libsigrok/driver-plugin.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file
 *
 * ABI-stable out-of-tree hardware driver plugin SDK (opaque host handles +
 * versioned struct sr_host_api callback table).
 */

/** Hidden visibility for plugin-internal symbols (shared across .c files in one plugin). */
#ifndef SR_SDK_INTERNAL
#if !defined(_WIN32) && defined(__GNUC__) && (__GNUC__ >= 4)
#  define SR_SDK_INTERNAL __attribute__((visibility("hidden")))
#else
#  define SR_SDK_INTERNAL
#endif
#endif

/** Printf format checking attribute across GCC/Clang/MinGW. */
#ifndef SR_SDK_ATTR_PRINTF
#if defined(_WIN32) && defined(__GNUC__) && \
	(__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 4))
#  define SR_SDK_ATTR_PRINTF(fmt_pos, arg_pos) \
	__attribute__((__format__(__gnu_printf__, fmt_pos, arg_pos)))
#else
#  define SR_SDK_ATTR_PRINTF(fmt_pos, arg_pos) G_GNUC_PRINTF(fmt_pos, arg_pos)
#endif
#endif

/** Scan options query key passed to config_list(). */
#ifndef SR_CONF_SCAN_OPTIONS
#define SR_CONF_SCAN_OPTIONS 0x7FFF0000
#endif

/** Device/driver options query key passed to config_list(). */
#ifndef SR_CONF_DEVICE_OPTIONS
#define SR_CONF_DEVICE_OPTIONS 0x7FFF0001
#endif

/** Mask separating enum sr_configkey values from SR_CONF_{GET,SET,LIST} capability bits. */
#ifndef SR_CONF_MASK
#define SR_CONF_MASK 0x1fffffff
#endif

/** Bitmask values for the changes argument of sr_dev_driver.config_channel_set. */
enum sr_sdk_channel_changes {
	SR_SDK_CHANNEL_SET_ENABLED = (1 << 0),
};

/** Flags passed to sr_host_api.serial_open(). */
enum sr_sdk_serial_flags {
	SR_SDK_SERIAL_RDWR   = 1,
	SR_SDK_SERIAL_RDONLY = 2,
};

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif

#ifndef ARRAY_AND_SIZE
#define ARRAY_AND_SIZE(a) (a), ARRAY_SIZE(a)
#endif

#ifndef SR_RECEIVE_DATA_CALLBACK
#define SR_RECEIVE_DATA_CALLBACK(f) \
	((sr_receive_data_callback)(void (*)(void))(f))
#endif

#ifndef ALL_ZERO
#ifdef __clang__
#  define ALL_ZERO { }
#else
#  define ALL_ZERO { 0 }
#endif
#endif

/* Opaque transport and acquisition helper handles owned/managed by the host. */
struct sr_serial_dev_inst;
struct sr_usb_dev_inst;
struct sr_scpi_dev_inst;
struct sr_tcp_dev_inst;
struct sr_modbus_dev_inst;
struct soft_trigger_logic;
struct sr_sw_limits;
struct feed_queue_logic;
struct feed_queue_analog;

/**
 * Versioned host callback table passed to external driver plugins.
 *
 * Rules for ABI stability:
 *   - Never use conditional compilation (\#ifdef) inside this struct.
 *   - Append new function pointers ONLY at the end of the struct.
 *   - Increment SR_PLUGIN_ABI_MINOR when appending fields.
 *   - Never reorder or remove existing fields without incrementing
 *     SR_PLUGIN_ABI_MAJOR.
 */
struct sr_host_api {
	uint32_t struct_size;
	uint16_t abi_major;
	uint16_t abi_minor;

	/*--- Driver Context & Standard Helpers -----------------------------*/
	int (*std_init)(struct sr_dev_driver *di, struct sr_context *sr_ctx);
	int (*std_cleanup)(const struct sr_dev_driver *di);
	GSList *(*std_scan_complete)(struct sr_dev_driver *di, GSList *devices);
	GSList *(*std_dev_list)(const struct sr_dev_driver *di);
	int (*std_dev_clear)(const struct sr_dev_driver *di);
	int (*std_dev_clear_with_cb)(const struct sr_dev_driver *di,
			void (*clear_priv)(void *priv));
	int (*std_dummy_dev_open)(struct sr_dev_inst *sdi);
	int (*std_dummy_dev_close)(struct sr_dev_inst *sdi);
	int (*std_dummy_dev_acquisition_start)(const struct sr_dev_inst *sdi);
	int (*std_dummy_dev_acquisition_stop)(struct sr_dev_inst *sdi);
	struct sr_context *(*drv_sr_ctx_get)(const struct sr_dev_driver *di);
	int (*opts_config_list)(uint32_t key, GVariant **data,
			const struct sr_dev_inst *sdi,
			const struct sr_channel_group *cg,
			const uint32_t *scanopts, size_t scansize,
			const uint32_t *drvopts, size_t drvsize,
			const uint32_t *devopts, size_t devsize);

	/*--- Opaque Device Instance (sr_dev_inst) Accessors ----------------*/
	struct sr_dev_inst *(*dev_inst_new)(void);
	void (*dev_inst_free)(struct sr_dev_inst *sdi);
	void (*dev_inst_set_meta)(struct sr_dev_inst *sdi,
			const char *vendor, const char *model,
			const char *version, const char *serial_num,
			const char *conn_id);
	const char *(*dev_inst_get_vendor)(const struct sr_dev_inst *sdi);
	const char *(*dev_inst_get_model)(const struct sr_dev_inst *sdi);
	const char *(*dev_inst_get_version)(const struct sr_dev_inst *sdi);
	const char *(*dev_inst_get_sernum)(const struct sr_dev_inst *sdi);
	const char *(*dev_inst_get_connid)(const struct sr_dev_inst *sdi);
	void (*dev_inst_set_type)(struct sr_dev_inst *sdi,
			enum sr_dev_inst_type inst_type, void *conn);
	enum sr_dev_inst_type (*dev_inst_get_type)(const struct sr_dev_inst *sdi);
	void *(*dev_inst_get_conn)(const struct sr_dev_inst *sdi);
	void (*dev_inst_set_status)(struct sr_dev_inst *sdi,
			enum sr_dev_inst_status status);
	enum sr_dev_inst_status (*dev_inst_get_status)(const struct sr_dev_inst *sdi);
	void (*dev_inst_set_priv)(struct sr_dev_inst *sdi, void *priv);
	void *(*dev_inst_get_priv)(const struct sr_dev_inst *sdi);
	struct sr_dev_driver *(*dev_inst_get_driver)(const struct sr_dev_inst *sdi);
	struct sr_session *(*dev_inst_get_session)(const struct sr_dev_inst *sdi);
	GSList *(*dev_inst_get_channels)(const struct sr_dev_inst *sdi);
	GSList *(*dev_inst_get_channel_groups)(const struct sr_dev_inst *sdi);

	/*--- Opaque Channel & Channel Group Accessors ----------------------*/
	struct sr_channel_group *(*cg_new)(struct sr_dev_inst *sdi,
			const char *name, void *priv);
	void (*cg_add_channel)(struct sr_channel_group *cg,
			struct sr_channel *ch);
	const char *(*cg_get_name)(const struct sr_channel_group *cg);
	GSList *(*cg_get_channels)(const struct sr_channel_group *cg);
	void (*cg_set_priv)(struct sr_channel_group *cg, void *priv);
	void *(*cg_get_priv)(const struct sr_channel_group *cg);
	int (*std_cg_idx)(const struct sr_channel_group *cg,
			struct sr_channel_group *const *cgs, size_t n);
	struct sr_channel *(*channel_new)(struct sr_dev_inst *sdi, int index,
			int type, gboolean enabled, const char *name);
	const char *(*channel_get_name)(const struct sr_channel *ch);
	int (*channel_set_name)(struct sr_channel *ch, const char *name);
	gboolean (*channel_is_enabled)(const struct sr_channel *ch);
	void (*channel_set_enabled)(struct sr_channel *ch, gboolean enabled);
	int (*channel_get_index)(const struct sr_channel *ch);
	int (*channel_get_type)(const struct sr_channel *ch);
	void (*channel_set_priv)(struct sr_channel *ch, void *priv);
	void *(*channel_get_priv)(const struct sr_channel *ch);
	struct sr_dev_inst *(*channel_get_sdi)(const struct sr_channel *ch);
	struct sr_channel *(*next_enabled_channel)(const struct sr_dev_inst *sdi,
			struct sr_channel *cur_channel);

	/*--- Session, Datafeed, Triggers, Limits, Queues & Event Loop ------*/
	int (*session_send)(const struct sr_dev_inst *sdi,
			const struct sr_datafeed_packet *packet);
	int (*session_send_meta)(const struct sr_dev_inst *sdi,
			uint32_t key, GVariant *var);
	int (*send_df_header)(const struct sr_dev_inst *sdi);
	int (*send_df_end)(const struct sr_dev_inst *sdi);
	int (*send_df_trigger)(const struct sr_dev_inst *sdi);
	int (*send_df_frame_begin)(const struct sr_dev_inst *sdi);
	int (*send_df_frame_end)(const struct sr_dev_inst *sdi);
	int (*analog_init)(struct sr_datafeed_analog *analog,
			struct sr_analog_encoding *encoding,
			struct sr_analog_meaning *meaning,
			struct sr_analog_spec *spec, int digits);
	struct sr_trigger *(*session_trigger_get)(struct sr_session *session);
	int (*source_add_fd)(struct sr_session *session, void *key,
			gintptr fd, int events, int timeout_ms,
			sr_receive_data_callback cb, void *cb_data);
	int (*source_remove)(struct sr_session *session, void *key);
	int (*source_add_channel)(struct sr_session *session,
			GIOChannel *channel, int events, int timeout_ms,
			sr_receive_data_callback cb, void *cb_data);
	int (*source_remove_channel)(struct sr_session *session,
			GIOChannel *channel);
	int (*logic_channel_unitsize)(GSList *channels);
	struct soft_trigger_logic *(*soft_trigger_logic_new)(
			const struct sr_dev_inst *sdi,
			struct sr_trigger *trigger, int pre_trigger_samples);
	void (*soft_trigger_logic_free)(struct soft_trigger_logic *st);
	int (*soft_trigger_logic_check)(struct soft_trigger_logic *st,
			uint8_t *buf, int len, int *pre_trigger_samples);
	struct sr_sw_limits *(*sw_limits_new)(void);
	void (*sw_limits_free)(struct sr_sw_limits *limits);
	void (*sw_limits_init)(struct sr_sw_limits *limits);
	int (*sw_limits_config_get)(const struct sr_sw_limits *limits,
			uint32_t key, GVariant **data);
	int (*sw_limits_config_set)(struct sr_sw_limits *limits,
			uint32_t key, GVariant *data);
	void (*sw_limits_acquisition_start)(struct sr_sw_limits *limits);
	gboolean (*sw_limits_check)(struct sr_sw_limits *limits);
	void (*sw_limits_update_samples_read)(struct sr_sw_limits *limits,
			uint64_t samples_read);
	void (*sw_limits_update_frames_read)(struct sr_sw_limits *limits,
			uint64_t frames_read);
	struct feed_queue_logic *(*feed_queue_logic_alloc)(
			const struct sr_dev_inst *sdi,
			size_t sample_count, size_t unit_size);
	int (*feed_queue_logic_submit_one)(struct feed_queue_logic *q,
			const uint8_t *data, size_t repeat_count);
	int (*feed_queue_logic_submit_many)(struct feed_queue_logic *q,
			const uint8_t *data, size_t samples_count);
	int (*feed_queue_logic_flush)(struct feed_queue_logic *q);
	int (*feed_queue_logic_send_trigger)(struct feed_queue_logic *q);
	void (*feed_queue_logic_free)(struct feed_queue_logic *q);
	struct feed_queue_analog *(*feed_queue_analog_alloc)(
			const struct sr_dev_inst *sdi,
			size_t sample_count, int digits,
			struct sr_channel *ch);
	int (*feed_queue_analog_mq_unit)(struct feed_queue_analog *q,
			enum sr_mq mq, enum sr_mqflag mq_flag,
			enum sr_unit unit);
	int (*feed_queue_analog_scale_offset)(struct feed_queue_analog *q,
			const struct sr_rational *scale,
			const struct sr_rational *offset);
	int (*feed_queue_analog_submit_one)(struct feed_queue_analog *q,
			float data, size_t repeat_count);
	int (*feed_queue_analog_flush)(struct feed_queue_analog *q);
	void (*feed_queue_analog_free)(struct feed_queue_analog *q);

	/*--- Serial Transport Helpers --------------------------------------*/
	struct sr_serial_dev_inst *(*serial_new)(const char *port,
			const char *serialcomm);
	void (*serial_free)(struct sr_serial_dev_inst *serial);
	const char *(*serial_get_port)(const struct sr_serial_dev_inst *serial);
	const char *(*serial_get_serialcomm)(const struct sr_serial_dev_inst *serial);
	void *(*serial_get_sp_port)(const struct sr_serial_dev_inst *serial);
	int (*std_serial_dev_open)(struct sr_dev_inst *sdi);
	int (*std_serial_dev_close)(struct sr_dev_inst *sdi);
	int (*std_serial_dev_acquisition_stop)(struct sr_dev_inst *sdi);
	int (*serial_open)(struct sr_serial_dev_inst *serial, int flags);
	int (*serial_close)(struct sr_serial_dev_inst *serial);
	int (*serial_flush)(struct sr_serial_dev_inst *serial);
	int (*serial_drain)(struct sr_serial_dev_inst *serial);
	int (*serial_write_blocking)(struct sr_serial_dev_inst *serial,
			const void *buf, size_t count, unsigned int timeout_ms);
	int (*serial_write_nonblocking)(struct sr_serial_dev_inst *serial,
			const void *buf, size_t count);
	int (*serial_read_blocking)(struct sr_serial_dev_inst *serial,
			void *buf, size_t count, unsigned int timeout_ms);
	int (*serial_read_nonblocking)(struct sr_serial_dev_inst *serial,
			void *buf, size_t count);
	int (*serial_set_params)(struct sr_serial_dev_inst *serial,
			int baudrate, int bits, int parity, int stopbits,
			int flowcontrol, int rts, int dtr);
	int (*serial_set_paramstr)(struct sr_serial_dev_inst *serial,
			const char *paramstr);
	int (*serial_set_handshake)(struct sr_serial_dev_inst *serial,
			int rts, int dtr);
	int (*serial_readline)(struct sr_serial_dev_inst *serial,
			char **buf, int *buflen, gint64 timeout_ms);
	int (*serial_timeout)(struct sr_serial_dev_inst *port, int num_bytes);
	int (*serial_extract_options)(GSList *options,
			const char **serial_device, const char **serial_options);
	int (*serial_source_add)(struct sr_session *session,
			struct sr_serial_dev_inst *serial, int events,
			int timeout_ms, sr_receive_data_callback cb,
			void *cb_data);
	int (*serial_source_remove)(struct sr_session *session,
			struct sr_serial_dev_inst *serial);
	GSList *(*serial_find_usb)(uint16_t vid, uint16_t pid);

	/*--- USB, EZ-USB & Resource Helpers --------------------------------*/
	void *(*ctx_libusb_get)(struct sr_context *ctx);
	struct sr_usb_dev_inst *(*usb_new)(uint8_t bus, uint8_t address,
			void *devhdl);
	GSList *(*usb_find)(struct sr_context *ctx, const char *conn);
	int (*usb_open)(struct sr_context *ctx, struct sr_usb_dev_inst *usb);
	void (*usb_close)(struct sr_usb_dev_inst *usb);
	void (*usb_free)(struct sr_usb_dev_inst *usb);
	void *(*usb_get_devhdl)(const struct sr_usb_dev_inst *usb);
	void (*usb_set_devhdl)(struct sr_usb_dev_inst *usb, void *devhdl);
	void (*usb_get_bus_addr)(const struct sr_usb_dev_inst *usb,
			uint8_t *bus, uint8_t *addr);
	int (*usb_split_conn)(const char *conn, uint16_t *vid, uint16_t *pid,
			uint8_t *bus, uint8_t *addr);
	int (*usb_source_add)(struct sr_session *session,
			struct sr_context *ctx, int timeout_ms,
			sr_receive_data_callback cb, void *cb_data);
	int (*usb_source_remove)(struct sr_session *session,
			struct sr_context *ctx);
	int (*ezusb_reset)(void *devhdl, int set_clear);
	int (*ezusb_install_firmware)(struct sr_context *ctx, void *devhdl,
			const char *name);
	int (*ezusb_upload_firmware)(struct sr_context *ctx, void *dev,
			int configuration, const char *name);
	void *(*resource_load)(struct sr_context *ctx, int res_type,
			const char *name, size_t *size, size_t max_size);
	int (*resource_open)(struct sr_context *ctx, struct sr_resource *res,
			int res_type, const char *name);
	int (*resource_close)(struct sr_context *ctx, struct sr_resource *res);
	gssize (*resource_read)(struct sr_context *ctx,
			const struct sr_resource *res, void *buf, size_t count);

	/*--- SCPI & TCP Transport Helpers ----------------------------------*/
	GSList *(*scpi_scan)(struct sr_dev_driver *di, GSList *options,
			struct sr_dev_inst *(*probe_device)(
				struct sr_scpi_dev_inst *scpi));
	struct sr_scpi_dev_inst *(*scpi_new)(struct sr_dev_driver *di,
			const char *resource, const char *serialcomm);
	int (*scpi_open)(struct sr_scpi_dev_inst *scpi);
	int (*scpi_close)(struct sr_scpi_dev_inst *scpi);
	void (*scpi_free)(struct sr_scpi_dev_inst *scpi);
	int (*scpi_connection_id)(struct sr_scpi_dev_inst *scpi,
			char **connection_id);
	int (*scpi_source_add)(struct sr_session *session,
			struct sr_scpi_dev_inst *scpi, int events,
			int timeout_ms, sr_receive_data_callback cb,
			void *cb_data);
	int (*scpi_source_remove)(struct sr_session *session,
			struct sr_scpi_dev_inst *scpi);
	int (*scpi_send_variadic)(struct sr_scpi_dev_inst *scpi,
			const char *format, va_list args);
	int (*scpi_send)(struct sr_scpi_dev_inst *scpi,
			const char *format, ...) SR_SDK_ATTR_PRINTF(2, 3);
	int (*scpi_read_begin)(struct sr_scpi_dev_inst *scpi);
	int (*scpi_read_data)(struct sr_scpi_dev_inst *scpi,
			char *buf, int maxlen);
	int (*scpi_write_data)(struct sr_scpi_dev_inst *scpi,
			char *buf, int len);
	int (*scpi_read_complete)(struct sr_scpi_dev_inst *scpi);
	int (*scpi_get_string)(struct sr_scpi_dev_inst *scpi,
			const char *command, char **scpi_response);
	int (*scpi_get_bool)(struct sr_scpi_dev_inst *scpi,
			const char *command, gboolean *scpi_response);
	int (*scpi_get_int)(struct sr_scpi_dev_inst *scpi,
			const char *command, int *scpi_response);
	int (*scpi_get_float)(struct sr_scpi_dev_inst *scpi,
			const char *command, float *scpi_response);
	int (*scpi_get_double)(struct sr_scpi_dev_inst *scpi,
			const char *command, double *scpi_response);
	int (*scpi_get_opc)(struct sr_scpi_dev_inst *scpi);
	int (*scpi_get_data)(struct sr_scpi_dev_inst *scpi,
			const char *command, GString **scpi_response);
	int (*scpi_get_block)(struct sr_scpi_dev_inst *scpi,
			const char *command, GByteArray **scpi_response);
	int (*scpi_read_hw_id)(struct sr_scpi_dev_inst *scpi,
			char **manufacturer, char **model,
			char **serial_number, char **firmware_version);
	struct sr_tcp_dev_inst *(*tcp_new)(const char *host_addr,
			const char *tcp_port);
	void (*tcp_free)(struct sr_tcp_dev_inst *tcp);
	int (*tcp_connect)(struct sr_tcp_dev_inst *tcp);
	int (*tcp_disconnect)(struct sr_tcp_dev_inst *tcp);
	int (*tcp_write_bytes)(struct sr_tcp_dev_inst *tcp,
			const uint8_t *data, size_t dlen);
	int (*tcp_read_bytes)(struct sr_tcp_dev_inst *tcp,
			uint8_t *data, size_t dlen, gboolean nonblocking);
	int (*tcp_source_add)(struct sr_session *session,
			struct sr_tcp_dev_inst *tcp, int events,
			int timeout_ms, sr_receive_data_callback cb,
			void *cb_data);
	int (*tcp_source_remove)(struct sr_session *session,
			struct sr_tcp_dev_inst *tcp);

	/*--- Logging, GVariant Config Helpers & Utilities ------------------*/
	int (*logv)(int loglevel, const char *prefix,
			const char *format, va_list args);
	int (*log)(int loglevel, const char *prefix,
			const char *format, ...) SR_SDK_ATTR_PRINTF(3, 4);
	GVariant *(*gvar_samplerates)(const uint64_t *rates, size_t count);
	GVariant *(*gvar_samplerates_steps)(const uint64_t *rates, size_t count);
	GVariant *(*gvar_min_max_step)(double min, double max, double step);
	GVariant *(*gvar_min_max_step_array)(const double a[3]);
	GVariant *(*gvar_min_max_step_thresholds)(double min, double max,
			double step);
	GVariant *(*gvar_tuple_u64)(uint64_t low, uint64_t high);
	GVariant *(*gvar_tuple_double)(double low, double high);
	GVariant *(*gvar_tuple_array)(const uint64_t (*tuples)[2], size_t count);
	GVariant *(*gvar_tuple_rational)(const struct sr_rational *r,
			size_t count);
	GVariant *(*gvar_thresholds)(const double (*thresholds)[2],
			size_t count);
	GVariant *(*gvar_array_i32)(const int32_t *vals, size_t count);
	GVariant *(*gvar_array_u32)(const uint32_t *vals, size_t count);
	GVariant *(*gvar_array_u64)(const uint64_t *vals, size_t count);
	GVariant *(*gvar_array_str)(const char *const *strs, size_t count);
	int (*std_str_idx)(GVariant *data, const char *const *strs, size_t n);
	int (*std_str_idx_s)(const char *s, const char *const *strs, size_t n);
	int (*std_u64_idx)(GVariant *data, const uint64_t *vals, size_t n);
	int (*std_u8_idx)(GVariant *data, const uint8_t *vals, size_t n);
	int (*std_u64_tuple_idx)(GVariant *data,
			const uint64_t (*tuples)[2], size_t n);
	int (*std_double_tuple_idx)(GVariant *data,
			const double (*tuples)[2], size_t n);
	void (*rational_set)(struct sr_rational *r, int64_t p, uint64_t q);
	uint16_t (*crc16)(uint16_t crc, const uint8_t *buffer, int len);
	const char *(*strerror)(int error_code);
	const char *(*strerror_name)(int error_code);
};

/*--- Plugin-Side Host Pointer & Convenience Wrappers -----------------------*/

/**
 * Module-private host vtable pointer shared across all translation units of
 * an external driver plugin. Instantiate once per plugin via
 * SR_SDK_DECLARE_HOST().
 */
extern SR_SDK_INTERNAL const struct sr_host_api *sr_sdk_host;

/** Define the plugin-local sr_sdk_host pointer in one .c file of the plugin. */
#define SR_SDK_DECLARE_HOST() \
	SR_SDK_INTERNAL const struct sr_host_api *sr_sdk_host = NULL

/**
 * Validate and bind the host callback table in sr_plugin_descriptor.module_onload.
 */
static inline int sr_sdk_bind_host(const struct sr_host_api *host)
{
	if (!host || host->abi_major != SR_PLUGIN_ABI_MAJOR ||
#if SR_PLUGIN_ABI_MINOR > 0
	    host->abi_minor < SR_PLUGIN_ABI_MINOR ||
#endif
	    host->struct_size < sizeof(struct sr_host_api))
		return SR_ERR;

	sr_sdk_host = host;

	return SR_OK;
}

static inline int sr_sdk_std_init(struct sr_dev_driver *di,
		struct sr_context *sr_ctx)
{
	return sr_sdk_host ? sr_sdk_host->std_init(di, sr_ctx) : SR_ERR_BUG;
}

static inline int sr_sdk_std_cleanup(const struct sr_dev_driver *di)
{
	return sr_sdk_host ? sr_sdk_host->std_cleanup(di) : SR_ERR_BUG;
}

static inline GSList *sr_sdk_std_scan_complete(struct sr_dev_driver *di,
		GSList *devices)
{
	return sr_sdk_host ? sr_sdk_host->std_scan_complete(di, devices) : NULL;
}

static inline GSList *sr_sdk_std_dev_list(const struct sr_dev_driver *di)
{
	return sr_sdk_host ? sr_sdk_host->std_dev_list(di) : NULL;
}

static inline int sr_sdk_std_dev_clear(const struct sr_dev_driver *di)
{
	return sr_sdk_host ? sr_sdk_host->std_dev_clear(di) : SR_ERR_BUG;
}

static inline int sr_sdk_std_dummy_dev_open(struct sr_dev_inst *sdi)
{
	return sr_sdk_host ? sr_sdk_host->std_dummy_dev_open(sdi) : SR_ERR_BUG;
}

static inline int sr_sdk_std_dummy_dev_close(struct sr_dev_inst *sdi)
{
	return sr_sdk_host ? sr_sdk_host->std_dummy_dev_close(sdi) : SR_ERR_BUG;
}

static inline int sr_sdk_std_dummy_dev_acquisition_start(
		const struct sr_dev_inst *sdi)
{
	return sr_sdk_host ?
		sr_sdk_host->std_dummy_dev_acquisition_start(sdi) : SR_ERR_BUG;
}

static inline int sr_sdk_std_dummy_dev_acquisition_stop(struct sr_dev_inst *sdi)
{
	return sr_sdk_host ?
		sr_sdk_host->std_dummy_dev_acquisition_stop(sdi) : SR_ERR_BUG;
}

static inline int sr_sdk_std_serial_dev_open(struct sr_dev_inst *sdi)
{
	return sr_sdk_host ? sr_sdk_host->std_serial_dev_open(sdi) : SR_ERR_BUG;
}

static inline int sr_sdk_std_serial_dev_close(struct sr_dev_inst *sdi)
{
	return sr_sdk_host ? sr_sdk_host->std_serial_dev_close(sdi) : SR_ERR_BUG;
}

static inline int sr_sdk_std_serial_dev_acquisition_stop(
		struct sr_dev_inst *sdi)
{
	return sr_sdk_host ?
		sr_sdk_host->std_serial_dev_acquisition_stop(sdi) : SR_ERR_BUG;
}

/** Sentinel array representing an empty option set for SR_SDK_STD_CONFIG_LIST. */
static const uint32_t sr_sdk_no_opts_[1] G_GNUC_UNUSED = { 0 };
#define SR_SDK_NO_OPTS sr_sdk_no_opts_

#define SR_SDK_OPTS_PAIR_(a) \
	(((const void *)(a) == (const void *)sr_sdk_no_opts_) ? \
		(const uint32_t *)NULL : (a)), \
	(((const void *)(a) == (const void *)sr_sdk_no_opts_) ? \
		(size_t)0 : ARRAY_SIZE(a))

#define SR_SDK_STD_CONFIG_LIST(key, data, sdi, cg, scanopts, drvopts, devopts) \
	((sr_sdk_host) ? sr_sdk_host->opts_config_list((key), (data), (sdi), (cg), \
		SR_SDK_OPTS_PAIR_(scanopts), \
		SR_SDK_OPTS_PAIR_(drvopts), \
		SR_SDK_OPTS_PAIR_(devopts)) : SR_ERR_BUG)

#if !defined(LIBSIGROK_LIBSIGROK_INTERNAL_H) && !defined(SR_SDK_NO_COMPAT_MACROS)

#define SR_CHANNEL_SET_ENABLED SR_SDK_CHANNEL_SET_ENABLED
#define SERIAL_RDWR            SR_SDK_SERIAL_RDWR
#define SERIAL_RDONLY          SR_SDK_SERIAL_RDONLY
#define NO_OPTS                SR_SDK_NO_OPTS

#define STD_CONFIG_LIST(key, data, sdi, cg, scanopts, drvopts, devopts) \
	SR_SDK_STD_CONFIG_LIST(key, data, sdi, cg, scanopts, drvopts, devopts)

#define sr_spew(...) \
	((sr_sdk_host) ? sr_sdk_host->log(SR_LOG_SPEW, LOG_PREFIX, __VA_ARGS__) : SR_ERR_BUG)
#define sr_dbg(...) \
	((sr_sdk_host) ? sr_sdk_host->log(SR_LOG_DBG,  LOG_PREFIX, __VA_ARGS__) : SR_ERR_BUG)
#define sr_info(...) \
	((sr_sdk_host) ? sr_sdk_host->log(SR_LOG_INFO, LOG_PREFIX, __VA_ARGS__) : SR_ERR_BUG)
#define sr_warn(...) \
	((sr_sdk_host) ? sr_sdk_host->log(SR_LOG_WARN, LOG_PREFIX, __VA_ARGS__) : SR_ERR_BUG)
#define sr_err(...) \
	((sr_sdk_host) ? sr_sdk_host->log(SR_LOG_ERR,  LOG_PREFIX, __VA_ARGS__) : SR_ERR_BUG)

#endif /* !LIBSIGROK_LIBSIGROK_INTERNAL_H && !SR_SDK_NO_COMPAT_MACROS */

#ifdef __cplusplus
}
#endif

#endif
