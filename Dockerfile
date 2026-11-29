ARG DEBIAN_IMAGE=debian:bookworm-slim@sha256:88200866dfff7ea7f5cbcb6ec7c8a701889efe6fe859fe64d6990e4b07ea4171
FROM ${DEBIAN_IMAGE} AS builder

ARG DEBIAN_IMAGE
ARG DEBIAN_SNAPSHOT=20260902T143423Z
ARG DEBIAN_SECURITY_SNAPSHOT=20260831T211327Z
ARG APT_PACKAGES
ARG SOURCE_DATE_EPOCH=1781646546

ENV DEBIAN_FRONTEND=noninteractive \
    LC_ALL=C \
    TZ=UTC \
    SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH}

RUN rm -f /etc/apt/sources.list.d/debian.sources \
    && printf '%s\n' \
        "deb [check-valid-until=no] http://snapshot.debian.org/archive/debian/${DEBIAN_SNAPSHOT} bookworm main" \
        "deb [check-valid-until=no] http://snapshot.debian.org/archive/debian/${DEBIAN_SNAPSHOT} bookworm-updates main" \
        "deb [check-valid-until=no] http://snapshot.debian.org/archive/debian-security/${DEBIAN_SECURITY_SNAPSHOT} bookworm-security main" \
        > /etc/apt/sources.list \
    && apt-get update \
    && apt-get install -y --no-install-recommends ${APT_PACKAGES} \
    && rm -rf /var/lib/apt/lists/*

# -------------------------------------------------------------------
# Stage 1: Build the profile's freestanding MIPS cross-compiler
# -------------------------------------------------------------------
WORKDIR /build

ARG TARGET_TRIPLE=mipsel-linux
ARG TARGET_ARCH=mips32r2
ARG GCC_VER=4.6.4
ARG GCC_URL
ARG GCC_SHA256
ARG BINUTILS_VER=2.22
ARG BINUTILS_URL
ARG BINUTILS_SHA256

# Binutils
RUN curl -fsSL "${BINUTILS_URL}" -o /tmp/binutils.tar.bz2 \
    && echo "${BINUTILS_SHA256}  /tmp/binutils.tar.bz2" | sha256sum -c - \
    && tar xf /tmp/binutils.tar.bz2 -C /build \
    && rm /tmp/binutils.tar.bz2

RUN mkdir -p /build/binutils-build && cd /build/binutils-build \
    && /build/binutils-${BINUTILS_VER}/configure \
        --target=${TARGET_TRIPLE} \
        --prefix=/opt/cross \
        --disable-nls \
        --disable-werror \
    && make -j$(nproc) \
    && make install

# GCC (C only, freestanding — kernel modules don't need libc)
RUN curl -fsSL "${GCC_URL}" -o /tmp/gcc.tar.bz2 \
    && echo "${GCC_SHA256}  /tmp/gcc.tar.bz2" | sha256sum -c - \
    && tar xf /tmp/gcc.tar.bz2 -C /build \
    && rm /tmp/gcc.tar.bz2

# GCC needs GMP/MPFR/MPC (and, for newer releases, ISL) in its source tree.
RUN cd /build/gcc-${GCC_VER} \
    && ./contrib/download_prerequisites

RUN mkdir -p /build/gcc-build && cd /build/gcc-build \
    && CXXFLAGS='-g -O2 -std=gnu++98' /build/gcc-${GCC_VER}/configure \
        --target=${TARGET_TRIPLE} \
        --prefix=/opt/cross \
        --enable-languages=c \
        --without-headers \
        --disable-shared \
        --disable-threads \
        --disable-libmudflap \
        --disable-libssp \
        --disable-libgomp \
        --disable-nls \
        --disable-multilib \
        --with-arch=${TARGET_ARCH} \
        --with-float=soft \
        --with-abi=32 \
    && make MAKEINFO=true -j4 all-gcc \
    && make MAKEINFO=true install-gcc

ENV PATH="/opt/cross/bin:${PATH}"

# -------------------------------------------------------------------
# Stage 2: Acquire and prepare the profile's kernel tree
# -------------------------------------------------------------------
ARG LINUX_VER=2.6.36
ARG LINUX_URL
ARG LINUX_SHA256
ARG KERNEL_SOURCE_KIND=tar
ARG LINUX_GIT_URL
ARG LINUX_GIT_COMMIT
ARG LINUX_GIT_SUBDIR
ARG KERNEL_DEFCONFIG
ARG KERNEL_OLD_CONFIG
ARG KERNEL_BUILD_NAME
ARG KERNEL_SWRT_NAME
ARG TARGET_PROFILE=tplink-c20-v6
ARG TARGET_ENDIAN=little

RUN set -eu; \
    if [ "${KERNEL_SOURCE_KIND}" = tar ]; then \
        wget -q --tries=5 --timeout=30 "${LINUX_URL}" -O /tmp/linux.tar.xz; \
        echo "${LINUX_SHA256}  /tmp/linux.tar.xz" | sha256sum -c -; \
        tar xf /tmp/linux.tar.xz -C /build; \
        mv "/build/linux-${LINUX_VER}" /build/linux; \
        rm /tmp/linux.tar.xz; \
    elif [ "${KERNEL_SOURCE_KIND}" = avm ]; then \
        wget -q --tries=5 --timeout=30 "${LINUX_URL}" -O /tmp/avm-source.tar.gz; \
        echo "${LINUX_SHA256}  /tmp/avm-source.tar.gz" | sha256sum -c -; \
        tar xzf /tmp/avm-source.tar.gz -C /build ./sources/kernel/linux; \
        mv /build/sources/kernel/linux /build/linux; \
        rm -rf /build/sources /tmp/avm-source.tar.gz; \
    elif [ "${KERNEL_SOURCE_KIND}" = git ]; then \
        git init /build/kernel-source; \
        cd /build/kernel-source; \
        git remote add origin "${LINUX_GIT_URL}"; \
        git config core.sparseCheckout true; \
        printf '/%s/\n' "${LINUX_GIT_SUBDIR}" > .git/info/sparse-checkout; \
        git fetch --depth=1 --filter=blob:none origin "${LINUX_GIT_COMMIT}"; \
        test "$(git rev-parse FETCH_HEAD)" = "${LINUX_GIT_COMMIT}"; \
        git checkout --detach FETCH_HEAD; \
        mv "/build/kernel-source/${LINUX_GIT_SUBDIR}" /build/linux; \
        cd /build; \
        rm -rf /build/kernel-source; \
    else \
        echo "unknown KERNEL_SOURCE_KIND=${KERNEL_SOURCE_KIND}" >&2; \
        exit 2; \
    fi

COPY targets/ /build/targets/
WORKDIR /build/linux
RUN test -r "/build/targets/${TARGET_PROFILE}/configure-kernel.sh" \
    && ARCH=mips CROSS_COMPILE="${TARGET_TRIPLE}-" \
        BUILD_NAME="${KERNEL_BUILD_NAME}" SWRT_NAME="${KERNEL_SWRT_NAME}" \
        sh "/build/targets/${TARGET_PROFILE}/configure-kernel.sh"

# -------------------------------------------------------------------
# Stage 3: Build the GDB stub kernel module
# -------------------------------------------------------------------
ARG MODULE_PORT=4447

COPY src/ /build/kgdbstub/
RUN test -r "/build/targets/${TARGET_PROFILE}/target_config.h" \
    && cp "/build/targets/${TARGET_PROFILE}/target_config.h" \
        /build/kgdbstub/target_config.h
WORKDIR /build/kgdbstub

RUN make -C /build/linux \
        ARCH=mips \
        CROSS_COMPILE=${TARGET_TRIPLE}- \
        BUILD_NAME="${KERNEL_BUILD_NAME}" \
        SWRT_NAME="${KERNEL_SWRT_NAME}" \
        MODULE_PORT=${MODULE_PORT} \
        M=/build/kgdbstub \
        modules \
    && ${TARGET_TRIPLE}-strip --strip-debug kgdbstub.ko

# Verify the module
RUN file kgdbstub.ko | grep -q 'MIPS' \
    && readelf -h kgdbstub.ko | grep -qi "${TARGET_ENDIAN} endian"

# -------------------------------------------------------------------
# Collect output
# -------------------------------------------------------------------
ARG TARGET_NAME
ARG TARGET_STATUS
ARG EXPECTED_VERMAGIC
RUN mkdir -p /output \
    && cp kgdbstub.ko /output/ \
    && printf '%s\n' \
        "debian_image=${DEBIAN_IMAGE}" \
        "debian_snapshot=${DEBIAN_SNAPSHOT}" \
        "source_date_epoch=${SOURCE_DATE_EPOCH}" \
        "target_profile=${TARGET_PROFILE}" \
        "target_name=${TARGET_NAME}" \
        "target_status=${TARGET_STATUS}" \
        "target_endian=${TARGET_ENDIAN}" \
        "target_triple=${TARGET_TRIPLE}" \
        "target_arch=${TARGET_ARCH}" \
        "gcc=${GCC_VER}" \
        "binutils=${BINUTILS_VER}" \
        "linux=${LINUX_VER}" \
        "kernel_source_kind=${KERNEL_SOURCE_KIND}" \
        "kernel_git_url=${LINUX_GIT_URL}" \
        "kernel_git_commit=${LINUX_GIT_COMMIT}" \
        "kernel_git_subdir=${LINUX_GIT_SUBDIR}" \
        "kernel_defconfig=${KERNEL_DEFCONFIG}" \
        "kernel_old_config=${KERNEL_OLD_CONFIG}" \
        "kernel_build_name=${KERNEL_BUILD_NAME}" \
        "kernel_swrt_name=${KERNEL_SWRT_NAME}" \
        "module_port=${MODULE_PORT}" \
        "vermagic_target=${EXPECTED_VERMAGIC}" \
        > /output/BUILDINFO \
    && dpkg-query -W -f='${binary:Package}=${Version}\n' | LC_ALL=C sort > /output/DEBIAN_PACKAGES \
    && cd /output \
    && sha256sum BUILDINFO DEBIAN_PACKAGES kgdbstub.ko > SHA256SUMS \
    && file kgdbstub.ko \
    && sha256sum -c SHA256SUMS

# A deterministic Malta guest for the real-GDB regression. Target-specific
# QEMU configs exercise both the old UP and newer SMP compatibility paths.
FROM builder AS qemu
ARG TARGET_TRIPLE=mipsel-linux
ARG TARGET_PROFILE=tplink-c20-v6
ARG KERNEL_BUILD_NAME
ARG KERNEL_SWRT_NAME
ARG MODULE_PORT=4447
ARG QEMU_KCFLAGS="-Wno-unused-but-set-variable"
COPY tests/qemu/init.c /build/qemu/init.c
RUN cd /build/linux \
    && ARCH=mips CROSS_COMPILE=${TARGET_TRIPLE}- \
        BUILD_NAME="${KERNEL_BUILD_NAME}" SWRT_NAME="${KERNEL_SWRT_NAME}" \
        sh "/build/targets/${TARGET_PROFILE}/configure-qemu-kernel.sh" \
    && make -C /build/linux ARCH=mips CROSS_COMPILE=${TARGET_TRIPLE}- \
        BUILD_NAME="${KERNEL_BUILD_NAME}" SWRT_NAME="${KERNEL_SWRT_NAME}" \
        MODULE_PORT=${MODULE_PORT} \
        M=/build/kgdbstub clean \
    && make -C /build/linux ARCH=mips CROSS_COMPILE=${TARGET_TRIPLE}- \
        BUILD_NAME="${KERNEL_BUILD_NAME}" SWRT_NAME="${KERNEL_SWRT_NAME}" \
        MODULE_PORT=${MODULE_PORT} \
        M=/build/kgdbstub modules \
    && ${TARGET_TRIPLE}-strip --strip-debug /build/kgdbstub/kgdbstub.ko \
    && mkdir -p /build/qemu \
    && ${TARGET_TRIPLE}-gcc -Os -ffreestanding -fno-builtin -nostdlib -static \
        -mabi=32 -march=mips32r2 -mno-abicalls -fno-pic \
        -Wl,-e,_start \
        /build/qemu/init.c -o /build/qemu/init \
    && printf '%s\n' \
        'dir /dev 0755 0 0' \
        'dir /proc 0555 0 0' \
        'nod /dev/console 0600 0 0 c 5 1' \
        'nod /dev/kmsg 0600 0 0 c 1 11' \
        'nod /dev/ttyS0 0600 0 0 c 4 64' \
        'file /init /build/qemu/init 0755 0 0' \
        'file /kgdbstub.ko /build/kgdbstub/kgdbstub.ko 0644 0 0' \
        > /build/qemu/initramfs.list \
    && cd /build/linux \
    && scripts/config --enable BLK_DEV_INITRD \
    && scripts/config --set-str INITRAMFS_SOURCE /build/qemu/initramfs.list \
    && if [ -f kernel/timeconst.pl ]; then \
        sed -i 's/if (!defined(@val))/if (!@val)/' kernel/timeconst.pl; \
       fi \
    && make ARCH=mips CROSS_COMPILE=${TARGET_TRIPLE}- oldnoconfig \
    && make -j4 ARCH=mips CROSS_COMPILE=${TARGET_TRIPLE}- \
        BUILD_NAME="${KERNEL_BUILD_NAME}" SWRT_NAME="${KERNEL_SWRT_NAME}" \
        KCFLAGS="${QEMU_KCFLAGS}" vmlinux \
    && mkdir -p /qemu-output \
    && cp vmlinux /qemu-output/ \
    && cp /build/kgdbstub/kgdbstub.ko /qemu-output/

FROM scratch AS export
COPY --from=builder /output/ /
