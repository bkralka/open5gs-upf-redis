FROM ubuntu:26.04
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
    ca-certificates build-essential meson ninja-build pkg-config cmake flex bison git \
    libsctp-dev libgnutls28-dev libgcrypt20-dev libssl-dev libidn-dev \
    libmongoc-dev libbson-dev libyaml-dev libnghttp2-dev libmicrohttpd-dev \
    libcurl4-gnutls-dev libtins-dev libtalloc-dev libhiredis-dev
WORKDIR /src
RUN git clone --depth 1 --branch v2.8.0 https://github.com/open5gs/open5gs.git .
COPY open5gs-2.8.0-upf-redis.patch /tmp/
RUN git apply /tmp/open5gs-2.8.0-upf-redis.patch
ENV CMAKE_POLICY_VERSION_MINIMUM=3.5
RUN meson setup build --prefix=/opt/open5gs-redis --libdir=lib --buildtype=release \
    && ninja -C build src/upf/open5gs-upfd
ENV PATH="/src/build/src/upf:${PATH}"
