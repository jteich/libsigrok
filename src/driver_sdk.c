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

#include <config.h>
#include <stdarg.h>
#include <string.h>
#include <glib.h>
#include <libsigrok/libsigrok.h>
#include "libsigrok-internal.h"
#include "scpi.h"
#include <libsigrok/driver-sdk.h>

/** @cond PRIVATE */
#define LOG_PREFIX "driver-sdk"

/*--- Driver Context & Standard Helpers -----------------------------------*/

static int sdk_std_init(struct sr_dev_driver *di, struct sr_context *sr_ctx)
{
	if (di && di->context && di->cleanup) {
		di->cleanup(di);
		di->context = NULL;
	}

	return std_init(di, sr_ctx);
}

static int sdk_std_cleanup(const struct sr_dev_driver *di)
{
	if (!di)
		return SR_ERR_ARG;

	return std_cleanup(di);
}

static GSList *sdk_std_scan_complete(struct sr_dev_driver *di, GSList *devices)
{
	if (!di || !di->context)
		return NULL;

	return std_scan_complete(di, devices);
}

static GSList *sdk_std_dev_list(const struct sr_dev_driver *di)
{
	if (!di || !di->context)
		return NULL;

	return std_dev_list(di);
}

static int sdk_std_dev_clear(const struct sr_dev_driver *di)
{
	if (!di || !di->context)
		return SR_ERR_ARG;

	return std_dev_clear(di);
}

static int sdk_std_dev_clear_with_cb(const struct sr_dev_driver *di,
		void (*clear_priv)(void *priv))
{
	if (!di || !di->context)
		return SR_ERR_ARG;

	return std_dev_clear_with_callback(di, clear_priv);
}

static int sdk_std_dummy_dev_open(struct sr_dev_inst *sdi)
{
	return std_dummy_dev_open(sdi);
}

static int sdk_std_dummy_dev_close(struct sr_dev_inst *sdi)
{
	return std_dummy_dev_close(sdi);
}

static int sdk_std_dummy_dev_acquisition_start(const struct sr_dev_inst *sdi)
{
	return std_dummy_dev_acquisition_start(sdi);
}

static int sdk_std_dummy_dev_acquisition_stop(struct sr_dev_inst *sdi)
{
	return std_dummy_dev_acquisition_stop(sdi);
}

static struct sr_context *sdk_drv_sr_ctx_get(const struct sr_dev_driver *di)
{
	struct drv_context *drvc;

	if (!di || !di->context)
		return NULL;

	drvc = di->context;

	return drvc->sr_ctx;
}

static int sdk_opts_config_list(uint32_t key, GVariant **data,
		const struct sr_dev_inst *sdi,
		const struct sr_channel_group *cg,
		const uint32_t *scanopts, size_t scansize,
		const uint32_t *drvopts, size_t drvsize,
		const uint32_t *devopts, size_t devsize)
{
	const uint32_t *eff_scanopts, *eff_drvopts, *eff_devopts;
	size_t eff_scansize, eff_drvsize, eff_devsize;

	if (!data)
		return SR_ERR_ARG;

	if (key == SR_CONF_DEVICE_OPTIONS && sdi && cg && !sdi->driver)
		return SR_ERR_ARG;

	eff_scanopts = (!scanopts || scansize == 0) ? NO_OPTS : scanopts;
	eff_scansize = (!scanopts || scansize == 0) ? 0 : scansize;
	eff_drvopts = (!drvopts || drvsize == 0) ? NO_OPTS : drvopts;
	eff_drvsize = (!drvopts || drvsize == 0) ? 0 : drvsize;
	eff_devopts = (!devopts || devsize == 0) ? NO_OPTS : devopts;
	eff_devsize = (!devopts || devsize == 0) ? 0 : devsize;

	return std_opts_config_list(key, data, sdi, cg,
		eff_scanopts, eff_scansize,
		eff_drvopts, eff_drvsize,
		eff_devopts, eff_devsize);
}

/*--- Opaque Device Instance (sr_dev_inst) Accessors ----------------------*/

static struct sr_dev_inst *sdk_dev_inst_new(void)
{
	struct sr_dev_inst *sdi;

	sdi = g_malloc0(sizeof(*sdi));
	sdi->status = SR_ST_INACTIVE;
	sdi->inst_type = SR_INST_USER;

	return sdi;
}

static void sdk_dev_inst_free(struct sr_dev_inst *sdi)
{
	sr_dev_inst_free(sdi);
}

static void sdk_dev_inst_set_meta(struct sr_dev_inst *sdi,
		const char *vendor, const char *model,
		const char *version, const char *serial_num,
		const char *conn_id)
{
	char *new_vendor, *new_model, *new_version, *new_serial, *new_conn_id;

	if (!sdi)
		return;

	/* Duplicate before freeing so self-referential updates remain valid. */
	new_vendor = g_strdup(vendor);
	new_model = g_strdup(model);
	new_version = g_strdup(version);
	new_serial = g_strdup(serial_num);
	new_conn_id = g_strdup(conn_id);

	g_free(sdi->vendor);
	g_free(sdi->model);
	g_free(sdi->version);
	g_free(sdi->serial_num);
	g_free(sdi->connection_id);

	sdi->vendor = new_vendor;
	sdi->model = new_model;
	sdi->version = new_version;
	sdi->serial_num = new_serial;
	sdi->connection_id = new_conn_id;
}

static const char *sdk_dev_inst_get_vendor(const struct sr_dev_inst *sdi)
{
	return sdi ? sdi->vendor : NULL;
}

static const char *sdk_dev_inst_get_model(const struct sr_dev_inst *sdi)
{
	return sdi ? sdi->model : NULL;
}

static const char *sdk_dev_inst_get_version(const struct sr_dev_inst *sdi)
{
	return sdi ? sdi->version : NULL;
}

static const char *sdk_dev_inst_get_sernum(const struct sr_dev_inst *sdi)
{
	return sdi ? sdi->serial_num : NULL;
}

static const char *sdk_dev_inst_get_connid(const struct sr_dev_inst *sdi)
{
	return sdi ? sdi->connection_id : NULL;
}

static void sdk_dev_inst_set_type(struct sr_dev_inst *sdi,
		enum sr_dev_inst_type inst_type, void *conn)
{
	if (!sdi)
		return;

	sdi->inst_type = inst_type;
	sdi->conn = conn;
}

static enum sr_dev_inst_type sdk_dev_inst_get_type(
		const struct sr_dev_inst *sdi)
{
	return sdi ? (enum sr_dev_inst_type)sdi->inst_type : SR_INST_USER;
}

static void *sdk_dev_inst_get_conn(const struct sr_dev_inst *sdi)
{
	return sdi ? sdi->conn : NULL;
}

static void sdk_dev_inst_set_status(struct sr_dev_inst *sdi,
		enum sr_dev_inst_status status)
{
	if (!sdi)
		return;

	sdi->status = status;
}

static enum sr_dev_inst_status sdk_dev_inst_get_status(
		const struct sr_dev_inst *sdi)
{
	return sdi ? (enum sr_dev_inst_status)sdi->status : SR_ST_NOT_FOUND;
}

