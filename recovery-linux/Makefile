# BSAFE Linux recovery - convenience targets (run from recovery-linux/)
.PHONY: iso usb help

help:
	@echo "Targets:"
	@echo "  make iso   - sudo ./build/build-debian-live.sh"
	@echo "  make usb   - write latest ISO to USB (requires DEV=/dev/sdX)"
	@echo "Example: sudo make iso && sudo make usb DEV=/dev/sdb"

iso:
	sudo ./build/build-debian-live.sh

usb:
ifndef DEV
	$(error Set DEV to the whole USB disk, e.g. make usb DEV=/dev/sdb not sdb1)
endif
	sudo ./build/write-usb.sh $$(ls -t work/live-build/*.iso 2>/dev/null | head -1) $(DEV)
