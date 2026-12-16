ARG BUILD_FROM=debian:bookworm-slim

FROM ${BUILD_FROM} AS builder

RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    pkg-config \
    libopencv-dev \
    libcfitsio-dev \
    libmosquitto-dev \
    libcpp-httplib-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /build
COPY allsky.hpp main.cpp fits_io.cpp processing.cpp ./

RUN g++ -O3 -std=c++17 main.cpp fits_io.cpp processing.cpp -o allsky_server \
    $(pkg-config --cflags --libs opencv4 cfitsio libmosquitto cpp-httplib) \
    -lpthread

FROM ${BUILD_FROM}

RUN apt-get update && apt-get install -y --no-install-recommends \
    libopencv-core406 \
    libopencv-imgproc406 \
    libopencv-imgcodecs406 \
    libopencv-calib3d406 \
    libopencv-features2d406 \
    libcfitsio10 \
    libmosquitto1 \
    libcpp-httplib0.11 \
    jq \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app
COPY --from=builder /build/allsky_server /app/allsky_server
COPY run.sh /app/run.sh
RUN chmod +x /app/run.sh

CMD [ "/app/run.sh" ]