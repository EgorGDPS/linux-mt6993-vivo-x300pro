// SPDX-License-Identifier: GPL-2.0-only
/*
 * Sensors behind the MT6993 SCP (sensor coprocessor) on the vivo X300 Pro (PD2502).
 *
 * The bootloader loads and verifies vivo's SCP firmware but leaves the cores in
 * reset. This driver starts them, talks to the firmware's sensor hub through
 * mailbox 1 and shared memory, and offers each sensor as a polled IIO device.
 * A sensor runs only while something reads it.
 *
 * Message formats were worked out from MediaTek's GPL sensorhub 2.0 sources and
 * checked against the firmware on the phone. vivo's data items are 44 bytes, not
 * 36 as in other trees; the firmware asserts on a wrong item size.
 */
#include <linux/arm-smccc.h>
#include <linux/completion.h>
#include <linux/crc32.h>
#include <linux/delay.h>
#include <linux/iio/iio.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/irqdomain.h>
#include <linux/ioport.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/random.h>
#include <linux/unaligned.h>
#include <linux/vmalloc.h>
#include <linux/workqueue.h>
#include <dt-bindings/interrupt-controller/arm-gic.h>

#define DRV			"mt6993-scp-sensors"

#define SIP_SCP_DVFS		0xc2000232
#define SIP_SCP_CTRL		0xc2000528
#define DVFS_RESOURCE_REQ	1
#define SCP_REQ_26M		1
#define SCP_RESET_RELEASE	3

/* registers */
#define SCP_CORE0		0x1df30000
#define CORE_STATUS		0x70
#define CORE_WDT_IRQ		0x30
#define CORE_WDT_CFG		0x34
#define CORE_PC			0x80
#define WDT_CFG_RESET		0x000fffff	/* value while the core has never run */
#define SCP_CFG_AP		0x1df50000
#define CFG_AP_SPM_CLR		0x18
#define SCP_MBOX(n)		(0x1dfa0000 + (n) * 0x10000)
#define MBOX_SET		0x100
#define MBOX_CLR		0x10c
#define NUM_MBOX		5
#define INFRACFG_AO		0x10001000
#define SCP_WAKE_STA		0xb10
#define SCP_WAKE_SET		0xb14
#define SCP_WAKE_CLR		0xb18
#define WAKE_KEY		0xa0
#define WAKE_LOCK		0
#define WAKE_UNLOCK		1

/* A message's words start at pin * 8 bytes; the pin is also its interrupt bit. */
#define MB0_READY_PIN		27
#define MB1_CTRL_PIN		3
#define MB1_NOTIFY_PIN		11
#define MB1_ACK_PIN		18
#define MB1_EVENT_PIN		19

/* shared memory, offsets from the start of LK's reserve-memory-scp_share */
#define SHM_SIZE		0xae0000
#define SHM_RING		0x5e6700
#define SHM_RING_SIZE		0x100000
#define SHM_WIDE		0x8a3700
#define SHM_WIDE_SIZE		0x10000
#define SHM_TX			0x8b3700
#define SHM_RX			0x8b5700
#define SHM_BUF_SIZE		0x2000
#define SHM_MAGIC		0xdeadbeef

#define RING_RP			0
#define RING_WP			4
#define RING_BYTES		8
#define RING_ITEM		12
#define RING_HDR		16
#define ITEM_SIZE		44
#define WIDE_ITEM_SIZE		76

#define LK_LOG_BASE		0x47ff70000ULL
#define LK_LOG_SIZE		0x80000

enum { CTRL_DISABLE, CTRL_ENABLE, CTRL_CONFIG = 4, CTRL_SHARE_MEMORY = 11 };
enum { EVENT_DATA, EVENT_FULL, EVENT_WIDE, EVENT_WIDE_FULL, EVENT_READY,
       EVENT_CUSTOM = 8, EVENT_BUFFER };

#define LIST_BYTES		4096
#define LIST_ENTRY		44

#define PERIOD_NS		100000000LL
#define IDLE_MS			3000
#define FIRST_SAMPLE_MS		1000

struct scp;

struct scp_sensor {
	struct scp *scp;
	const char *label;
	u8 type;
	u32 gain;
	/* serialises enable, disable and the wait for a first sample */
	struct mutex lock;
	bool on, valid;
	s32 val[3];
	struct completion sample;
	struct delayed_work idle;
};

