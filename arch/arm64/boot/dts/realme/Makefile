# SPDX-License-Identifier: GPL-2.0
# Overlays applied by the bootloader on top of qcom/sdm710.dtb

rmx1921-dtbo-y += sdm710-pm660a-mtp-overlay.dtbo

$(obj)/%.dtbo: $(src)/%.dts $(DTC) FORCE
	$(call if_changed_dep,dtc)

always		:= $(rmx1921-dtbo-y)
clean-files	:= *.dtbo
