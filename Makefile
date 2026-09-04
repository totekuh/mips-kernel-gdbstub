include .env

.DEFAULT_GOAL := all

OUTDIR := output
IMAGE_REF := $(IMAGE_NAME):$(IMAGE_TAG)
PYTHON ?= python3
KALLSYMS ?= kallsyms
SYMBOL_OUTPUT ?= $(OUTDIR)/kernel-symbols.elf
BUILD_ARGS := \
	--build-arg DEBIAN_IMAGE=$(DEBIAN_IMAGE) \
	--build-arg DEBIAN_SNAPSHOT=$(DEBIAN_SNAPSHOT) \
	--build-arg DEBIAN_SECURITY_SNAPSHOT=$(DEBIAN_SECURITY_SNAPSHOT) \
	--build-arg APT_PACKAGES="$(APT_PACKAGES)" \
	--build-arg SOURCE_DATE_EPOCH=$(SOURCE_DATE_EPOCH) \
	--build-arg TARGET_TRIPLE=$(TARGET_TRIPLE) \
	--build-arg TARGET_ARCH=$(TARGET_ARCH) \
	--build-arg GCC_VER=$(GCC_VER) \
	--build-arg GCC_URL=$(GCC_URL) \
	--build-arg GCC_SHA256=$(GCC_SHA256) \
	--build-arg BINUTILS_VER=$(BINUTILS_VER) \
	--build-arg BINUTILS_URL=$(BINUTILS_URL) \
	--build-arg BINUTILS_SHA256=$(BINUTILS_SHA256) \
	--build-arg LINUX_VER=$(LINUX_VER) \
	--build-arg LINUX_URL=$(LINUX_URL) \
	--build-arg LINUX_SHA256=$(LINUX_SHA256) \
	--build-arg MODULE_PORT=$(MODULE_PORT)

.PHONY: all build extract verify symbols clean help

all: extract

help:
	@echo "make         — build and verify output/kgdbstub.ko"
	@echo "make verify  — verify the existing artifact"
	@echo "make symbols — compile ./kallsyms for GDB (or set KALLSYMS=...)"
	@echo "make clean   — remove Docker artifacts and output"

build:
	docker build --pull --target builder $(BUILD_ARGS) -t $(IMAGE_REF) .

extract: build
	mkdir -p $(OUTDIR)
	@container_id="$$(docker create $(IMAGE_REF))"; \
	trap 'docker rm -f "$$container_id" >/dev/null 2>&1 || true' EXIT; \
	docker cp "$$container_id:/output/." "$(OUTDIR)/"
	$(MAKE) verify

verify:
	cd $(OUTDIR) && sha256sum -c SHA256SUMS
	@file $(OUTDIR)/kgdbstub.ko | grep -q 'MIPS' || { echo "wrong arch" >&2; exit 1; }
	@modinfo -F vermagic $(OUTDIR)/kgdbstub.ko | grep -Fx '2.6.36 mod_unload MIPS32_R2 32BIT '
	@file $(OUTDIR)/kgdbstub.ko
	@readelf -h $(OUTDIR)/kgdbstub.ko | grep -i 'machine\|class\|data'

symbols:
	@if [ "$(KALLSYMS)" != "-" ] && [ ! -r "$(KALLSYMS)" ]; then \
		echo "No readable kallsyms snapshot at: $(KALLSYMS)" >&2; \
		echo "Save /proc/kallsyms as ./kallsyms, or set KALLSYMS=/path/to/snapshot" >&2; \
		exit 2; \
	fi
	$(PYTHON) tools/kallsyms_to_elf.py --output "$(SYMBOL_OUTPUT)" -- "$(KALLSYMS)"

clean:
	rm -rf $(OUTDIR)
	-docker rmi $(IMAGE_REF) 2>/dev/null
