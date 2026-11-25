#!/bin/bash
set -e

# ==============================================================================
# potDB Standardized Isolation Benchmark (4GB RAM / 2 vCPU Profile)
# ==============================================================================
# Mirrors the standard industry benchmarking VM tier (e.g. AWS t3.medium / 
# GCP e2-medium: 2 vCPU, 4GB RAM) by strictly constraining CPU affinity and
# virtual/data memory limits.
# ==============================================================================

HISTORY_DIR="bench/history"
TIMESTAMP=$(date +"%Y%m%d_%H%M%S")
SNAPSHOT_FILE="${HISTORY_DIR}/${TIMESTAMP}_standard_4gb.json"

mkdir -p "$HISTORY_DIR"

echo "========================================================================"
echo "      potDB RESOURCE-CONSTRAINED STANDARD BENCHMARK (4GB / 2 vCPU)      "
echo "========================================================================"

# 1. Compile benchmark binary
make -s build/bench_standard

# 2. Sync storage
sync

# 3. Enforce 4GB memory cap & 2-core CPU pinning
echo "[ISOLATION] Capping memory at 4.0 GB RAM (prlimit --as=4GB --data=4GB)"
echo "[ISOLATION] Pinning execution to 2 CPU Cores (taskset -c 0,1)"

prlimit --as=4294967296 --data=4294967296 taskset -c 0,1 ./build/bench_standard "$SNAPSHOT_FILE"

echo "========================================================================"
echo "[SUCCESS] Standard 4GB profile benchmark complete. Snapshot: $SNAPSHOT_FILE"
echo "========================================================================"

# 4. Update latest symlink
ln -sf "$(basename "$SNAPSHOT_FILE")" "${HISTORY_DIR}/latest.json"

# 5. Automatically compare against previous standard baseline
if [ -f "bench/compare_standard.py" ]; then
    python3 bench/compare_standard.py
fi