static void sdk_dev_inst_set_priv(struct sr_dev_inst *sdi, void *priv)
{
	if (!sdi)
		return;

	sdi->priv = priv;
}

static void *sdk_dev_inst_get_priv(const struct sr_dev_inst *sdi)
{
	return sdi ? sdi->priv : NULL;
}

static struct sr_dev_driver *sdk_dev_inst_get_driver(
		const struct sr_dev_inst *sdi)
{
	return sdi ? sdi->driver : NULL;
}

static struct sr_session *sdk_dev_inst_get_session(
		const struct sr_dev_inst *sdi)
{
	return sdi ? sdi->session : NULL;
}

static GSList *sdk_dev_inst_get_channels(const struct sr_dev_inst *sdi)
{
	return sdi ? sdi->channels : NULL;
}

static GSList *sdk_dev_inst_get_channel_groups(const struct sr_dev_inst *sdi)
{
	return sdi ? sdi->channel_groups : NULL;
}

/*--- Opaque Channel & Channel Group Accessors ----------------------------*/

static struct sr_channel_group *sdk_cg_new(struct sr_dev_inst *sdi,
		const char *name, void *priv)
{
	return sr_channel_group_new(sdi, name, priv);
}

static void sdk_cg_add_channel(struct sr_channel_group *cg,
		struct sr_channel *ch)
{
	if (!cg || !ch)
		return;

	cg->channels = g_slist_append(cg->channels, ch);
}

static const char *sdk_cg_get_name(const struct sr_channel_group *cg)
{
	return cg ? cg->name : NULL;
}

static GSList *sdk_cg_get_channels(const struct sr_channel_group *cg)
{
	return cg ? cg->channels : NULL;
}

static void sdk_cg_set_priv(struct sr_channel_group *cg, void *priv)
{
	if (!cg)
		return;

	cg->priv = priv;
}

static void *sdk_cg_get_priv(const struct sr_channel_group *cg)
{
	return cg ? cg->priv : NULL;
}

static int sdk_std_cg_idx(const struct sr_channel_group *cg,
		struct sr_channel_group *const *cgs, size_t n)
{
	if (!cg || !cgs || n == 0)
		return -1;

	return std_cg_idx(cg, (struct sr_channel_group **)cgs, (unsigned int)n);
}

static struct sr_channel *sdk_channel_new(struct sr_dev_inst *sdi,
		int index, int type, gboolean enabled, const char *name)
{
	if (!sdi)
		return NULL;

	return sr_channel_new(sdi, index, type, enabled, name);
}

static const char *sdk_channel_get_name(const struct sr_channel *ch)
{
	return ch ? ch->name : NULL;
}

static int sdk_channel_set_name(struct sr_channel *ch, const char *name)
{
	return sr_dev_channel_name_set(ch, name);
}

static gboolean sdk_channel_is_enabled(const struct sr_channel *ch)
{
	return ch ? ch->enabled : FALSE;
}

static void sdk_channel_set_enabled(struct sr_channel *ch, gboolean enabled)
{
	if (!ch)
		return;

	ch->enabled = enabled;
}

static int sdk_channel_get_index(const struct sr_channel *ch)
{
	return ch ? ch->index : -1;
}

static int sdk_channel_get_type(const struct sr_channel *ch)
{
	return ch ? ch->type : -1;
}

static void sdk_channel_set_priv(struct sr_channel *ch, void *priv)
{
	if (!ch)
		return;

	ch->priv = priv;
}

static void *sdk_channel_get_priv(const struct sr_channel *ch)
{
	return ch ? ch->priv : NULL;
}

static struct sr_dev_inst *sdk_channel_get_sdi(const struct sr_channel *ch)
{
	return ch ? ch->sdi : NULL;
}

static struct sr_channel *sdk_next_enabled_channel(
		const struct sr_dev_inst *sdi, struct sr_channel *cur_channel)
{
	if (!sdi || !sdi->channels)
		return NULL;

	return sr_next_enabled_channel(sdi, cur_channel);
}

/*--- Session, Datafeed, Triggers, Limits, Queues & Event Loop ------------*/

static int sdk_session_send(const struct sr_dev_inst *sdi,
		const struct sr_datafeed_packet *packet)
{
	return sr_session_send(sdi, packet);
}

static int sdk_session_send_meta(const struct sr_dev_inst *sdi,
		uint32_t key, GVariant *var)
{
	if (!sdi || !var)
		return SR_ERR_ARG;

	return sr_session_send_meta(sdi, key, var);
}

static int sdk_send_df_header(const struct sr_dev_inst *sdi)
{
	return std_session_send_df_header(sdi);
}

static int sdk_send_df_end(const struct sr_dev_inst *sdi)
{
	return std_session_send_df_end(sdi);
}

static int sdk_send_df_trigger(const struct sr_dev_inst *sdi)
{
	return std_session_send_df_trigger(sdi);
}

static int sdk_send_df_frame_begin(const struct sr_dev_inst *sdi)
{
	return std_session_send_df_frame_begin(sdi);
}

static int sdk_send_df_frame_end(const struct sr_dev_inst *sdi)
{
	return std_session_send_df_frame_end(sdi);
}

static int sdk_analog_init(struct sr_datafeed_analog *analog,
		struct sr_analog_encoding *encoding,
		struct sr_analog_meaning *meaning,
		struct sr_analog_spec *spec, int digits)
{
	if (!analog || !encoding || !meaning || !spec)
		return SR_ERR_ARG;

	return sr_analog_init(analog, encoding, meaning, spec, digits);
}

static struct sr_trigger *sdk_session_trigger_get(struct sr_session *session)
{
	return sr_session_trigger_get(session);
}

static int sdk_source_add_fd(struct sr_session *session, void *key,
		gintptr fd, int events, int timeout_ms,
		sr_receive_data_callback cb, void *cb_data)
{
	if (!session || !cb)
		return SR_ERR_ARG;
	if (fd < 0 && timeout_ms < 0)
		return SR_ERR_ARG;

	return sr_session_fd_source_add(session, key, fd, events,
		timeout_ms, cb, cb_data);
}

static int sdk_source_remove(struct sr_session *session, void *key)
{
	if (!session)
		return SR_ERR_ARG;

	return sr_session_source_remove_internal(session, key);
}

static int sdk_source_add_channel(struct sr_session *session,
		GIOChannel *channel, int events, int timeout_ms,
		sr_receive_data_callback cb, void *cb_data)
{
	if (!session || !cb)
		return SR_ERR_ARG;

	return sr_session_source_add_channel(session, channel, events,
		timeout_ms, cb, cb_data);
}

static int sdk_source_remove_channel(struct sr_session *session,
		GIOChannel *channel)
{
	if (!session)
		return SR_ERR_ARG;

	return sr_session_source_remove_channel(session, channel);
}

static int sdk_logic_channel_unitsize(GSList *channels)
{
	return logic_channel_unitsize(channels);
}

