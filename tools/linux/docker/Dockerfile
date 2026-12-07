FROM docker.io/library/ubuntu:24.04 AS builder

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update     && apt-get install -y --no-install-recommends         clang         g++         cmake         ninja-build         libcurl4-openssl-dev         libssl-dev         ca-certificates     && rm -rf /var/lib/apt/lists/*

WORKDIR /src

COPY src/common/ src/common/
COPY src/server/ src/server/
COPY third_party/enet/ third_party/enet/
COPY tools/linux/server/ tools/linux/server/

RUN cmake         -S tools/linux/server         -B /build         -G Ninja         -DCMAKE_BUILD_TYPE=Release         -DCMAKE_C_COMPILER=clang         -DCMAKE_CXX_COMPILER=clang++     && cmake --build /build         --target coop-server enet-smoke common-smoke         --parallel 2     && ctest --test-dir /build --output-on-failure

FROM docker.io/library/ubuntu:24.04 AS runtime

RUN apt-get update     && apt-get install -y --no-install-recommends         libcurl4t64         libssl3t64         libstdc++6         ca-certificates     && rm -rf /var/lib/apt/lists/*     && groupadd --gid 10001 coop     && useradd --uid 10001 --gid 10001 --no-create-home coop     && mkdir -p /data /etc/sa-coop     && chown coop:coop /data

COPY --from=builder /build/coop-server /usr/local/bin/coop-server
COPY tools/linux/docker/server.ini /etc/sa-coop/server.ini
COPY LICENSE /usr/share/licenses/sa-coop/LICENSE
COPY third_party/enet/LICENSE /usr/share/licenses/sa-coop/ENet.txt

USER 10001:10001

WORKDIR /data

VOLUME ["/data"]

EXPOSE 7788/udp

STOPSIGNAL SIGTERM

ENTRYPOINT ["/usr/local/bin/coop-server"]

CMD ["--config", "/etc/sa-coop/server.ini", "--data", "/data/"]
