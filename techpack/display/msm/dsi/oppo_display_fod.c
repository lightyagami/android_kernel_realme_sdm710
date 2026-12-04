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
#include <drm/drm_atomic.h>
#include <drm/drm_modeset_lock.h>

#include "dsi_display.h"
#include "dsi_panel.h"

extern int dsi_panel_set_hbm(struct dsi_panel *panel, int mode);
extern int dsi_panel_send_custom_cmd(struct dsi_panel *panel, enum dsi_cmd_set_type type);
extern int dsi_panel_set_backlight(struct dsi_panel *panel, u32 bl_lvl);
#ifdef CONFIG_TOUCHSCREEN_SYNAPTICS_DSX_CORE
extern int synaptics_dsx_set_dt2w(bool enable);
extern bool synaptics_dsx_get_dt2w(void);
#else
static inline int synaptics_dsx_set_dt2w(bool enable) { return 0; }
static inline bool synaptics_dsx_get_dt2w(void) { return false; }
#endif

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
static int g_aod_light_mode;
static int g_seed_mode;
static int g_force_screenfp;
static int g_tp_game_switch;
static int g_tp_limit_enable;
static int g_tp_direction;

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

static int g_fp_pressed;

bool oppo_fod_hbm_active(void)
{
	struct dsi_display *display = g_primary_display;

	return g_fp_pressed && display && display->panel &&
	       display->panel->is_hbm_enabled;
}
EXPORT_SYMBOL(oppo_fod_hbm_active);

bool oppo_fod_dc_dimming_active(u32 bl_lvl)
{
	return g_dimlayer_bl_en && bl_lvl > 1 && bl_lvl < 260;
}
EXPORT_SYMBOL(oppo_fod_dc_dimming_active);

bool oppo_fod_dimlayer_enabled(void)
{
	struct dsi_display *display = g_primary_display;

	if (!display || !display->panel)
		return false;

	if (oppo_fod_hbm_active())
		return true;

	if (display->panel->is_hbm_enabled)
		return false;

	return oppo_fod_dc_dimming_active(display->panel->last_bl_lvl);
}
EXPORT_SYMBOL(oppo_fod_dimlayer_enabled);

int oppo_fod_get_dim_alpha(void)
{
	struct dsi_display *display = g_primary_display;
	u32 bl;
	int alpha;

	if (!display || !display->panel)
		return 0;

	bl = display->panel->last_bl_lvl;
	if (oppo_fod_hbm_active()) {
		alpha = g_dim_alpha ? g_dim_alpha : fod_bl_to_alpha(bl);
		return clamp(alpha, 0, 255);
	}

	if (!display->panel->is_hbm_enabled && oppo_fod_dc_dimming_active(bl)) {
		if (g_dim_dc_alpha)
			return clamp(g_dim_dc_alpha, 0, 255);
		alpha = (260 - (int)bl) * 230 / 260;
		return clamp(alpha, 0, 235);
	}

	return 0;
}
EXPORT_SYMBOL(oppo_fod_get_dim_alpha);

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

