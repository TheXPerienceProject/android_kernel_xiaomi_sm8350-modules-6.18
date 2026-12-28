// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Goodix "Berlin" Touchscreen IC driver
 * Copyright (C) 2020 - 2021 Goodix, Inc.
 * Copyright (C) 2023 Linaro Ltd.
 *
 * Based on goodix_ts_berlin driver.
 *
 * This driver is distinct from goodix.c since hardware interface
 * is different enough to require a new driver.
 * None of the register address or data structure are close enough
 * to the previous generations.
 *
 * Currently the driver only handles Multitouch events with already
 * programmed firmware and "config" for "Revision A/D" Berlin IC.
 *
 * Support is missing for:
 * - ESD Management
 * - Firmware update/flashing
 * - "Config" update/flashing
 * - Stylus Events
 * - Gesture Events
 * - Support for revision B
 */

#include <linux/bitfield.h>
#include <linux/export.h>
#include <linux/gpio/consumer.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/input/touchscreen.h>
#include <linux/property.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/sizes.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/power_supply.h>
#include <linux/unaligned.h>
#include <linux/workqueue.h>
#include <drm/drm_panel.h>

#include "goodix_berlin.h"
#include <linux/soc/qcom/panel_event_notifier.h>
#include "xiaomi_touch.h"

#define GOODIX_BERLIN_MAX_TOUCH			10

#define GOODIX_BERLIN_NORMAL_RESET_DELAY_MS	100

#define GOODIX_BERLIN_TOUCH_EVENT		BIT(7)
#define GOODIX_BERLIN_REQUEST_EVENT		BIT(6)
#define GOODIX_BERLIN_GESTURE_EVENT		BIT(5)
#define GOODIX_BERLIN_LARGE_TOUCH_EVENT		BIT(4)
#define GOODIX_BERLIN_GESTURE_DOUBLE_TAP	0xcc
#define GOODIX_BERLIN_GESTURE_SINGLE_TAP	0x4c

#define GOODIX_BERLIN_CMD_GESTURE		0xa6
#define GOODIX_BERLIN_CMD_GESTURE_GT9897	0x12
#define GOODIX_BERLIN_CMD_GAME_ON		0x17
#define GOODIX_BERLIN_CMD_GAME_OFF		0x18
#define GOODIX_BERLIN_CMD_PALM			0x70
#define GOODIX_BERLIN_CMD_CHARGER		0xaf
#define GOODIX_BERLIN_CMD_REPORT_RATE		0xc0
#define GOODIX_BERLIN_CMD_BUF_LEN		16
#define GOODIX_BERLIN_CMD_ACK_OK		0x80
#define GOODIX_BERLIN_CMD_ACK_BUSY		0x02
#define GOODIX_BERLIN_CMD_RETRY			6

#define GOODIX_PANEL_ORIENTATION_90		1
#define GOODIX_PANEL_ORIENTATION_270		3
#define GOODIX_BERLIN_TOUCH_COUNT_MASK		GENMASK(3, 0)

#define GOODIX_BERLIN_REQUEST_CODE_RESET	3

#define GOODIX_BERLIN_POINT_TYPE_MASK		GENMASK(3, 0)
#define GOODIX_BERLIN_POINT_TYPE_STYLUS_HOVER	1
#define GOODIX_BERLIN_POINT_TYPE_STYLUS		3

#define GOODIX_BERLIN_TOUCH_ID_MASK		GENMASK(7, 4)

#define GOODIX_BERLIN_DEV_CONFIRM_VAL		0xAA
#define GOODIX_BERLIN_BOOTOPTION_ADDR		0x10000

#define GOODIX_BERLIN_IC_INFO_MAX_LEN		SZ_1K

#define GOODIX_BERLIN_CHECKSUM_SIZE		sizeof(u16)

struct goodix_berlin_fw_version {
	u8 rom_pid[6];
	u8 rom_vid[3];
	u8 rom_vid_reserved;
	u8 patch_pid[8];
	u8 patch_vid[4];
	u8 patch_vid_reserved;
	u8 sensor_id;
	u8 reserved[2];
	__le16 checksum;
};

struct goodix_berlin_ic_info_version {
	u8 info_customer_id;
	u8 info_version_id;
	u8 ic_die_id;
	u8 ic_version_id;
	__le32 config_id;
	u8 config_version;
	u8 frame_data_customer_id;
	u8 frame_data_version_id;
	u8 touch_data_customer_id;
	u8 touch_data_version_id;
	u8 reserved[3];
} __packed;

struct goodix_berlin_ic_info_feature {
	__le16 freqhop_feature;
	__le16 calibration_feature;
	__le16 gesture_feature;
	__le16 side_touch_feature;
	__le16 stylus_feature;
} __packed;

struct goodix_berlin_ic_info_misc {
	__le32 cmd_addr;
	__le16 cmd_max_len;
	__le32 cmd_reply_addr;
	__le16 cmd_reply_len;
	__le32 fw_state_addr;
	__le16 fw_state_len;
	__le32 fw_buffer_addr;
	__le16 fw_buffer_max_len;
	__le32 frame_data_addr;
	__le16 frame_data_head_len;
	__le16 fw_attr_len;
	__le16 fw_log_len;
	u8 pack_max_num;
	u8 pack_compress_version;
	__le16 stylus_struct_len;
	__le16 mutual_struct_len;
	__le16 self_struct_len;
	__le16 noise_struct_len;
	__le32 touch_data_addr;
	__le16 touch_data_head_len;
	__le16 point_struct_len;
	__le16 reserved1;
	__le16 reserved2;
	__le32 mutual_rawdata_addr;
	__le32 mutual_diffdata_addr;
	__le32 mutual_refdata_addr;
	__le32 self_rawdata_addr;
	__le32 self_diffdata_addr;
	__le32 self_refdata_addr;
	__le32 iq_rawdata_addr;
	__le32 iq_refdata_addr;
	__le32 im_rawdata_addr;
	__le16 im_readata_len;
	__le32 noise_rawdata_addr;
	__le16 noise_rawdata_len;
	__le32 stylus_rawdata_addr;
	__le16 stylus_rawdata_len;
	__le32 noise_data_addr;
	__le32 esd_addr;
} __packed;

struct goodix_berlin_touch {
	u8 status;
	u8 reserved;
	__le16 x;
	__le16 y;
	__le16 w;
};
#define GOODIX_BERLIN_TOUCH_SIZE	sizeof(struct goodix_berlin_touch)

struct goodix_berlin_header {
	u8 status;
	u8 reserved1;
	u8 request_type;
	u8 reserved2[3];
	__le16 checksum;
};
#define GOODIX_BERLIN_HEADER_SIZE	sizeof(struct goodix_berlin_header)

struct goodix_berlin_event {
	struct goodix_berlin_header hdr;
	/* The data below is u16/__le16 aligned */
	u8 data[GOODIX_BERLIN_TOUCH_SIZE * GOODIX_BERLIN_MAX_TOUCH +
		GOODIX_BERLIN_CHECKSUM_SIZE];
};

