include docker.mk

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
	--build-arg MODULE_PORT=$(MODULE_PORT) \
	--build-arg QEMU_KCFLAGS="$(QEMU_KCFLAGS)"

.PHONY: all build extract verify symbols clean help list-targets test e2e qemu-image qemu-test verify-formal

all: extract

help:
	@echo "make                         — build module (default: tplink-c20-v6)"
	@echo "make TARGET=<profile>        — build module for a specific target"
	@echo "make list-targets            — show target profiles"
	@echo "make test                    — host-side unit tests"
	@echo "make e2e                     — QEMU regression for all targets"
	@echo "make verify [TARGET=...]     — verify a built artifact"
	@echo "make symbols KALLSYMS=<path> — generate GDB/MCP symbols from kallsyms"
	@echo "make clean [TARGET=...]      — remove artifacts"

list-targets:
	@for profile in targets/*/target.mk; do \
		target="$${profile%/target.mk}"; target="$${target#targets/}"; \
		status="$$(sed -n 's/^TARGET_STATUS := //p' "$$profile")"; \
		printf '%-20s %s\n' "$$target" "$$status"; \
	done

build:
	DOCKER_BUILDKIT=0 docker build --pull --target builder $(BUILD_ARGS) -t $(IMAGE_REF) .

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
	DOCKER_BUILDKIT=0 docker build --pull --target qemu $(BUILD_ARGS) -t $(IMAGE_REF)-qemu .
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
	@for trace_test in ordinary branch nohit timeout; do \
		$(PYTHON) tests/qemu_integration.py --directory "$(QEMU_OUTDIR)" \
			--cpu "$(QEMU_CPU)" --smp "$(QEMU_SMP)" \
			--endian "$(TARGET_ENDIAN)" \
			--trace-test "$$trace_test" \
			--expect-log "target=$(TARGET_NAME) kernel=$(LINUX_VER)" || exit; \
	done
	@if [ "$(QEMU_SMP)" -ge 4 ]; then \
		$(PYTHON) tests/qemu_integration.py --directory "$(QEMU_OUTDIR)" \
			--cpu "$(QEMU_CPU)" --smp "$(QEMU_SMP)" \
			--endian "$(TARGET_ENDIAN)" \
			--trace-test multishot \
			--expect-log "target=$(TARGET_NAME) kernel=$(LINUX_VER)"; \
	fi
	@if [ "$(QEMU_SMP)" -gt 1 ]; then \
		$(PYTHON) tests/qemu_integration.py --directory "$(QEMU_OUTDIR)" \
			--cpu "$(QEMU_CPU)" --smp 1 \
			--endian "$(TARGET_ENDIAN)" \
			--expect-load-error "requires an SMP runtime"; \
	fi
	@for bad in bad_selftest bad_count bad_delay bad_conflict bad_deref bad_align; do \
		$(PYTHON) tests/qemu_integration.py --directory "$(QEMU_OUTDIR)" \
			--cpu "$(QEMU_CPU)" --smp "$(QEMU_SMP)" \
			--endian "$(TARGET_ENDIAN)" \
			--trace-test "$$bad" \
			--expect-load-error "LOAD_FAILED" || exit; \
	done

e2e:
	@for target in $$(ls -d targets/*/target.mk | sed 's|targets/||;s|/target.mk||'); do \
		echo "=== e2e: $$target ===" && \
		$(MAKE) qemu-test TARGET="$$target" || exit; \
	done


symbols:
	@if [ "$(KALLSYMS)" != "-" ] && [ ! -r "$(KALLSYMS)" ]; then \
		echo "No readable kallsyms snapshot at: $(KALLSYMS)" >&2; \
		echo "Save /proc/kallsyms as ./kallsyms, or set KALLSYMS=/path/to/snapshot" >&2; \
		exit 2; \
	fi
	$(PYTHON) tools/kallsyms_to_elf.py --output "$(SYMBOL_OUTPUT)" \
		--endian "$(TARGET_ENDIAN)" -- "$(KALLSYMS)"

verify-formal:
	$(MAKE) -C formal all

clean:
	rm -rf $(OUTDIR)
	-docker rmi $(IMAGE_REF) 2>/dev/null
