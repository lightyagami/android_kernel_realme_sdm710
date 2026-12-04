// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minimal /sys/kernel/oppo_display FOD HBM & optical fingerprint bridge
 * for RMX1921 on Linux 4.19.
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include <linux/device.h>
#include <linux/mutex.h>
#include <linux/proc_fs.h>
#include <linux/uaccess.h>

#include "dsi_display.h"
#include "dsi_panel.h"

extern int dsi_panel_set_hbm(struct dsi_panel *panel, int mode);

struct fp_underscreen_info {
	uint8_t touch_state;
	uint8_t area_rate;
	uint16_t x;
	uint16_t y;
};

#ifdef CONFIG_OPPO_FINGERPRINT
extern int opticalfp_irq_handler(struct fp_underscreen_info *tp_info);
extern void gf_notify_fod_ui(int op_mode);
#else
static inline int opticalfp_irq_handler(struct fp_underscreen_info *tp_info) { return 0; }
static inline void gf_notify_fod_ui(int op_mode) {}
#endif

static struct dsi_display *g_primary_display;
static struct kobject *oppo_display_kobj;
static DEFINE_MUTEX(fod_lock);

static int g_hbm_mode;
static int g_dimlayer_hbm;
static int g_dimlayer_bl_en;
static int g_dim_alpha;
static int g_dim_dc_alpha;
static int g_aod_mode;
static int g_force_screenfp;

struct fod_ba {
	u32 brightness;
	u32 alpha;
};

static const struct fod_ba brightness_alpha_lut[] = {
	{0, 0xff}, {1, 0xee}, {2, 0xe8}, {3, 0xe6}, {4, 0xe5},
	{6, 0xe4}, {10, 0xe0}, {20, 0xd5}, {30, 0xce}, {45, 0xc6},
	{70, 0xb7}, {100, 0xad}, {150, 0xa0}, {227, 0x8a}, {300, 0x80},
	{400, 0x6e}, {500, 0x5b}, {600, 0x50}, {800, 0x38}, {1023, 0x18},
};

static int fod_bl_to_alpha(u32 bl)
{
	int i, count = ARRAY_SIZE(brightness_alpha_lut);
	int x1, x2, y1, y2;

	for (i = 0; i < count; i++) {
		if (brightness_alpha_lut[i].brightness >= bl)
			break;
	}
	if (i == 0)
		return brightness_alpha_lut[0].alpha;
	if (i >= count)
		return brightness_alpha_lut[count - 1].alpha;

	x1 = brightness_alpha_lut[i - 1].brightness;
	x2 = brightness_alpha_lut[i].brightness;
	y1 = brightness_alpha_lut[i - 1].alpha;
	y2 = brightness_alpha_lut[i].alpha;
	return y1 + ((int)bl - x1) * (y2 - y1) / (x2 - x1);
}

void oppo_display_fod_set_display(struct dsi_display *display)
{
	g_primary_display = display;
}
EXPORT_SYMBOL(oppo_display_fod_set_display);

static int oppo_fod_apply_hbm(int mode)
{
	struct dsi_display *display = g_primary_display;
	int rc = 0;

	if (!display || !display->panel)
		return -ENODEV;

	mutex_lock(&display->display_lock);
	if (!display->panel->panel_initialized ||
	    display->panel->power_mode == SDE_MODE_DPMS_OFF) {
		mutex_unlock(&display->display_lock);
		return -EAGAIN;
	}

	rc = dsi_display_clk_ctrl(display->dsi_clk_handle,
			DSI_CORE_CLK, DSI_CLK_ON);
	if (rc) {
		pr_err("oppo_fod: failed to enable dsi clks, rc=%d\n", rc);
		mutex_unlock(&display->display_lock);
		return rc;
	}

	rc = dsi_panel_set_hbm(display->panel, mode);

	dsi_display_clk_ctrl(display->dsi_clk_handle,
			DSI_CORE_CLK, DSI_CLK_OFF);
	mutex_unlock(&display->display_lock);
	return rc;
}

static int g_fp_pressed;

static void oppo_fod_notify_fp(int pressed)
{
	struct fp_underscreen_info tp_info = {
		.touch_state = pressed ? 1 : 0,
		.area_rate = pressed ? 100 : 0,
		.x = 540,
		.y = 2000,
	};

	pressed = !!pressed;
	if (pressed == g_fp_pressed)
		return;
	g_fp_pressed = pressed;

	opticalfp_irq_handler(&tp_info);
	if (pressed)
		gf_notify_fod_ui(1);
}

static ssize_t hbm_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", g_hbm_mode);
}

static ssize_t hbm_store(struct kobject *kobj, struct kobj_attribute *attr,
			 const char *buf, size_t count)
{
	int val = 0;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;

	mutex_lock(&fod_lock);
	g_hbm_mode = val;
	oppo_fod_apply_hbm(val);
	mutex_unlock(&fod_lock);
	return count;
}

static ssize_t dimlayer_hbm_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", g_dimlayer_hbm);
}

