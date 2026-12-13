# M-Film darkroom for a Sony NEX-5N, in Linux (Docker).
#
# The darkroom is the open-source PC darkroom of "M-Film X-Pan for Sony" (Perry76/mfilm-sony,
# GPL-2.0). It develops RAW files with HNGSeries' M-Film darkroom code (fos_dev.c) and its 68 film
# stocks, and reads any RAW that LibRaw reads, the NEX-5N's ARW included.
#
# Why Linux: Smart App Control is on on this PC, and it blocks unsigned Windows programs such as
# the prebuilt engine (mfilm-engine.exe) and HNGSeries' Darkrooms app. Here the engine is compiled
# from source with gcc and runs in the container.
#
#   docker build -t nex5n-darkroom:1 darkroom        (Start-Darkroom.ps1 does this once)

ARG PY=python:3.12-slim-bookworm

# ---------------------------------------------------------------- source and engine
FROM ${PY} AS build
ARG MFILM_SONY_REPO=https://github.com/Perry76/mfilm-sony.git
# M-Film X-Pan for Sony 0.9 (M-Film 0.2.4 inside, 68 films): the commit this was tested with
ARG MFILM_SONY_COMMIT=56f451553ffecd9b9b7afc65dbc41890acb09d0d
RUN apt-get update -qq \
    && apt-get install -y -qq --no-install-recommends git ca-certificates gcc libc6-dev \
    && rm -rf /var/lib/apt/lists/*
RUN git init -q /src \
    && git -C /src remote add origin "$MFILM_SONY_REPO" \
    && git -C /src fetch -q --depth 1 origin "$MFILM_SONY_COMMIT" \
    && git -C /src checkout -q FETCH_HEAD
# The engine: M-Film's darkroom with its PC program devtest, compiled as the upstream
# build/build-engine-win.sh does for Windows, with gcc for Linux instead of MinGW.
WORKDIR /src/mfilm/ml-dev/filmos/sim
RUN gcc -O2 -std=gnu99 -Wall -Wno-unused-parameter -Wno-format-truncation \
        -DFOS_DEV_TEST -DMFILM_VERSION="\"$(tr -d ' \r\n' < /src/mfilm/VERSION)\"" \
        -o /src/darkroom/engine/mfilm-engine \
        devtest.c port_files.c films.c ../fos_dev.c ../fos_print.c ../fos_looks.c ../fos_film.c \
        ../fos_gfx.c ../fos_jpeg.c \
        -lm -lpthread
# Check it: all 68 films listed, each with its colour table on hand.
RUN cd /src/darkroom/engine \
    && n=$(FOS_FILMS=FOSFILMS.BIN ./mfilm-engine -L | awk -F'\t' 'NF >= 8' | wc -l) \
    && t=$(ls DARKROOM/LOOK*.LUT | wc -l) \
    && echo "films: $n, colour tables: $t" \
    && [ "$n" -eq 68 ] && [ "$t" -eq 68 ]

# ---------------------------------------------------------------- the darkroom
FROM ${PY}
# the versions the first working build installed (2026-12-13)
RUN pip install --no-cache-dir rawpy==0.28.0 pillow==13.0.0 numpy==2.5.5
COPY --from=build /src/darkroom /opt/mfilm-sony/darkroom
# M-Film's film data: presets/make_presets.py reads the films from these
COPY --from=build /src/mfilm/ml-dev/films/films.py /src/mfilm/ml-dev/films/filmluts.py /opt/mfilm-sony/mfilm/ml-dev/films/
COPY --from=build /src/mfilm/ml-dev/filmos/tools/catalog.py /opt/mfilm-sony/mfilm/ml-dev/filmos/tools/
COPY --from=build /src/mfilm/ml-dev/filmos/fos_film.c /opt/mfilm-sony/mfilm/ml-dev/filmos/
COPY --from=build /src/LICENSE /opt/mfilm-sony/LICENSE
# the Windows build that comes with the source; ours is engine/mfilm-engine
RUN rm -f /opt/mfilm-sony/darkroom/engine/mfilm-engine.exe
COPY docker_main.py /opt/nex5n/docker_main.py
EXPOSE 8765
ENTRYPOINT ["python", "/opt/nex5n/docker_main.py"]
CMD ["--out", "/out", "--no-browser"]
