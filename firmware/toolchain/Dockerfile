FROM ubuntu:20.04@sha256:8feb4d8ca5354def3d8fce243717141ce31e2c428701f6682bd2fafe15388214 AS sdk
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
    ca-certificates cmake make python3 python3-pip python3-setuptools python-is-python3 \
    libstdc++6 libtinfo5 file binutils && rm -rf /var/lib/apt/lists/*
RUN python3 -m pip install --no-cache-dir kconfiglib==14.1.0 pycparser==2.21
WORKDIR /sdk
COPY build.sh /build.sh
ENTRYPOINT ["bash", "/build.sh"]

FROM sdk AS workstation
COPY install-ws63flash.py /tmp/install-ws63flash.py
RUN python3 /tmp/install-ws63flash.py && rm /tmp/install-ws63flash.py
