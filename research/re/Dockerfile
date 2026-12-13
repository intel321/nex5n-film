# nex5n-re:1, tools for reading the camera's ARM libraries offline:
#   docker build -t nex5n-re:1 research/re
FROM python:3.12-slim-bookworm
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends binutils-arm-linux-gnueabi file >/dev/null && rm -rf /var/lib/apt/lists/*
RUN pip install --no-cache-dir -q pyelftools==0.32 capstone==5.0.6