static struct soft_trigger_logic *sdk_soft_trigger_logic_new(
		const struct sr_dev_inst *sdi, struct sr_trigger *trigger,
		int pre_trigger_samples)
{
	if (!sdi || !trigger)
		return NULL;

	return soft_trigger_logic_new(sdi, trigger, pre_trigger_samples);
}

static void sdk_soft_trigger_logic_free(struct soft_trigger_logic *st)
{
	if (!st)
		return;

	soft_trigger_logic_free(st);
}

static int sdk_soft_trigger_logic_check(struct soft_trigger_logic *st,
		uint8_t *buf, int len, int *pre_trigger_samples)
{
	if (!st || !buf || len < 0)
		return SR_ERR_ARG;

	return soft_trigger_logic_check(st, buf, len, pre_trigger_samples);
}

static struct sr_sw_limits *sdk_sw_limits_new(void)
{
	struct sr_sw_limits *limits;

	limits = g_malloc0(sizeof(*limits));
	sr_sw_limits_init(limits);

	return limits;
}

static void sdk_sw_limits_free(struct sr_sw_limits *limits)
{
	g_free(limits);
}

static void sdk_sw_limits_init(struct sr_sw_limits *limits)
{
	if (!limits)
		return;

	sr_sw_limits_init(limits);
}

static int sdk_sw_limits_config_get(const struct sr_sw_limits *limits,
		uint32_t key, GVariant **data)
{
	if (!limits || !data)
		return SR_ERR_ARG;

	return sr_sw_limits_config_get(limits, key, data);
}

static int sdk_sw_limits_config_set(struct sr_sw_limits *limits,
		uint32_t key, GVariant *data)
{
	if (!limits || !data)
		return SR_ERR_ARG;

	return sr_sw_limits_config_set(limits, key, data);
}

static void sdk_sw_limits_acquisition_start(struct sr_sw_limits *limits)
{
	if (!limits)
		return;

	sr_sw_limits_acquisition_start(limits);
}

static gboolean sdk_sw_limits_check(struct sr_sw_limits *limits)
{
	if (!limits)
		return FALSE;

	return sr_sw_limits_check(limits);
}

static void sdk_sw_limits_update_samples_read(struct sr_sw_limits *limits,
		uint64_t samples_read)
{
	if (!limits)
		return;

	sr_sw_limits_update_samples_read(limits, samples_read);
}

static void sdk_sw_limits_update_frames_read(struct sr_sw_limits *limits,
		uint64_t frames_read)
{
	if (!limits)
		return;

	sr_sw_limits_update_frames_read(limits, frames_read);
}

static struct feed_queue_logic *sdk_feed_queue_logic_alloc(
		const struct sr_dev_inst *sdi,
		size_t sample_count, size_t unit_size)
{
	if (!sdi || sample_count == 0 || unit_size == 0)
		return NULL;

	return feed_queue_logic_alloc(sdi, sample_count, unit_size);
}

static int sdk_feed_queue_logic_submit_one(struct feed_queue_logic *q,
		const uint8_t *data, size_t repeat_count)
{
	if (!q || !data)
		return SR_ERR_ARG;

	return feed_queue_logic_submit_one(q, data, repeat_count);
}

static int sdk_feed_queue_logic_submit_many(struct feed_queue_logic *q,
		const uint8_t *data, size_t samples_count)
{
	if (!q || (!data && samples_count > 0))
		return SR_ERR_ARG;

	return feed_queue_logic_submit_many(q, data, samples_count);
}

static int sdk_feed_queue_logic_flush(struct feed_queue_logic *q)
{
	if (!q)
		return SR_ERR_ARG;

	return feed_queue_logic_flush(q);
}

static int sdk_feed_queue_logic_send_trigger(struct feed_queue_logic *q)
{
	if (!q)
		return SR_ERR_ARG;

	return feed_queue_logic_send_trigger(q);
}

static void sdk_feed_queue_logic_free(struct feed_queue_logic *q)
{
	if (!q)
		return;

	feed_queue_logic_free(q);
}

static struct feed_queue_analog *sdk_feed_queue_analog_alloc(
		const struct sr_dev_inst *sdi, size_t sample_count,
		int digits, struct sr_channel *ch)
{
	if (!sdi || !ch || sample_count == 0)
		return NULL;

	return feed_queue_analog_alloc(sdi, sample_count, digits, ch);
}

static int sdk_feed_queue_analog_mq_unit(struct feed_queue_analog *q,
		enum sr_mq mq, enum sr_mqflag mq_flag, enum sr_unit unit)
{
	if (!q)
		return SR_ERR_ARG;

	return feed_queue_analog_mq_unit(q, mq, mq_flag, unit);
}

static int sdk_feed_queue_analog_scale_offset(struct feed_queue_analog *q,
		const struct sr_rational *scale,
		const struct sr_rational *offset)
{
	if (!q || !scale || !offset)
		return SR_ERR_ARG;

	return feed_queue_analog_scale_offset(q, scale, offset);
}

static int sdk_feed_queue_analog_submit_one(struct feed_queue_analog *q,
		float data, size_t repeat_count)
{
	if (!q)
		return SR_ERR_ARG;

	return feed_queue_analog_submit_one(q, data, repeat_count);
}

static int sdk_feed_queue_analog_flush(struct feed_queue_analog *q)
{
	if (!q)
		return SR_ERR_ARG;

	return feed_queue_analog_flush(q);
}

static void sdk_feed_queue_analog_free(struct feed_queue_analog *q)
{
	if (!q)
		return;

	feed_queue_analog_free(q);
}

/*--- Serial Transport Helpers --------------------------------------------*/

static struct sr_serial_dev_inst *sdk_serial_new(const char *port,
		const char *serialcomm)
{
#ifdef HAVE_SERIAL_COMM
	if (!port || !*port)
		return NULL;

	return sr_serial_dev_inst_new(port, serialcomm);
#else
	(void)port;
	(void)serialcomm;
	return NULL;
#endif
}

static void sdk_serial_free(struct sr_serial_dev_inst *serial)
{
#ifdef HAVE_SERIAL_COMM
	sr_serial_dev_inst_free(serial);
#else
	(void)serial;
#endif
}

static const char *sdk_serial_get_port(const struct sr_serial_dev_inst *serial)
{
#ifdef HAVE_SERIAL_COMM
	return serial ? serial->port : NULL;
#else
	(void)serial;
	return NULL;
#endif
}

static const char *sdk_serial_get_serialcomm(
		const struct sr_serial_dev_inst *serial)
{
#ifdef HAVE_SERIAL_COMM
	return serial ? serial->serialcomm : NULL;
#else
	(void)serial;
	return NULL;
#endif
}

static void *sdk_serial_get_sp_port(const struct sr_serial_dev_inst *serial)
{
#if defined(HAVE_SERIAL_COMM) && defined(HAVE_LIBSERIALPORT)
	return serial ? serial->sp_data : NULL;
#else
	(void)serial;
	return NULL;
#endif
}

