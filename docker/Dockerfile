FROM ubuntu:24.04@sha256:541f4bc68ba6724c7bbf055e3f8e9fd1be134f690a5521a22e7904249ed82f09 AS builder

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates \
    cmake \
    g++-14 \
    gcc-14 \
    git \
    ninja-build \
    pkg-config \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .

RUN cmake -S /src -B /src/build/release -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER=gcc-14 \
    -DCMAKE_CXX_COMPILER=g++-14 \
    -DBUILD_TESTING=OFF \
    && cmake --build /src/build/release --target vestad vestactl -j"$(nproc)"

FROM ubuntu:24.04@sha256:541f4bc68ba6724c7bbf055e3f8e9fd1be134f690a5521a22e7904249ed82f09 AS runtime

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates \
    curl \
    libstdc++6 \
    && rm -rf /var/lib/apt/lists/* \
    && useradd -r -u 10001 -m -s /usr/sbin/nologin vesta \
    && install -d -o vesta -g vesta -m 0750 /var/lib/vesta /etc/vesta

COPY --from=builder /src/build/release/vestad /usr/local/bin/vestad
COPY --from=builder /src/build/release/vestactl /usr/local/bin/vestactl
COPY docker/vestad.conf /etc/vesta/vestad.conf

RUN chmod 0755 /usr/local/bin/vestad /usr/local/bin/vestactl \
    && chmod 0644 /etc/vesta/vestad.conf

USER 10001:10001
WORKDIR /var/lib/vesta

EXPOSE 7070 9100

HEALTHCHECK --interval=5s --timeout=2s --start-period=5s --retries=6 \
    CMD ["curl", "-fsS", "http://127.0.0.1:9100/health"]

ENTRYPOINT ["/usr/local/bin/vestad"]
CMD ["--config", "/etc/vesta/vestad.conf"]
