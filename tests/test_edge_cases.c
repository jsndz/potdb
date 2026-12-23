#include "ptdb.h"
#include <stdio.h>
#include <assert.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <string.h>
#include <math.h>

#define EDGE_DB_2D "edge_test_2d.db"
#define EDGE_DB_3D "edge_test_3d.db"
#define EDGE_DB_CORRUPT "edge_test_corrupt.db"

static void test_timestamp_edges(void)
{
    printf("[Edge Test 1] Timestamp Boundaries & Monotonicity...\n");
    unlink(EDGE_DB_2D);
    assert(ptdb_init(EDGE_DB_2D, 2, PTDB_TIME_UNIT_MS) == 0);

    PTDBConfig config = { .max_points = 50, .max_time_window_ms = 1000 };
    PTDB *db = ptdb_open(EDGE_DB_2D, &config);
    assert(db != NULL);

    assert(ptdb_insert_2d(db, -5000, 1.0f, 2.0f) == 0);
    assert(ptdb_insert_2d(db, -5000, 1.5f, 2.5f) == 0);
    assert(ptdb_insert_2d(db, -3000, 2.0f, 3.0f) == 0);
    assert(ptdb_insert_2d(db, 0, 3.0f, 4.0f) == 0);

    assert(ptdb_insert_2d(db, -1, 0.0f, 0.0f) == -2);

    assert(ptdb_insert_2d(db, 100, 4.0f, 5.0f) == 0);
    assert(ptdb_insert_2d(db, 5000, 5.0f, 6.0f) == 0);

    assert(ptdb_insert_2d(db, 4999, 0.0f, 0.0f) == -2);

    assert(ptdb_close(db) == 0);

    PTDBReader *reader = ptdb_reader_open(EDGE_DB_2D);
    assert(reader != NULL);

    ChunkHeader ch;
    void *points = NULL;
    uint32_t count = 0;
    uint32_t total_points = 0;
    uint32_t total_chunks = 0;

    while (ptdb_reader_next_chunk(reader, &ch, &points, &count) == 1)
    {
        total_chunks++;
        total_points += count;
        assert(ch.start_time <= ch.end_time);
    }
    assert(total_points == 6);
    assert(total_chunks >= 2);

    ptdb_reader_close(reader);
    unlink(EDGE_DB_2D);
    printf("  -> PASSED\n");
}

static void test_coordinate_edges(void)
{
    printf("[Edge Test 2] Coordinate Boundaries & Zero-Span MBR...\n");
    unlink(EDGE_DB_2D);
    assert(ptdb_init(EDGE_DB_2D, 2, PTDB_TIME_UNIT_MS) == 0);

    PTDB *db = ptdb_open(EDGE_DB_2D, NULL);
    assert(db != NULL);

    assert(ptdb_insert_2d(db, 100, 42.0f, -99.0f) == 0);
    assert(ptdb_insert_2d(db, 200, 42.0f, -99.0f) == 0);
    assert(ptdb_insert_2d(db, 300, 42.0f, -99.0f) == 0);
    assert(ptdb_flush(db) == 0);

    assert(ptdb_insert_2d(db, 1000, 0.0f, 0.0f) == 0);
    assert(ptdb_insert_2d(db, 1010, -1000.5f, 2000.5f) == 0);
    assert(ptdb_insert_2d(db, 1020, 1000.5f, -2000.5f) == 0);
    assert(ptdb_insert_2d(db, 1030, 1e20f, -1e20f) == 0);
    assert(ptdb_flush(db) == 0);

    assert(ptdb_insert_2d(db, 5000, 7.77f, 8.88f) == 0);
    assert(ptdb_close(db) == 0);

    PTDBReader *reader = ptdb_reader_open(EDGE_DB_2D);
    assert(reader != NULL);

    ChunkHeader ch1, ch2, ch3;
    void *pts = NULL;
    uint32_t cnt = 0;

    assert(ptdb_reader_next_chunk(reader, &ch1, &pts, &cnt) == 1);
    assert(cnt == 3);
    assert(ch1.min_x == 42.0f && ch1.max_x == 42.0f);
    assert(ch1.min_y == -99.0f && ch1.max_y == -99.0f);

    assert(ptdb_reader_next_chunk(reader, &ch2, &pts, &cnt) == 1);
    assert(cnt == 4);
    assert(ch2.min_x == -1000.5f);
    assert(ch2.max_x == 1e20f);
    assert(ch2.min_y == -1e20f);
    assert(ch2.max_y == 2000.5f);

    assert(ptdb_reader_next_chunk(reader, &ch3, &pts, &cnt) == 1);
    assert(cnt == 1);
    assert(ch3.start_time == 5000 && ch3.end_time == 5000);
    assert(ch3.min_x == 7.77f && ch3.max_x == 7.77f);
    assert(ch3.min_y == 8.88f && ch3.max_y == 8.88f);

    assert(ptdb_reader_next_chunk(reader, &ch3, &pts, &cnt) == 0);

    ptdb_reader_close(reader);
    unlink(EDGE_DB_2D);
    printf("  -> PASSED\n");
}

static void test_buffer_and_config_edges(void)
{
    printf("[Edge Test 3] Buffer Extremes (max_points=1, clamp >65535, empty flush)...\n");
    unlink(EDGE_DB_2D);
    assert(ptdb_init(EDGE_DB_2D, 2, PTDB_TIME_UNIT_MS) == 0);

    PTDBConfig cfg1 = { .max_points = 1, .max_time_window_ms = 100000 };
    PTDB *db = ptdb_open(EDGE_DB_2D, &cfg1);
    assert(db != NULL);

    for (int i = 0; i < 5; i++)
    {
        assert(ptdb_insert_2d(db, 1000 + i * 10, (float)i, (float)i * 2) == 0);
    }
    assert(ptdb_close(db) == 0);

    PTDBReader *reader = ptdb_reader_open(EDGE_DB_2D);
    assert(reader != NULL);

    ChunkHeader ch;
    void *pts = NULL;
    uint32_t cnt = 0;
    int chunk_count = 0;

    while (ptdb_reader_next_chunk(reader, &ch, &pts, &cnt) == 1)
    {
        assert(cnt == 1);
        chunk_count++;
    }
    assert(chunk_count == 5);
    ptdb_reader_close(reader);

    db = ptdb_open(EDGE_DB_2D, NULL);
    assert(db != NULL);
    assert(ptdb_flush(db) == 0);
    assert(ptdb_flush(db) == 0);
    assert(ptdb_close(db) == 0);

    reader = ptdb_reader_open(EDGE_DB_2D);
    assert(reader != NULL);
    chunk_count = 0;
    while (ptdb_reader_next_chunk(reader, &ch, &pts, &cnt) == 1)
    {
        chunk_count++;
    }
    assert(chunk_count == 5);
    ptdb_reader_close(reader);

    PTDBConfig cfg_large = { .max_points = 100000, .max_time_window_ms = 10000 };
    db = ptdb_open(EDGE_DB_2D, &cfg_large);
    assert(db != NULL);
    assert(ptdb_insert_2d(db, 2000, 1.0f, 2.0f) == 0);
    assert(ptdb_close(db) == 0);

    unlink(EDGE_DB_2D);
    printf("  -> PASSED\n");
}