struct scp {
	struct device *dev;
	void __iomem *mbox[NUM_MBOX], *core0, *cfg_ap, *infra;
	u8 __iomem *shm;
	phys_addr_t shm_phys;
	int irq[NUM_MBOX];
	int mapped;
	/* one message at a time; also protects seq */
	struct mutex msg_lock;
	/* protects samples and message copies against the interrupt handler */
	spinlock_t lock;
	bool was_running;
	struct completion booted, ack, ready, reply;
	u8 ack_msg[8];
	u32 reply_msg[7];
	u8 seq;
	struct scp_sensor *sensor[128];
};

static bool log_raw;
module_param(log_raw, bool, 0644);
MODULE_PARM_DESC(log_raw, "Log every sample as the firmware sent it");

/*
 * Both are properties of one phone and come from user space. Without its baseline
 * the under-display proximity sensor cannot tell a face from the display itself.
 */
static int ps_bias;
module_param(ps_bias, int, 0444);
MODULE_PARM_DESC(ps_bias, "Proximity baseline from vivo's calibration (0: none)");
static int panel_id;
module_param(panel_id, int, 0444);
MODULE_PARM_DESC(panel_id, "Display panel ID for the light sensor (0: none)");

static u8 scp_crc8(const u8 *p, int n)
{
	u8 c = 0;
	int i;

	while (n--)
		for (c ^= *p++, i = 0; i < 8; i++)
			c = c & 1 ? (c >> 1) ^ 0x8c : c >> 1;
	return c;
}

/* Tell the SCP to stay awake (or that it may sleep) around a mailbox write. */
static int scp_wake(struct scp *scp, int bit)
{
	u32 v;
	int i, ret = -ETIMEDOUT;

	writel(WAKE_KEY | BIT(bit), scp->infra + SCP_WAKE_SET);
	for (i = 0; i < 100; i++) {
		v = readl(scp->infra + SCP_WAKE_STA);
		if ((v & WAKE_KEY) != WAKE_KEY)
			break;
		if (!(v & BIT(bit))) {
			ret = 0;
			break;
		}
		usleep_range(50, 100);
	}
	writel(WAKE_KEY | BIT(bit), scp->infra + SCP_WAKE_CLR);
	return ret;
}

static int scp_send(struct scp *scp, int pin, const void *msg, int len)
{
	void __iomem *mb = scp->mbox[1];
	int i, ret;

	lockdep_assert_held(&scp->msg_lock);
	ret = scp_wake(scp, WAKE_LOCK);
	if (ret)
		return ret;
	for (i = 0; i < 20 && readl(mb + MBOX_SET) & BIT(pin); i++)
		usleep_range(500, 1000);
	if (readl(mb + MBOX_SET) & BIT(pin)) {
		ret = -EBUSY;
	} else {
		for (i = 0; i < len; i += 4)
			writel(get_unaligned((u32 *)(msg + i)), mb + pin * 8 + i);
		writel(BIT(pin), mb + MBOX_SET);
	}
	if (scp_wake(scp, WAKE_UNLOCK))
		dev_warn(scp->dev, "SCP did not confirm the wake release\n");
	return ret;
}

/* Control message: the firmware answers with a return code. */
static int scp_ctrl(struct scp *scp, u8 type, u8 cmd, const void *data, u8 len)
{
	u8 m[64] = {}, ack[8];
	int try, ret = -EINVAL;

	if (len > sizeof(m) - 8)
		return ret;
	mutex_lock(&scp->msg_lock);
	for (try = 0; try < 3; try++) {
		m[0] = scp->seq++;	/* the firmware drops a repeated number */
		m[1] = type;
		m[2] = cmd;
		m[3] = len;
		m[4] = scp_crc8(m, 4);
		memcpy(m + 8, data, len);
		reinit_completion(&scp->ack);
		ret = scp_send(scp, MB1_CTRL_PIN, m, round_up(8 + len, 4));
		if (ret)
			break;
		ret = -ETIMEDOUT;
		if (!wait_for_completion_timeout(&scp->ack, msecs_to_jiffies(200)))
			continue;
		spin_lock_irq(&scp->lock);
		memcpy(ack, scp->ack_msg, sizeof(ack));
		spin_unlock_irq(&scp->lock);
		if (ack[4] != scp_crc8(ack, 4) || memcmp(ack, m, 3))
			continue;
		ret = (s8)ack[3] < 0 ? -EREMOTEIO : 0;
		break;
	}
	mutex_unlock(&scp->msg_lock);
	return ret;
}

