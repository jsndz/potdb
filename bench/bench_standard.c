#include "ptdb.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <time.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <math.h>
#include <sqlite3.h>

#define STANDARD_DB "standard_bench.db"
#define SQLITE_DB "standard_sqlite.db"

static inline uint64_t get_time_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

static int cmp_u32(const void *a, const void *b)
{
    uint32_t va = *(const uint32_t *)a;
    uint32_t vb = *(const uint32_t *)b;
    return (va > vb) - (va < vb);
}

static size_t get_file_size(const char *path)
{
    struct stat st;
    if (stat(path, &st) == 0) return (size_t)st.st_size;
    return 0;
}

static void count_cb(const Point2D *pt, void *user_data)
{
    (void)pt;
    uint64_t *cnt = (uint64_t *)user_data;
    (*cnt)++;
}

static void collect_metadata(char *cpu_model, size_t cpu_sz, char *git_commit, size_t git_sz, char *ts_buf, size_t ts_sz)
{
    time_t now = time(NULL);
    struct tm *tm_info = gmtime(&now);
    if (tm_info) {
        strftime(ts_buf, ts_sz, "%Y-%m-%dT%H:%M:%SZ", tm_info);
    } else {
        snprintf(ts_buf, ts_sz, "unknown");
    }

    strncpy(cpu_model, "Unknown CPU", cpu_sz - 1);
    cpu_model[cpu_sz - 1] = '\0';
    FILE *f_cpu = fopen("/proc/cpuinfo", "r");
    if (f_cpu) {
        char line[256];
        while (fgets(line, sizeof(line), f_cpu)) {
            if (strncmp(line, "model name", 10) == 0) {
                char *colon = strchr(line, ':');
                if (colon) {
                    colon++;
                    while (*colon == ' ' || *colon == '\t') colon++;
                    size_t len = strlen(colon);
                    if (len > 0 && colon[len - 1] == '\n') colon[len - 1] = '\0';
                    strncpy(cpu_model, colon, cpu_sz - 1);
                    break;
                }
            }
        }
        fclose(f_cpu);
    }

    strncpy(git_commit, "HEAD", git_sz - 1);
    git_commit[git_sz - 1] = '\0';
    FILE *f_git = popen("git rev-parse --short HEAD 2>/dev/null", "r");
    if (f_git) {
        if (fgets(git_commit, git_sz, f_git)) {
            size_t len = strlen(git_commit);
            if (len > 0 && git_commit[len - 1] == '\n') git_commit[len - 1] = '\0';
        }
        pclose(f_git);
    }
}