static void test_corrupted_and_malformed_files(void)
{
    printf("[Edge Test 4] Corrupted & Malformed Files...\n");

    assert(ptdb_reader_open("non_existent_file.db") == NULL);
    assert(ptdb_open("non_existent_file.db", NULL) == NULL);

    int fd = open(EDGE_DB_CORRUPT, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert(fd != -1);
    close(fd);

    assert(ptdb_open(EDGE_DB_CORRUPT, NULL) == NULL);
    assert(ptdb_reader_open(EDGE_DB_CORRUPT) == NULL);

    fd = open(EDGE_DB_CORRUPT, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert(fd != -1);
    assert(write(fd, "PTDB_SHORT", 10) == 10);
    close(fd);

    assert(ptdb_open(EDGE_DB_CORRUPT, NULL) == NULL);
    assert(ptdb_reader_open(EDGE_DB_CORRUPT) == NULL);

    unlink(EDGE_DB_CORRUPT);
    assert(ptdb_init(EDGE_DB_CORRUPT, 2, PTDB_TIME_UNIT_MS) == 0);

    fd = open(EDGE_DB_CORRUPT, O_RDWR);
    assert(fd != -1);
    uint32_t bad_magic = 0xDEADBEEF;
    assert(lseek(fd, 0, SEEK_SET) == 0);
    assert(write(fd, &bad_magic, sizeof(uint32_t)) == sizeof(uint32_t));
    close(fd);

    assert(ptdb_open(EDGE_DB_CORRUPT, NULL) == NULL);
    assert(ptdb_reader_open(EDGE_DB_CORRUPT) == NULL);

    unlink(EDGE_DB_CORRUPT);
    assert(ptdb_init(EDGE_DB_CORRUPT, 2, PTDB_TIME_UNIT_MS) == 0);

    fd = open(EDGE_DB_CORRUPT, O_RDWR);
    assert(fd != -1);
    uint16_t bad_version = 99;
    assert(lseek(fd, 4, SEEK_SET) == 4);
    assert(write(fd, &bad_version, sizeof(uint16_t)) == sizeof(uint16_t));
    close(fd);

    assert(ptdb_open(EDGE_DB_CORRUPT, NULL) == NULL);

    unlink(EDGE_DB_CORRUPT);
    assert(ptdb_init(EDGE_DB_CORRUPT, 2, PTDB_TIME_UNIT_MS) == 0);

    PTDBReader *reader = ptdb_reader_open(EDGE_DB_CORRUPT);
    assert(reader != NULL);
    ChunkHeader ch;
    void *pts = NULL;
    uint32_t cnt = 0;
    assert(ptdb_reader_next_chunk(reader, &ch, &pts, &cnt) == 0);
    ptdb_reader_close(reader);

    PTDB *db = ptdb_open(EDGE_DB_CORRUPT, NULL);
    assert(db != NULL);
    for (int i = 0; i < 20; i++)
    {
        assert(ptdb_insert_2d(db, 1000 + i * 10, (float)i, (float)i) == 0);
    }
    assert(ptdb_close(db) == 0);

    off_t good_size = lseek(open(EDGE_DB_CORRUPT, O_RDONLY), 0, SEEK_END);
    assert(good_size > 0);

    assert(truncate(EDGE_DB_CORRUPT, FILE_HEADER_SIZE + 10) == 0);
    reader = ptdb_reader_open(EDGE_DB_CORRUPT);
    assert(reader != NULL);
    assert(ptdb_reader_next_chunk(reader, &ch, &pts, &cnt) == -1);
    ptdb_reader_close(reader);

    unlink(EDGE_DB_CORRUPT);
    assert(ptdb_init(EDGE_DB_CORRUPT, 2, PTDB_TIME_UNIT_MS) == 0);
    db = ptdb_open(EDGE_DB_CORRUPT, NULL);
    assert(db != NULL);
    for (int i = 0; i < 20; i++)
    {
        assert(ptdb_insert_2d(db, 1000 + i * 10, (float)i, (float)i) == 0);
    }
    assert(ptdb_close(db) == 0);

    assert(truncate(EDGE_DB_CORRUPT, FILE_HEADER_SIZE + CHUNK_HEADER_SIZE + 20) == 0);
    reader = ptdb_reader_open(EDGE_DB_CORRUPT);
    assert(reader != NULL);
    assert(ptdb_reader_next_chunk(reader, &ch, &pts, &cnt) == -1);
    ptdb_reader_close(reader);

    unlink(EDGE_DB_CORRUPT);
    assert(ptdb_init(EDGE_DB_CORRUPT, 2, PTDB_TIME_UNIT_MS) == 0);
    db = ptdb_open(EDGE_DB_CORRUPT, NULL);
    assert(db != NULL);
    for (int i = 0; i < 20; i++)
    {
        assert(ptdb_insert_2d(db, 1000 + i * 10, (float)i, (float)i) == 0);
    }
    assert(ptdb_close(db) == 0);

    fd = open(EDGE_DB_CORRUPT, O_RDWR);
    assert(fd != -1);
    uint32_t bad_payload = 999999;
    assert(lseek(fd, FILE_HEADER_SIZE + 44, SEEK_SET) == FILE_HEADER_SIZE + 44);
    assert(write(fd, &bad_payload, 4) == 4);
    close(fd);

    reader = ptdb_reader_open(EDGE_DB_CORRUPT);
    assert(reader != NULL);
    assert(ptdb_reader_next_chunk(reader, &ch, &pts, &cnt) == -1);
    ptdb_reader_close(reader);

    unlink(EDGE_DB_CORRUPT);
    printf("  -> PASSED\n");
}

static void test_report_issue_fixes(void)
{
    printf("[Edge Test 5] Robustness & Reliability Issue Fixes Verification...\n");
    const char *test_db = "edge_test_fixes.db";
    unlink(test_db);

    // 1. Test Issue 7: ptdb_init with directory sync
    assert(ptdb_init(test_db, 2, PTDB_TIME_UNIT_MS) == 0);

    // 2. Test Issue 5: ptdb_open restoring last_timestamp
    PTDB *db = ptdb_open(test_db, NULL);
    assert(db != NULL);
    for (int i = 0; i < 10; i++)
    {
        assert(ptdb_insert_2d(db, 1000 + i * 100, (float)i, (float)i) == 0);
    }
    assert(ptdb_close(db) == 0);

    // Reopen DB: last_timestamp should be restored to 1900
    db = ptdb_open(test_db, NULL);
    assert(db != NULL);
    // Out-of-order point (1500 < 1900) must be rejected
    assert(ptdb_insert_2d(db, 1500, 1.0f, 1.0f) == -2);
    // In-order point (2000 >= 1900) must succeed
    assert(ptdb_insert_2d(db, 2000, 10.0f, 10.0f) == 0);

    // 3. Test Issue 4: ptdb_poll wall-clock flush
    // max_time_window_ms is default 5000ms. Point 2000 has been inserted.
    assert(ptdb_poll(db, 3000) == 0); // 3000 - 2000 = 1000 < 5000: no flush
    assert(ptdb_poll(db, 7500) == 1); // 7500 - 2000 = 5500 >= 5000: flush triggered!
    assert(ptdb_close(db) == 0);

    // 4. Test Issue 1: Torn trailing chunk truncation on ptdb_open & subsequent append accessibility
    // Current DB has 2 valid chunks. Let's append 15 bytes of torn junk to simulate crash mid-header.
    int fd = open(test_db, O_WRONLY | O_APPEND);
    assert(fd != -1);
    uint8_t junk[15] = { 'C', 'H', 0x01, 0x00, 0xAA, 0xBB, 0xCC };
    assert(write(fd, junk, sizeof(junk)) == (ssize_t)sizeof(junk));
    close(fd);

    // Opening with ptdb_open should detect torn chunk and truncate back to end of 2nd chunk
    db = ptdb_open(test_db, NULL);
    assert(db != NULL);
    // Append a 3rd valid chunk
    assert(ptdb_insert_2d(db, 8000, 20.0f, 20.0f) == 0);
    assert(ptdb_insert_2d(db, 8100, 21.0f, 21.0f) == 0);
    assert(ptdb_close(db) == 0);

    // Reader should seamlessly read all 3 chunks with zero errors!
    PTDBReader *reader = ptdb_reader_open(test_db);
    assert(reader != NULL);
    ChunkHeader ch;
    void *pts = NULL;
    uint32_t cnt = 0;
    int chunks_read = 0;
    while (ptdb_reader_next_chunk(reader, &ch, &pts, &cnt) == 1)
    {
        chunks_read++;
    }
    assert(chunks_read == 3);
    ptdb_reader_close(reader);

    // 5. Test Issue 3: CRC-32 covers header fields as well as payload
    // Corrupt a header field in chunk 1 (min_x float at offset FILE_HEADER_SIZE + 20)
    fd = open(test_db, O_RDWR);
    assert(fd != -1);
    float corrupted_coord = 9999.0f;
    assert(pwrite(fd, &corrupted_coord, sizeof(float), FILE_HEADER_SIZE + 20) == (ssize_t)sizeof(float));
    close(fd);

    reader = ptdb_reader_open(test_db);
    assert(reader != NULL);
    int res = ptdb_reader_next_chunk(reader, &ch, &pts, &cnt);
    assert(res == PTDB_ERR_CHECKSUM); // Checksum mismatch detected on corrupted header!
    ptdb_reader_close(reader);

    unlink(test_db);
    printf("  -> PASSED\n");
}

static void test_writer_file_locking(void)
{
    printf("[Edge Test 6] Exclusive Writer File Locking (Single & Multi-Process)...\n");
    const char *lock_db = "edge_test_lock.db";
    unlink(lock_db);
    assert(ptdb_init(lock_db, 2, PTDB_TIME_UNIT_MS) == 0);

    PTDB *db1 = ptdb_open(lock_db, NULL);
    assert(db1 != NULL);

    // Second writer in same process must fail while db1 is open
    PTDB *db2 = ptdb_open(lock_db, NULL);
    assert(db2 == NULL);

    // Second writer in a child process must also fail while db1 is open
    pid_t pid = fork();
    assert(pid != -1);
    if (pid == 0)
    {
        PTDB *child_db = ptdb_open(lock_db, NULL);
        _exit(child_db == NULL ? 0 : 1);
    }
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    // Closing db1 releases the lock so a new writer can open it
    assert(ptdb_close(db1) == 0);

    db2 = ptdb_open(lock_db, NULL);
    assert(db2 != NULL);
    assert(ptdb_insert_2d(db2, 1000, 1.0f, 2.0f) == 0);
    assert(ptdb_close(db2) == 0);

    unlink(lock_db);
    unlink("edge_test_lock.db.idx");
    printf("  -> PASSED\n");
}

static void edge_count_2d(const Point2D *pt, void *ud)
{
    (void)pt;
    uint64_t *cnt = (uint64_t *)ud;
    (*cnt)++;
}

static void test_sidecar_time_index(void)
{
    printf("[Edge Test 7] Sidecar Time Index, Fallback & Auto-Rebuild...\n");
    const char *idx_db = "edge_test_idx.db";
    const char *idx_file = "edge_test_idx.db.idx";
    unlink(idx_db);
    unlink(idx_file);

    assert(ptdb_init(idx_db, 2, PTDB_TIME_UNIT_MS) == 0);
    PTDBConfig cfg = { .max_points = 10, .max_time_window_ms = 100000, .sync_mode = PTDB_SYNC_NONE };
    PTDB *db = ptdb_open(idx_db, &cfg);
    assert(db != NULL);

    for (int i = 0; i < 100; i++)
    {
        assert(ptdb_insert_2d(db, (int64_t)i * 100, (float)i, (float)i) == 0);
    }
    assert(ptdb_close(db) == 0);

    // 1. Query using .db.idx via a stateful PTDBReader
    PTDBReader *qr_idx = ptdb_reader_open(idx_db);
    assert(qr_idx != NULL);
    PTDBQueryRange2D r = {
        .min_time = 2500, .max_time = 5400,
        .min_x = -1e6f, .max_x = 1e6f,
        .min_y = -1e6f, .max_y = 1e6f
    };
    uint64_t indexed_cnt = 0;
    assert(ptdb_query_range_2d(qr_idx, &r, edge_count_2d, &indexed_cnt) == 30);

    // Out-of-bounds future query should return 0 immediately via index
    PTDBQueryRange2D r_future = {
        .min_time = 50000, .max_time = 60000,
        .min_x = -1e6f, .max_x = 1e6f,
        .min_y = -1e6f, .max_y = 1e6f
    };
    uint64_t future_cnt = 0;
    assert(ptdb_query_range_2d(qr_idx, &r_future, edge_count_2d, &future_cnt) == 0);

    // 2. Delete .db.idx and verify linear fallback gives exact same count on same reader
    unlink(idx_file);
    uint64_t fallback_cnt = 0;
    assert(ptdb_query_range_2d(qr_idx, &r, edge_count_2d, &fallback_cnt) == 30);
    assert(fallback_cnt == indexed_cnt);

    // 3. Reopen writer -> must automatically rebuild .db.idx
    db = ptdb_open(idx_db, &cfg);
    assert(db != NULL);
    assert(ptdb_insert_2d(db, 10000, 100.0f, 100.0f) == 0);
    assert(ptdb_close(db) == 0);

    // Verify cached reader refreshes rebuilt index for both old and new points
    uint64_t rebuilt_cnt = 0;
    assert(ptdb_query_range_2d(qr_idx, &r, edge_count_2d, &rebuilt_cnt) == 30);
    PTDBQueryRange2D r_new = {
        .min_time = 10000, .max_time = 10000,
        .min_x = -1e6f, .max_x = 1e6f,
        .min_y = -1e6f, .max_y = 1e6f
    };
    uint64_t new_cnt = 0;
    assert(ptdb_query_range_2d(qr_idx, &r_new, edge_count_2d, &new_cnt) == 1);
    ptdb_reader_close(qr_idx);

    unlink(idx_db);
    unlink(idx_file);
    printf("  -> PASSED\n");
}

static void test_dod_compression(void)
{
    printf("[Edge Test 8] DoD Timestamp Compression (2D, 3D, Jitter, Reopen & Query)...\n");
    const char *comp_db = "edge_test_comp2d.db";
    const char *raw_db = "edge_test_raw2d.db";
    const char *comp_db3 = "edge_test_comp3d.db";
    unlink(comp_db); unlink("edge_test_comp2d.db.idx");
    unlink(raw_db);  unlink("edge_test_raw2d.db.idx");
    unlink(comp_db3); unlink("edge_test_comp3d.db.idx");

    assert(ptdb_init_ex(comp_db, 2, PTDB_TIME_UNIT_MS, PTDB_COMPRESS_DOD) == 0);
    assert(ptdb_init(raw_db, 2, PTDB_TIME_UNIT_MS) == 0);

    PTDBConfig cfg = { .max_points = 500, .max_time_window_ms = 1000000, .sync_mode = PTDB_SYNC_NONE };
    PTDB *db_c = ptdb_open(comp_db, &cfg);
    PTDB *db_r = ptdb_open(raw_db, &cfg);
    assert(db_c != NULL && db_r != NULL);

    // 1000 points covering DoD == 0, small jitter, medium jitter, and large jump
    int64_t expected_ts[1001];
    int64_t ts = 1000000;
    for (int i = 0; i < 1000; i++)
    {
        if (i == 10) ts += 15;         // +5 DoD
        else if (i == 20) ts += 120;   // +105 DoD
        else if (i == 30) ts += 1200;  // +1080 DoD
        else if (i == 40) ts += 50000; // >2048 fallback DoD
        else ts += 10;                 // 0 DoD

        expected_ts[i] = ts;
        float x = (float)i * 0.5f;
        float y = (float)i * -0.25f;
        assert(ptdb_insert_2d(db_c, ts, x, y) == 0);
        assert(ptdb_insert_2d(db_r, ts, x, y) == 0);
    }
    assert(ptdb_close(db_c) == 0);
    assert(ptdb_close(db_r) == 0);

    // Verify compressed file is significantly smaller than uncompressed
    int fd_c = open(comp_db, O_RDONLY);
    int fd_r = open(raw_db, O_RDONLY);
    off_t sz_c = lseek(fd_c, 0, SEEK_END);
    off_t sz_r = lseek(fd_r, 0, SEEK_END);
    close(fd_c);
    close(fd_r);
    assert(sz_c < (sz_r * 2) / 3);

    // Reopen compressed DB and append a 1-point chunk (count == 1 edge case)
    db_c = ptdb_open(comp_db, &cfg);
    assert(db_c != NULL);
    expected_ts[1000] = ts + 777;
    assert(ptdb_insert_2d(db_c, expected_ts[1000], 500.0f, -250.0f) == 0);
    assert(ptdb_close(db_c) == 0);

    // Verify every single point roundtrips bit-for-bit via PTDBReader
    PTDBReader *reader = ptdb_reader_open(comp_db);
    assert(reader != NULL);
    ChunkHeader ch;
    void *pts = NULL;
    uint32_t cnt = 0;
    int idx = 0;
    while (ptdb_reader_next_chunk(reader, &ch, &pts, &cnt) == 1)
    {
        for (uint32_t j = 0; j < cnt; j++)
        {
            Point2D pt;
            ptdb_get_point_2d(pts, j, &pt);
            assert(pt.timestamp == expected_ts[idx]);
            if (idx < 1000)
            {
                assert(pt.x == (float)idx * 0.5f);
                assert(pt.y == (float)idx * -0.25f);
            }
            idx++;
        }
    }
    assert(idx == 1001);
    ptdb_reader_close(reader);

    // Verify indexed range query on compressed chunks
    PTDBReader *qr_comp = ptdb_reader_open(comp_db);
    assert(qr_comp != NULL);
    PTDBQueryRange2D rq = {
        .min_time = expected_ts[250], .max_time = expected_ts[749],
        .min_x = -1e6f, .max_x = 1e6f,
        .min_y = -1e6f, .max_y = 1e6f
    };
    uint64_t q_cnt = 0;
    assert(ptdb_query_range_2d(qr_comp, &rq, edge_count_2d, &q_cnt) == 500);
    ptdb_reader_close(qr_comp);

    // Verify 3D compression roundtrip
    assert(ptdb_init_ex(comp_db3, 3, PTDB_TIME_UNIT_MS, PTDB_COMPRESS_DOD) == 0);
    PTDB *db3 = ptdb_open(comp_db3, &cfg);
    assert(db3 != NULL);
    for (int i = 0; i < 50; i++)
    {
        assert(ptdb_insert_3d(db3, 2000 + (int64_t)i * 10, (float)i, (float)i * 2.0f, (float)i * 3.0f) == 0);
    }
    assert(ptdb_close(db3) == 0);

    PTDBReader *r3 = ptdb_reader_open(comp_db3);
    assert(r3 != NULL);
    ChunkHeader ch3;
    assert(ptdb_reader_next_chunk(r3, &ch3, &pts, &cnt) == 1);
    assert(cnt == 50);
    Point3D p3;
    ptdb_get_point_3d(pts, 49, &p3);
    assert(p3.timestamp == 2000 + 490 && p3.x == 49.0f && p3.y == 98.0f && p3.z == 147.0f);
    ptdb_reader_close(r3);

    // Verify Gorilla float XOR shrinks stationary/repeated 2D coordinates dramatically (< 1/10 of raw)
    const char *xor_db = "edge_test_xor2d.db";
    unlink(xor_db); unlink("edge_test_xor2d.db.idx");
    assert(ptdb_init_ex(xor_db, 2, PTDB_TIME_UNIT_MS, PTDB_COMPRESS_DOD) == 0);
    PTDB *db_x = ptdb_open(xor_db, &cfg);
    assert(db_x != NULL);
    for (int i = 0; i < 500; i++)
    {
        assert(ptdb_insert_2d(db_x, 5000 + (int64_t)i * 10, 37.7749f, -122.4194f) == 0);
    }
    assert(ptdb_close(db_x) == 0);

    int fd_x = open(xor_db, O_RDONLY);
    off_t sz_x = lseek(fd_x, 0, SEEK_END);
    close(fd_x);
    assert(sz_x < 500);

    PTDBReader *rx = ptdb_reader_open(xor_db);
    assert(rx != NULL);
    assert(ptdb_reader_next_chunk(rx, &ch, &pts, &cnt) == 1);
    assert(cnt == 500);
    for (uint32_t j = 0; j < cnt; j++)
    {
        Point2D px;
        ptdb_get_point_2d(pts, j, &px);
        assert(px.timestamp == 5000 + (int64_t)j * 10);
        assert(px.x == 37.7749f && px.y == -122.4194f);
    }
    ptdb_reader_close(rx);

    unlink(xor_db);  unlink("edge_test_xor2d.db.idx");
    unlink(comp_db); unlink("edge_test_comp2d.db.idx");
    unlink(raw_db);  unlink("edge_test_raw2d.db.idx");
    unlink(comp_db3); unlink("edge_test_comp3d.db.idx");
    printf("  -> PASSED\n");
}

static void edge_count_3d(const Point3D *pt, void *user_data)
{
    (void)pt;
    (*(uint64_t *)user_data)++;
}

static void test_spatial_index(void)
{
    printf("[Edge Test 9] STR R-Tree Spatial Index (2D, 3D, Tail Scan & Fallback)...\n");
    const char *s2_db = "edge_test_sidx2d.db";
    const char *s2_idx = "edge_test_sidx2d.db.idx";
    const char *s2_sidx = "edge_test_sidx2d.db.sidx";
    const char *s3_db = "edge_test_sidx3d.db";
    const char *s3_idx = "edge_test_sidx3d.db.idx";
    const char *s3_sidx = "edge_test_sidx3d.db.sidx";

    unlink(s2_db); unlink(s2_idx); unlink(s2_sidx);
    unlink(s3_db); unlink(s3_idx); unlink(s3_sidx);

    assert(ptdb_init(s2_db, 2, PTDB_TIME_UNIT_MS) == 0);
    PTDBConfig cfg = {
        .max_points = 10,
        .max_time_window_ms = 1000000,
        .sync_mode = PTDB_SYNC_NONE,
        .enable_spatial_index = true
    };
    PTDB *db = ptdb_open(s2_db, &cfg);
    assert(db != NULL);

    // 50 chunks across a 10x5 grid; each chunk has 10 points at (gx*100 + k, gy*100 + k)
    int64_t ts = 1000;
    for (int c = 0; c < 50; c++)
    {
        float gx = (float)(c % 10) * 100.0f;
        float gy = (float)(c / 10) * 100.0f;
        for (int k = 0; k < 10; k++)
        {
            assert(ptdb_insert_2d(db, ts++, gx + (float)k, gy + (float)k) == 0);
        }
    }
    assert(ptdb_close(db) == 0);
    assert(access(s2_sidx, F_OK) == 0);

    // 1. Pure spatial query (all time) targeting cell (3, 2) => x in [300,309], y in [200,209]
    PTDBReader *qr2 = ptdb_reader_open(s2_db);
    assert(qr2 != NULL);
    PTDBQueryRange2D r2 = {
        .min_time = 0, .max_time = INT64_MAX,
        .min_x = 300.0f, .max_x = 309.0f,
        .min_y = 200.0f, .max_y = 209.0f
    };
    uint64_t cnt = 0;
    assert(ptdb_query_range_2d(qr2, &r2, edge_count_2d, &cnt) == 10);
    assert(cnt == 10);

    // Empty spatial region (reuses cached .db.sidx)
    PTDBQueryRange2D r2_empty = {
        .min_time = 0, .max_time = INT64_MAX,
        .min_x = 5000.0f, .max_x = 5010.0f,
        .min_y = 5000.0f, .max_y = 5010.0f
    };
    uint64_t empty_cnt = 0;
    assert(ptdb_query_range_2d(qr2, &r2_empty, edge_count_2d, &empty_cnt) == 0);

    // 2. Delete .db.sidx -> fallback must match, then standalone ptdb_build_spatial_index() restores it
    unlink(s2_sidx);
    uint64_t fb_cnt = 0;
    assert(ptdb_query_range_2d(qr2, &r2, edge_count_2d, &fb_cnt) == 10);
    assert(fb_cnt == 10);

    assert(ptdb_build_spatial_index(s2_db) == 0);
    assert(access(s2_sidx, F_OK) == 0);
    uint64_t rebuilt_cnt = 0;
    assert(ptdb_query_range_2d(qr2, &r2, edge_count_2d, &rebuilt_cnt) == 10);
    assert(rebuilt_cnt == 10);

    // 3. Live-writer tail scan: flush 10 new points into cell (3,2) without closing yet
    db = ptdb_open(s2_db, &cfg);
    assert(db != NULL);
    for (int k = 0; k < 10; k++)
    {
        assert(ptdb_insert_2d(db, ts++, 300.0f + (float)k, 200.0f + (float)k) == 0);
    }
    uint64_t tail_cnt = 0;
    assert(ptdb_query_range_2d(qr2, &r2, edge_count_2d, &tail_cnt) == 20);
    assert(tail_cnt == 20);
    assert(ptdb_close(db) == 0);

    uint64_t after_close_cnt = 0;
    assert(ptdb_query_range_2d(qr2, &r2, edge_count_2d, &after_close_cnt) == 20);
    assert(after_close_cnt == 20);
    ptdb_reader_close(qr2);

    // 4. 3D STR R-Tree with Z-axis filtering
    assert(ptdb_init(s3_db, 3, PTDB_TIME_UNIT_MS) == 0);
    PTDB *db3 = ptdb_open(s3_db, &cfg);
    assert(db3 != NULL);
    int64_t ts3 = 1000;
    for (int c = 0; c < 30; c++)
    {
        float gx = (float)(c % 5) * 50.0f;
        float gy = (float)((c / 5) % 3) * 50.0f;
        float gz = (float)(c / 15) * 50.0f;
        for (int k = 0; k < 10; k++)
        {
            assert(ptdb_insert_3d(db3, ts3++, gx + (float)k, gy + (float)k, gz + (float)k) == 0);
        }
    }
    assert(ptdb_close(db3) == 0);
    assert(access(s3_sidx, F_OK) == 0);

    PTDBReader *qr3 = ptdb_reader_open(s3_db);
    assert(qr3 != NULL);
    PTDBQueryRange3D r3 = {
        .min_time = 0, .max_time = INT64_MAX,
        .min_x = 100.0f, .max_x = 109.0f,
        .min_y = 50.0f,  .max_y = 59.0f,
        .min_z = 50.0f,  .max_z = 59.0f
    };
    uint64_t cnt3 = 0;
    assert(ptdb_query_range_3d(qr3, &r3, edge_count_3d, &cnt3) == 10);
    assert(cnt3 == 10);
    ptdb_reader_close(qr3);

    unlink(s2_db); unlink(s2_idx); unlink(s2_sidx);
    unlink(s3_db); unlink(s3_idx); unlink(s3_sidx);
    printf("  -> PASSED\n");
}

static void test_lifecycle_management(void)
{
    printf("[Edge Test 10] Lifecycle Management (Compaction, Rotation & TTL)...\n");
    const char *cmp_db = "edge_test_compact.db";
    const char *cmp_idx = "edge_test_compact.db.idx";
    const char *cmp_sidx = "edge_test_compact.db.sidx";
    unlink(cmp_db); unlink(cmp_idx); unlink(cmp_sidx);

    assert(ptdb_init_ex(cmp_db, 2, PTDB_TIME_UNIT_MS, PTDB_COMPRESS_DOD) == 0);
    PTDBConfig cfg_frag = {
        .max_points = 500,
        .max_time_window_ms = 10,
        .sync_mode = PTDB_SYNC_NONE,
        .enable_spatial_index = true
    };
    PTDB *db = ptdb_open(cmp_db, &cfg_frag);
    assert(db != NULL);
    for (int i = 0; i < 500; i++)
    {
        assert(ptdb_insert_2d(db, (int64_t)i * 100, (float)i, (float)i * 0.5f) == 0);
    }
    assert(ptdb_close(db) == 0);

    struct stat st_before;
    assert(stat(cmp_db, &st_before) == 0);

    assert(ptdb_compact(cmp_db, NULL) == 0);

    struct stat st_after;
    assert(stat(cmp_db, &st_after) == 0);
    assert(st_after.st_size < st_before.st_size / 3);
    assert(access(cmp_sidx, F_OK) == 0);

    PTDBReader *r_cmp = ptdb_reader_open(cmp_db);
    assert(r_cmp != NULL);
    void *pts = NULL;
    uint32_t cnt = 0;
    uint32_t chunks = 0;
    uint32_t total_pts = 0;
    while (ptdb_reader_next_chunk(r_cmp, NULL, &pts, &cnt) == 1)
    {
        chunks++;
        for (uint32_t j = 0; j < cnt; j++)
        {
            Point2D p;
            ptdb_get_point_2d(pts, j, &p);
            assert(p.timestamp == (int64_t)total_pts * 100);
            assert(p.x == (float)total_pts);
            assert(p.y == (float)total_pts * 0.5f);
            total_pts++;
        }
    }
    assert(chunks == 1 && total_pts == 500);
    ptdb_reader_close(r_cmp);

    unlink(cmp_db); unlink(cmp_idx); unlink(cmp_sidx);

    const char *store_dir = "edge_test_store_dir";
    char path_buf[256];
    for (int s = 1; s <= 5; s++)
    {
        snprintf(path_buf, sizeof(path_buf), "%s/data_%06d.db", store_dir, s); unlink(path_buf);
        snprintf(path_buf, sizeof(path_buf), "%s/data_%06d.db.idx", store_dir, s); unlink(path_buf);
        snprintf(path_buf, sizeof(path_buf), "%s/data_%06d.db.sidx", store_dir, s); unlink(path_buf);
    }
    snprintf(path_buf, sizeof(path_buf), "%s/MANIFEST", store_dir); unlink(path_buf);
    rmdir(store_dir);

    assert(ptdb_store_init(store_dir, 2, PTDB_TIME_UNIT_MS, PTDB_COMPRESS_DOD) == 0);
    PTDBConfig scfg = {
        .max_points = 50,
        .max_time_window_ms = 10,
        .sync_mode = PTDB_SYNC_NONE,
        .enable_spatial_index = true,
        .max_file_bytes = 0,
        .max_file_duration_ms = 5000,
        .retention_ms = 12000,
        .compact_fill_threshold = 0.25f,
        .auto_compact_on_rotate = true
    };

    PTDB *store = ptdb_open(store_dir, &scfg);
    assert(store != NULL);

    for (int i = 0; i < 50; i++)
        assert(ptdb_insert_2d(store, (int64_t)i * 100, (float)i, (float)i) == 0);
    for (int i = 0; i < 50; i++)
        assert(ptdb_insert_2d(store, 5000 + (int64_t)i * 100, (float)i, (float)i) == 0);
    for (int i = 0; i < 50; i++)
        assert(ptdb_insert_2d(store, 20000 + (int64_t)i * 100, (float)i, (float)i) == 0);

    assert(ptdb_close(store) == 0);

    snprintf(path_buf, sizeof(path_buf), "%s/data_000001.db", store_dir);
    assert(access(path_buf, F_OK) == -1);
    snprintf(path_buf, sizeof(path_buf), "%s/data_000002.db", store_dir);
    assert(access(path_buf, F_OK) == 0);
    snprintf(path_buf, sizeof(path_buf), "%s/data_000003.db", store_dir);
    assert(access(path_buf, F_OK) == 0);

    PTDBReader *store_reader = ptdb_reader_open(store_dir);
    assert(store_reader != NULL);
    PTDBQueryRange2D q_all = {
        .min_time = 0, .max_time = INT64_MAX,
        .min_x = -1e6f, .max_x = 1e6f,
        .min_y = -1e6f, .max_y = 1e6f
    };
    uint64_t store_cnt = 0;
    assert(ptdb_query_range_2d(store_reader, &q_all, edge_count_2d, &store_cnt) == 100);
    assert(store_cnt == 100);

    /* Second query on the same stateful store reader reuses cached MANIFEST and file readers. */
    store_cnt = 0;
    assert(ptdb_query_range_2d(store_reader, &q_all, edge_count_2d, &store_cnt) == 100);
    assert(store_cnt == 100);
    ptdb_reader_close(store_reader);

    for (int s = 1; s <= 3; s++)
    {
        snprintf(path_buf, sizeof(path_buf), "%s/data_%06d.db", store_dir, s); unlink(path_buf);
        snprintf(path_buf, sizeof(path_buf), "%s/data_%06d.db.idx", store_dir, s); unlink(path_buf);
        snprintf(path_buf, sizeof(path_buf), "%s/data_%06d.db.sidx", store_dir, s); unlink(path_buf);
    }
    snprintf(path_buf, sizeof(path_buf), "%s/MANIFEST", store_dir); unlink(path_buf);
    rmdir(store_dir);

    printf("  -> PASSED\n");
}

static void test_buffer_query_and_concurrent_tail_scan(void)
{
    printf("[Edge Test 11] Buffer Query Helpers, Distinct Errors & Live Writer Tail Scan...\n");
    assert(PTDB_ERR_CHECKSUM != PTDB_ERR_NON_MONOTONIC);

    const char *db2 = "edge_test_live_buf2d.db";
    const char *db3 = "edge_test_live_buf3d.db";
    unlink(db2); unlink("edge_test_live_buf2d.db.idx"); unlink("edge_test_live_buf2d.db.sidx");
    unlink(db3); unlink("edge_test_live_buf3d.db.idx"); unlink("edge_test_live_buf3d.db.sidx");

    assert(ptdb_init_ex(db2, 2, PTDB_TIME_UNIT_SEC, PTDB_COMPRESS_DOD) == 0);
    PTDBConfig cfg = {
        .max_points = 10,
        .max_time_window_ms = 100000,
        .sync_mode = PTDB_SYNC_NONE,
        .enable_spatial_index = true
    };
    PTDB *writer = ptdb_open(db2, &cfg);
    assert(writer != NULL);

    /* Phase A: write 50 points and close to build initial .db.sidx */
    for (int i = 0; i < 50; i++)
    {
        assert(ptdb_insert_2d(writer, 1000 + i, 12.0f + (float)i * 0.01f, 77.0f + (float)i * 0.01f) == 0);
    }
    assert(ptdb_close(writer) == 0);

    /* Phase B: reopen writer and flush NEW tail points WITHOUT closing writer yet */
    writer = ptdb_open(db2, &cfg);
    assert(writer != NULL);
    for (int i = 50; i < 75; i++)
    {
        assert(ptdb_insert_2d(writer, 1000 + i, 12.0f + (float)i * 0.01f, 77.0f + (float)i * 0.01f) == 0);
    }
    assert(ptdb_flush(writer) == 0);

    /* Open reader concurrently while writer still holds lock */
    PTDBReader *reader = ptdb_reader_open(db2);
    assert(reader != NULL);

    PTDBQueryRange2D r_all = {
        .min_time = 0, .max_time = 2000,
        .min_x = 11.0f, .max_x = 14.0f,
        .min_y = 76.0f, .max_y = 79.0f
    };
    Point2D buf2[100];
    uint64_t got = ptdb_query_buffer_2d(reader, &r_all, buf2, 100);
    assert(got == 75);
    assert(buf2[0].timestamp == 1000);
    assert(buf2[74].timestamp == 1074);

    /* Test max_points cap safety */
    Point2D small_buf[10];
    uint64_t capped = ptdb_query_buffer_2d(reader, &r_all, small_buf, 10);
    assert(capped == 10);

    ptdb_reader_close(reader);
    assert(ptdb_close(writer) == 0);

    /* Test 3D buffer query helper */
    assert(ptdb_init_ex(db3, 3, PTDB_TIME_UNIT_SEC, PTDB_COMPRESS_DOD) == 0);
    PTDB *w3 = ptdb_open(db3, &cfg);
    assert(w3 != NULL);
    for (int i = 0; i < 30; i++)
    {
        assert(ptdb_insert_3d(w3, 2000 + i, (float)i, (float)i * 2.0f, 100.0f + (float)i) == 0);
    }
    assert(ptdb_close(w3) == 0);

    PTDBReader *r3 = ptdb_reader_open(db3);
    assert(r3 != NULL);
    PTDBQueryRange3D q3 = {
        .min_time = 2010, .max_time = 2019,
        .min_x = 0.0f, .max_x = 100.0f,
        .min_y = 0.0f, .max_y = 100.0f,
        .min_z = 110.0f, .max_z = 119.0f
    };
    Point3D buf3[32];
    uint64_t got3 = ptdb_query_buffer_3d(r3, &q3, buf3, 32);
    assert(got3 == 10);
    assert(buf3[0].timestamp == 2010 && buf3[9].timestamp == 2019);
    ptdb_reader_close(r3);

    unlink(db2); unlink("edge_test_live_buf2d.db.idx"); unlink("edge_test_live_buf2d.db.sidx");
    unlink(db3); unlink("edge_test_live_buf3d.db.idx"); unlink("edge_test_live_buf3d.db.sidx");
    printf("  -> PASSED\n");
}

typedef struct {
    uint64_t count;
    int64_t last_ts;
    uint8_t last_dim;
    float last_vals[PTDB_MAX_CHANNELS];
} EdgeNDCtx;

static void edge_count_nd(int64_t timestamp, const float *values, uint8_t dim, void *ud)
{
    EdgeNDCtx *ctx = (EdgeNDCtx *)ud;
    ctx->count++;
    ctx->last_ts = timestamp;
    ctx->last_dim = dim;
    memcpy(ctx->last_vals, values, (size_t)dim * sizeof(float));
}

static void test_multichannel_records(void)
{
    printf("[Edge Test 12] Multi-Channel Records (6ch IMU, 7ch 6DoF Pose, Compaction & v1 Rejection)...\n");
    const char *pose_db = "edge_test_pose7.db";
    const char *imu_db = "edge_test_imu6.db";
    const char *v1_db = "edge_test_v1.db";
    unlink(pose_db); unlink("edge_test_pose7.db.idx"); unlink("edge_test_pose7.db.sidx");
    unlink(imu_db); unlink("edge_test_imu6.db.idx"); unlink("edge_test_imu6.db.sidx");
    unlink(v1_db);

    // 1. Invalid dim bounds
    assert(ptdb_init_ex(pose_db, 1, PTDB_TIME_UNIT_MS, PTDB_COMPRESS_DOD) == PTDB_ERR_IO);
    assert(ptdb_init_ex(pose_db, PTDB_MAX_CHANNELS + 1, PTDB_TIME_UNIT_MS, PTDB_COMPRESS_DOD) == PTDB_ERR_IO);

    // 2. 7-channel 6DoF Pose with DoD+XOR compression + spatial index
    assert(ptdb_init_ex(pose_db, 7, PTDB_TIME_UNIT_MS, PTDB_COMPRESS_DOD) == PTDB_OK);
    PTDBConfig cfg = {
        .max_points = 50,
        .max_time_window_ms = 5000,
        .sync_mode = PTDB_SYNC_NONE,
        .enable_spatial_index = true
    };
    PTDB *db = ptdb_open(pose_db, &cfg);
    assert(db != NULL && ptdb_get_dim(db) == 7);

    // Mismatched dim insert rejected
    float wrong6[6] = {0};
    assert(ptdb_insert_nd(db, 1000, wrong6, 6) == PTDB_ERR_IO);

    for (int i = 0; i < 120; i++)
    {
        float pose[7] = {
            (float)i * 0.5f, (float)i * 0.25f, (float)i * 0.1f,
            0.0f, (float)i * 0.01f, 0.0f, 1.0f - (float)i * 0.001f
        };
        assert(ptdb_insert_nd(db, 1000 + (int64_t)i * 16, pose, 7) == PTDB_OK);
    }
    assert(ptdb_close(db) == PTDB_OK);

    // Verify exact roundtrip via sequential reader
    PTDBReader *r = ptdb_reader_open(pose_db);
    assert(r != NULL && ptdb_reader_get_dim(r) == 7);
    ChunkHeader ch;
    void *pts = NULL;
    uint32_t cnt = 0, total = 0;
    float out_vals[7];
    while (ptdb_reader_next_chunk(r, &ch, &pts, &cnt) == 1)
    {
        for (uint32_t i = 0; i < cnt; i++)
        {
            int64_t ts = 0;
            ptdb_get_point_nd(pts, i, 7, &ts, out_vals);
            assert(ts == 1000 + (int64_t)total * 16);
            assert(fabsf(out_vals[0] - (float)total * 0.5f) < 1e-5f);
            assert(fabsf(out_vals[4] - (float)total * 0.01f) < 1e-5f);
            assert(fabsf(out_vals[6] - (1.0f - (float)total * 0.001f)) < 1e-5f);
            total++;
        }
    }
    assert(total == 120);

    // Verify spatial/time range query on channels 0..2
    PTDBQueryRange3D qr = {
        .min_time = 1000, .max_time = 10000,
        .min_x = 10.0f, .max_x = 14.5f,
        .min_y = 0.0f, .max_y = 100.0f,
        .min_z = 0.0f, .max_z = 100.0f
    };
    EdgeNDCtx ctx = {0};
    assert(ptdb_query_range_nd(r, &qr, edge_count_nd, &ctx) == 10);
    assert(ctx.count == 10 && ctx.last_dim == 7);
    assert(fabsf(ctx.last_vals[0] - 14.5f) < 1e-5f);
    ptdb_reader_close(r);

    // Compaction preserves all 7 channels
    assert(ptdb_compact(pose_db, &cfg) == PTDB_OK);
    r = ptdb_reader_open(pose_db);
    assert(r != NULL);
    PTDBQueryRange3D qr_all = {
        .min_time = 0, .max_time = INT64_MAX,
        .min_x = -1000.0f, .max_x = 1000.0f,
        .min_y = -1000.0f, .max_y = 1000.0f,
        .min_z = -1000.0f, .max_z = 1000.0f
    };
    memset(&ctx, 0, sizeof(ctx));
    assert(ptdb_query_range_nd(r, &qr_all, edge_count_nd, &ctx) == 120);
    ptdb_reader_close(r);

    // 3. 6-channel raw IMU (uncompressed)
    assert(ptdb_init_ex(imu_db, 6, PTDB_TIME_UNIT_MS, PTDB_COMPRESS_NONE) == PTDB_OK);
    db = ptdb_open(imu_db, &cfg);
    assert(db != NULL && ptdb_get_dim(db) == 6);
    for (int i = 0; i < 60; i++)
    {
        float imu[6] = {
            (float)i * 0.1f, -0.5f, 9.81f,
            0.01f * (float)i, -0.02f * (float)i, 0.03f * (float)i
        };
        assert(ptdb_insert_nd(db, 2000 + (int64_t)i * 5, imu, 6) == PTDB_OK);
    }
    assert(ptdb_close(db) == PTDB_OK);
    r = ptdb_reader_open(imu_db);
    assert(r != NULL);
    memset(&ctx, 0, sizeof(ctx));
    assert(ptdb_query_range_nd(r, &qr_all, edge_count_nd, &ctx) == 60);
    assert(ctx.last_dim == 6 && fabsf(ctx.last_vals[2] - 9.81f) < 1e-5f);
    assert(fabsf(ctx.last_vals[5] - 0.03f * 59.0f) < 1e-5f);
    ptdb_reader_close(r);

    // 4. Reject old v1 file header cleanly
    int vfd = open(v1_db, O_RDWR | O_CREAT | O_TRUNC, 0600);
    assert(vfd != -1);
    FileHeader old_fh = { .magic = PTDB_FILE_MAGIC, .version = 1, .dim = 2, .time_unit = PTDB_TIME_UNIT_MS, .reserved = 0 };
    assert(write(vfd, &old_fh, sizeof(old_fh)) == (ssize_t)sizeof(old_fh));
    close(vfd);
    assert(ptdb_open(v1_db, NULL) == NULL);
    assert(ptdb_reader_open(v1_db) == NULL);

    unlink(pose_db); unlink("edge_test_pose7.db.idx"); unlink("edge_test_pose7.db.sidx");
    unlink(imu_db); unlink("edge_test_imu6.db.idx"); unlink("edge_test_imu6.db.sidx");
    unlink(v1_db);
    printf("  -> PASSED\n");
}

static void test_reader_stats_and_verify(void)
{
    printf("[Edge Test 13] Reader Metadata, Chunk-Header Stats & Full Verify API...\n");
    const char *empty_db = "edge_test_stats_empty.db";
    const char *db_path = "edge_test_stats_comp.db";
    unlink(empty_db); unlink("edge_test_stats_empty.db.idx");
    unlink(db_path); unlink("edge_test_stats_comp.db.idx");

    // 1. Empty database stats & verify
    assert(ptdb_init_ex(empty_db, 2, PTDB_TIME_UNIT_SEC, PTDB_COMPRESS_NONE) == 0);
    PTDBReader *er = ptdb_reader_open(empty_db);
    assert(er != NULL);
    assert(ptdb_reader_get_time_unit(er) == PTDB_TIME_UNIT_SEC);
    assert(ptdb_reader_get_compression(er) == PTDB_COMPRESS_NONE);
    PTDBStats es;
    assert(ptdb_reader_stats(er, &es) == PTDB_OK);
    assert(es.dim == 2 && es.chunk_count == 0 && es.point_count == 0 && es.file_bytes == FILE_HEADER_SIZE);
    assert(ptdb_reader_verify(er) == PTDB_OK);
    ptdb_reader_close(er);

    // 2. Populated 3D compressed database stats & verify
    assert(ptdb_init_ex(db_path, 3, PTDB_TIME_UNIT_MS, PTDB_COMPRESS_DOD) == 0);
    PTDBConfig cfg = { .max_points = 20, .max_time_window_ms = 100000, .sync_mode = PTDB_SYNC_NONE };
    PTDB *w = ptdb_open(db_path, &cfg);
    assert(w != NULL);
    for (int i = 0; i < 65; i++)
    {
        assert(ptdb_insert_3d(w, 5000 + (int64_t)i * 10, (float)i, (float)(i * 2), 10.0f + (float)i) == 0);
    }
    assert(ptdb_close(w) == 0);

    PTDBReader *r = ptdb_reader_open(db_path);
    assert(r != NULL);
    assert(ptdb_reader_get_time_unit(r) == PTDB_TIME_UNIT_MS);
    assert(ptdb_reader_get_compression(r) == PTDB_COMPRESS_DOD);

    PTDBStats st;
    assert(ptdb_reader_stats(r, &st) == PTDB_OK);
    assert(st.dim == 3 && st.time_unit == PTDB_TIME_UNIT_MS && st.compression_mode == PTDB_COMPRESS_DOD);
    assert(st.chunk_count == 4 && st.point_count == 65);
    assert(st.min_time == 5000 && st.max_time == 5640);
    assert(fabsf(st.min_x - 0.0f) < 1e-5f && fabsf(st.max_x - 64.0f) < 1e-5f);
    assert(fabsf(st.min_y - 0.0f) < 1e-5f && fabsf(st.max_y - 128.0f) < 1e-5f);
    assert(fabsf(st.min_z - 10.0f) < 1e-5f && fabsf(st.max_z - 74.0f) < 1e-5f);
    assert(ptdb_reader_verify(r) == PTDB_OK);

    // 3. Corrupt a payload byte -> stats still works on headers, verify detects PTDB_ERR_CHECKSUM
    int fd = open(db_path, O_RDWR);
    assert(fd != -1);
    off_t pos = (off_t)FILE_HEADER_SIZE + (off_t)CHUNK_HEADER_SIZE + 1;
    uint8_t b = 0;
    assert(pread(fd, &b, 1, pos) == 1);
    b ^= 0xFF;
    assert(pwrite(fd, &b, 1, pos) == 1);
    close(fd);

    assert(ptdb_reader_verify(r) == PTDB_ERR_CHECKSUM);
    ptdb_reader_close(r);

    unlink(empty_db); unlink("edge_test_stats_empty.db.idx");
    unlink(db_path); unlink("edge_test_stats_comp.db.idx");
    printf("  -> PASSED\n");
}

int main(void)
{
    printf("==================================================\n");
    printf("       PTDB EXTENSIVE EDGE-CASE TEST SUITE        \n");
    printf("==================================================\n");

    test_timestamp_edges();
    test_coordinate_edges();
    test_buffer_and_config_edges();
    test_corrupted_and_malformed_files();
    test_report_issue_fixes();
    test_writer_file_locking();
    test_sidecar_time_index();
    test_dod_compression();
    test_spatial_index();
    test_lifecycle_management();
    test_buffer_query_and_concurrent_tail_scan();
    test_multichannel_records();
    test_reader_stats_and_verify();

    printf("==================================================\n");
    printf("       ALL EDGE-CASE TESTS PASSED SUCCESSFULLY!   \n");
    printf("==================================================\n");
    return 0;
}
