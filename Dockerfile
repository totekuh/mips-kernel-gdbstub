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
# Stage 1: Build mipsel cross-compiler (GCC 4.6.x to match kernel)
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
    && tar xjf /tmp/binutils.tar.bz2 -C /build \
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
    && tar xjf /tmp/gcc.tar.bz2 -C /build \
    && rm /tmp/gcc.tar.bz2

# GCC 4.6 needs GMP/MPFR/MPC — download into gcc source tree
RUN cd /build/gcc-${GCC_VER} \
    && ./contrib/download_prerequisites

RUN mkdir -p /build/gcc-build && cd /build/gcc-build \
    && /build/gcc-${GCC_VER}/configure \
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
# Stage 2: Prepare Linux 2.6.36 kernel headers + minimal Kbuild
# -------------------------------------------------------------------
ARG LINUX_VER=2.6.36
ARG LINUX_URL
ARG LINUX_SHA256

RUN curl -fsSL "${LINUX_URL}" -o /tmp/linux.tar.xz \
    && echo "${LINUX_SHA256}  /tmp/linux.tar.xz" | sha256sum -c - \
    && tar xJf /tmp/linux.tar.xz -C /build \
    && rm /tmp/linux.tar.xz

# Generate a minimal .config matching the target:
# - MIPS32r2, little-endian, 32-bit, non-preemptible, single-core
# - mod_unload (vermagic includes this)
# - MIPS32_R2
WORKDIR /build/linux-${LINUX_VER}
RUN make ARCH=mips CROSS_COMPILE=${TARGET_TRIPLE}- malta_defconfig \
    && scripts/config --set-str LOCALVERSION "" \
    && scripts/config --disable LOCALVERSION_AUTO \
    && scripts/config --enable MODULES \
    && scripts/config --enable MODULE_UNLOAD \
    && scripts/config --disable MODULE_FORCE_UNLOAD \
    && scripts/config --disable MODVERSIONS \
    && scripts/config --disable SMP \
    && scripts/config --disable PREEMPT \
    && scripts/config --disable PREEMPT_VOLUNTARY \
    && scripts/config --disable PREEMPT_NONE \
    && scripts/config --disable MIPS_MT_SMP \
    && scripts/config --disable MIPS_MT_SMTC \
    && scripts/config --enable MIPS_MT_DISABLED \
    && scripts/config --enable CPU_MIPS32_R2 \
    && scripts/config --disable CPU_MIPS32_R1 \
    && scripts/config --disable 64BIT \
    && scripts/config --enable 32BIT \
    && scripts/config --enable CPU_LITTLE_ENDIAN \
    && scripts/config --disable CPU_BIG_ENDIAN \
    && make ARCH=mips CROSS_COMPILE=${TARGET_TRIPLE}- oldnoconfig \
    && make ARCH=mips CROSS_COMPILE=${TARGET_TRIPLE}- modules_prepare

# -------------------------------------------------------------------
# Stage 3: Build the GDB stub kernel module
# -------------------------------------------------------------------
ARG MODULE_PORT=4447

COPY src/ /build/kgdbstub/
WORKDIR /build/kgdbstub

RUN make -C /build/linux-${LINUX_VER} \
        ARCH=mips \
        CROSS_COMPILE=${TARGET_TRIPLE}- \
        M=/build/kgdbstub \
        modules \
    && ${TARGET_TRIPLE}-strip --strip-debug kgdbstub.ko

# Verify the module
RUN file kgdbstub.ko | grep -q 'MIPS' \
    && readelf -h kgdbstub.ko | grep -qi 'little endian'

# -------------------------------------------------------------------
# Collect output
# -------------------------------------------------------------------
RUN mkdir -p /output \
    && cp kgdbstub.ko /output/ \
    && printf '%s\n' \
        "debian_image=${DEBIAN_IMAGE}" \
        "debian_snapshot=${DEBIAN_SNAPSHOT}" \
        "source_date_epoch=${SOURCE_DATE_EPOCH}" \
        "target_triple=${TARGET_TRIPLE}" \
        "target_arch=${TARGET_ARCH}" \
        "gcc=${GCC_VER}" \
        "binutils=${BINUTILS_VER}" \
        "linux=${LINUX_VER}" \
        "module_port=${MODULE_PORT}" \
        "vermagic_target=2.6.36 mod_unload MIPS32_R2 32BIT" \
        > /output/BUILDINFO \
    && dpkg-query -W -f='${binary:Package}=${Version}\n' | LC_ALL=C sort > /output/DEBIAN_PACKAGES \
    && cd /output \
    && sha256sum BUILDINFO DEBIAN_PACKAGES kgdbstub.ko > SHA256SUMS \
    && file kgdbstub.ko \
    && sha256sum -c SHA256SUMS

FROM scratch AS export
COPY --from=builder /output/ /