struct goodix_berlin_core {
	struct device *dev;
	struct regmap *regmap;
	struct regulator *avdd;
	struct regulator *vddio;
	struct gpio_desc *reset_gpio;
	struct touchscreen_properties props;
	struct goodix_berlin_fw_version fw_version;
	struct input_dev *input_dev;
	int irq;

	/* Runtime parameters extracted from IC_INFO buffer  */
	u32 touch_data_addr;
	u32 cmd_addr;

	/* Xiaomi Touch integration (DT2W/AOD, game DSP, palm, charger, 480Hz) */
	struct mutex dt2w_lock;
	struct delayed_work panel_work;
	struct work_struct blank_work;
	struct work_struct game_work;
	struct work_struct charger_work;
	struct work_struct reapply_work;
	struct notifier_block charger_notifier;
	void *panel_cookie;
	int panel_tries;
	bool dt2w;
	bool aod_status;
	bool fod_icon_status;
	bool nonui_status;
	bool screen_off;
	bool gesture_mode;
	bool irq_wake;
	bool palm_status;
	bool palm_active;
	bool charger_on;
	bool report_rate;
	int touch_mode[Touch_Mode_NUM][VALUE_TYPE_SIZE];

	const struct goodix_berlin_ic_data *ic_data;

	struct goodix_berlin_event event;
};

static bool goodix_berlin_checksum_valid(const u8 *data, int size)
{
	u32 cal_checksum = 0;
	u16 r_checksum;
	int i;

	if (size < GOODIX_BERLIN_CHECKSUM_SIZE)
		return false;

	for (i = 0; i < size - GOODIX_BERLIN_CHECKSUM_SIZE; i++)
		cal_checksum += data[i];

	r_checksum = get_unaligned_le16(&data[i]);

	return (u16)cal_checksum == r_checksum;
}

static bool goodix_berlin_is_dummy_data(struct goodix_berlin_core *cd,
					const u8 *data, int size)
{
	int i;

	/*
	 * If the device is missing or doesn't respond the buffer
	 * could be filled with bus default line state, 0x00 or 0xff,
	 * so declare success the first time we encounter neither.
	 */
	for (i = 0; i < size; i++)
		if (data[i] > 0 && data[i] < 0xff)
			return false;

	return true;
}

static int goodix_berlin_dev_confirm(struct goodix_berlin_core *cd)
{
	u8 tx_buf[8], rx_buf[8];
	int retry = 3;
	int error;

	memset(tx_buf, GOODIX_BERLIN_DEV_CONFIRM_VAL, sizeof(tx_buf));
	while (retry--) {
		error = regmap_raw_write(cd->regmap,
					 GOODIX_BERLIN_BOOTOPTION_ADDR,
					 tx_buf, sizeof(tx_buf));
		if (error)
			return error;

		error = regmap_raw_read(cd->regmap,
					GOODIX_BERLIN_BOOTOPTION_ADDR,
					rx_buf, sizeof(rx_buf));
		if (error)
			return error;

		if (!memcmp(tx_buf, rx_buf, sizeof(tx_buf)))
			return 0;

		usleep_range(5000, 5100);
	}

	dev_err(cd->dev, "device confirm failed, rx_buf: %*ph\n",
		(int)sizeof(rx_buf), rx_buf);

	return -EINVAL;
}

static int goodix_berlin_power_on(struct goodix_berlin_core *cd)
{
	int error;

	error = regulator_enable(cd->vddio);
	if (error) {
		dev_err(cd->dev, "Failed to enable vddio: %d\n", error);
		return error;
	}

	/* Vendor waits 3ms for VDDIO to settle */
	usleep_range(3000, 3100);

	error = regulator_enable(cd->avdd);
	if (error) {
		dev_err(cd->dev, "Failed to enable avdd: %d\n", error);
		goto err_vddio_disable;
	}

	/* Vendor waits 15ms for AVDD to settle */
	usleep_range(15000, 15100);

	gpiod_set_value_cansleep(cd->reset_gpio, 0);

	/* Vendor waits 4ms for Firmware to initialize */
	usleep_range(4000, 4100);

	error = goodix_berlin_dev_confirm(cd);
	if (error)
		goto err_dev_reset;

	/* Vendor waits 100ms for Firmware to fully boot */
	msleep(GOODIX_BERLIN_NORMAL_RESET_DELAY_MS);

	return 0;

err_dev_reset:
	gpiod_set_value_cansleep(cd->reset_gpio, 1);
	regulator_disable(cd->avdd);
err_vddio_disable:
	regulator_disable(cd->vddio);
	return error;
}

static void goodix_berlin_power_off(struct goodix_berlin_core *cd)
{
	gpiod_set_value_cansleep(cd->reset_gpio, 1);
	regulator_disable(cd->avdd);
	regulator_disable(cd->vddio);
}

static int goodix_berlin_read_version(struct goodix_berlin_core *cd)
{
	int error;

	error = regmap_raw_read(cd->regmap, cd->ic_data->fw_version_info_addr,
				&cd->fw_version, sizeof(cd->fw_version));
	if (error) {
		dev_err(cd->dev, "error reading fw version, %d\n", error);
		return error;
	}

	if (!goodix_berlin_checksum_valid((u8 *)&cd->fw_version,
					  sizeof(cd->fw_version))) {
		dev_err(cd->dev, "invalid fw version: checksum error\n");
		return -EINVAL;
	}

	return 0;
}

/* Only extract necessary data for runtime */
static int goodix_berlin_parse_ic_info(struct goodix_berlin_core *cd,
				       const u8 *data, u16 length)
{
	struct goodix_berlin_ic_info_misc *misc;
	unsigned int offset = 0;

	offset += sizeof(__le16); /* length */
	offset += sizeof(struct goodix_berlin_ic_info_version);
	offset += sizeof(struct goodix_berlin_ic_info_feature);

	/* IC_INFO Parameters, variable width structure */
	offset += 4 * sizeof(u8); /* drv_num, sen_num, button_num, force_num */
	if (offset >= length)
		goto invalid_offset;

#define ADVANCE_LE16_PARAMS()				\
	do {						\
		u8 param_num = data[offset++];		\
		offset += param_num * sizeof(__le16);	\
		if (offset >= length)			\
			goto invalid_offset;		\
	} while (0)
	ADVANCE_LE16_PARAMS(); /* active_scan_rate_num */
	ADVANCE_LE16_PARAMS(); /* mutual_freq_num*/
	ADVANCE_LE16_PARAMS(); /* self_tx_freq_num */
	ADVANCE_LE16_PARAMS(); /* self_rx_freq_num */
	ADVANCE_LE16_PARAMS(); /* stylus_freq_num */
#undef ADVANCE_LE16_PARAMS

	misc = (struct goodix_berlin_ic_info_misc *)&data[offset];
	cd->touch_data_addr = le32_to_cpu(misc->touch_data_addr);
	cd->cmd_addr = le32_to_cpu(misc->cmd_addr);

	return 0;

invalid_offset:
	dev_err(cd->dev, "ic_info length is invalid (offset %d length %d)\n",
		offset, length);
	return -EINVAL;
}