/* Notification: the firmware answers with one of its own, or not at all (done NULL). */
static int scp_notify(struct scp *scp, u8 type, u8 cmd, const void *data, u8 len,
		      struct completion *done, int ms)
{
	u8 m[28] = {};
	int try, ret = -EINVAL;

	if (len > sizeof(m) - 8)
		return ret;
	mutex_lock(&scp->msg_lock);
	for (try = 0; try < 3; try++) {
		m[0] = scp->seq++;
		m[1] = type;
		m[2] = cmd;
		m[3] = len;
		m[4] = scp_crc8(m, 4);
		if (len)
			memcpy(m + 8, data, len);
		if (done)
			reinit_completion(done);
		ret = scp_send(scp, MB1_NOTIFY_PIN, m, sizeof(m));
		if (ret || !done)
			break;
		if (wait_for_completion_timeout(done, msecs_to_jiffies(ms)))
			break;
		ret = -ETIMEDOUT;
	}
	mutex_unlock(&scp->msg_lock);
	return ret;
}

static void scp_ring_init(struct scp *scp, u32 ofs, u32 bytes, u32 item)
{
	writel(0, scp->shm + ofs + RING_RP);
	writel(0, scp->shm + ofs + RING_WP);
	writel((bytes - RING_HDR) / item * item, scp->shm + ofs + RING_BYTES);
	writel(item, scp->shm + ofs + RING_ITEM);
}

static void scp_ring_read(struct scp *scp, u32 ofs, u32 space, u32 item, u32 wp)
{
	u8 __iomem *ring = scp->shm + ofs;
	u32 bytes = (space - RING_HDR) / item * item;
	u32 rp = readl(ring + RING_RP), head;
	int i;

	if (wp >= bytes || rp >= bytes || wp % item || rp % item) {
		dev_err_ratelimited(scp->dev, "bad ring position %u/%u\n", rp, wp);
		return;
	}
	for (; rp != wp; rp = (rp + item) % bytes) {
		struct scp_sensor *s;
		s32 v[3];

		head = readl(ring + RING_HDR + rp);
		for (i = 0; i < 3; i++)
			v[i] = readl(ring + RING_HDR + rp + 12 + i * 4);
		if (log_raw)
			dev_info(scp->dev, "type %u action %u: %d %d %d\n", head & 0xff,
				 head >> 8 & 0xff, v[0], v[1], v[2]);
		s = (head & 0xff) < ARRAY_SIZE(scp->sensor) ? scp->sensor[head & 0xff] : NULL;
		if (!s || head >> 8 & 0xff)	/* action 0 is a sample */
			continue;
		spin_lock_irq(&scp->lock);
		memcpy(s->val, v, sizeof(v));
		s->valid = true;
		spin_unlock_irq(&scp->lock);
		complete_all(&s->sample);
	}
	writel(rp, ring + RING_RP);
}

static void scp_event(struct scp *scp, const u32 *m)
{
	const u8 *b = (const u8 *)m;

	if (b[4] != scp_crc8(b, 4)) {
		dev_err_ratelimited(scp->dev, "corrupt event %*ph\n", 8, b);
		return;
	}
	switch (b[2]) {
	case EVENT_DATA:
	case EVENT_FULL:
		scp_ring_read(scp, SHM_RING, SHM_RING_SIZE, ITEM_SIZE, m[2]);
		break;
	case EVENT_WIDE:
	case EVENT_WIDE_FULL:
		scp_ring_read(scp, SHM_WIDE, SHM_WIDE_SIZE, WIDE_ITEM_SIZE, m[2]);
		break;
	case EVENT_READY:
		complete(&scp->ready);
		break;
	case EVENT_BUFFER:
		spin_lock_irq(&scp->lock);
		memcpy(scp->reply_msg, m, sizeof(scp->reply_msg));
		spin_unlock_irq(&scp->lock);
		complete(&scp->reply);
		break;
	}
}