static int sdk_std_serial_dev_open(struct sr_dev_inst *sdi)
{
#ifdef HAVE_SERIAL_COMM
	return std_serial_dev_open(sdi);
#else
	(void)sdi;
	return SR_ERR_NA;
#endif
}

static int sdk_std_serial_dev_close(struct sr_dev_inst *sdi)
{
#ifdef HAVE_SERIAL_COMM
	return std_serial_dev_close(sdi);
#else
	(void)sdi;
	return SR_ERR_NA;
#endif
}

static int sdk_std_serial_dev_acquisition_stop(struct sr_dev_inst *sdi)
{
#ifdef HAVE_SERIAL_COMM
	if (!sdi || !sdi->driver)
		return SR_ERR_ARG;

	return std_serial_dev_acquisition_stop(sdi);
#else
	(void)sdi;
	return SR_ERR_NA;
#endif
}

static int sdk_serial_open(struct sr_serial_dev_inst *serial, int flags)
{
#ifdef HAVE_SERIAL_COMM
	return serial_open(serial, flags);
#else
	(void)serial;
	(void)flags;
	return SR_ERR_NA;
#endif
}

static int sdk_serial_close(struct sr_serial_dev_inst *serial)
{
#ifdef HAVE_SERIAL_COMM
	return serial_close(serial);
#else
	(void)serial;
	return SR_ERR_NA;
#endif
}

static int sdk_serial_flush(struct sr_serial_dev_inst *serial)
{
#ifdef HAVE_SERIAL_COMM
	return serial_flush(serial);
#else
	(void)serial;
	return SR_ERR_NA;
#endif
}

static int sdk_serial_drain(struct sr_serial_dev_inst *serial)
{
#ifdef HAVE_SERIAL_COMM
	return serial_drain(serial);
#else
	(void)serial;
	return SR_ERR_NA;
#endif
}

static int sdk_serial_write_blocking(struct sr_serial_dev_inst *serial,
		const void *buf, size_t count, unsigned int timeout_ms)
{
#ifdef HAVE_SERIAL_COMM
	return serial_write_blocking(serial, buf, count, timeout_ms);
#else
	(void)serial;
	(void)buf;
	(void)count;
	(void)timeout_ms;
	return SR_ERR_NA;
#endif
}

static int sdk_serial_write_nonblocking(struct sr_serial_dev_inst *serial,
		const void *buf, size_t count)
{
#ifdef HAVE_SERIAL_COMM
	return serial_write_nonblocking(serial, buf, count);
#else
	(void)serial;
	(void)buf;
	(void)count;
	return SR_ERR_NA;
#endif
}

static int sdk_serial_read_blocking(struct sr_serial_dev_inst *serial,
		void *buf, size_t count, unsigned int timeout_ms)
{
#ifdef HAVE_SERIAL_COMM
	return serial_read_blocking(serial, buf, count, timeout_ms);
#else
	(void)serial;
	(void)buf;
	(void)count;
	(void)timeout_ms;
	return SR_ERR_NA;
#endif
}

static int sdk_serial_read_nonblocking(struct sr_serial_dev_inst *serial,
		void *buf, size_t count)
{
#ifdef HAVE_SERIAL_COMM
	return serial_read_nonblocking(serial, buf, count);
#else
	(void)serial;
	(void)buf;
	(void)count;
	return SR_ERR_NA;
#endif
}

static int sdk_serial_set_params(struct sr_serial_dev_inst *serial,
		int baudrate, int bits, int parity, int stopbits,
		int flowcontrol, int rts, int dtr)
{
#ifdef HAVE_SERIAL_COMM
	return serial_set_params(serial, baudrate, bits, parity,
		stopbits, flowcontrol, rts, dtr);
#else
	(void)serial;
	(void)baudrate;
	(void)bits;
	(void)parity;
	(void)stopbits;
	(void)flowcontrol;
	(void)rts;
	(void)dtr;
	return SR_ERR_NA;
#endif
}

static int sdk_serial_set_paramstr(struct sr_serial_dev_inst *serial,
		const char *paramstr)
{
#ifdef HAVE_SERIAL_COMM
	return serial_set_paramstr(serial, paramstr);
#else
	(void)serial;
	(void)paramstr;
	return SR_ERR_NA;
#endif
}

static int sdk_serial_set_handshake(struct sr_serial_dev_inst *serial,
		int rts, int dtr)
{
#ifdef HAVE_SERIAL_COMM
	return serial_set_handshake(serial, rts, dtr);
#else
	(void)serial;
	(void)rts;
	(void)dtr;
	return SR_ERR_NA;
#endif
}

static int sdk_serial_readline(struct sr_serial_dev_inst *serial,
		char **buf, int *buflen, gint64 timeout_ms)
{
#ifdef HAVE_SERIAL_COMM
	return serial_readline(serial, buf, buflen, timeout_ms);
#else
	(void)serial;
	(void)buf;
	(void)buflen;
	(void)timeout_ms;
	return SR_ERR_NA;
#endif
}

static int sdk_serial_timeout(struct sr_serial_dev_inst *port, int num_bytes)
{
#ifdef HAVE_SERIAL_COMM
	if (!port)
		return SR_ERR_ARG;

	return serial_timeout(port, num_bytes);
#else
	(void)port;
	(void)num_bytes;
	return SR_ERR_NA;
#endif
}

static int sdk_serial_extract_options(GSList *options,
		const char **serial_device, const char **serial_options)
{
	return sr_serial_extract_options(options, serial_device, serial_options);
}

static int sdk_serial_source_add(struct sr_session *session,
		struct sr_serial_dev_inst *serial, int events,
		int timeout_ms, sr_receive_data_callback cb, void *cb_data)
{
#ifdef HAVE_SERIAL_COMM
	if (!session || !serial || !cb)
		return SR_ERR_ARG;

	return serial_source_add(session, serial, events, timeout_ms,
		cb, cb_data);
#else
	(void)session;
	(void)serial;
	(void)events;
	(void)timeout_ms;
	(void)cb;
	(void)cb_data;
	return SR_ERR_NA;
#endif
}

static int sdk_serial_source_remove(struct sr_session *session,
		struct sr_serial_dev_inst *serial)
{
#ifdef HAVE_SERIAL_COMM
	if (!session || !serial)
		return SR_ERR_ARG;

	return serial_source_remove(session, serial);
#else
	(void)session;
	(void)serial;
	return SR_ERR_NA;
#endif
}

static GSList *sdk_serial_find_usb(uint16_t vid, uint16_t pid)
{
#ifdef HAVE_SERIAL_COMM
	return sr_serial_find_usb(vid, pid);
#else
	(void)vid;
	(void)pid;
	return NULL;
#endif
}

/*--- USB, EZ-USB & Resource Helpers --------------------------------------*/

static void *sdk_ctx_libusb_get(struct sr_context *ctx)
{
#ifdef HAVE_LIBUSB_1_0
	return ctx ? ctx->libusb_ctx : NULL;
#else
	(void)ctx;
	return NULL;
#endif
}

