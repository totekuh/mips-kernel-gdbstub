include .env

OUTDIR := output
IMAGE_REF := $(IMAGE_NAME):$(IMAGE_TAG)
SELFTEST ?= 0
ROUTER_SHELL := python3 tests/router_shell.py --host $(ROUTER_IP) \
	--port $(ROUTER_SHELL_PORT)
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

.PHONY: build extract deploy load unload verify rsp-smoke mcp-smoke clean help

help:
	@echo "make build         — build cross-compiler + kernel module in Docker"
	@echo "make extract       — copy kgdbstub.ko to ./output/"
	@echo "make verify        — verify ELF arch and module structure"
	@echo "make deploy        — upload module to router /var/tmp/"
	@echo "make load          — insmod on router"
	@echo "make unload        — rmmod on router"
	@echo "make rsp-smoke     — run raw RSP parser checks against a loaded module"
	@echo "make mcp-smoke POINT=0x... WATCH=0x... — test through pygdbmi-mcp"
	@echo "make clean         — remove Docker artifacts and output"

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

deploy: $(OUTDIR)/kgdbstub.ko
	@echo "Serving $(OUTDIR) on $(HOST_IP):$(HTTP_PORT)..."
	@python3 -m http.server $(HTTP_PORT) --bind $(HOST_IP) --directory $(OUTDIR) \
		>/var/tmp/kgdbstub-http.log 2>&1 & server_pid=$$!; \
		trap 'kill $$server_pid 2>/dev/null || true' EXIT INT TERM; \
		sleep 1; \
		kill -0 $$server_pid; \
		$(ROUTER_SHELL) --command \
			"curl -fsS -o $(ROUTER_TMP) http://$(HOST_IP):$(HTTP_PORT)/kgdbstub.ko"; \
		sleep 1
	@echo "Module deployed to $(ROUTER_IP):$(ROUTER_TMP)"

load:
	@$(ROUTER_SHELL) --command \
		"insmod $(ROUTER_TMP) port=$(MODULE_PORT) selftest=$(SELFTEST)"
	@echo "Module loaded — connect with: gdb-multiarch -ex 'set architecture mips:isa32r2' -ex 'set endian little' -ex 'target remote $(ROUTER_IP):$(MODULE_PORT)'"

unload:
	@$(ROUTER_SHELL) --command "rmmod kgdbstub"
	@echo "Module unloaded"

rsp-smoke:
	python3 tests/rsp_smoke.py --host $(ROUTER_IP) --port $(MODULE_PORT)

mcp-smoke:
	@test -n "$(POINT)" -a -n "$(WATCH)" || { echo "POINT and WATCH are required" >&2; exit 2; }
	/home/witchtape/tools/pygdbmi-mcp/.venv/bin/python tests/pygdbmi_mcp_smoke.py \
		--host $(ROUTER_IP) --port $(MODULE_PORT) --point $(POINT) --watch $(WATCH)

clean:
	rm -rf $(OUTDIR)
	-docker rmi $(IMAGE_REF) 2>/dev/null
