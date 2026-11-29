include .env

TARGET ?= tplink-c20-v6
TARGET_PROFILE := targets/$(TARGET)/target.mk
ifeq ($(wildcard $(TARGET_PROFILE)),)
$(error Unknown TARGET '$(TARGET)'; run 'make list-targets')
endif
include $(TARGET_PROFILE)

.DEFAULT_GOAL := all

OUTDIR ?= $(TARGET_OUTDIR)
IMAGE_REF := $(IMAGE_NAME):$(IMAGE_TAG)
PYTHON ?= python3
KALLSYMS ?= kallsyms
SYMBOL_OUTPUT ?= $(OUTDIR)/kernel-symbols.elf
QEMU_OUTDIR ?= output/qemu/$(TARGET)
MCP_PYTHON ?= python3
MCP_EXECUTABLE ?= pygdbmi-mcp
BUILD_ARGS := \
	--build-arg DEBIAN_IMAGE=$(DEBIAN_IMAGE) \
	--build-arg DEBIAN_SNAPSHOT=$(DEBIAN_SNAPSHOT) \
	--build-arg DEBIAN_SECURITY_SNAPSHOT=$(DEBIAN_SECURITY_SNAPSHOT) \
	--build-arg APT_PACKAGES="$(APT_PACKAGES)" \
	--build-arg SOURCE_DATE_EPOCH=$(SOURCE_DATE_EPOCH) \
	--build-arg TARGET_PROFILE=$(TARGET) \
	--build-arg TARGET_NAME="$(TARGET_NAME)" \
	--build-arg TARGET_STATUS=$(TARGET_STATUS) \
	--build-arg TARGET_TRIPLE=$(TARGET_TRIPLE) \
	--build-arg TARGET_ARCH=$(TARGET_ARCH) \
	--build-arg TARGET_ENDIAN=$(TARGET_ENDIAN) \
	--build-arg GCC_VER=$(GCC_VER) \
	--build-arg GCC_URL=$(GCC_URL) \
	--build-arg GCC_SHA256=$(GCC_SHA256) \
	--build-arg BINUTILS_VER=$(BINUTILS_VER) \
	--build-arg BINUTILS_URL=$(BINUTILS_URL) \
	--build-arg BINUTILS_SHA256=$(BINUTILS_SHA256) \
	--build-arg LINUX_VER=$(LINUX_VER) \
	--build-arg LINUX_URL=$(LINUX_URL) \
	--build-arg LINUX_SHA256=$(LINUX_SHA256) \
	--build-arg KERNEL_SOURCE_KIND=$(KERNEL_SOURCE_KIND) \
	--build-arg LINUX_GIT_URL=$(LINUX_GIT_URL) \
	--build-arg LINUX_GIT_COMMIT=$(LINUX_GIT_COMMIT) \
	--build-arg LINUX_GIT_SUBDIR=$(LINUX_GIT_SUBDIR) \
	--build-arg KERNEL_DEFCONFIG=$(KERNEL_DEFCONFIG) \
	--build-arg KERNEL_OLD_CONFIG=$(KERNEL_OLD_CONFIG) \
	--build-arg KERNEL_BUILD_NAME=$(KERNEL_BUILD_NAME) \
	--build-arg KERNEL_SWRT_NAME=$(KERNEL_SWRT_NAME) \
	--build-arg EXPECTED_VERMAGIC="$(EXPECTED_VERMAGIC)" \
	--build-arg MODULE_PORT=$(MODULE_PORT)

.PHONY: all build extract verify symbols clean help list-targets test e2e qemu-image qemu-test qemu-stress qemu-mcp-test

all: extract

help:
	@echo "make                         — build the proven TP-Link module"
	@echo "make TARGET=asus-rt-ax53u    — build the live-verified ASUS module"
	@echo "make TARGET=fritzbox-7590     — build the live-load-verified Fritz!Box 7590 module"
	@echo "make list-targets            — show target profiles"
	@echo "make verify [TARGET=...]     — verify the existing artifact"
	@echo "make test                    — run host-side unit tests"
	@echo "make qemu-test [TARGET=...]  — emulated kernel/GDB regression"
	@echo "make e2e                      — QEMU regression for all targets"
	@echo "make qemu-stress [TARGET=...] — three cold-boot regression rounds"
	@echo "make qemu-mcp-test MCP_PYTHON=... MCP_EXECUTABLE=... — include real MCP"
	@echo "make symbols — compile ./kallsyms for GDB (or set KALLSYMS=...)"
	@echo "make clean [TARGET=...]      — remove that target's artifacts"