static ssize_t dimlayer_hbm_store(struct kobject *kobj, struct kobj_attribute *attr,
				  const char *buf, size_t count)
{
	int val = 0;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;

	mutex_lock(&fod_lock);
	g_dimlayer_hbm = val;
	if (val) {
		oppo_fod_apply_hbm(1);
		oppo_fod_notify_fp(1);
	} else {
		oppo_fod_notify_fp(0);
		oppo_fod_apply_hbm(0);
	}
	mutex_unlock(&fod_lock);
	return count;
}

static ssize_t notify_fppress_store(struct kobject *kobj, struct kobj_attribute *attr,
				    const char *buf, size_t count)
{
	int val = 0;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;

	mutex_lock(&fod_lock);
	oppo_fod_notify_fp(val ? 1 : 0);
	mutex_unlock(&fod_lock);
	return count;
}

#define SIMPLE_INT_ATTR(_name, _var) \
static ssize_t _name##_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf) \
{ return scnprintf(buf, PAGE_SIZE, "%d\n", _var); } \
static ssize_t _name##_store(struct kobject *kobj, struct kobj_attribute *attr, \
			     const char *buf, size_t count) \
{ int v = 0; if (!kstrtoint(buf, 10, &v)) _var = v; return count; } \
static struct kobj_attribute _name##_attr = __ATTR_RW(_name)

static ssize_t dim_alpha_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	struct dsi_display *display = g_primary_display;
	u32 bl;

	if (!display || !display->panel || !display->panel->is_hbm_enabled)
		return scnprintf(buf, PAGE_SIZE, "0\n");

	if (g_dim_alpha)
		return scnprintf(buf, PAGE_SIZE, "%d\n", g_dim_alpha);

	bl = display->panel->last_bl_lvl;
	return scnprintf(buf, PAGE_SIZE, "%d\n", fod_bl_to_alpha(bl));
}

static ssize_t dim_alpha_store(struct kobject *kobj, struct kobj_attribute *attr,
			       const char *buf, size_t count)
{
	int v = 0;

	if (!kstrtoint(buf, 16, &v))
		g_dim_alpha = v;
	return count;
}

static struct kobj_attribute hbm_attr = __ATTR_RW(hbm);
static struct kobj_attribute dimlayer_hbm_attr = __ATTR_RW(dimlayer_hbm);
static struct kobj_attribute notify_fppress_attr = __ATTR_WO(notify_fppress);
static struct kobj_attribute dim_alpha_attr = __ATTR_RW(dim_alpha);
SIMPLE_INT_ATTR(dimlayer_bl_en, g_dimlayer_bl_en);
SIMPLE_INT_ATTR(dim_dc_alpha, g_dim_dc_alpha);
SIMPLE_INT_ATTR(aod, g_aod_mode);
SIMPLE_INT_ATTR(force_screenfp, g_force_screenfp);

static struct attribute *oppo_display_attrs[] = {
	&hbm_attr.attr,
	&dimlayer_hbm_attr.attr,
	&notify_fppress_attr.attr,
	&dimlayer_bl_en_attr.attr,
	&dim_alpha_attr.attr,
	&dim_dc_alpha_attr.attr,
	&aod_attr.attr,
	&force_screenfp_attr.attr,
	NULL,
};

static const struct attribute_group oppo_display_attr_group = {
	.attrs = oppo_display_attrs,
};

static int g_tp_fp_enable;

static ssize_t tp_fp_enable_read(struct file *file, char __user *buf,
				 size_t count, loff_t *ppos)
{
	char tmp[8];
	int len = scnprintf(tmp, sizeof(tmp), "%d\n", g_tp_fp_enable);

	return simple_read_from_buffer(buf, count, ppos, tmp, len);
}

static ssize_t tp_fp_enable_write(struct file *file, const char __user *buf,
				  size_t count, loff_t *ppos)
{
	char tmp[16];
	int val = 0;

	if (count >= sizeof(tmp))
		return -EINVAL;
	if (copy_from_user(tmp, buf, count))
		return -EFAULT;
	tmp[count] = '\0';
	if (!kstrtoint(strim(tmp), 10, &val))
		g_tp_fp_enable = val;
	return count;
}

static const struct file_operations tp_fp_enable_fops = {
	.owner = THIS_MODULE,
	.read = tp_fp_enable_read,
	.write = tp_fp_enable_write,
};

static int __init oppo_display_fod_init(void)
{
	struct proc_dir_entry *tp_dir;
	int rc;

	tp_dir = proc_mkdir("touchpanel", NULL);
	if (tp_dir)
		proc_create("fp_enable", 0666, tp_dir, &tp_fp_enable_fops);

	oppo_display_kobj = kobject_create_and_add("oppo_display", kernel_kobj);
	if (!oppo_display_kobj)
		return -ENOMEM;

	rc = sysfs_create_group(oppo_display_kobj, &oppo_display_attr_group);
	if (rc)
		pr_err("oppo_fod: sysfs_create_group failed: %d\n", rc);
	return rc;
}
late_initcall(oppo_display_fod_init);
