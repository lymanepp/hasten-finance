# Linux build environment for Hasten. Everything needed to build, test and run
# the app lives in this image, so nothing is installed on the host.
FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential cmake ninja-build git ca-certificates python3-venv \
        gdb locales \
        # Needed to build against Qt
        libgl1-mesa-dev libxkbcommon-dev \
        # Needed to show windows through WSLg or a Linux desktop
        libegl1 libfontconfig1 libdbus-1-3 libxkbcommon-x11-0 libxcb-cursor0 \
        libxcb-icccm4 libxcb-image0 libxcb-keysyms1 libxcb-randr0 \
        libxcb-render-util0 libxcb-shape0 libxcb-xinerama0 libxcb-xkb1 \
        libwayland-client0 libwayland-cursor0 libwayland-egl1 fonts-dejavu-core \
    && rm -rf /var/lib/apt/lists/* \
    && locale-gen en_US.UTF-8 en_GB.UTF-8 de_DE.UTF-8

# Qt comes from Qt's own servers, not Ubuntu's older packages, so Linux and
# Windows use the same release. QT_SERIES picks the newest patch release.
ARG QT_SERIES=6.12
RUN python3 -m venv /opt/aqt \
    && /opt/aqt/bin/pip install --no-cache-dir aqtinstall \
    && version="$(/opt/aqt/bin/aqt list-qt linux desktop --spec "${QT_SERIES}" --latest-version)" \
    && /opt/aqt/bin/aqt install-qt linux desktop "${version}" linux_gcc_64 -O /opt/qt \
    && ln -s "/opt/qt/${version}/gcc_64" /opt/qt/current \
    && echo "${version}" > /opt/qt/VERSION \
    && rm -rf /opt/aqt /root/.cache

ENV CMAKE_PREFIX_PATH=/opt/qt/current \
    LANG=C.UTF-8

# The system credential store (the Secret Service) for feeds. After the Qt
# layer, so adding it doesn't download Qt again.
RUN apt-get update && apt-get install -y --no-install-recommends \
        libsecret-1-dev libsecret-1-0 pkg-config \
    && rm -rf /var/lib/apt/lists/*
