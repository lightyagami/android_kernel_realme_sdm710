// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2018-2020 Oplus. All rights reserved.
 * Minimal 4.19 port exposing /proc/oppoVersion and /proc/oplusVersion from
 * QCOM SMEM_PROJECT (135) with cmdline fallback for prjName.
 */

#include <linux/fs.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/soc/qcom/smem.h>
#include <linux/string.h>
#include <linux/uaccess.h>

#define SMEM_PROJECT		135
#define MAX_OCP			6
#define FEATURE_COUNT		10
#define OCDT_VERSION_1_0	1

#define PROJECT_VERSION		0x1UL
#define PCB_VERSION		0x2UL
#define RF_INFO			0x3UL
#define MODEM_TYPE		0x4UL
#define OPPO_BOOTMODE		0x5UL
#define SECURE_TYPE		0x6UL
#define SECURE_STAGE		0x7UL
#define OCP_NUMBER		0x8UL
#define SERIAL_NUMBER		0x9UL
#define ENG_VERSION		0xAUL
#define CONFIDENTIAL_STATUS	0xBUL
#define CDT_INTEGRITY		0xCUL
#define OPPO_FEATURE		0xDUL
#define OPERATOR_NAME		0xEUL
#define PROJECT_TEST		0x1FUL

struct project_data_bcdt {
	unsigned int project_no;
	unsigned int dtsi_no;
	unsigned int audio_idx;
	unsigned int feature[FEATURE_COUNT];
};

struct project_data_ecdt {
	unsigned int version;
	unsigned int is_confidential;
};

struct project_data_scdt {
	unsigned int oppo_boot_mode;
	unsigned int rf;
	unsigned int pcb;
	unsigned char pmic_ocp[MAX_OCP];
	unsigned char op_ver;
	unsigned char reserved[15];
};

struct project_info_ocdt {
	unsigned int version;
	struct project_data_bcdt bcdt;
	struct project_data_scdt scdt;
	struct project_data_ecdt ecdt;
};

static struct project_info_ocdt *g_project;
static struct proc_dir_entry *oppo_info;
static struct proc_dir_entry *oplus_info;
static bool cdt_integrity;
static unsigned int cmdline_prjname;

static int __init cdt_setup(char *str)
{
	if (str && str[0] == '1')
		cdt_integrity = true;
	return 1;
}
__setup("cdt_integrity=", cdt_setup);

static int __init prjname_setup(char *str)
{
	if (str && kstrtouint(str, 10, &cmdline_prjname))
		cmdline_prjname = 0;
	return 1;
}
__setup("androidboot.prjname=", prjname_setup);

static void init_project_version(void)
{
	size_t smem_size = 0;
	void *smem_addr;

	if (g_project)
		return;

	smem_addr = qcom_smem_get(QCOM_SMEM_HOST_ANY, SMEM_PROJECT, &smem_size);
	if (IS_ERR_OR_NULL(smem_addr)) {
		pr_warn_once("oplus_project: unable to acquire SMEM_PROJECT (%ld)\n",
			     IS_ERR(smem_addr) ? PTR_ERR(smem_addr) : -ENODATA);
		return;
	}

	g_project = (struct project_info_ocdt *)smem_addr;
	pr_info("oplus_project: project=%u cdt_ver=%u pcb=%u rf=%u op=%u\n",
		g_project->bcdt.project_no,
		g_project->version,
		g_project->scdt.pcb,
		g_project->scdt.rf,
		g_project->scdt.op_ver);
}

static unsigned int get_project(void)
{
	init_project_version();
	if (g_project && g_project->bcdt.project_no)
		return g_project->bcdt.project_no;
	return cmdline_prjname;
}

static unsigned int is_new_cdt(void)
{
	init_project_version();
	return (g_project && g_project->version == OCDT_VERSION_1_0) ? 1 : 0;
}

static int get_pcb_version(void)
{
	init_project_version();
	return g_project ? (int)g_project->scdt.pcb : -EINVAL;
}

static unsigned int get_oppo_boot_mode(void)
{
	init_project_version();
	return g_project ? g_project->scdt.oppo_boot_mode : 0;
}

static int32_t get_modem_version(void)
{
	init_project_version();
	return g_project ? (int32_t)g_project->scdt.rf : -EINVAL;
}

static int32_t get_operator_version(void)
{
	init_project_version();
	if (!is_new_cdt())
		return g_project ? (int32_t)g_project->scdt.op_ver : -EINVAL;
	return -EINVAL;
}

static unsigned int get_eng_version(void)
{
	init_project_version();
	return g_project ? g_project->ecdt.version : 0;
}

static unsigned int is_confidential(void)
{
	init_project_version();
	return g_project ? g_project->ecdt.is_confidential : 0;
}

static unsigned int get_serial_id(void)
{
	unsigned int serial_id = 0xFFFFFFFF;
	char *ptr;
	char serialno[20] = { 0 };

	ptr = strstr(saved_command_line, "androidboot.serialno=");
	if (!ptr)
		return serial_id;

	ptr += strlen("androidboot.serialno=");
	strlcpy(serialno, ptr, 17);
	if (kstrtouint(serialno, 16, &serial_id))
		serial_id = 0xFFFFFFFF;
	return serial_id;
}

