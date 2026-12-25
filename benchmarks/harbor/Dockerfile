FROM alpine:3.23@sha256:469c9ea410b9215eaee7976ba6c0639039b444be8e5d638f7abbada189971eb2 AS builder

RUN apk add --no-cache build-base cmake ninja linux-headers openssl-dev openssl-libs-static

ARG JOBS=4
WORKDIR /build
COPY build/harbor/boost_1_90_0.tar.bz2 .
RUN echo '49551aff3b22cbc5c5a9ed3dbc92f0e23ea50a0f7325b0d198b705e8ee3fc305  boost_1_90_0.tar.bz2' | sha256sum -c - \
    && tar -xjf boost_1_90_0.tar.bz2 \
    && cd boost_1_90_0 \
    && ./bootstrap.sh --prefix=/opt/boost --with-libraries=json,url,process,program_options \
    && ./b2 -j"${JOBS}" link=static variant=release install

WORKDIR /src
COPY CMakeLists.txt .
COPY include include
COPY src src
COPY apps/cli apps/cli
RUN cmake -S . -B /out -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_PREFIX_PATH=/opt/boost -DBoost_USE_STATIC_LIBS=ON \
        -DOPENSSL_USE_STATIC_LIBS=ON -DCMAKE_EXE_LINKER_FLAGS=-static \
    && cmake --build /out --parallel "${JOBS}" \
    && strip /out/my-little-agent \
    && ! readelf -l /out/my-little-agent | grep -q INTERP \
    && /out/my-little-agent --version

FROM scratch
COPY --from=builder /out/my-little-agent /
