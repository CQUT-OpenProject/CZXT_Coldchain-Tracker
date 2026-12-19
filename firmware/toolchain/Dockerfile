FROM ubuntu:22.04@sha256:f8094bc50f643efc04935a4bc01e4050c7e117cfaefc6653c8215aa876f7762f AS sdk
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
    ca-certificates cmake make python3 python3-venv \
    libstdc++6 libtinfo5 file binutils && rm -rf /var/lib/apt/lists/*
ENV PATH="/opt/sdk-venv/bin:$PATH"
RUN python3 -m venv /opt/sdk-venv && python3 -m pip install --no-cache-dir kconfiglib==14.1.0 pycparser==2.21
WORKDIR /sdk
COPY build.sh /build.sh
ENTRYPOINT ["bash", "/build.sh"]

FROM sdk AS workstation
COPY install-ws63flash.py /tmp/install-ws63flash.py
RUN python3 /tmp/install-ws63flash.py && rm /tmp/install-ws63flash.py
