#include "p4_agent_store.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef P4_AGENT_STORE_DIR
#define P4_AGENT_STORE_DIR "/agentfs/agent-ui"
#endif

typedef struct {
    uint32_t magic, version, size, generation, checksum;
} record_t;

static const uint32_t magic = 0x53414750;
static uint32_t generation[P4_AGENT_SESSIONS];

static uint32_t checksum(const void *buffer, size_t length)
{
    const unsigned char *p = buffer;
    uint32_t sum = 2166136261u;
    while (length--) {
        sum = (sum ^ *p++) * 16777619u;
    }
    return sum;
}

static void record_path(char *path, size_t size, unsigned slot, unsigned copy)
{
    snprintf(path, size, P4_AGENT_STORE_DIR "/s%u-%u.bin", slot, copy);
}

bool p4_agent_store_init(void)
{
    struct stat info;
    return mkdir(P4_AGENT_STORE_DIR, 0777) == 0 ||
        (errno == EEXIST && stat(P4_AGENT_STORE_DIR, &info) == 0 && S_ISDIR(info.st_mode));
}

static int read_copy(unsigned slot, unsigned copy, p4_agent_session_t *session, uint32_t *revision)
{
    char path[96];
    record_path(path, sizeof(path), slot, copy);
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return errno;
    }
    record_t header;
    const bool valid = fread(&header, sizeof(header), 1, fp) == 1 && header.magic == magic &&
        header.version == 1 && header.size == sizeof(*session) && header.generation != 0 &&
        fread(session, sizeof(*session), 1, fp) == 1 && checksum(session, sizeof(*session)) == header.checksum &&
        session->activity && session->turns <= P4_AGENT_TURNS && session->runs <= P4_AGENT_RUNS &&
        (!session->runs || session->run < session->runs);
    fclose(fp);
    if (!valid) {
        return EINVAL;
    }
    *revision = header.generation;
    return 0;
}

int p4_agent_store_load(unsigned slot, p4_agent_session_t *session, p4_agent_session_t *scratch)
{
    uint32_t first = 0, second = 0;
    const int a = read_copy(slot, 0, session, &first);
    const int b = read_copy(slot, 1, scratch, &second);
    if (a && b) {
        memset(session, 0, sizeof(*session));
        return a == ENOENT && b == ENOENT ? ENOENT : EIO;
    }
    if (second > first) {
        *session = *scratch;
    }
    generation[slot] = second > first ? second : first;
    return 0;
}

int p4_agent_store_write(unsigned slot, const p4_agent_session_t *session)
{
    const uint32_t revision = generation[slot] + 1;
    const record_t header = { magic, 1, sizeof(*session), revision, checksum(session, sizeof(*session)) };
    char path[96];
    record_path(path, sizeof(path), slot, revision & 1u);
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        return errno;
    }
    const bool stored = fwrite(&header, sizeof(header), 1, fp) == 1 &&
        fwrite(session, sizeof(*session), 1, fp) == 1 && fflush(fp) == 0 && fsync(fileno(fp)) == 0;
    const int closed = fclose(fp);
    if (!stored || closed) {
        return EIO;
    }
    generation[slot] = revision;
    return 0;
}