static int goodix_berlin_get_ic_info(struct goodix_berlin_core *cd)
{
	u8 *afe_data __free(kfree) = NULL;
	__le16 length_raw;
	u16 length;
	int error;

	afe_data = kzalloc(GOODIX_BERLIN_IC_INFO_MAX_LEN, GFP_KERNEL);
	if (!afe_data)
		return -ENOMEM;

	error = regmap_raw_read(cd->regmap, cd->ic_data->ic_info_addr,
				&length_raw, sizeof(length_raw));
	if (error) {
		dev_err(cd->dev, "failed get ic info length, %d\n", error);
		return error;
	}

	length = le16_to_cpu(length_raw);
	if (length >= GOODIX_BERLIN_IC_INFO_MAX_LEN) {
		dev_err(cd->dev, "invalid ic info length %d\n", length);
		return -EINVAL;
	}

	error = regmap_raw_read(cd->regmap, cd->ic_data->ic_info_addr, afe_data,
				length);
	if (error) {
		dev_err(cd->dev, "failed get ic info data, %d\n", error);
		return error;
	}

	/* check whether the data is valid (ex. bus default values) */
	if (goodix_berlin_is_dummy_data(cd, afe_data, length)) {
		dev_err(cd->dev, "fw info data invalid\n");
		return -EINVAL;
	}

	if (!goodix_berlin_checksum_valid(afe_data, length)) {
		dev_err(cd->dev, "fw info checksum error\n");
		return -EINVAL;
	}

	error = goodix_berlin_parse_ic_info(cd, afe_data, length);
	if (error)
		return error;

	/* check some key info */
	if (!cd->touch_data_addr) {
		dev_err(cd->dev, "touch_data_addr is null\n");
		return -EINVAL;
	}

	return 0;
}

static int goodix_berlin_get_remaining_contacts(struct goodix_berlin_core *cd,
						int n)
{
	size_t offset = 2 * GOODIX_BERLIN_TOUCH_SIZE +
				GOODIX_BERLIN_CHECKSUM_SIZE;
	u32 addr = cd->touch_data_addr + GOODIX_BERLIN_HEADER_SIZE + offset;
	int error;

	error = regmap_raw_read(cd->regmap, addr,
				&cd->event.data[offset],
				(n - 2) * GOODIX_BERLIN_TOUCH_SIZE);
	if (error) {
		dev_err_ratelimited(cd->dev, "failed to get touch data, %d\n",
				    error);
		return error;
	}

	return 0;
}

static void goodix_berlin_report_state(struct goodix_berlin_core *cd, int n)
{
	struct goodix_berlin_touch *touch_data =
			(struct goodix_berlin_touch *)cd->event.data;
	struct goodix_berlin_touch *t;
	int i;
	u8 type, id;

	for (i = 0; i < n; i++) {
		t = &touch_data[i];

		type = FIELD_GET(GOODIX_BERLIN_POINT_TYPE_MASK, t->status);
		if (type == GOODIX_BERLIN_POINT_TYPE_STYLUS ||
		    type == GOODIX_BERLIN_POINT_TYPE_STYLUS_HOVER) {
			dev_warn_once(cd->dev, "Stylus event type not handled\n");
			continue;
		}

		id = FIELD_GET(GOODIX_BERLIN_TOUCH_ID_MASK, t->status);
		if (id >= GOODIX_BERLIN_MAX_TOUCH) {
			dev_warn_ratelimited(cd->dev, "invalid finger id %d\n", id);
			continue;
		}

		input_mt_slot(cd->input_dev, id);
		input_mt_report_slot_state(cd->input_dev, MT_TOOL_FINGER, true);

		touchscreen_report_pos(cd->input_dev, &cd->props,
				       __le16_to_cpu(t->x), __le16_to_cpu(t->y),
				       true);
		input_report_abs(cd->input_dev, ABS_MT_TOUCH_MAJOR,
				 __le16_to_cpu(t->w));
	}

	input_mt_sync_frame(cd->input_dev);
	input_sync(cd->input_dev);
}

static void goodix_berlin_touch_handler(struct goodix_berlin_core *cd)
{
	u8 touch_num;
	int error;

	touch_num = FIELD_GET(GOODIX_BERLIN_TOUCH_COUNT_MASK,
			      cd->event.hdr.request_type);
	if (touch_num > GOODIX_BERLIN_MAX_TOUCH) {
		dev_warn(cd->dev, "invalid touch num %d\n", touch_num);
		return;
	}

	if (touch_num > 2) {
		/* read additional contact data if more than 2 touch events */
		error = goodix_berlin_get_remaining_contacts(cd, touch_num);
		if (error)
			return;
	}

	if (touch_num) {
		int len = touch_num * GOODIX_BERLIN_TOUCH_SIZE +
			  GOODIX_BERLIN_CHECKSUM_SIZE;
		if (!goodix_berlin_checksum_valid(cd->event.data, len)) {
			dev_err(cd->dev, "touch data checksum error: %*ph\n",
				len, cd->event.data);
			return;
		}
	}

	goodix_berlin_report_state(cd, touch_num);
}

static int goodix_berlin_request_handle_reset(struct goodix_berlin_core *cd)
{
	gpiod_set_value_cansleep(cd->reset_gpio, 1);
	usleep_range(2000, 2100);
	gpiod_set_value_cansleep(cd->reset_gpio, 0);

	msleep(GOODIX_BERLIN_NORMAL_RESET_DELAY_MS);

	return 0;
}

/*
 * Command packet layout: { state, ack, len, cmd, data..., checksum_le16 }.
 * Checksum covers bytes [2 .. len - 1] and is written at &buf[len].
 */
static int goodix_berlin_send_cmd(struct goodix_berlin_core *cd, u8 cmd,
				  const u8 *data, u8 data_len)
{
	u8 buf[GOODIX_BERLIN_CMD_BUF_LEN] = { 0 };
	u8 ack[GOODIX_BERLIN_CMD_BUF_LEN];
	u16 sum = 0;
	int retry, i, error;

	if (!cd->cmd_addr || data_len > GOODIX_BERLIN_CMD_BUF_LEN - 6)
		return -EINVAL;

	buf[2] = data_len + 4;
	buf[3] = cmd;
	memcpy(&buf[4], data, data_len);
	for (i = 2; i < buf[2]; i++)
		sum += buf[i];
	put_unaligned_le16(sum, &buf[buf[2]]);

	for (retry = 0; retry < GOODIX_BERLIN_CMD_RETRY; retry++) {
		error = regmap_raw_write(cd->regmap, cd->cmd_addr, buf,
					 sizeof(buf));
		if (error)
			return error;

		for (i = 0; i < GOODIX_BERLIN_CMD_RETRY; i++) {
			error = regmap_raw_read(cd->regmap, cd->cmd_addr, ack,
						sizeof(ack));
			if (error)
				return error;
			if (ack[1] == GOODIX_BERLIN_CMD_ACK_OK)
				return 0;
			usleep_range(1000, 1100);
			if (ack[1] != GOODIX_BERLIN_CMD_ACK_BUSY && ack[1])
				break;
		}
	}

	dev_err(cd->dev, "command 0x%02x not acked\n", cmd);
	return -EIO;
}

