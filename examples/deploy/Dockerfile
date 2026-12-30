# An image for an application made with Akhal. Copy this file beside your package.blood and
# package.lock, and set APP to the name of your package.
FROM ubuntu:24.04 AS build
RUN apt-get update \
    && apt-get install -y --no-install-recommends ca-certificates clang-18 curl git lld-18 \
        libdeflate-dev libssl-dev liburing-dev \
    && rm -rf /var/lib/apt/lists/* \
    && ln -s /usr/bin/clang-18 /usr/local/bin/clang \
    && ln -s /usr/bin/ld.lld-18 /usr/local/bin/ld.lld
ARG BLOOD=0.0.26
RUN case "$(uname -m)" in \
        x86_64) arch=x86_64; sum=48d8559540831112ae35d5699db990eec5176566eee8e3ac29505fd34e62c1e6 ;; \
        aarch64) arch=arm64; sum=5dfb7513c951b806aa32caf6c2bfedefd07e509571634624f5f27062ad219870 ;; \
        *) echo "no Blood release for $(uname -m)" >&2; exit 1 ;; \
    esac \
    && curl -fsSL -o /tmp/blood.tar.gz "https://github.com/anomalyco/blood/releases/download/v$BLOOD/blood-$BLOOD-linux-$arch.tar.gz" \
    && echo "$sum  /tmp/blood.tar.gz" | sha256sum -c - \
    && mkdir -p /opt/blood && tar xzf /tmp/blood.tar.gz -C /opt/blood
ENV PATH=/opt/blood:$PATH
WORKDIR /src
COPY . .
ARG APP=hello
RUN blood build "$APP.main" --opt 3 --lto full -o /app

FROM ubuntu:24.04
RUN apt-get update \
    && apt-get install -y --no-install-recommends ca-certificates libdeflate0 libmimalloc2.0 libssl3t64 liburing2 \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --create-home app
COPY --from=build /app /usr/local/bin/app
ENV LD_PRELOAD=libmimalloc.so.2
# What the application writes, such as a database, goes here. Mount a volume to keep it.
USER app
WORKDIR /home/app
EXPOSE 8080
CMD ["app"]