static void oppo_fod_commit_dimlayer(void)
{
	struct dsi_display *display = g_primary_display;
	struct drm_device *drm_dev;
	struct drm_connector *dsi_conn;
	struct drm_atomic_state *state;
	struct drm_crtc *crtc;
	struct drm_crtc_state *crtc_state;
	int rc;

	if (!display || !display->drm_dev || !display->drm_conn)
		return;

	drm_dev = display->drm_dev;
	dsi_conn = display->drm_conn;

	drm_modeset_lock_all(drm_dev);
	if (!dsi_conn->state || !dsi_conn->state->crtc ||
	    !dsi_conn->state->crtc->state ||
	    !dsi_conn->state->crtc->state->active) {
		drm_modeset_unlock_all(drm_dev);
		return;
	}

	state = drm_atomic_state_alloc(drm_dev);
	if (!state) {
		drm_modeset_unlock_all(drm_dev);
		return;
	}

	state->acquire_ctx = drm_dev->mode_config.acquire_ctx;
	crtc = dsi_conn->state->crtc;
	crtc_state = drm_atomic_get_crtc_state(state, crtc);
	if (IS_ERR(crtc_state)) {
		drm_atomic_state_put(state);
		drm_modeset_unlock_all(drm_dev);
		return;
	}

	rc = drm_atomic_add_affected_planes(state, crtc);
	if (rc) {
		drm_atomic_state_put(state);
		drm_modeset_unlock_all(drm_dev);
		return;
	}
	crtc_state->planes_changed = true;

	rc = drm_atomic_commit(state);
	if (rc)
		pr_warn("oppo_fod: dimlayer atomic commit failed: %d\n", rc);
	drm_atomic_state_put(state);
	drm_modeset_unlock_all(drm_dev);
}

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
	oppo_fod_commit_dimlayer();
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
	if (!val) {
		oppo_fod_notify_fp(0);
		oppo_fod_apply_hbm(0);
		oppo_fod_commit_dimlayer();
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
	if (val) {
		oppo_fod_apply_hbm(1);
		oppo_fod_notify_fp(1);
		oppo_fod_commit_dimlayer();
	} else {
		oppo_fod_notify_fp(0);
		oppo_fod_apply_hbm(0);
		oppo_fod_commit_dimlayer();
	}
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

static int oppo_display_send_cmd(enum dsi_cmd_set_type type)
{
	struct dsi_display *display = g_primary_display;
	int rc;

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
		mutex_unlock(&display->display_lock);
		return rc;
	}
	rc = dsi_panel_send_custom_cmd(display->panel, type);
	dsi_display_clk_ctrl(display->dsi_clk_handle,
			DSI_CORE_CLK, DSI_CLK_OFF);
	mutex_unlock(&display->display_lock);
	return rc;
}

static ssize_t dimlayer_bl_en_show(struct kobject *kobj,
				   struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", g_dimlayer_bl_en);
}

static ssize_t dimlayer_bl_en_store(struct kobject *kobj,
				    struct kobj_attribute *attr,
				    const char *buf, size_t count)
{
	struct dsi_display *display = g_primary_display;
	int v = 0;

	if (kstrtoint(buf, 10, &v))
		return -EINVAL;

	mutex_lock(&fod_lock);
	g_dimlayer_bl_en = !!v;
	if (display && display->panel && display->panel->panel_initialized &&
	    display->panel->power_mode != SDE_MODE_DPMS_OFF &&
	    !display->panel->is_hbm_enabled) {
		mutex_lock(&display->display_lock);
		if (!dsi_display_clk_ctrl(display->dsi_clk_handle,
					  DSI_CORE_CLK, DSI_CLK_ON)) {
			mutex_lock(&display->panel->panel_lock);
			dsi_panel_set_backlight(display->panel,
						display->panel->last_bl_lvl);
			mutex_unlock(&display->panel->panel_lock);
			dsi_display_clk_ctrl(display->dsi_clk_handle,
					     DSI_CORE_CLK, DSI_CLK_OFF);
		}
		mutex_unlock(&display->display_lock);
		oppo_fod_commit_dimlayer();
	}
	mutex_unlock(&fod_lock);
	return count;
}

static ssize_t aod_light_mode_set_show(struct kobject *kobj,
				       struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", g_aod_light_mode);
}

static ssize_t aod_light_mode_set_store(struct kobject *kobj,
					struct kobj_attribute *attr,
					const char *buf, size_t count)
{
	int v = 0;

	if (kstrtoint(buf, 10, &v))
		return -EINVAL;

	mutex_lock(&fod_lock);
	g_aod_light_mode = v;
	oppo_display_send_cmd(v ? DSI_CMD_SET_AOD_LOW_MODE :
				  DSI_CMD_SET_AOD_HIGH_MODE);
	mutex_unlock(&fod_lock);
	return count;
}

static ssize_t seed_show(struct kobject *kobj, struct kobj_attribute *attr,
			 char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n", g_seed_mode);
}

static ssize_t seed_store(struct kobject *kobj, struct kobj_attribute *attr,
			  const char *buf, size_t count)
{
	enum dsi_cmd_set_type type;
	int v = 0;

	if (kstrtoint(buf, 10, &v))
		return -EINVAL;

	switch (v) {
	case 0:
		type = DSI_CMD_SET_SEED_OFF;
		break;
	case 1:
		type = DSI_CMD_SET_SEED_0;
		break;
	case 2:
		type = DSI_CMD_SET_SEED_1;
		break;
	case 3:
		type = DSI_CMD_SET_SEED_SRGB;
		break;
	case 4:
		type = DSI_CMD_SET_SEED_DCIP3;
		break;
	default:
		return -EINVAL;
	}

	mutex_lock(&fod_lock);
	g_seed_mode = v;
	oppo_display_send_cmd(type);
	mutex_unlock(&fod_lock);
	return count;
}