static bool goodix_berlin_gesture_aod_active(const struct goodix_berlin_core *cd)
{
	return (cd->aod_status || cd->fod_icon_status) && !cd->nonui_status;
}

/* Called with dt2w_lock held */
static int goodix_berlin_arm_gesture_locked(struct goodix_berlin_core *cd)
{
	bool aod = goodix_berlin_gesture_aod_active(cd);
	u8 data[2];

	if (of_device_is_compatible(cd->dev->of_node, "goodix,gt9897")) {
		data[0] = cd->dt2w ? 1 : 0;
		data[1] = aod ? 1 : 0;
		return goodix_berlin_send_cmd(cd,
					      GOODIX_BERLIN_CMD_GESTURE_GT9897,
					      data, sizeof(data));
	}

	if (cd->dt2w && aod) {
		data[0] = 0x00;
		data[1] = 0x00;
	} else if (cd->dt2w) {
		data[0] = 0x00;
		data[1] = 0x10;
	} else if (aod) {
		data[0] = 0x80;
		data[1] = 0x00;
	} else {
		data[0] = 0x80;
		data[1] = 0x10;
	}

	return goodix_berlin_send_cmd(cd, GOODIX_BERLIN_CMD_GESTURE,
				      data, sizeof(data));
}

/* Called with dt2w_lock held */
static int goodix_berlin_send_bool_cmd_locked(struct goodix_berlin_core *cd,
					      u8 cmd, bool on)
{
	u8 data = on ? 1 : 0;

	if (cd->screen_off || cd->gesture_mode)
		return 0;

	return goodix_berlin_send_cmd(cd, cmd, &data, sizeof(data));
}

/* Called with dt2w_lock held */
static int goodix_berlin_send_game_locked(struct goodix_berlin_core *cd)
{
	bool on = !!cd->touch_mode[Touch_Game_Mode][GET_CUR_VALUE];
	int up = cd->touch_mode[Touch_UP_THRESHOLD][SET_CUR_VALUE] & 0x7;
	int tol = cd->touch_mode[Touch_Tolerance][SET_CUR_VALUE] & 0x7;
	int orient = cd->touch_mode[Touch_Panel_Orientation][SET_CUR_VALUE];
	int aim = cd->touch_mode[Touch_Aim_Sensitivity][SET_CUR_VALUE] & 0x7;
	int stab = cd->touch_mode[Touch_Tap_Stability][SET_CUR_VALUE] & 0x7;
	int edge = cd->touch_mode[Touch_Edge_Filter][SET_CUR_VALUE] & 0x3;
	u8 orient_bits;
	u8 data[2];

	if (cd->screen_off || cd->gesture_mode)
		return 0;

	if (orient == GOODIX_PANEL_ORIENTATION_90)
		orient_bits = 1;
	else if (orient == GOODIX_PANEL_ORIENTATION_270)
		orient_bits = 2;
	else
		orient_bits = 0;

	data[0] = (u8)(up | (tol << 3) | (orient_bits << 6));
	data[1] = (u8)(stab | (aim << 3) | (edge << 6));

	return goodix_berlin_send_cmd(cd,
		on ? GOODIX_BERLIN_CMD_GAME_ON : GOODIX_BERLIN_CMD_GAME_OFF,
		data, sizeof(data));
}

/* Called with dt2w_lock held */
static void goodix_berlin_reapply_locked(struct goodix_berlin_core *cd)
{
	if (cd->screen_off || cd->gesture_mode)
		return;

	if (cd->charger_on)
		goodix_berlin_send_bool_cmd_locked(cd, GOODIX_BERLIN_CMD_CHARGER, true);
	if (cd->palm_status)
		goodix_berlin_send_bool_cmd_locked(cd, GOODIX_BERLIN_CMD_PALM, true);
	if (cd->report_rate)
		goodix_berlin_send_bool_cmd_locked(cd, GOODIX_BERLIN_CMD_REPORT_RATE, true);
	if (cd->touch_mode[Touch_Game_Mode][GET_CUR_VALUE])
		goodix_berlin_send_game_locked(cd);
}

/* Called with dt2w_lock held */
static void goodix_berlin_update_gesture_locked(struct goodix_berlin_core *cd)
{
	bool aod = goodix_berlin_gesture_aod_active(cd);
	bool want = (cd->dt2w || aod) && cd->screen_off;

	if (want == cd->gesture_mode) {
		if (want)
			goodix_berlin_arm_gesture_locked(cd);
		return;
	}

	if (want) {
		if (goodix_berlin_arm_gesture_locked(cd))
			return;
		if (!enable_irq_wake(cd->irq))
			cd->irq_wake = true;
		WRITE_ONCE(cd->gesture_mode, true);
	} else {
		if (cd->irq_wake && !disable_irq_wake(cd->irq))
			cd->irq_wake = false;
		WRITE_ONCE(cd->gesture_mode, false);
		/* a reset takes the IC back to normal reporting */
		if (cd->reset_gpio)
			goodix_berlin_request_handle_reset(cd);
		goodix_berlin_reapply_locked(cd);
	}
	dev_info(cd->dev, "gesture mode %s (dt2w=%d aod=%d)\n",
		 cd->gesture_mode ? "on" : "off", cd->dt2w, aod);
}

static void goodix_berlin_blank_work(struct work_struct *work)
{
	struct goodix_berlin_core *cd =
		container_of(work, struct goodix_berlin_core, blank_work);
	bool clear_palm = false;

	mutex_lock(&cd->dt2w_lock);
	goodix_berlin_update_gesture_locked(cd);
	if (cd->screen_off && READ_ONCE(cd->palm_active)) {
		WRITE_ONCE(cd->palm_active, false);
		clear_palm = true;
	}
	mutex_unlock(&cd->dt2w_lock);

	if (clear_palm)
		update_palm_sensor_value(0);
}

static void goodix_berlin_game_work(struct work_struct *work)
{
	struct goodix_berlin_core *cd =
		container_of(work, struct goodix_berlin_core, game_work);

	mutex_lock(&cd->dt2w_lock);
	goodix_berlin_send_game_locked(cd);
	mutex_unlock(&cd->dt2w_lock);
}

