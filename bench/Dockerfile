# ==============================================================================
# potDB Standardized 4GB RAM / 2 vCPU Benchmarking Container
# ==============================================================================
# Usage:
#   docker build -t potdb-bench -f bench/Dockerfile .
#   docker run --memory=4g --cpus=2 --rm potdb-bench
# ==============================================================================

FROM ubuntu:24.04

RUN apt-get update && apt-get install -y \
    build-essential \
    libsqlite3-dev \
    sqlite3 \
    util-linux \
    python3 \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /workspace
COPY . .

RUN make clean && make potdb lib build/bench_standard

CMD ["./bench/run_standard.sh"]