static struct sr_usb_dev_inst *sdk_usb_new(uint8_t bus, uint8_t address,
		void *devhdl)
{
#ifdef HAVE_LIBUSB_1_0
	return sr_usb_dev_inst_new(bus, address,
		(struct libusb_device_handle *)devhdl);
#else
	(void)bus;
	(void)address;
	(void)devhdl;
	return NULL;
#endif
}

static GSList *sdk_usb_find(struct sr_context *ctx, const char *conn)
{
#ifdef HAVE_LIBUSB_1_0
	if (!ctx || !ctx->libusb_ctx || !conn)
		return NULL;

	return sr_usb_find(ctx->libusb_ctx, conn);
#else
	(void)ctx;
	(void)conn;
	return NULL;
#endif
}

static int sdk_usb_open(struct sr_context *ctx, struct sr_usb_dev_inst *usb)
{
#ifdef HAVE_LIBUSB_1_0
	if (!ctx || !ctx->libusb_ctx || !usb)
		return SR_ERR_ARG;

	return sr_usb_open(ctx->libusb_ctx, usb);
#else
	(void)ctx;
	(void)usb;
	return SR_ERR_NA;
#endif
}

static void sdk_usb_close(struct sr_usb_dev_inst *usb)
{
#ifdef HAVE_LIBUSB_1_0
	if (!usb || !usb->devhdl)
		return;

	sr_usb_close(usb);
#else
	(void)usb;
#endif
}

static void sdk_usb_free(struct sr_usb_dev_inst *usb)
{
#ifdef HAVE_LIBUSB_1_0
	sr_usb_dev_inst_free(usb);
#else
	(void)usb;
#endif
}

static void *sdk_usb_get_devhdl(const struct sr_usb_dev_inst *usb)
{
#ifdef HAVE_LIBUSB_1_0
	return usb ? usb->devhdl : NULL;
#else
	(void)usb;
	return NULL;
#endif
}

static void sdk_usb_set_devhdl(struct sr_usb_dev_inst *usb, void *devhdl)
{
#ifdef HAVE_LIBUSB_1_0
	if (!usb)
		return;

	usb->devhdl = (struct libusb_device_handle *)devhdl;
#else
	(void)usb;
	(void)devhdl;
#endif
}

static void sdk_usb_get_bus_addr(const struct sr_usb_dev_inst *usb,
		uint8_t *bus, uint8_t *addr)
{
#ifdef HAVE_LIBUSB_1_0
	if (!usb) {
		if (bus)
			*bus = 0;
		if (addr)
			*addr = 0;
		return;
	}
	if (bus)
		*bus = usb->bus;
	if (addr)
		*addr = usb->address;
#else
	(void)usb;
	if (bus)
		*bus = 0;
	if (addr)
		*addr = 0;
#endif
}

static int sdk_usb_split_conn(const char *conn, uint16_t *vid, uint16_t *pid,
		uint8_t *bus, uint8_t *addr)
{
#ifdef HAVE_LIBUSB_1_0
	if (!conn)
		return SR_ERR_ARG;

	return sr_usb_split_conn(conn, vid, pid, bus, addr);
#else
	(void)conn;
	(void)vid;
	(void)pid;
	(void)bus;
	(void)addr;
	return SR_ERR_NA;
#endif
}

static int sdk_usb_source_add(struct sr_session *session,
		struct sr_context *ctx, int timeout_ms,
		sr_receive_data_callback cb, void *cb_data)
{
#ifdef HAVE_LIBUSB_1_0
	if (!session || !ctx || !ctx->libusb_ctx || !cb)
		return SR_ERR_ARG;

	return usb_source_add(session, ctx, timeout_ms, cb, cb_data);
#else
	(void)session;
	(void)ctx;
	(void)timeout_ms;
	(void)cb;
	(void)cb_data;
	return SR_ERR_NA;
#endif
}

static int sdk_usb_source_remove(struct sr_session *session,
		struct sr_context *ctx)
{
#ifdef HAVE_LIBUSB_1_0
	if (!session || !ctx || !ctx->libusb_ctx)
		return SR_ERR_ARG;

	return usb_source_remove(session, ctx);
#else
	(void)session;
	(void)ctx;
	return SR_ERR_NA;
#endif
}

static int sdk_ezusb_reset(void *devhdl, int set_clear)
{
#ifdef HAVE_LIBUSB_1_0
	if (!devhdl)
		return SR_ERR_ARG;

	return ezusb_reset((struct libusb_device_handle *)devhdl, set_clear);
#else
	(void)devhdl;
	(void)set_clear;
	return SR_ERR_NA;
#endif
}

static int sdk_ezusb_install_firmware(struct sr_context *ctx, void *devhdl,
		const char *name)
{
#ifdef HAVE_LIBUSB_1_0
	if (!ctx || !devhdl || !name)
		return SR_ERR_ARG;

	return ezusb_install_firmware(ctx,
		(libusb_device_handle *)devhdl, name);
#else
	(void)ctx;
	(void)devhdl;
	(void)name;
	return SR_ERR_NA;
#endif
}

static int sdk_ezusb_upload_firmware(struct sr_context *ctx, void *dev,
		int configuration, const char *name)
{
#ifdef HAVE_LIBUSB_1_0
	if (!ctx || !dev || !name)
		return SR_ERR_ARG;

	return ezusb_upload_firmware(ctx, (libusb_device *)dev,
		configuration, name);
#else
	(void)ctx;
	(void)dev;
	(void)configuration;
	(void)name;
	return SR_ERR_NA;
#endif
}

static void *sdk_resource_load(struct sr_context *ctx, int res_type,
		const char *name, size_t *size, size_t max_size)
{
	if (!ctx || !name || !size)
		return NULL;

	return sr_resource_load(ctx, res_type, name, size, max_size);
}

static int sdk_resource_open(struct sr_context *ctx, struct sr_resource *res,
		int res_type, const char *name)
{
	if (!ctx || !res || !name)
		return SR_ERR_ARG;

	return sr_resource_open(ctx, res, res_type, name);
}

static int sdk_resource_close(struct sr_context *ctx, struct sr_resource *res)
{
	if (!ctx || !res)
		return SR_ERR_ARG;

	return sr_resource_close(ctx, res);
}

static gssize sdk_resource_read(struct sr_context *ctx,
		const struct sr_resource *res, void *buf, size_t count)
{
	if (!ctx || !res || !buf)
		return SR_ERR_ARG;

	return sr_resource_read(ctx, res, buf, count);
}

/*--- SCPI & TCP Transport Helpers ----------------------------------------*/

static GSList *sdk_scpi_scan(struct sr_dev_driver *di, GSList *options,
		struct sr_dev_inst *(*probe_device)(struct sr_scpi_dev_inst *scpi))
{
	if (!di || !di->context || !probe_device)
		return NULL;

	return sr_scpi_scan((struct drv_context *)di->context, options,
		probe_device);
}

static struct sr_scpi_dev_inst *sdk_scpi_new(struct sr_dev_driver *di,
		const char *resource, const char *serialcomm)
{
	if (!di || !di->context || !resource)
		return NULL;

	return scpi_dev_inst_new((struct drv_context *)di->context,
		resource, serialcomm);
}