int main(int argc, char **argv)
{
    const char *out_json = (argc > 1) ? argv[1] : "bench/history/standard_profile.json";
    const uint32_t INGEST_POINTS = 5000000; // 5 Million points (~80 MB)
    const uint32_t CHUNK_SIZE = 500;

    printf("========================================================================\n");
    printf("         potDB STANDARDIZED BENCHMARK (4GB RAM / 2 vCPU PROFILE)        \n");
    printf("========================================================================\n");

    // -------------------------------------------------------------------------
    // 1. Sustained Ingestion: SYNC_NONE (5,000,000 Points)
    // -------------------------------------------------------------------------
    printf("\n[1/4] Sustained Ingestion: SYNC_NONE (%u Points, chunk_size=%u)...\n",
           INGEST_POINTS, CHUNK_SIZE);
    unlink(STANDARD_DB);
    ptdb_init(STANDARD_DB, 2, PTDB_TIME_UNIT_MS);

    PTDBConfig cfg_none = {
        .max_points = CHUNK_SIZE,
        .max_time_window_ms = 10000000,
        .sync_mode = PTDB_SYNC_NONE
    };
    PTDB *db = ptdb_open(STANDARD_DB, &cfg_none);

    uint64_t t_ing_start = get_time_ns();
    for (uint32_t i = 0; i < INGEST_POINTS; i++)
    {
        int64_t t = 1000000000LL + (int64_t)i * 10;
        float x = (float)(i % 5000) * 0.1f;
        float y = (float)(i % 5000) * 0.1f;
        ptdb_insert_2d(db, t, x, y);
    }
    ptdb_close(db);
    uint64_t t_ing_end = get_time_ns();

    double ing_sec = (double)(t_ing_end - t_ing_start) / 1e9;
    double ing_tps = (double)INGEST_POINTS / ing_sec;
    size_t file_size = get_file_size(STANDARD_DB);
    double ing_mb_s = ((double)file_size / (1024.0 * 1024.0)) / ing_sec;

    printf("  -> Written %u points in %.3f s (Throughput: %'.0f pts/sec | %.2f MB/s)\n",
           INGEST_POINTS, ing_sec, ing_tps, ing_mb_s);
    printf("  -> Total On-Disk Database Size: %.2f MB\n", (double)file_size / (1024.0 * 1024.0));

    // -------------------------------------------------------------------------
    // 2. Latency & Jitter Percentiles: SYNC_ALWAYS (100,000 Points)
    // -------------------------------------------------------------------------
    const uint32_t ALWAYS_POINTS = 100000;
    printf("\n[2/4] Crash-Durable Latency & Jitter: SYNC_ALWAYS (%u Points)...\n", ALWAYS_POINTS);
    unlink("temp_always.db");
    ptdb_init("temp_always.db", 2, PTDB_TIME_UNIT_MS);

    PTDBConfig cfg_always = {
        .max_points = CHUNK_SIZE,
        .max_time_window_ms = 10000000,
        .sync_mode = PTDB_SYNC_ALWAYS
    };
    PTDB *db_always = ptdb_open("temp_always.db", &cfg_always);

    uint32_t *latencies = (uint32_t *)malloc(ALWAYS_POINTS * sizeof(uint32_t));
    uint64_t flush_stall_sum = 0;
    uint32_t flush_count = 0;

    for (uint32_t i = 0; i < ALWAYS_POINTS; i++)
    {
        int64_t t = 1000000000LL + (int64_t)i * 10;
        uint64_t t0 = get_time_ns();
        ptdb_insert_2d(db_always, t, 1.0f, 2.0f);
        uint64_t t1 = get_time_ns();
        uint32_t dt = (uint32_t)(t1 - t0);
        latencies[i] = dt;

        if ((i + 1) % CHUNK_SIZE == 0)
        {
            flush_stall_sum += dt;
            flush_count++;
        }
    }
    ptdb_close(db_always);
    unlink("temp_always.db");

    qsort(latencies, ALWAYS_POINTS, sizeof(uint32_t), cmp_u32);
    double p50_ns = latencies[(size_t)(0.50 * ALWAYS_POINTS)];
    double p95_ns = latencies[(size_t)(0.95 * ALWAYS_POINTS)];
    double p99_ns = latencies[(size_t)(0.99 * ALWAYS_POINTS)];
    double flush_stall_mean_ms = ((double)flush_stall_sum / flush_count) / 1e6;
    free(latencies);

    printf("  -> Insertion p50: %.1f ns | p95: %.1f ns | p99: %.1f ns\n", p50_ns, p95_ns, p99_ns);
    printf("  -> Flush Stall Cost (every %u points): %.2f ms (Physical fsync barrier)\n",
           CHUNK_SIZE, flush_stall_mean_ms);

    // -------------------------------------------------------------------------
    // 3. Spatiotemporal Range Queries (Hot vs Cold Cache on 5M Points)
    // -------------------------------------------------------------------------
    printf("\n[3/4] Spatiotemporal Query Performance (%u Points Dataset)...\n", INGEST_POINTS);
    printf("%-26s | %-12s | %-14s | %-14s\n", "Scenario", "Matched", "Hot Cache", "Cold Storage");
    printf("---------------------------+--------------+----------------+---------------\n");

    struct {
        const char *name;
        int64_t min_t, max_t;
        float min_x, max_x, min_y, max_y;
    } q_cases[3] = {
        { "Point Lookup (0.001%)", 1000000000LL + 2500000LL * 10LL, 1000000000LL + 2500050LL * 10LL, -1e9, 1e9, -1e9, 1e9 },
        { "Window Query (1.0%)",   1000000000LL + 2000000LL * 10LL, 1000000000LL + 2050000LL * 10LL, -1e9, 1e9, -1e9, 1e9 },
        { "Full Scan (100% CRC32)",1000000000LL, 1000000000LL + (int64_t)INGEST_POINTS * 10,         -1e9, 1e9, -1e9, 1e9 }
    };

    double hot_ms[3];
    double cold_ms[3];

    PTDBReader *bench_reader = ptdb_reader_open(STANDARD_DB);
    for (int i = 0; i < 3; i++)
    {
        PTDBQueryRange2D q = {
            .min_time = q_cases[i].min_t, .max_time = q_cases[i].max_t,
            .min_x = q_cases[i].min_x, .max_x = q_cases[i].max_x,
            .min_y = q_cases[i].min_y, .max_y = q_cases[i].max_y
        };
        uint64_t matched_hot = 0;
        uint64_t h0 = get_time_ns();
        ptdb_query_range_2d(bench_reader, &q, count_cb, &matched_hot);
        uint64_t h1 = get_time_ns();
        hot_ms[i] = (double)(h1 - h0) / 1e6;

        // Invalidate page cache for cold test
        int fd = open(STANDARD_DB, O_RDONLY);
        if (fd != -1) {
            fdatasync(fd);
            posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
            close(fd);
        }

        uint64_t matched_cold = 0;
        uint64_t c0 = get_time_ns();
        ptdb_query_range_2d(bench_reader, &q, count_cb, &matched_cold);
        uint64_t c1 = get_time_ns();
        cold_ms[i] = (double)(c1 - c0) / 1e6;

        printf("%-26s | %'12lu | %10.3f ms | %10.3f ms\n",
               q_cases[i].name, matched_hot, hot_ms[i], cold_ms[i]);
    }
    ptdb_reader_close(bench_reader);
    unlink(STANDARD_DB);

    // -------------------------------------------------------------------------
    // 4. Baseline Head-to-Head vs SQLite WAL (1,000,000 Points)
    // -------------------------------------------------------------------------
    const uint32_t SQLITE_POINTS = 1000000;
    printf("\n[4/4] Head-to-Head Comparison: potDB vs SQLite WAL (%u Points)...\n", SQLITE_POINTS);

    // potDB run
    unlink(STANDARD_DB);
    ptdb_init(STANDARD_DB, 2, PTDB_TIME_UNIT_MS);
    PTDB *db_comp = ptdb_open(STANDARD_DB, &cfg_none);
    uint64_t pt0 = get_time_ns();
    for (uint32_t i = 0; i < SQLITE_POINTS; i++) {
        ptdb_insert_2d(db_comp, 1000000000LL + (int64_t)i * 10, (float)i * 0.1f, (float)i * 0.2f);
    }
    ptdb_close(db_comp);
    uint64_t pt1 = get_time_ns();
    double ptdb_tps = (double)SQLITE_POINTS / ((double)(pt1 - pt0) / 1e9);
    size_t ptdb_size = get_file_size(STANDARD_DB);

    // SQLite run
    unlink(SQLITE_DB);
    sqlite3 *sdb = NULL;
    sqlite3_open(SQLITE_DB, &sdb);
    sqlite3_exec(sdb, "PRAGMA journal_mode = WAL;", NULL, NULL, NULL);
    sqlite3_exec(sdb, "PRAGMA synchronous = NORMAL;", NULL, NULL, NULL);
    sqlite3_exec(sdb, "CREATE TABLE telemetry (timestamp INTEGER, x REAL, y REAL);", NULL, NULL, NULL);

    sqlite3_stmt *stmt = NULL;
    sqlite3_prepare_v2(sdb, "INSERT INTO telemetry VALUES (?, ?, ?);", -1, &stmt, NULL);
    sqlite3_exec(sdb, "BEGIN TRANSACTION;", NULL, NULL, NULL);

    uint64_t st0 = get_time_ns();
    for (uint32_t i = 0; i < SQLITE_POINTS; i++) {
        sqlite3_bind_int64(stmt, 1, 1000000000LL + (int64_t)i * 10);
        sqlite3_bind_double(stmt, 2, (double)(i * 0.1f));
        sqlite3_bind_double(stmt, 3, (double)(i * 0.2f));
        sqlite3_step(stmt);
        sqlite3_reset(stmt);
    }
    sqlite3_exec(sdb, "COMMIT;", NULL, NULL, NULL);
    uint64_t st1 = get_time_ns();
    double sqlite_tps = (double)SQLITE_POINTS / ((double)(st1 - st0) / 1e9);
    sqlite3_finalize(stmt);
    sqlite3_close(sdb);
    size_t sqlite_size = get_file_size(SQLITE_DB);

    printf("%-24s | %-16s | %-16s | %-12s\n", "Metric", "potDB (PTDB)", "SQLite (WAL)", "Advantage");
    printf("-------------------------+------------------+------------------+-------------\n");
    printf("%-24s | %'14.0f p/s| %'14.0f p/s| %10.1fx\n",
           "Ingestion Throughput", ptdb_tps, sqlite_tps, ptdb_tps / sqlite_tps);
    printf("%-24s | %13.2f MB | %13.2f MB | %10.1fx\n",
           "Storage Size on Disk", (double)ptdb_size / (1024.0 * 1024.0),
           (double)sqlite_size / (1024.0 * 1024.0), (double)sqlite_size / (double)ptdb_size);

    unlink(STANDARD_DB);
    unlink(SQLITE_DB);
    unlink("standard_sqlite.db-wal");
    unlink("standard_sqlite.db-shm");

    // -------------------------------------------------------------------------
    // 5. Memory Footprint
    // -------------------------------------------------------------------------
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    printf("\n[Memory Footprint (4GB Standard Cap)] Peak RSS: %'ld KB (%.2f MB)\n",
           ru.ru_maxrss, (double)ru.ru_maxrss / 1024.0);

    // Save JSON report
    char cpu_model[128] = {0};
    char git_commit[64] = {0};
    char timestamp[64] = {0};
    collect_metadata(cpu_model, sizeof(cpu_model), git_commit, sizeof(git_commit), timestamp, sizeof(timestamp));

    FILE *f = fopen(out_json, "w");
    if (f) {
        fprintf(f, "{\n");
        fprintf(f, "  \"metadata\": {\n");
        fprintf(f, "    \"timestamp\": \"%s\",\n", timestamp);
        fprintf(f, "    \"git_commit\": \"%s\",\n", git_commit);
        fprintf(f, "    \"cpu_model\": \"%s\"\n", cpu_model);
        fprintf(f, "  },\n");
        fprintf(f, "  \"profile\": \"4GB_RAM_2_vCPU\",\n");
        fprintf(f, "  \"ingestion_none_tps\": %.0f,\n", ing_tps);
        fprintf(f, "  \"ingestion_none_mb_s\": %.2f,\n", ing_mb_s);
        fprintf(f, "  \"latency_always_p50_ns\": %.1f,\n", p50_ns);
        fprintf(f, "  \"latency_always_p99_ns\": %.1f,\n", p99_ns);
        fprintf(f, "  \"flush_stall_ms\": %.2f,\n", flush_stall_mean_ms);
        fprintf(f, "  \"query_lookup_hot_ms\": %.3f,\n", hot_ms[0]);
        fprintf(f, "  \"query_lookup_cold_ms\": %.3f,\n", cold_ms[0]);
        fprintf(f, "  \"query_full_hot_ms\": %.3f,\n", hot_ms[2]);
        fprintf(f, "  \"query_full_cold_ms\": %.3f,\n", cold_ms[2]);
        fprintf(f, "  \"sqlite_comp\": {\n");
        fprintf(f, "    \"ptdb_tps\": %.0f,\n", ptdb_tps);
        fprintf(f, "    \"sqlite_tps\": %.0f,\n", sqlite_tps);
        fprintf(f, "    \"speedup\": %.2f,\n", ptdb_tps / sqlite_tps);
        fprintf(f, "    \"size_ratio\": %.2f\n", (double)sqlite_size / (double)ptdb_size);
        fprintf(f, "  },\n");
        fprintf(f, "  \"peak_rss_kb\": %ld\n", ru.ru_maxrss);
        fprintf(f, "}\n");
        fclose(f);
        printf("[OK] Standardized benchmark report saved to: %s\n", out_json);
    }

    return 0;
}