static irqreturn_t scp_irq(int irq, void *data)
{
	struct scp *scp = data;
	u32 msg[7], st;
	int n, i;

	for (n = 0; n < NUM_MBOX && scp->irq[n] != irq; n++)
		;
	if (n == NUM_MBOX)
		return IRQ_NONE;
	st = readl(scp->mbox[n] + MBOX_CLR);
	if (!st)
		return IRQ_NONE;
	if (n == 1 && st & BIT(MB1_ACK_PIN)) {
		spin_lock_irq(&scp->lock);
		for (i = 0; i < 2; i++)
			put_unaligned(readl(scp->mbox[1] + MB1_ACK_PIN * 8 + i * 4),
				      (u32 *)scp->ack_msg + i);
		spin_unlock_irq(&scp->lock);
	}
	if (n == 1 && st & BIT(MB1_EVENT_PIN))
		for (i = 0; i < 7; i++)
			msg[i] = readl(scp->mbox[1] + MB1_EVENT_PIN * 8 + i * 4);

	/* Free the slots before acting on the copies; other pins have no user here. */
	writel(1, scp->cfg_ap + CFG_AP_SPM_CLR);
	writel(st, scp->mbox[n] + MBOX_CLR);

	if (n == 0 && st & BIT(MB0_READY_PIN))
		complete(&scp->booted);
	if (n == 1 && st & BIT(MB1_ACK_PIN))
		complete(&scp->ack);
	if (n == 1 && st & BIT(MB1_EVENT_PIN))
		scp_event(scp, msg);
	return IRQ_HANDLED;
}

static void scp_sensor_idle(struct work_struct *work)
{
	struct scp_sensor *s = container_of(to_delayed_work(work), struct scp_sensor, idle);
	int ret;

	mutex_lock(&s->lock);
	if (s->on) {
		ret = scp_ctrl(s->scp, s->type, CTRL_DISABLE, NULL, 0);
		if (ret)
			dev_warn(s->scp->dev, "%s: disable failed: %d\n", s->label, ret);
		s->on = false;
	}
	mutex_unlock(&s->lock);
}

static int scp_sensor_get(struct scp_sensor *s, int axis, int *val)
{
	__le64 batch[2] = { cpu_to_le64(PERIOD_NS), 0 };
	int ret = 0;

	mutex_lock(&s->lock);
	if (!s->on) {
		spin_lock_irq(&s->scp->lock);
		s->valid = false;
		spin_unlock_irq(&s->scp->lock);
		reinit_completion(&s->sample);
		ret = scp_ctrl(s->scp, s->type, CTRL_ENABLE, batch, sizeof(batch));
		if (ret)
			goto out;
		s->on = true;
	}
	mod_delayed_work(system_percpu_wq, &s->idle, msecs_to_jiffies(IDLE_MS));
	if (!wait_for_completion_timeout(&s->sample, msecs_to_jiffies(FIRST_SAMPLE_MS))) {
		ret = -ETIMEDOUT;
		goto out;
	}
	spin_lock_irq(&s->scp->lock);
	if (s->valid)
		*val = s->val[axis];
	else
		ret = -EAGAIN;
	spin_unlock_irq(&s->scp->lock);
out:
	mutex_unlock(&s->lock);
	return ret;
}

/* IEEE 754 single, as the firmware sends lux, to thousandths; negatives read 0. */
static int scp_float_to_milli(u32 f)
{
	int exp = (f >> 23 & 0xff) - 127 - 23;
	u64 m = (u64)((f & GENMASK(22, 0)) | BIT(23)) * 1000;

	if (f & BIT(31) || !(f >> 23))
		return 0;
	if (exp >= 0)
		return exp > 7 ? INT_MAX : min_t(u64, m << exp, INT_MAX);
	return exp < -40 ? 0 : min_t(u64, m >> -exp, INT_MAX);
}