list-targets:
	@for profile in targets/*/target.mk; do \
		target="$${profile%/target.mk}"; target="$${target#targets/}"; \
		status="$$(sed -n 's/^TARGET_STATUS := //p' "$$profile")"; \
		printf '%-20s %s\n' "$$target" "$$status"; \
	done

build:
	docker build --pull --target builder $(BUILD_ARGS) -t $(IMAGE_REF) .

extract: build
	mkdir -p $(OUTDIR)
	@container_id="$$(docker create $(IMAGE_REF))"; \
	trap 'docker rm -f "$$container_id" >/dev/null 2>&1 || true' EXIT; \
	docker cp "$$container_id:/output/." "$(OUTDIR)/"
	$(MAKE) verify

verify:
	$(PYTHON) tools/verify_module.py \
		--directory "$(OUTDIR)" \
		--target "$(TARGET)" \
		--expected-vermagic "$(EXPECTED_VERMAGIC)" \
		--expected-elf-flags "$(EXPECTED_ELF_FLAGS)" \
		--expected-endian "$(TARGET_ENDIAN)" \
		--required-exports "targets/$(TARGET)/required_exports.txt"

test:
	$(PYTHON) -m unittest discover -v tests

qemu-image:
	docker build --pull --target qemu $(BUILD_ARGS) -t $(IMAGE_REF)-qemu .
	mkdir -p $(QEMU_OUTDIR)
	@container_id="$$(docker create $(IMAGE_REF)-qemu)"; \
	trap 'docker rm -f "$$container_id" >/dev/null 2>&1 || true' EXIT; \
	docker cp "$$container_id:/qemu-output/." "$(QEMU_OUTDIR)/"

qemu-test: qemu-image
	$(PYTHON) tests/qemu_integration.py --directory "$(QEMU_OUTDIR)" \
		--cpu "$(QEMU_CPU)" --smp "$(QEMU_SMP)" \
		--endian "$(TARGET_ENDIAN)" \
		--expect-watchpoint-skip \
		--expect-log "target=$(TARGET_NAME) kernel=$(LINUX_VER)"
	@for trace_test in ordinary branch multishot nohit timeout; do \
		$(PYTHON) tests/qemu_integration.py --directory "$(QEMU_OUTDIR)" \
			--cpu "$(QEMU_CPU)" --smp "$(QEMU_SMP)" \
			--endian "$(TARGET_ENDIAN)" \
			--trace-test "$$trace_test" \
			--expect-log "target=$(TARGET_NAME) kernel=$(LINUX_VER)" || exit; \
	done
	@if [ "$(QEMU_SMP)" -gt 1 ]; then \
		$(PYTHON) tests/qemu_integration.py --directory "$(QEMU_OUTDIR)" \
			--cpu "$(QEMU_CPU)" --smp 1 \
			--endian "$(TARGET_ENDIAN)" \
			--expect-load-error "requires an SMP runtime"; \
	fi

e2e:
	@for target in $$(ls -d targets/*/target.mk | sed 's|targets/||;s|/target.mk||'); do \
		echo "=== e2e: $$target ===" && \
		$(MAKE) qemu-test TARGET="$$target" || exit; \
	done

qemu-stress: qemu-image
	$(PYTHON) tests/qemu_integration.py --directory "$(QEMU_OUTDIR)" \
		--cpu "$(QEMU_CPU)" --smp "$(QEMU_SMP)" --rounds 3 \
		--endian "$(TARGET_ENDIAN)" \
		--expect-log "target=$(TARGET_NAME) kernel=$(LINUX_VER)"

qemu-mcp-test: qemu-image
	$(PYTHON) tests/qemu_integration.py --directory "$(QEMU_OUTDIR)" \
		--cpu "$(QEMU_CPU)" --smp "$(QEMU_SMP)" \
		--expect-log "target=$(TARGET_NAME) kernel=$(LINUX_VER)" \
		--mcp-python "$(MCP_PYTHON)" --mcp-executable "$(MCP_EXECUTABLE)"

symbols:
	@if [ "$(KALLSYMS)" != "-" ] && [ ! -r "$(KALLSYMS)" ]; then \
		echo "No readable kallsyms snapshot at: $(KALLSYMS)" >&2; \
		echo "Save /proc/kallsyms as ./kallsyms, or set KALLSYMS=/path/to/snapshot" >&2; \
		exit 2; \
	fi
	$(PYTHON) tools/kallsyms_to_elf.py --output "$(SYMBOL_OUTPUT)" \
		--endian "$(TARGET_ENDIAN)" -- "$(KALLSYMS)"

clean:
	rm -rf $(OUTDIR)
	-docker rmi $(IMAGE_REF) 2>/dev/null