static int sdk_scpi_open(struct sr_scpi_dev_inst *scpi)
{
	if (!scpi || !scpi->open)
		return SR_ERR_ARG;

	return sr_scpi_open(scpi);
}

static int sdk_scpi_close(struct sr_scpi_dev_inst *scpi)
{
	if (!scpi || !scpi->close)
		return SR_ERR_ARG;

	return sr_scpi_close(scpi);
}

static void sdk_scpi_free(struct sr_scpi_dev_inst *scpi)
{
	sr_scpi_free(scpi);
}

static int sdk_scpi_connection_id(struct sr_scpi_dev_inst *scpi,
		char **connection_id)
{
	if (!scpi || !scpi->connection_id || !connection_id)
		return SR_ERR_ARG;

	return sr_scpi_connection_id(scpi, connection_id);
}

static int sdk_scpi_source_add(struct sr_session *session,
		struct sr_scpi_dev_inst *scpi, int events, int timeout_ms,
		sr_receive_data_callback cb, void *cb_data)
{
	if (!session || !scpi || !scpi->source_add || !cb)
		return SR_ERR_ARG;

	return sr_scpi_source_add(session, scpi, events, timeout_ms,
		cb, cb_data);
}

static int sdk_scpi_source_remove(struct sr_session *session,
		struct sr_scpi_dev_inst *scpi)
{
	if (!session || !scpi || !scpi->source_remove)
		return SR_ERR_ARG;

	return sr_scpi_source_remove(session, scpi);
}

static int sdk_scpi_send_variadic(struct sr_scpi_dev_inst *scpi,
		const char *format, va_list args)
{
	if (!scpi || !scpi->send || !format)
		return SR_ERR_ARG;

	return sr_scpi_send_variadic(scpi, format, args);
}

static int sdk_scpi_send(struct sr_scpi_dev_inst *scpi,
		const char *format, ...)
{
	va_list args;
	int ret;

	if (!scpi || !scpi->send || !format)
		return SR_ERR_ARG;

	va_start(args, format);
	ret = sr_scpi_send_variadic(scpi, format, args);
	va_end(args);

	return ret;
}

static int sdk_scpi_read_begin(struct sr_scpi_dev_inst *scpi)
{
	if (!scpi || !scpi->read_begin)
		return SR_ERR_ARG;

	return sr_scpi_read_begin(scpi);
}

static int sdk_scpi_read_data(struct sr_scpi_dev_inst *scpi,
		char *buf, int maxlen)
{
	if (!scpi || !scpi->read_data || !buf || maxlen < 0)
		return SR_ERR_ARG;

	return sr_scpi_read_data(scpi, buf, maxlen);
}

static int sdk_scpi_write_data(struct sr_scpi_dev_inst *scpi,
		char *buf, int len)
{
	if (!scpi || !scpi->write_data || !buf || len < 0)
		return SR_ERR_ARG;

	return sr_scpi_write_data(scpi, buf, len);
}

static int sdk_scpi_read_complete(struct sr_scpi_dev_inst *scpi)
{
	if (!scpi || !scpi->read_complete)
		return SR_ERR_ARG;

	return sr_scpi_read_complete(scpi);
}

static int sdk_scpi_get_string(struct sr_scpi_dev_inst *scpi,
		const char *command, char **scpi_response)
{
	if (!scpi || !scpi_response)
		return SR_ERR_ARG;

	return sr_scpi_get_string(scpi, command, scpi_response);
}

static int sdk_scpi_get_bool(struct sr_scpi_dev_inst *scpi,
		const char *command, gboolean *scpi_response)
{
	if (!scpi || !scpi_response)
		return SR_ERR_ARG;

	return sr_scpi_get_bool(scpi, command, scpi_response);
}

static int sdk_scpi_get_int(struct sr_scpi_dev_inst *scpi,
		const char *command, int *scpi_response)
{
	if (!scpi || !scpi_response)
		return SR_ERR_ARG;

	return sr_scpi_get_int(scpi, command, scpi_response);
}

static int sdk_scpi_get_float(struct sr_scpi_dev_inst *scpi,
		const char *command, float *scpi_response)
{
	if (!scpi || !scpi_response)
		return SR_ERR_ARG;

	return sr_scpi_get_float(scpi, command, scpi_response);
}

static int sdk_scpi_get_double(struct sr_scpi_dev_inst *scpi,
		const char *command, double *scpi_response)
{
	if (!scpi || !scpi_response)
		return SR_ERR_ARG;

	return sr_scpi_get_double(scpi, command, scpi_response);
}

static int sdk_scpi_get_opc(struct sr_scpi_dev_inst *scpi)
{
	if (!scpi)
		return SR_ERR_ARG;

	return sr_scpi_get_opc(scpi);
}

static int sdk_scpi_get_data(struct sr_scpi_dev_inst *scpi,
		const char *command, GString **scpi_response)
{
	if (!scpi || !scpi_response)
		return SR_ERR_ARG;

	return sr_scpi_get_data(scpi, command, scpi_response);
}

static int sdk_scpi_get_block(struct sr_scpi_dev_inst *scpi,
		const char *command, GByteArray **scpi_response)
{
	if (!scpi || !scpi_response)
		return SR_ERR_ARG;

	return sr_scpi_get_block(scpi, command, scpi_response);
}

static int sdk_scpi_read_hw_id(struct sr_scpi_dev_inst *scpi,
		char **manufacturer, char **model,
		char **serial_number, char **firmware_version)
{
	struct sr_scpi_hw_info *hw_info;
	int ret;

	if (manufacturer)
		*manufacturer = NULL;
	if (model)
		*model = NULL;
	if (serial_number)
		*serial_number = NULL;
	if (firmware_version)
		*firmware_version = NULL;

	if (!scpi)
		return SR_ERR_ARG;

	hw_info = NULL;
	ret = sr_scpi_get_hw_id(scpi, &hw_info);
	if (ret != SR_OK || !hw_info) {
		sr_scpi_hw_info_free(hw_info);
		return (ret != SR_OK) ? ret : SR_ERR;
	}

	if (manufacturer)
		*manufacturer = g_strdup(hw_info->manufacturer);
	if (model)
		*model = g_strdup(hw_info->model);
	if (serial_number)
		*serial_number = g_strdup(hw_info->serial_number);
	if (firmware_version)
		*firmware_version = g_strdup(hw_info->firmware_version);

	sr_scpi_hw_info_free(hw_info);

	return SR_OK;
}

static struct sr_tcp_dev_inst *sdk_tcp_new(const char *host_addr,
		const char *tcp_port)
{
	return sr_tcp_dev_inst_new(host_addr, tcp_port);
}

static void sdk_tcp_free(struct sr_tcp_dev_inst *tcp)
{
	sr_tcp_dev_inst_free(tcp);
}

static int sdk_tcp_connect(struct sr_tcp_dev_inst *tcp)
{
	return sr_tcp_connect(tcp);
}

static int sdk_tcp_disconnect(struct sr_tcp_dev_inst *tcp)
{
	return sr_tcp_disconnect(tcp);
}