static int scp_read_raw(struct iio_dev *iio, struct iio_chan_spec const *chan,
			int *val, int *val2, long mask)
{
	struct scp_sensor *s = *(struct scp_sensor **)iio_priv(iio);
	int ret;

	switch (mask) {
	case IIO_CHAN_INFO_RAW:
		ret = scp_sensor_get(s, chan->scan_index, val);
		if (ret)
			return ret;
		/* firmware: distance in cm; IIO: larger means closer */
		if (chan->type == IIO_PROXIMITY)
			*val = *val < 1;
		if (chan->type == IIO_LIGHT)
			*val = scp_float_to_milli(*val);
		return IIO_VAL_INT;
	case IIO_CHAN_INFO_SCALE:
		*val = 1;
		*val2 = s->gain;
		if (chan->type == IIO_MAGN)
			*val2 = s->gain * 100;	/* microtesla to gauss */
		if (chan->type == IIO_LIGHT)
			*val2 = 1000;
		return IIO_VAL_FRACTIONAL;
	}
	return -EINVAL;
}

static const struct iio_info scp_iio_info = {
	.read_raw = scp_read_raw,
};

static ssize_t scp_nearlevel(struct iio_dev *iio, uintptr_t priv,
			     const struct iio_chan_spec *chan, char *buf)
{
	return sysfs_emit(buf, "1\n");
}

static const struct iio_chan_spec_ext_info scp_prox_ext[] = {
	{ .name = "nearlevel", .shared = IIO_SEPARATE, .read = scp_nearlevel },
	{ }
};

/*
 * The firmware uses Android's axes: upright reads +Y, face up reads +Z.
 * iio-sensor-proxy wants upright as -Y and face up as +Z, half a turn around Z.
 */
static const struct iio_mount_matrix scp_accel_matrix = {
	.rotation = { "-1", "0", "0", "0", "-1", "0", "0", "0", "1" },
};

static const struct iio_mount_matrix *scp_get_matrix(const struct iio_dev *iio,
						     const struct iio_chan_spec *chan)
{
	return &scp_accel_matrix;
}

static const struct iio_chan_spec_ext_info scp_accel_ext[] = {
	IIO_MOUNT_MATRIX(IIO_SHARED_BY_TYPE, scp_get_matrix),
	{ }
};

#define AXIS(_type, _axis, _i, _ext) {					\
	.type = _type,							\
	.modified = 1,							\
	.channel2 = IIO_MOD_##_axis,					\
	.info_mask_separate = BIT(IIO_CHAN_INFO_RAW),			\
	.info_mask_shared_by_type = BIT(IIO_CHAN_INFO_SCALE),		\
	.scan_index = _i,						\
	.ext_info = _ext,						\
}
#define AXES(_type, _ext) \
	{ AXIS(_type, X, 0, _ext), AXIS(_type, Y, 1, _ext), AXIS(_type, Z, 2, _ext) }

static const struct iio_chan_spec scp_accel_ch[] = AXES(IIO_ACCEL, scp_accel_ext);
static const struct iio_chan_spec scp_gyro_ch[] = AXES(IIO_ANGL_VEL, NULL);
static const struct iio_chan_spec scp_magn_ch[] = AXES(IIO_MAGN, NULL);
static const struct iio_chan_spec scp_light_ch[] = {
	{ .type = IIO_LIGHT,
	  .info_mask_separate = BIT(IIO_CHAN_INFO_RAW) | BIT(IIO_CHAN_INFO_SCALE) },
};
static const struct iio_chan_spec scp_prox_ch[] = {
	{ .type = IIO_PROXIMITY, .info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
	  .ext_info = scp_prox_ext },
};

static const struct {
	const char *name;
	const struct iio_chan_spec *ch;
	u8 type, num;
} scp_sensors[] = {
	{ "scp-accel", scp_accel_ch, 1, ARRAY_SIZE(scp_accel_ch) },
	{ "scp-magn", scp_magn_ch, 2, ARRAY_SIZE(scp_magn_ch) },
	{ "scp-gyro", scp_gyro_ch, 4, ARRAY_SIZE(scp_gyro_ch) },
	{ "scp-light", scp_light_ch, 5, ARRAY_SIZE(scp_light_ch) },
	{ "scp-proximity", scp_prox_ch, 8, ARRAY_SIZE(scp_prox_ch) },
};

static void scp_sensor_stop(void *data)
{
	struct scp_sensor *s = data;

	cancel_delayed_work_sync(&s->idle);
	scp_sensor_idle(&s->idle.work);
}