static void goodix_berlin_charger_work(struct work_struct *work)
{
	struct goodix_berlin_core *cd =
		container_of(work, struct goodix_berlin_core, charger_work);
	bool supplied = power_supply_is_system_supplied() > 0;

	mutex_lock(&cd->dt2w_lock);
	if (supplied != cd->charger_on) {
		cd->charger_on = supplied;
		goodix_berlin_send_bool_cmd_locked(cd, GOODIX_BERLIN_CMD_CHARGER,
						   supplied);
	}
	mutex_unlock(&cd->dt2w_lock);
}

static void goodix_berlin_reapply_work(struct work_struct *work)
{
	struct goodix_berlin_core *cd =
		container_of(work, struct goodix_berlin_core, reapply_work);

	mutex_lock(&cd->dt2w_lock);
	goodix_berlin_reapply_locked(cd);
	mutex_unlock(&cd->dt2w_lock);
}

static int goodix_berlin_charger_cb(struct notifier_block *nb,
				    unsigned long event, void *ptr)
{
	struct goodix_berlin_core *cd =
		container_of(nb, struct goodix_berlin_core, charger_notifier);

	schedule_work(&cd->charger_work);
	return NOTIFY_OK;
}

static void goodix_berlin_panel_event(enum panel_event_notifier_tag tag,
				      struct panel_event_notification *event,
				      void *data)
{
	struct goodix_berlin_core *cd = data;
	bool off;

	if (!event || event->notif_data.early_trigger)
		return;

	switch (event->notif_type) {
	case DRM_PANEL_EVENT_BLANK:
	case DRM_PANEL_EVENT_BLANK_LP:
		off = true;
		break;
	case DRM_PANEL_EVENT_UNBLANK:
		off = false;
		break;
	default:
		return;
	}

	WRITE_ONCE(cd->screen_off, off);
	schedule_work(&cd->blank_work);
}

static struct goodix_berlin_core *goodix_berlin_xm_cd;

static void goodix_berlin_init_touchmode(struct goodix_berlin_core *cd)
{
	struct {
		int mode;
		int min_val;
		int max_val;
		int def_val;
		int cur_val;
	} init_table[] = {
		{ Touch_Game_Mode,         0, 1, 0, 0 },
		{ Touch_Active_MODE,       0, 1, 0, 0 },
		{ Touch_UP_THRESHOLD,      0, 4, 2, 0 },
		{ Touch_Tolerance,         0, 4, 2, 0 },
		{ Touch_Aim_Sensitivity,   0, 4, 0, 0 },
		{ Touch_Tap_Stability,     0, 4, 0, 0 },
		{ Touch_Edge_Filter,       0, 3, 2, 2 },
		{ Touch_Panel_Orientation, 0, 3, 0, 0 },
		{ Touch_Report_Rate,       0, 1, 0, 0 },
		{ Touch_Aod_Enable,        0, 1, 0, 0 },
		{ Touch_Doubletap_Mode,    0, 1, 0, 0 },
		{ Touch_FodIcon_Enable,    0, 1, 0, 0 },
		{ Touch_Nonui_Mode,        0, 1, 0, 0 },
	};
	size_t i;

	for (i = 0; i < ARRAY_SIZE(init_table); i++) {
		int m = init_table[i].mode;

		cd->touch_mode[m][GET_MIN_VALUE] = init_table[i].min_val;
		cd->touch_mode[m][GET_MAX_VALUE] = init_table[i].max_val;
		cd->touch_mode[m][GET_DEF_VALUE] = init_table[i].def_val;
		cd->touch_mode[m][SET_CUR_VALUE] = init_table[i].cur_val;
		cd->touch_mode[m][GET_CUR_VALUE] = init_table[i].cur_val;
	}
}

static void goodix_berlin_apply_report_rate(struct goodix_berlin_core *cd, bool on)
{
	mutex_lock(&cd->dt2w_lock);
	cd->report_rate = on;
	cd->touch_mode[Touch_Report_Rate][SET_CUR_VALUE] = on ? 1 : 0;
	cd->touch_mode[Touch_Report_Rate][GET_CUR_VALUE] = on ? 1 : 0;
	goodix_berlin_send_bool_cmd_locked(cd, GOODIX_BERLIN_CMD_REPORT_RATE, on);
	mutex_unlock(&cd->dt2w_lock);
}

static int goodix_berlin_xm_set_mode(int mode, int value)
{
	struct goodix_berlin_core *cd = goodix_berlin_xm_cd;
	int clamped;

	if (!cd || mode < 0 || mode >= Touch_Mode_NUM)
		return -EINVAL;

	if (mode == Touch_Doubletap_Mode || mode == Touch_Aod_Enable ||
	    mode == Touch_FodIcon_Enable || mode == Touch_Nonui_Mode) {
		bool on = value > 0;

		mutex_lock(&cd->dt2w_lock);
		cd->touch_mode[mode][SET_CUR_VALUE] = on ? 1 : 0;
		cd->touch_mode[mode][GET_CUR_VALUE] = on ? 1 : 0;
		if (mode == Touch_Doubletap_Mode)
			cd->dt2w = on;
		else if (mode == Touch_Aod_Enable)
			cd->aod_status = on;
		else if (mode == Touch_FodIcon_Enable)
			cd->fod_icon_status = on;
		else
			cd->nonui_status = on;
		goodix_berlin_update_gesture_locked(cd);
		mutex_unlock(&cd->dt2w_lock);
		return 0;
	}

	if (mode == Touch_Report_Rate) {
		goodix_berlin_apply_report_rate(cd, value > 0);
		return 0;
	}

	clamped = clamp(value,
			cd->touch_mode[mode][GET_MIN_VALUE],
			cd->touch_mode[mode][GET_MAX_VALUE]);
	mutex_lock(&cd->dt2w_lock);
	cd->touch_mode[mode][SET_CUR_VALUE] = clamped;
	cd->touch_mode[mode][GET_CUR_VALUE] = clamped;
	mutex_unlock(&cd->dt2w_lock);

	if (mode <= Touch_Panel_Orientation)
		schedule_work(&cd->game_work);

	return 0;
}

static int goodix_berlin_xm_get_mode_value(int mode, int value_type)
{
	struct goodix_berlin_core *cd = goodix_berlin_xm_cd;

	if (!cd || mode < 0 || mode >= Touch_Mode_NUM ||
	    value_type < 0 || value_type >= VALUE_TYPE_SIZE)
		return -1;

	return READ_ONCE(cd->touch_mode[mode][value_type]);
}

static int goodix_berlin_xm_get_mode_all(int mode, int *value)
{
	struct goodix_berlin_core *cd = goodix_berlin_xm_cd;

	if (!cd || !value || mode < 0 || mode >= Touch_Mode_NUM)
		return -EINVAL;

	value[0] = cd->touch_mode[mode][GET_CUR_VALUE];
	value[1] = cd->touch_mode[mode][GET_DEF_VALUE];
	value[2] = cd->touch_mode[mode][GET_MIN_VALUE];
	value[3] = cd->touch_mode[mode][GET_MAX_VALUE];
	return 0;
}

