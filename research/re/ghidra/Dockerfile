# nex5n-ghidra:12.2, Ghidra headless for the camera's libraries, nothing installed on Windows:
#   docker build -t nex5n-ghidra:12.2 research/re/ghidra
# Ghidra 12.2 needs JDK 25 (application.java.min=25)
FROM eclipse-temurin:25-jdk-noble
ARG ZIP=ghidra_12.2_PUBLIC_20261016.zip
# SHA-256 from the release page (Ghidra_12.2_build, 2026-10-22)
ARG SHA=2c2cd776db3c1f6a097ba418922378ac3649cadd5e844a6f5f088ae628a7be67
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends unzip curl >/dev/null \
 && curl -fsSL -o /tmp/g.zip "https://github.com/NationalSecurityAgency/ghidra/releases/download/Ghidra_12.2_build/$ZIP" \
 && echo "$SHA  /tmp/g.zip" | sha256sum -c - \
 && unzip -q /tmp/g.zip -d /opt && rm /tmp/g.zip && mv /opt/ghidra_12.2_PUBLIC /opt/ghidra \
 && rm -rf /var/lib/apt/lists/*
ENV MAXMEM=10G
ENTRYPOINT ["/opt/ghidra/support/analyzeHeadless"]