static int scp_add_sensor(struct scp *scp, int idx, u32 gain)
{
	struct scp_sensor *s;
	struct iio_dev *iio;
	int ret;

	s = devm_kzalloc(scp->dev, sizeof(*s), GFP_KERNEL);
	iio = devm_iio_device_alloc(scp->dev, sizeof(s));
	if (!s || !iio)
		return -ENOMEM;
	s->scp = scp;
	s->label = scp_sensors[idx].name;
	s->type = scp_sensors[idx].type;
	s->gain = gain;
	mutex_init(&s->lock);
	init_completion(&s->sample);
	INIT_DELAYED_WORK(&s->idle, scp_sensor_idle);
	*(struct scp_sensor **)iio_priv(iio) = s;
	iio->name = s->label;
	iio->info = &scp_iio_info;
	iio->modes = INDIO_DIRECT_MODE;
	iio->channels = scp_sensors[idx].ch;
	iio->num_channels = scp_sensors[idx].num;
	scp->sensor[s->type] = s;
	ret = devm_add_action_or_reset(scp->dev, scp_sensor_stop, s);
	if (ret)
		return ret;
	return devm_iio_device_register(scp->dev, iio);
}

/* Ask the firmware which sensors it has and register the ones known here. */
static int scp_add_sensors(struct scp *scp)
{
	/* checksum, then { seq, type, channel and command, sub, tx, rx }, length */
	__le32 h[5] = { 0, 0, 0, cpu_to_le32(LIST_BYTES), cpu_to_le32(LIST_BYTES) };
	u32 crc, len;
	u8 *list, name[16];
	int i, j, ret;

	h[0] = cpu_to_le32(~crc32_le(~0, (u8 *)&h[1], 16));
	memcpy_toio(scp->shm + SHM_TX + 4, h, sizeof(h));
	ret = scp_notify(scp, 0, EVENT_BUFFER, &h[1], 12, &scp->reply, 200);
	if (ret)
		return ret;

	list = devm_kzalloc(scp->dev, LIST_BYTES + 20, GFP_KERNEL);
	if (!list)
		return -ENOMEM;
	memcpy_fromio(list, scp->shm + SHM_RX + 4, 20);
	len = get_unaligned_le32(list + 12);
	if (len > LIST_BYTES)
		return -EPROTO;
	memcpy_fromio(list, scp->shm + SHM_RX + 4, 20 + len);
	crc = ~crc32_le(~0, list + 4, 16 + len);
	if (crc != get_unaligned_le32(list))
		return -EBADMSG;

	for (i = 0; i + LIST_ENTRY <= len; i += LIST_ENTRY) {
		u8 *e = list + 20 + i;
		u32 gain = get_unaligned_le32(e + 4);

		strscpy(name, e + 9, sizeof(name));
		dev_dbg(scp->dev, "sensor %u gain %u %s\n", e[0], gain, name);
		for (j = 0; j < ARRAY_SIZE(scp_sensors); j++) {
			if (scp_sensors[j].type != e[0] || !gain || scp->sensor[e[0]])
				continue;
			ret = scp_add_sensor(scp, j, gain);
			if (ret)
				return ret;
			dev_info(scp->dev, "%s: %s\n", scp_sensors[j].name, name);
		}
	}
	return 0;
}

/* What vivo's sensor service tells the firmware at start. */
static void scp_send_calibration(struct scp *scp)
{
	/* custom command { 11, bytes sent, bytes expected, 0 }, panel */
	__le32 cmd[2] = { cpu_to_le32(0x010b), cpu_to_le32(panel_id) };
	__le32 bias = cpu_to_le32(ps_bias);
	int ret;

	if (panel_id > 0) {
		ret = scp_notify(scp, 5, EVENT_CUSTOM, cmd, sizeof(cmd), NULL, 0);
		dev_info(scp->dev, "panel ID %d: %d\n", panel_id, ret);
	}
	if (ps_bias > 0) {
		ret = scp_ctrl(scp, 8, CTRL_CONFIG, &bias, sizeof(bias));
		dev_info(scp->dev, "proximity baseline %d: %d\n", ps_bias, ret);
	}
}

