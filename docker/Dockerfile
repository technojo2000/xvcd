# Cross-build xvcd with zig. Run through ./build.sh.

FROM debian:trixie-slim AS build

# The checksum belongs to this Zig version: update them together, and
# ZIG_VERSION in build.sh.
ARG ZIG_VERSION=0.16.0
ARG ZIG_SHA256=70e49664a74374b48b51e6f3fdfbf437f6395d42509050588bd49abe52ba3d00
ARG ASSET=xvcd-linux-aarch64

RUN apt-get update && apt-get install -y --no-install-recommends \
	ca-certificates curl xz-utils \
	&& rm -rf /var/lib/apt/lists/*

RUN curl -fsSL --retry 3 -o /tmp/zig.tar.xz \
		"https://ziglang.org/download/${ZIG_VERSION}/zig-x86_64-linux-${ZIG_VERSION}.tar.xz" \
	&& echo "${ZIG_SHA256}  /tmp/zig.tar.xz" | sha256sum -c - \
	&& tar -xJf /tmp/zig.tar.xz -C /opt \
	&& ln -s "/opt/zig-x86_64-linux-${ZIG_VERSION}/zig" /usr/local/bin/zig

WORKDIR /src
COPY build.zig ./
COPY src/ src/
RUN zig build \
	&& mkdir /out \
	&& cp bin/xvcd "/out/${ASSET}" \
	&& cd /out \
	&& sha256sum "${ASSET}" > SHA256SUMS.txt

FROM scratch
COPY --from=build /out/ /
