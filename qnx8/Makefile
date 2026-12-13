# PulseMedQNX 8.0 — QNX SDP 8.0 Target Build (qcc / secpolcompile / mkifs)
# Run inside a sourced QNX SDP 8.0 environment (`source ~/qnx800/qnxsdp-env.sh`).
# Supported ARCH: x86_64 | aarch64le

ARCH ?= x86_64
QCC  ?= qcc
VOPT := -Vgcc_nto$(ARCH)
CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror -I../include

.PHONY: all clean ifs

all: build_$(ARCH)/pulsemed_resmgr build_$(ARCH)/pulsemed.secpol.bin

build_$(ARCH):
	mkdir -p build_$(ARCH)

build_$(ARCH)/pulsemed_resmgr: build_$(ARCH) ../src/pulsemed_core.c ../src/qnx8/pulsemed_resmgr.c
	$(QCC) $(VOPT) $(CFLAGS) ../src/pulsemed_core.c ../src/qnx8/pulsemed_resmgr.c -o $@ -lsecpol

build_$(ARCH)/pulsemed.secpol.bin: build_$(ARCH) pulsemed.secpol
	secpolcompile -o $@ pulsemed.secpol

ifs: all
	cp build_$(ARCH)/pulsemed_resmgr build_$(ARCH)/
	cd build_$(ARCH) && mkifs ../pulsemed_$(ARCH).build pulsemed_$(ARCH).ifs

clean:
	rm -rf build_x86_64 build_aarch64le