/* LK places the shared memory and does not tell Linux; its log does. */
static phys_addr_t scp_find_shm(void)
{
	static const char tag[] = "name:reserve-memory-scp_share";
	unsigned long long start, size, found = 0;
	unsigned int idx, map;
	char *log, *line, *next;
	void *src;
	int i;

	src = memremap(LK_LOG_BASE, LK_LOG_SIZE, MEMREMAP_WB);
	log = vmalloc(LK_LOG_SIZE + 1);
	if (src && log) {
		memcpy(log, src, LK_LOG_SIZE);
		for (i = 0; i < LK_LOG_SIZE; i++)
			if (!log[i])
				log[i] = '\n';
		log[LK_LOG_SIZE] = 0;
		next = log;
		while ((line = strsep(&next, "\n"))) {
			char *p = strstr(line, "mblock-R[");

			if (!p || !strstr(p, tag) ||
			    sscanf(p, "mblock-R[%u].start: 0x%llx, size: 0x%llx map:%u",
				   &idx, &start, &size, &map) != 4)
				continue;
			if (size != SHM_SIZE || map || (found && found != start)) {
				found = 0;
				break;
			}
			found = start;
		}
	}
	vfree(log);
	if (src)
		memunmap(src);
	return found;
}

static bool scp_shm_ok(struct scp *scp)
{
	static const u32 marks[] = {
		SHM_TX, SHM_TX + SHM_BUF_SIZE - 4, SHM_RX, SHM_RX + SHM_BUF_SIZE - 4,
	};
	int i;

	for (i = 0; i < ARRAY_SIZE(marks); i++)
		if (readl(scp->shm + marks[i]) != SHM_MAGIC)
			return false;
	return true;
}

static int scp_boot(struct scp *scp)
{
	struct arm_smccc_res res;

	arm_smccc_smc(SIP_SCP_DVFS, DVFS_RESOURCE_REQ, SCP_REQ_26M, 0, 0, 0, 0, 0, &res);
	if (res.a0)
		return dev_err_probe(scp->dev, -EIO, "26 MHz request: %ld\n", (long)res.a0);

	/* The registers read 0 while a running SCP sleeps. */
	if (readl(scp->core0 + CORE_WDT_CFG) != WDT_CFG_RESET || readl(scp->core0 + CORE_PC)) {
		scp->was_running = true;
		return 0;
	}
	arm_smccc_smc(SIP_SCP_CTRL, SCP_RESET_RELEASE, 0, 0, 0, 0, 0, 0, &res);
	if (res.a0)
		return dev_err_probe(scp->dev, -EIO, "start: %ld\n", (long)res.a0);
	if (!wait_for_completion_timeout(&scp->booted, 5 * HZ))
		return dev_err_probe(scp->dev, -ETIMEDOUT, "firmware did not start\n");
	return 0;
}

static void scp_unmap_irqs(void *data)
{
	struct scp *scp = data;

	while (scp->mapped--)
		irq_dispose_mapping(scp->irq[scp->mapped]);
}

static int scp_request_irqs(struct scp *scp)
{
	static const u16 spi[NUM_MBOX] = { 0x1b8, 0x20a, 0x20b, 0x20c, 0x20d };
	struct device_node *np = of_find_compatible_node(NULL, NULL, "arm,gic-v3");
	int i, ret;

	if (!np)
		return -ENODEV;
	ret = devm_add_action_or_reset(scp->dev, scp_unmap_irqs, scp);
	for (i = 0; !ret && i < NUM_MBOX; i++) {
		struct irq_fwspec spec = {
			.fwnode = of_fwnode_handle(np),
			.param_count = 4,
			.param = { GIC_SPI, spi[i], IRQ_TYPE_LEVEL_HIGH, 0 },
		};

		scp->irq[i] = irq_create_fwspec_mapping(&spec);
		if (scp->irq[i] <= 0) {
			ret = -ENXIO;
			break;
		}
		scp->mapped++;
	}
	of_node_put(np);
	for (i = 0; !ret && i < NUM_MBOX; i++)
		ret = devm_request_threaded_irq(scp->dev, scp->irq[i], NULL, scp_irq,
						IRQF_ONESHOT, DRV, scp);
	return ret;
}