static int sdk_tcp_write_bytes(struct sr_tcp_dev_inst *tcp,
		const uint8_t *data, size_t dlen)
{
	return sr_tcp_write_bytes(tcp, data, dlen);
}

static int sdk_tcp_read_bytes(struct sr_tcp_dev_inst *tcp,
		uint8_t *data, size_t dlen, gboolean nonblocking)
{
	return sr_tcp_read_bytes(tcp, data, dlen, nonblocking);
}

static int sdk_tcp_source_add(struct sr_session *session,
		struct sr_tcp_dev_inst *tcp, int events, int timeout_ms,
		sr_receive_data_callback cb, void *cb_data)
{
	if (!session || !tcp || !cb)
		return SR_ERR_ARG;

	return sr_tcp_source_add(session, tcp, events, timeout_ms, cb, cb_data);
}

static int sdk_tcp_source_remove(struct sr_session *session,
		struct sr_tcp_dev_inst *tcp)
{
	if (!session || !tcp)
		return SR_ERR_ARG;

	return sr_tcp_source_remove(session, tcp);
}

/*--- Logging, GVariant Config Helpers & Utilities ------------------------*/

static int sdk_logv(int loglevel, const char *prefix,
		const char *format, va_list args)
{
	char *msg;
	int ret;

	if (!format || loglevel < SR_LOG_NONE || loglevel > sr_log_loglevel_get())
		return SR_OK;

	msg = g_strdup_vprintf(format, args);
	if (!msg)
		return SR_ERR_MALLOC;

	if (prefix && *prefix)
		ret = sr_log(loglevel, "%s: %s", prefix, msg);
	else
		ret = sr_log(loglevel, "%s", msg);

	g_free(msg);

	return ret;
}

static int sdk_log(int loglevel, const char *prefix, const char *format, ...)
{
	va_list args;
	int ret;

	if (!format || loglevel < SR_LOG_NONE || loglevel > sr_log_loglevel_get())
		return SR_OK;

	va_start(args, format);
	ret = sdk_logv(loglevel, prefix, format, args);
	va_end(args);

	return ret;
}

static GVariant *sdk_gvar_samplerates(const uint64_t *rates, size_t count)
{
	return std_gvar_samplerates(rates, (unsigned int)count);
}

static GVariant *sdk_gvar_samplerates_steps(const uint64_t *rates, size_t count)
{
	return std_gvar_samplerates_steps(rates, (unsigned int)count);
}

static GVariant *sdk_gvar_min_max_step(double min, double max, double step)
{
	return std_gvar_min_max_step(min, max, step);
}

static GVariant *sdk_gvar_min_max_step_array(const double a[3])
{
	if (!a)
		return NULL;

	return std_gvar_min_max_step_array(a);
}

static GVariant *sdk_gvar_min_max_step_thresholds(double min, double max,
		double step)
{
	return std_gvar_min_max_step_thresholds(min, max, step);
}

static GVariant *sdk_gvar_tuple_u64(uint64_t low, uint64_t high)
{
	return std_gvar_tuple_u64(low, high);
}

static GVariant *sdk_gvar_tuple_double(double low, double high)
{
	return std_gvar_tuple_double(low, high);
}

static GVariant *sdk_gvar_tuple_array(const uint64_t (*tuples)[2], size_t count)
{
	return std_gvar_tuple_array(tuples, (unsigned int)count);
}

static GVariant *sdk_gvar_tuple_rational(const struct sr_rational *r,
		size_t count)
{
	return std_gvar_tuple_rational(r, (unsigned int)count);
}

static GVariant *sdk_gvar_thresholds(const double (*thresholds)[2],
		size_t count)
{
	return std_gvar_thresholds(thresholds, (unsigned int)count);
}

static GVariant *sdk_gvar_array_i32(const int32_t *vals, size_t count)
{
	return std_gvar_array_i32(vals, (unsigned int)count);
}

static GVariant *sdk_gvar_array_u32(const uint32_t *vals, size_t count)
{
	return std_gvar_array_u32(vals, (unsigned int)count);
}

static GVariant *sdk_gvar_array_u64(const uint64_t *vals, size_t count)
{
	return std_gvar_array_u64(vals, (unsigned int)count);
}

static GVariant *sdk_gvar_array_str(const char *const *strs, size_t count)
{
	return std_gvar_array_str((const char **)strs, (unsigned int)count);
}

static int sdk_std_str_idx(GVariant *data, const char *const *strs, size_t n)
{
	if (!data || !strs || n == 0)
		return -1;

	return std_str_idx(data, (const char **)strs, (unsigned int)n);
}

static int sdk_std_str_idx_s(const char *s, const char *const *strs, size_t n)
{
	if (!s || !strs || n == 0)
		return -1;

	return std_str_idx_s(s, (const char **)strs, (unsigned int)n);
}

static int sdk_std_u64_idx(GVariant *data, const uint64_t *vals, size_t n)
{
	if (!data || !vals || n == 0)
		return -1;

	return std_u64_idx(data, vals, (unsigned int)n);
}

static int sdk_std_u8_idx(GVariant *data, const uint8_t *vals, size_t n)
{
	if (!data || !vals || n == 0)
		return -1;

	return std_u8_idx(data, vals, (unsigned int)n);
}

static int sdk_std_u64_tuple_idx(GVariant *data,
		const uint64_t (*tuples)[2], size_t n)
{
	if (!data || !tuples || n == 0)
		return -1;

	return std_u64_tuple_idx(data, tuples, (unsigned int)n);
}

static int sdk_std_double_tuple_idx(GVariant *data,
		const double (*tuples)[2], size_t n)
{
	if (!data || !tuples || n == 0)
		return -1;

	return std_double_tuple_idx(data, tuples, (unsigned int)n);
}

static void sdk_rational_set(struct sr_rational *r, int64_t p, uint64_t q)
{
	if (!r)
		return;

	sr_rational_set(r, p, q);
}

static uint16_t sdk_crc16(uint16_t crc, const uint8_t *buffer, int len)
{
	if (!buffer || len < 0)
		return crc;

	return sr_crc16(crc, buffer, len);
}

static const char *sdk_strerror(int error_code)
{
	return sr_strerror(error_code);
}

static const char *sdk_strerror_name(int error_code)
{
	return sr_strerror_name(error_code);
}

