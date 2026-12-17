#include "ptdb.h"
#include <stdio.h>
#include <assert.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/wait.h>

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

    ChunkHeader2D ch;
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

    ChunkHeader2D ch1, ch2, ch3;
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

    ChunkHeader2D ch;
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
    ChunkHeader2D ch;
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

    assert(truncate(EDGE_DB_CORRUPT, FILE_HEADER_SIZE + CHUNK_HEADER_2D_SIZE + 20) == 0);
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
    assert(lseek(fd, FILE_HEADER_SIZE + 36, SEEK_SET) == FILE_HEADER_SIZE + 36);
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
    ChunkHeader2D ch;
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
    assert(res == -2); // Checksum mismatch detected on corrupted header!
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

    // 1. Query using .db.idx
    PTDBQueryRange2D r = {
        .min_time = 2500, .max_time = 5400,
        .min_x = -1e6f, .max_x = 1e6f,
        .min_y = -1e6f, .max_y = 1e6f
    };
    uint64_t indexed_cnt = 0;
    assert(ptdb_query_range_2d(idx_db, &r, edge_count_2d, &indexed_cnt) == 30);

    // Out-of-bounds future query should return 0 immediately via index
    PTDBQueryRange2D r_future = {
        .min_time = 50000, .max_time = 60000,
        .min_x = -1e6f, .max_x = 1e6f,
        .min_y = -1e6f, .max_y = 1e6f
    };
    uint64_t future_cnt = 0;
    assert(ptdb_query_range_2d(idx_db, &r_future, edge_count_2d, &future_cnt) == 0);

    // 2. Delete .db.idx and verify linear fallback gives exact same count
    unlink(idx_file);
    uint64_t fallback_cnt = 0;
    assert(ptdb_query_range_2d(idx_db, &r, edge_count_2d, &fallback_cnt) == 30);
    assert(fallback_cnt == indexed_cnt);

    // 3. Reopen writer -> must automatically rebuild .db.idx
    db = ptdb_open(idx_db, &cfg);
    assert(db != NULL);
    assert(ptdb_insert_2d(db, 10000, 100.0f, 100.0f) == 0);
    assert(ptdb_close(db) == 0);

    // Verify rebuilt index works for both old and new points
    uint64_t rebuilt_cnt = 0;
    assert(ptdb_query_range_2d(idx_db, &r, edge_count_2d, &rebuilt_cnt) == 30);
    PTDBQueryRange2D r_new = {
        .min_time = 10000, .max_time = 10000,
        .min_x = -1e6f, .max_x = 1e6f,
        .min_y = -1e6f, .max_y = 1e6f
    };
    uint64_t new_cnt = 0;
    assert(ptdb_query_range_2d(idx_db, &r_new, edge_count_2d, &new_cnt) == 1);

    unlink(idx_db);
    unlink(idx_file);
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

    printf("==================================================\n");
    printf("       ALL EDGE-CASE TESTS PASSED SUCCESSFULLY!   \n");
    printf("==================================================\n");
    return 0;
}