static int goodix_berlin_xm_reset_mode(int mode)
{
	struct goodix_berlin_core *cd = goodix_berlin_xm_cd;
	int i;

	if (!cd || mode < 0 || mode >= Touch_Mode_NUM)
		return -EINVAL;

	if (mode == Touch_Report_Rate) {
		goodix_berlin_apply_report_rate(cd, false);
		return 0;
	}

	mutex_lock(&cd->dt2w_lock);
	if (mode == 0) {
		for (i = 0; i <= Touch_Panel_Orientation; i++) {
			if (i == Touch_Panel_Orientation)
				continue;
			cd->touch_mode[i][SET_CUR_VALUE] =
				cd->touch_mode[i][GET_DEF_VALUE];
			cd->touch_mode[i][GET_CUR_VALUE] =
				cd->touch_mode[i][GET_DEF_VALUE];
		}
		schedule_work(&cd->game_work);
	} else {
		int def = cd->touch_mode[mode][GET_DEF_VALUE];

		cd->touch_mode[mode][SET_CUR_VALUE] = def;
		cd->touch_mode[mode][GET_CUR_VALUE] = def;
		if (mode == Touch_Doubletap_Mode) {
			cd->dt2w = !!def;
			goodix_berlin_update_gesture_locked(cd);
		} else if (mode <= Touch_Panel_Orientation) {
			schedule_work(&cd->game_work);
		}
	}
	mutex_unlock(&cd->dt2w_lock);
	return 0;
}

static int goodix_berlin_xm_palm_read(void)
{
	struct goodix_berlin_core *cd = goodix_berlin_xm_cd;

	return (cd && READ_ONCE(cd->palm_active)) ? 1 : 0;
}

static int goodix_berlin_xm_palm_write(int on)
{
	struct goodix_berlin_core *cd = goodix_berlin_xm_cd;
	bool enable = !!on;
	bool clear_palm = false;
	int ret = 0;

	if (!cd)
		return -ENODEV;

	mutex_lock(&cd->dt2w_lock);
	WRITE_ONCE(cd->palm_status, enable);
	if (!enable && READ_ONCE(cd->palm_active)) {
		WRITE_ONCE(cd->palm_active, false);
		clear_palm = true;
	}
	ret = goodix_berlin_send_bool_cmd_locked(cd, GOODIX_BERLIN_CMD_PALM, enable);
	mutex_unlock(&cd->dt2w_lock);

	if (clear_palm)
		update_palm_sensor_value(0);

	return ret;
}

static char goodix_berlin_xm_vendor_read(void)
{
	return '2';
}

/*
 * The panel registers once the display driver probes, and xiaomi_touch may
 * finish probing after us too, so keep looking for both for a while.
 */
static void goodix_berlin_panel_work(struct work_struct *work)
{
	struct goodix_berlin_core *cd = container_of(to_delayed_work(work),
					struct goodix_berlin_core, panel_work);
	struct device_node *np = NULL;
	struct drm_panel *panel;

	if (!cd->panel_cookie) {
		while ((np = of_find_node_with_property(np,
					"qcom,mdss-dsi-panel-name"))) {
			panel = of_drm_find_panel(np);
			if (IS_ERR(panel))
				continue;
			cd->panel_cookie = panel_event_notifier_register(
					PANEL_EVENT_NOTIFICATION_PRIMARY,
					PANEL_EVENT_NOTIFIER_CLIENT_PRIMARY_TOUCH,
					panel, goodix_berlin_panel_event, cd);
			if (IS_ERR(cd->panel_cookie))
				cd->panel_cookie = NULL;
			of_node_put(np);
			break;
		}
	}

	if (!goodix_berlin_xm_cd && get_xiaomi_touch_dev()) {
		struct xiaomi_touch_interface *xm;

		xm = devm_kzalloc(cd->dev, sizeof(*xm), GFP_KERNEL);
		if (xm) {
			goodix_berlin_xm_cd = cd;
			xm->setModeValue = goodix_berlin_xm_set_mode;
			xm->getModeValue = goodix_berlin_xm_get_mode_value;
			xm->getModeAll = goodix_berlin_xm_get_mode_all;
			xm->resetMode = goodix_berlin_xm_reset_mode;
			xm->palm_sensor_read = goodix_berlin_xm_palm_read;
			xm->palm_sensor_write = goodix_berlin_xm_palm_write;
			xm->touch_vendor_read = goodix_berlin_xm_vendor_read;
			xiaomitouch_register_modedata(0, xm);
		}
	}

	if ((!cd->panel_cookie || !goodix_berlin_xm_cd) &&
	    ++cd->panel_tries < 120)
		schedule_delayed_work(&cd->panel_work, HZ);
	else
		dev_info(cd->dev, "xiaomi touch: panel %s, xiaomi_touch %s\n",
			 cd->panel_cookie ? "found" : "missing",
			 goodix_berlin_xm_cd ? "found" : "missing");
}

static void goodix_berlin_gesture_irq(struct goodix_berlin_core *cd)
{
	unsigned int key = 0;

	if (cd->event.hdr.status & GOODIX_BERLIN_GESTURE_EVENT) {
		u8 gtype = cd->event.hdr.reserved2[1];

		if (READ_ONCE(cd->dt2w) &&
		    gtype == GOODIX_BERLIN_GESTURE_DOUBLE_TAP)
			key = KEY_WAKEUP;
		else if (goodix_berlin_gesture_aod_active(cd) &&
			 gtype == GOODIX_BERLIN_GESTURE_SINGLE_TAP)
			key = KEY_GOTO;
	}

	if (key) {
		pm_wakeup_event(cd->dev, 500);
		input_report_key(cd->input_dev, key, 1);
		input_sync(cd->input_dev);
		input_report_key(cd->input_dev, key, 0);
		input_sync(cd->input_dev);
	}

	regmap_write(cd->regmap, cd->touch_data_addr, 0);
	mutex_lock(&cd->dt2w_lock);
	if (cd->gesture_mode)
		goodix_berlin_arm_gesture_locked(cd);
	mutex_unlock(&cd->dt2w_lock);
}

