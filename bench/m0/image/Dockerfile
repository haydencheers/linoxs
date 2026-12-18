# One image for the M0 probes and the Go baselines, used by every runtime.
# Everything a workload needs is installed here, so runs test the kernel
# feature, not the runtime's ability to run apt or the Go toolchain (both of
# which fail under Carrick at the pinned commit; see docs/workloads.md).
FROM golang:1.23-bookworm AS go
WORKDIR /src
COPY go/ ./
RUN CGO_ENABLED=0 go build -o /out/syscall ./syscall && \
    CGO_ENABLED=0 go build -o /out/httpload ./httpload

FROM debian:12
RUN apt-get update && \
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        strace gdb python3 redis-server redis-tools docker.io ca-certificates \
        iptables curl bpftrace bubblewrap iproute2 procps && \
    rm -rf /var/lib/apt/lists/*
COPY --from=go /out/ /opt/linoxs/