static struct kobj_attribute hbm_attr = __ATTR_RW(hbm);
static struct kobj_attribute dimlayer_hbm_attr = __ATTR_RW(dimlayer_hbm);
static struct kobj_attribute notify_fppress_attr = __ATTR_WO(notify_fppress);
static struct kobj_attribute dim_alpha_attr = __ATTR_RW(dim_alpha);
static struct kobj_attribute dimlayer_bl_en_attr = __ATTR_RW(dimlayer_bl_en);
static struct kobj_attribute aod_light_mode_set_attr = __ATTR_RW(aod_light_mode_set);
static struct kobj_attribute seed_attr = __ATTR_RW(seed);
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
	&aod_light_mode_set_attr.attr,
	&seed_attr.attr,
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

static ssize_t tp_dt2w_read(struct file *file, char __user *buf,
			    size_t count, loff_t *ppos)
{
	char tmp[8];
	int len = scnprintf(tmp, sizeof(tmp), "%d\n",
			    synaptics_dsx_get_dt2w() ? 1 : 0);

	return simple_read_from_buffer(buf, count, ppos, tmp, len);
}

static ssize_t tp_dt2w_write(struct file *file, const char __user *buf,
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
		synaptics_dsx_set_dt2w(val != 0);
	return count;
}

static const struct file_operations tp_dt2w_fops = {
	.owner = THIS_MODULE,
	.read = tp_dt2w_read,
	.write = tp_dt2w_write,
};

#define TP_INT_PROC(_name, _var) \
static ssize_t _name##_read(struct file *file, char __user *buf, \
			    size_t count, loff_t *ppos) \
{ \
	char tmp[16]; \
	int len = scnprintf(tmp, sizeof(tmp), "%d\n", _var); \
	return simple_read_from_buffer(buf, count, ppos, tmp, len); \
} \
static ssize_t _name##_write(struct file *file, const char __user *buf, \
			     size_t count, loff_t *ppos) \
{ \
	char tmp[16]; \
	int val = 0; \
	if (count >= sizeof(tmp)) \
		return -EINVAL; \
	if (copy_from_user(tmp, buf, count)) \
		return -EFAULT; \
	tmp[count] = '\0'; \
	if (!kstrtoint(strim(tmp), 10, &val)) \
		_var = val; \
	return count; \
} \
static const struct file_operations _name##_fops = { \
	.owner = THIS_MODULE, \
	.read = _name##_read, \
	.write = _name##_write, \
}

TP_INT_PROC(tp_game_switch, g_tp_game_switch);
TP_INT_PROC(tp_limit_enable, g_tp_limit_enable);
TP_INT_PROC(tp_direction, g_tp_direction);

static int __init oppo_display_fod_init(void)
{
	struct proc_dir_entry *tp_dir;
	int rc;

	tp_dir = proc_mkdir("touchpanel", NULL);
	if (tp_dir) {
		proc_create("fp_enable", 0666, tp_dir, &tp_fp_enable_fops);
		proc_create("double_tap_enable", 0666, tp_dir, &tp_dt2w_fops);
		proc_create("game_switch_enable", 0666, tp_dir, &tp_game_switch_fops);
		proc_create("oppo_tp_limit_enable", 0666, tp_dir, &tp_limit_enable_fops);
		proc_create("oppo_tp_direction", 0666, tp_dir, &tp_direction_fops);
	}

	oppo_display_kobj = kobject_create_and_add("oppo_display", kernel_kobj);
	if (!oppo_display_kobj)
		return -ENOMEM;

	rc = sysfs_create_group(oppo_display_kobj, &oppo_display_attr_group);
	if (rc)
		pr_err("oppo_fod: sysfs_create_group failed: %d\n", rc);
	return rc;
}
late_initcall(oppo_display_fod_init);