static irqreturn_t goodix_berlin_irq(int irq, void *data)
{
	struct goodix_berlin_core *cd = data;
	int error;

	/*
	 * First, read buffer with space for 2 touch events:
	 * - GOODIX_BERLIN_HEADER_SIZE = 8 bytes
	 * - GOODIX_BERLIN_TOUCH_SIZE * 2 = 16 bytes
	 * - GOODIX_BERLIN_CHECKLSUM_SIZE = 2 bytes
	 * For a total of 26 bytes.
	 *
	 * If only a single finger is reported, we will read 8 bytes more than
	 * needed:
	 * - bytes 0-7:   Header (GOODIX_BERLIN_HEADER_SIZE)
	 * - bytes 8-15:  Finger 0 Data
	 * - bytes 24-25: Checksum
	 * - bytes 18-25: Unused 8 bytes
	 *
	 * If 2 fingers are reported, we would have read the exact needed
	 * amount of data and checksum would be at the end of the buffer:
	 * - bytes 0-7:   Header (GOODIX_BERLIN_HEADER_SIZE)
	 * - bytes 8-15:  Finger 0 Bytes 0-7
	 * - bytes 16-23: Finger 1 Bytes 0-7
	 * - bytes 24-25: Checksum
	 *
	 * If more than 2 fingers were reported, the "Checksum" bytes would
	 * in fact contain part of the next finger data, and then
	 * goodix_berlin_get_remaining_contacts() would complete the buffer
	 * with the missing bytes, including the trailing checksum.
	 * For example, if 3 fingers are reported, then we would do:
	 * Read 1:
	 * - bytes 0-7:   Header (GOODIX_BERLIN_HEADER_SIZE)
	 * - bytes 8-15:  Finger 0 Bytes 0-7
	 * - bytes 16-23: Finger 1 Bytes 0-7
	 * - bytes 24-25: Finger 2 Bytes 0-1
	 * Read 2 (with length of (3 - 2) * 8 = 8 bytes):
	 * - bytes 26-31: Finger 2 Bytes 2-7
	 * - bytes 32-33: Checksum
	 */
	error = regmap_raw_read(cd->regmap, cd->touch_data_addr,
				&cd->event,
				GOODIX_BERLIN_HEADER_SIZE +
					2 * GOODIX_BERLIN_TOUCH_SIZE +
					GOODIX_BERLIN_CHECKSUM_SIZE);
	if (error) {
		dev_warn_ratelimited(cd->dev,
				     "failed get event head data: %d\n", error);
		goto out;
	}

	if (cd->event.hdr.status == 0)
		goto out;

	if (!goodix_berlin_checksum_valid((u8 *)&cd->event.hdr,
					  GOODIX_BERLIN_HEADER_SIZE)) {
		dev_warn_ratelimited(cd->dev,
				     "touch head checksum error: %*ph\n",
				     (int)GOODIX_BERLIN_HEADER_SIZE,
				     &cd->event.hdr);
		goto out_clear;
	}

	if (READ_ONCE(cd->gesture_mode)) {
		goodix_berlin_gesture_irq(cd);
		goto out;
	}

	if (cd->event.hdr.status & GOODIX_BERLIN_TOUCH_EVENT) {
		if (READ_ONCE(cd->palm_status)) {
			if (cd->event.hdr.request_type & GOODIX_BERLIN_LARGE_TOUCH_EVENT) {
				if (!READ_ONCE(cd->palm_active)) {
					WRITE_ONCE(cd->palm_active, true);
					update_palm_sensor_value(1);
				}
				goto out_clear;
			} else if (READ_ONCE(cd->palm_active)) {
				WRITE_ONCE(cd->palm_active, false);
				update_palm_sensor_value(0);
			}
		} else if (READ_ONCE(cd->palm_active)) {
			WRITE_ONCE(cd->palm_active, false);
			update_palm_sensor_value(0);
		}
		goodix_berlin_touch_handler(cd);
	}

	if (cd->event.hdr.status & GOODIX_BERLIN_REQUEST_EVENT) {
		switch (cd->event.hdr.request_type) {
		case GOODIX_BERLIN_REQUEST_CODE_RESET:
			if (cd->reset_gpio) {
				goodix_berlin_request_handle_reset(cd);
				schedule_work(&cd->reapply_work);
			}
			break;

		default:
			dev_warn(cd->dev, "unsupported request code 0x%x\n",
				 cd->event.hdr.request_type);
		}
	}


out_clear:
	/* Clear up status field */
	regmap_write(cd->regmap, cd->touch_data_addr, 0);

out:
	return IRQ_HANDLED;
}

static int goodix_berlin_input_dev_config(struct goodix_berlin_core *cd,
					  const struct input_id *id)
{
	struct input_dev *input_dev;
	int error;

	input_dev = devm_input_allocate_device(cd->dev);
	if (!input_dev)
		return -ENOMEM;

	cd->input_dev = input_dev;
	input_set_drvdata(input_dev, cd);

	input_dev->name = "Goodix Berlin Capacitive TouchScreen";
	input_dev->phys = "input/ts";

	input_dev->id = *id;

	input_set_abs_params(cd->input_dev, ABS_MT_POSITION_X,
			     0, SZ_64K - 1, 0, 0);
	input_set_abs_params(cd->input_dev, ABS_MT_POSITION_Y,
			     0, SZ_64K - 1, 0, 0);
	input_set_abs_params(cd->input_dev, ABS_MT_TOUCH_MAJOR, 0, 255, 0, 0);
	input_set_capability(cd->input_dev, EV_KEY, KEY_WAKEUP);
	input_set_capability(cd->input_dev, EV_KEY, KEY_GOTO);

	touchscreen_parse_properties(cd->input_dev, true, &cd->props);

	/*
	 * The resolution of these touchscreens is about 10 units/mm, the actual
	 * resolution does not matter much since we set INPUT_PROP_DIRECT.
	 * Set it to 10 to ensure userspace isn't off by an order of magnitude.
	 */
	input_abs_set_res(cd->input_dev, ABS_MT_POSITION_X, 10);
	input_abs_set_res(cd->input_dev, ABS_MT_POSITION_Y, 10);

	error = input_mt_init_slots(cd->input_dev, GOODIX_BERLIN_MAX_TOUCH,
				    INPUT_MT_DIRECT | INPUT_MT_DROP_UNUSED);
	if (error)
		return error;

	error = input_register_device(cd->input_dev);
	if (error)
		return error;

	return 0;
}

static int goodix_berlin_suspend(struct device *dev)
{
	struct goodix_berlin_core *cd = dev_get_drvdata(dev);

	disable_irq(cd->irq);
	if (READ_ONCE(cd->gesture_mode))
		return 0;
	goodix_berlin_power_off(cd);

	return 0;
}

static int goodix_berlin_resume(struct device *dev)
{
	struct goodix_berlin_core *cd = dev_get_drvdata(dev);
	int error;

	if (READ_ONCE(cd->gesture_mode)) {
		enable_irq(cd->irq);
		return 0;
	}

	error = goodix_berlin_power_on(cd);
	if (error)
		return error;

	enable_irq(cd->irq);
	schedule_work(&cd->reapply_work);

	return 0;
}

EXPORT_GPL_SIMPLE_DEV_PM_OPS(goodix_berlin_pm_ops,
			     goodix_berlin_suspend, goodix_berlin_resume);

static void goodix_berlin_power_off_act(void *data)
{
	struct goodix_berlin_core *cd = data;

	goodix_berlin_power_off(cd);
}