static const struct sr_host_api sr_host_vtable = {
	sizeof(struct sr_host_api),
	SR_PLUGIN_ABI_MAJOR,
	SR_PLUGIN_ABI_MINOR,

	/* Driver Context & Standard Helpers */
	sdk_std_init,
	sdk_std_cleanup,
	sdk_std_scan_complete,
	sdk_std_dev_list,
	sdk_std_dev_clear,
	sdk_std_dev_clear_with_cb,
	sdk_std_dummy_dev_open,
	sdk_std_dummy_dev_close,
	sdk_std_dummy_dev_acquisition_start,
	sdk_std_dummy_dev_acquisition_stop,
	sdk_drv_sr_ctx_get,
	sdk_opts_config_list,

	/* Opaque Device Instance Accessors */
	sdk_dev_inst_new,
	sdk_dev_inst_free,
	sdk_dev_inst_set_meta,
	sdk_dev_inst_get_vendor,
	sdk_dev_inst_get_model,
	sdk_dev_inst_get_version,
	sdk_dev_inst_get_sernum,
	sdk_dev_inst_get_connid,
	sdk_dev_inst_set_type,
	sdk_dev_inst_get_type,
	sdk_dev_inst_get_conn,
	sdk_dev_inst_set_status,
	sdk_dev_inst_get_status,
	sdk_dev_inst_set_priv,
	sdk_dev_inst_get_priv,
	sdk_dev_inst_get_driver,
	sdk_dev_inst_get_session,
	sdk_dev_inst_get_channels,
	sdk_dev_inst_get_channel_groups,

	/* Opaque Channel & Channel Group Accessors */
	sdk_cg_new,
	sdk_cg_add_channel,
	sdk_cg_get_name,
	sdk_cg_get_channels,
	sdk_cg_set_priv,
	sdk_cg_get_priv,
	sdk_std_cg_idx,
	sdk_channel_new,
	sdk_channel_get_name,
	sdk_channel_set_name,
	sdk_channel_is_enabled,
	sdk_channel_set_enabled,
	sdk_channel_get_index,
	sdk_channel_get_type,
	sdk_channel_set_priv,
	sdk_channel_get_priv,
	sdk_channel_get_sdi,
	sdk_next_enabled_channel,

	/* Session, Datafeed, Triggers, Limits, Queues & Event Loop */
	sdk_session_send,
	sdk_session_send_meta,
	sdk_send_df_header,
	sdk_send_df_end,
	sdk_send_df_trigger,
	sdk_send_df_frame_begin,
	sdk_send_df_frame_end,
	sdk_analog_init,
	sdk_session_trigger_get,
	sdk_source_add_fd,
	sdk_source_remove,
	sdk_source_add_channel,
	sdk_source_remove_channel,
	sdk_logic_channel_unitsize,
	sdk_soft_trigger_logic_new,
	sdk_soft_trigger_logic_free,
	sdk_soft_trigger_logic_check,
	sdk_sw_limits_new,
	sdk_sw_limits_free,
	sdk_sw_limits_init,
	sdk_sw_limits_config_get,
	sdk_sw_limits_config_set,
	sdk_sw_limits_acquisition_start,
	sdk_sw_limits_check,
	sdk_sw_limits_update_samples_read,
	sdk_sw_limits_update_frames_read,
	sdk_feed_queue_logic_alloc,
	sdk_feed_queue_logic_submit_one,
	sdk_feed_queue_logic_submit_many,
	sdk_feed_queue_logic_flush,
	sdk_feed_queue_logic_send_trigger,
	sdk_feed_queue_logic_free,
	sdk_feed_queue_analog_alloc,
	sdk_feed_queue_analog_mq_unit,
	sdk_feed_queue_analog_scale_offset,
	sdk_feed_queue_analog_submit_one,
	sdk_feed_queue_analog_flush,
	sdk_feed_queue_analog_free,

	/* Serial Transport Helpers */
	sdk_serial_new,
	sdk_serial_free,
	sdk_serial_get_port,
	sdk_serial_get_serialcomm,
	sdk_serial_get_sp_port,
	sdk_std_serial_dev_open,
	sdk_std_serial_dev_close,
	sdk_std_serial_dev_acquisition_stop,
	sdk_serial_open,
	sdk_serial_close,
	sdk_serial_flush,
	sdk_serial_drain,
	sdk_serial_write_blocking,
	sdk_serial_write_nonblocking,
	sdk_serial_read_blocking,
	sdk_serial_read_nonblocking,
	sdk_serial_set_params,
	sdk_serial_set_paramstr,
	sdk_serial_set_handshake,
	sdk_serial_readline,
	sdk_serial_timeout,
	sdk_serial_extract_options,
	sdk_serial_source_add,
	sdk_serial_source_remove,
	sdk_serial_find_usb,

	/* USB, EZ-USB & Resource Helpers */
	sdk_ctx_libusb_get,
	sdk_usb_new,
	sdk_usb_find,
	sdk_usb_open,
	sdk_usb_close,
	sdk_usb_free,
	sdk_usb_get_devhdl,
	sdk_usb_set_devhdl,
	sdk_usb_get_bus_addr,
	sdk_usb_split_conn,
	sdk_usb_source_add,
	sdk_usb_source_remove,
	sdk_ezusb_reset,
	sdk_ezusb_install_firmware,
	sdk_ezusb_upload_firmware,
	sdk_resource_load,
	sdk_resource_open,
	sdk_resource_close,
	sdk_resource_read,

	/* SCPI & TCP Transport Helpers */
	sdk_scpi_scan,
	sdk_scpi_new,
	sdk_scpi_open,
	sdk_scpi_close,
	sdk_scpi_free,
	sdk_scpi_connection_id,
	sdk_scpi_source_add,
	sdk_scpi_source_remove,
	sdk_scpi_send_variadic,
	sdk_scpi_send,
	sdk_scpi_read_begin,
	sdk_scpi_read_data,
	sdk_scpi_write_data,
	sdk_scpi_read_complete,
	sdk_scpi_get_string,
	sdk_scpi_get_bool,
	sdk_scpi_get_int,
	sdk_scpi_get_float,
	sdk_scpi_get_double,
	sdk_scpi_get_opc,
	sdk_scpi_get_data,
	sdk_scpi_get_block,
	sdk_scpi_read_hw_id,
	sdk_tcp_new,
	sdk_tcp_free,
	sdk_tcp_connect,
	sdk_tcp_disconnect,
	sdk_tcp_write_bytes,
	sdk_tcp_read_bytes,
	sdk_tcp_source_add,
	sdk_tcp_source_remove,

	/* Logging, GVariant Config Helpers & Utilities */
	sdk_logv,
	sdk_log,
	sdk_gvar_samplerates,
	sdk_gvar_samplerates_steps,
	sdk_gvar_min_max_step,
	sdk_gvar_min_max_step_array,
	sdk_gvar_min_max_step_thresholds,
	sdk_gvar_tuple_u64,
	sdk_gvar_tuple_double,
	sdk_gvar_tuple_array,
	sdk_gvar_tuple_rational,
	sdk_gvar_thresholds,
	sdk_gvar_array_i32,
	sdk_gvar_array_u32,
	sdk_gvar_array_u64,
	sdk_gvar_array_str,
	sdk_std_str_idx,
	sdk_std_str_idx_s,
	sdk_std_u64_idx,
	sdk_std_u8_idx,
	sdk_std_u64_tuple_idx,
	sdk_std_double_tuple_idx,
	sdk_rational_set,
	sdk_crc16,
	sdk_strerror,
	sdk_strerror_name,
};
/** @endcond */

/** @private */
SR_PRIV const struct sr_host_api *sr_plugin_host_api_get(void)
{
	return &sr_host_vtable;
}