static int scp_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	u8 mem[36] = { 2 };	/* count, then { u8 kind, pad[3], u32 address } from byte 1 */
	struct scp *scp;
	int i, ret;

	scp = devm_kzalloc(dev, sizeof(*scp), GFP_KERNEL);
	if (!scp)
		return -ENOMEM;
	scp->dev = dev;
	scp->seq = get_random_u8();
	mutex_init(&scp->msg_lock);
	spin_lock_init(&scp->lock);
	init_completion(&scp->booted);
	init_completion(&scp->ack);
	init_completion(&scp->ready);
	init_completion(&scp->reply);

	scp->shm_phys = scp_find_shm();
	if (!scp->shm_phys)
		return dev_err_probe(dev, -ENODEV, "no SCP memory in the bootloader log\n");
	if (region_intersects(scp->shm_phys, SHM_SIZE, IORESOURCE_SYSTEM_RAM,
			      IORES_DESC_NONE) != REGION_DISJOINT)
		return dev_err_probe(dev, -EBUSY, "Linux uses the SCP memory at %pa\n",
				     &scp->shm_phys);

	for (i = 0; i < NUM_MBOX; i++) {
		scp->mbox[i] = devm_ioremap(dev, SCP_MBOX(i), 0x200);
		if (!scp->mbox[i])
			return -ENOMEM;
	}
	scp->core0 = devm_ioremap(dev, SCP_CORE0, 0x100);
	scp->cfg_ap = devm_ioremap(dev, SCP_CFG_AP, 0x100);
	scp->infra = devm_ioremap(dev, INFRACFG_AO, 0x1000);
	scp->shm = devm_ioremap_wc(dev, scp->shm_phys, SHM_SIZE);
	if (!scp->core0 || !scp->cfg_ap || !scp->infra || !scp->shm)
		return -ENOMEM;

	ret = scp_request_irqs(scp);
	if (ret)
		return dev_err_probe(dev, ret, "interrupts\n");
	ret = scp_boot(scp);
	if (ret)
		return ret;
	/* Answered only once per SCP start, so a reloaded driver gets no reply. */
	ret = scp_notify(scp, 0, EVENT_READY, NULL, 0, &scp->ready, 300);
	if (ret && !(scp->was_running && ret == -ETIMEDOUT))
		return dev_err_probe(dev, ret, "sensor hub did not answer\n");
	/* the firmware marks its buffers some time after it starts */
	for (i = 0; i < 100 && !scp_shm_ok(scp); i++)
		usleep_range(10000, 12000);
	if (!scp_shm_ok(scp))
		return dev_err_probe(dev, -ENODEV, "unexpected shared memory layout\n");

	scp_ring_init(scp, SHM_RING, SHM_RING_SIZE, ITEM_SIZE);
	scp_ring_init(scp, SHM_WIDE, SHM_WIDE_SIZE, WIDE_ITEM_SIZE);
	put_unaligned_le32(scp->shm_phys + SHM_RING, mem + 5);
	mem[9] = 1;
	put_unaligned_le32(scp->shm_phys + SHM_WIDE, mem + 13);
	ret = scp_ctrl(scp, 0, CTRL_SHARE_MEMORY, mem, sizeof(mem));
	if (ret)
		return dev_err_probe(dev, ret, "shared memory setup\n");
	ret = scp_add_sensors(scp);
	if (ret)
		return dev_err_probe(dev, ret, "sensor list\n");
	scp_send_calibration(scp);
	return 0;
}

static struct platform_driver scp_driver = {
	.probe = scp_probe,
	.driver = {
		.name = DRV,
		.suppress_bind_attrs = true,
	},
};

static struct platform_device *scp_pdev;

static int __init scp_init(void)
{
	int ret;

	if (!of_machine_is_compatible("vivo,pd2502"))
		return -ENODEV;
	ret = platform_driver_register(&scp_driver);
	if (ret)
		return ret;
	scp_pdev = platform_device_register_simple(DRV, PLATFORM_DEVID_NONE, NULL, 0);
	if (IS_ERR(scp_pdev)) {
		platform_driver_unregister(&scp_driver);
		return PTR_ERR(scp_pdev);
	}
	return 0;
}
module_init(scp_init);

static void __exit scp_exit(void)
{
	platform_device_unregister(scp_pdev);
	platform_driver_unregister(&scp_driver);
}
module_exit(scp_exit);

MODULE_DESCRIPTION("vivo X300 Pro (MT6993) SCP sensors");
MODULE_LICENSE("GPL");