static void dump_secure_reg(struct seq_file *s, phys_addr_t reg)
{
	void __iomem *base;
	uint32_t val = 0;

	base = ioremap(reg, 4);
	if (base) {
		val = __raw_readl(base);
		iounmap(base);
	}
	seq_printf(s, "%u", val);
}

static int project_read_func(struct seq_file *s, void *v)
{
	unsigned long id = (unsigned long)s->private;
	unsigned int prj;

	switch (id) {
	case PROJECT_VERSION:
		prj = get_project();
		if (prj > 0x20000)
			seq_printf(s, "%X", prj);
		else
			seq_printf(s, "%u", prj);
		break;
	case PCB_VERSION:
		seq_printf(s, "%d", get_pcb_version());
		break;
	case OPPO_BOOTMODE:
		seq_printf(s, "%u", get_oppo_boot_mode());
		break;
	case MODEM_TYPE:
	case RF_INFO:
		seq_printf(s, "%d", get_modem_version());
		break;
	case SECURE_TYPE:
		dump_secure_reg(s, 0x780350);
		break;
	case SECURE_STAGE:
		dump_secure_reg(s, 0x78019c);
		break;
	case OCP_NUMBER:
		init_project_version();
		if (g_project)
			seq_printf(s, "ocp: %u 0x%x %u 0x%x %c %c",
				   g_project->scdt.pmic_ocp[0],
				   g_project->scdt.pmic_ocp[1],
				   g_project->scdt.pmic_ocp[2],
				   g_project->scdt.pmic_ocp[3],
				   g_project->scdt.pmic_ocp[4],
				   g_project->scdt.pmic_ocp[5]);
		break;
	case SERIAL_NUMBER:
		seq_printf(s, "0x%x", get_serial_id());
		break;
	case ENG_VERSION:
		seq_printf(s, "%u", get_eng_version());
		break;
	case CONFIDENTIAL_STATUS:
		seq_printf(s, "%u", is_confidential());
		break;
	case PROJECT_TEST:
		break;
	case CDT_INTEGRITY:
		seq_printf(s, "%d", cdt_integrity ? 1 : 0);
		break;
	case OPPO_FEATURE:
		init_project_version();
		if (g_project)
			seq_printf(s, "%u,%u,%u,%u,%u,%u,%u,%u,%u,%u\n",
				   g_project->bcdt.feature[0],
				   g_project->bcdt.feature[1],
				   g_project->bcdt.feature[2],
				   g_project->bcdt.feature[3],
				   g_project->bcdt.feature[4],
				   g_project->bcdt.feature[5],
				   g_project->bcdt.feature[6],
				   g_project->bcdt.feature[7],
				   g_project->bcdt.feature[8],
				   g_project->bcdt.feature[9]);
		break;
	case OPERATOR_NAME:
		seq_printf(s, "%d", get_operator_version());
		break;
	default:
		seq_puts(s, "not support\n");
		break;
	}

	return 0;
}

static int projects_open(struct inode *inode, struct file *file)
{
	return single_open(file, project_read_func, PDE_DATA(inode));
}

static const struct file_operations project_info_fops = {
	.owner = THIS_MODULE,
	.open = projects_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};

static int create_project_entries(struct proc_dir_entry *parent)
{
	static const struct {
		const char *name;
		unsigned long id;
	} entries[] = {
		{ "prjName", PROJECT_VERSION },
		{ "pcbVersion", PCB_VERSION },
		{ "oplusBootmode", OPPO_BOOTMODE },
		{ "RFType", RF_INFO },
		{ "modemType", MODEM_TYPE },
		{ "operatorName", OPERATOR_NAME },
		{ "secureType", SECURE_TYPE },
		{ "secureStage", SECURE_STAGE },
		{ "ocp", OCP_NUMBER },
		{ "serialID", SERIAL_NUMBER },
		{ "engVersion", ENG_VERSION },
		{ "isConfidential", CONFIDENTIAL_STATUS },
		{ "cdt", CDT_INTEGRITY },
		{ "feature", OPPO_FEATURE },
		{ "test", PROJECT_TEST },
	};
	int i;

	for (i = 0; i < ARRAY_SIZE(entries); i++) {
		if (!proc_create_data(entries[i].name, 0444, parent,
				      &project_info_fops,
				      (void *)entries[i].id))
			return -ENOMEM;
	}
	return 0;
}

static int __init oppo_project_init(void)
{
	oplus_info = proc_mkdir("oplusVersion", NULL);
	oppo_info = proc_mkdir("oppoVersion", NULL);
	if (!oppo_info || !oplus_info)
		goto error_init;

	if (create_project_entries(oppo_info) ||
	    create_project_entries(oplus_info))
		goto error_init;

	return 0;

error_init:
	remove_proc_entry("oppoVersion", NULL);
	remove_proc_entry("oplusVersion", NULL);
	return -ENOENT;
}
arch_initcall(oppo_project_init);

MODULE_DESCRIPTION("OPLUS/OPPO project version procfs");
MODULE_LICENSE("GPL v2");