static void goodix_berlin_cleanup_act(void *data)
{
	struct goodix_berlin_core *cd = data;

	power_supply_unreg_notifier(&cd->charger_notifier);
	cancel_delayed_work_sync(&cd->panel_work);
	cancel_work_sync(&cd->blank_work);
	cancel_work_sync(&cd->game_work);
	cancel_work_sync(&cd->charger_work);
	cancel_work_sync(&cd->reapply_work);
	if (cd->panel_cookie)
		panel_event_notifier_unregister(cd->panel_cookie);
	if (goodix_berlin_xm_cd == cd)
		goodix_berlin_xm_cd = NULL;
}

static ssize_t registers_read(struct file *filp, struct kobject *kobj,
			      const struct bin_attribute *bin_attr,
			      char *buf, loff_t off, size_t count)
{
	struct device *dev = kobj_to_dev(kobj);
	struct goodix_berlin_core *cd = dev_get_drvdata(dev);
	int error;

	error = regmap_raw_read(cd->regmap, off, buf, count);

	return error ? error : count;
}

static ssize_t registers_write(struct file *filp, struct kobject *kobj,
			       const struct bin_attribute *bin_attr,
			       char *buf, loff_t off, size_t count)
{
	struct device *dev = kobj_to_dev(kobj);
	struct goodix_berlin_core *cd = dev_get_drvdata(dev);
	int error;

	error = regmap_raw_write(cd->regmap, off, buf, count);

	return error ? error : count;
}

static ssize_t switch_report_rate_show(struct device *dev,
				       struct device_attribute *attr, char *buf)
{
	struct goodix_berlin_core *cd = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%s\n",
			READ_ONCE(cd->report_rate) ? "480HZ" : "240HZ");
}

static ssize_t switch_report_rate_store(struct device *dev,
					struct device_attribute *attr,
					const char *buf, size_t count)
{
	struct goodix_berlin_core *cd = dev_get_drvdata(dev);
	bool on;

	if (kstrtobool(buf, &on))
		return -EINVAL;

	goodix_berlin_apply_report_rate(cd, on);
	return count;
}

static DEVICE_ATTR_RW(switch_report_rate);

static ssize_t game_mode_show(struct device *dev,
			      struct device_attribute *attr, char *buf)
{
	struct goodix_berlin_core *cd = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n",
			!!READ_ONCE(cd->touch_mode[Touch_Game_Mode][GET_CUR_VALUE]));
}

static ssize_t game_mode_store(struct device *dev,
			       struct device_attribute *attr,
			       const char *buf, size_t count)
{
	bool on;
	int ret;

	if (kstrtobool(buf, &on))
		return -EINVAL;

	ret = goodix_berlin_xm_set_mode(Touch_Game_Mode, on);
	return ret ? ret : count;
}

static DEVICE_ATTR_RW(game_mode);

static struct attribute *goodix_berlin_attrs[] = {
	&dev_attr_switch_report_rate.attr,
	&dev_attr_game_mode.attr,
	NULL,
};

static const BIN_ATTR_ADMIN_RW(registers, 0);

static const struct bin_attribute *const goodix_berlin_bin_attrs[] = {
	&bin_attr_registers,
	NULL,
};

static const struct attribute_group goodix_berlin_attr_group = {
	.attrs = goodix_berlin_attrs,
	.bin_attrs = goodix_berlin_bin_attrs,
};

const struct attribute_group *goodix_berlin_groups[] = {
	&goodix_berlin_attr_group,
	NULL,
};
EXPORT_SYMBOL_GPL(goodix_berlin_groups);

int goodix_berlin_probe(struct device *dev, int irq, const struct input_id *id,
			struct regmap *regmap,
			const struct goodix_berlin_ic_data *ic_data)
{
	struct goodix_berlin_core *cd;
	int error;

	if (irq <= 0) {
		dev_err(dev, "Missing interrupt number\n");
		return -EINVAL;
	}

	cd = devm_kzalloc(dev, sizeof(*cd), GFP_KERNEL);
	if (!cd)
		return -ENOMEM;

	cd->dev = dev;
	cd->regmap = regmap;
	cd->irq = irq;
	cd->ic_data = ic_data;

	cd->reset_gpio = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(cd->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(cd->reset_gpio),
				     "Failed to request reset gpio\n");

	cd->avdd = devm_regulator_get(dev, "avdd");
	if (IS_ERR(cd->avdd))
		return dev_err_probe(dev, PTR_ERR(cd->avdd),
				     "Failed to request avdd regulator\n");

	cd->vddio = devm_regulator_get(dev, "vddio");
	if (IS_ERR(cd->vddio))
		return dev_err_probe(dev, PTR_ERR(cd->vddio),
				     "Failed to request vddio regulator\n");

	error = goodix_berlin_power_on(cd);
	if (error) {
		dev_err(dev, "failed power on");
		return error;
	}

	error = devm_add_action_or_reset(dev, goodix_berlin_power_off_act, cd);
	if (error)
		return error;

	error = goodix_berlin_read_version(cd);
	if (error) {
		dev_err(dev, "failed to get version info");
		return error;
	}

	error = goodix_berlin_get_ic_info(cd);
	if (error) {
		dev_err(dev, "invalid ic info, abort");
		return error;
	}

	error = goodix_berlin_input_dev_config(cd, id);
	if (error) {
		dev_err(dev, "failed set input device");
		return error;
	}

	error = devm_request_threaded_irq(dev, cd->irq, NULL, goodix_berlin_irq,
					  IRQF_ONESHOT, "goodix-berlin", cd);
	if (error) {
		dev_err(dev, "request threaded irq failed: %d\n", error);
		return error;
	}

	dev_set_drvdata(dev, cd);
	device_init_wakeup(dev, true);

	mutex_init(&cd->dt2w_lock);
	goodix_berlin_init_touchmode(cd);
	INIT_WORK(&cd->blank_work, goodix_berlin_blank_work);
	INIT_WORK(&cd->game_work, goodix_berlin_game_work);
	INIT_WORK(&cd->charger_work, goodix_berlin_charger_work);
	INIT_WORK(&cd->reapply_work, goodix_berlin_reapply_work);
	INIT_DELAYED_WORK(&cd->panel_work, goodix_berlin_panel_work);
	cd->charger_notifier.notifier_call = goodix_berlin_charger_cb;
	power_supply_reg_notifier(&cd->charger_notifier);
	error = devm_add_action_or_reset(dev, goodix_berlin_cleanup_act, cd);
	if (error)
		return error;
	schedule_delayed_work(&cd->panel_work, 0);
	schedule_work(&cd->charger_work);

	dev_dbg(dev, "Goodix Berlin %s Touchscreen Controller",
		cd->fw_version.patch_pid);

	return 0;
}
EXPORT_SYMBOL_GPL(goodix_berlin_probe);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Goodix Berlin Core Touchscreen driver");
MODULE_AUTHOR("Neil Armstrong <neil.armstrong@linaro.org>");
