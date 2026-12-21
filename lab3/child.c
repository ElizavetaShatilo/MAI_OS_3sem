#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <semaphore.h>
#include <stdlib.h>
#include <string.h>

#define SHM_SIZE 4096
#define LINE_MAX 2048

typedef struct {
    char line[LINE_MAX];
    int  sum;
    int  done;
} shared_t;

static size_t my_strlen(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

static void put_str(int fd, const char *s) {
    size_t len = my_strlen(s), off = 0;
    while (off < len) {
        ssize_t w = write(fd, s + off, len - off);
        if (w <= 0) return;
        off += (size_t)w;
    }
}

static int parse_int(const char **p, int *out) {
    const char *s = *p;
    while (*s == ' ' || *s == '\t') s++;
    int sign = 1;
    if (*s == '-') { sign = -1; s++; }
    else if (*s == '+') s++;
    if (*s < '0' || *s > '9') return 0;
    long long v = 0;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); s++; }
    *out = (int)(sign * v);
    *p = s;
    return 1;
}

static void int_to_str(int v, char *out) {
    int pos = 0;
    if (v < 0) { out[pos++] = '-'; v = -v; }
    char tmp[16]; int t = 0;
    if (v == 0) tmp[t++] = '0';
    else while (v > 0) { tmp[t++] = (char)('0' + v % 10); v /= 10; }
    while (t > 0) out[pos++] = tmp[--t];
    out[pos++] = '\n';
    out[pos] = '\0';
}

int main(int argc, char **argv) {
    if (argc < 5) {
        put_str(2, "Usage: child <shm> <sem_req> <sem_ans> <filename>\n");
        return 1;
    }

    const char *shm_name    = argv[1];
    const char *sem_req_name = argv[2];
    const char *sem_ans_name = argv[3];
    const char *fileName     = argv[4];

    int fd = shm_open(shm_name, O_RDWR, 0600);
    if (fd == -1) { put_str(2, "Error: shm_open child\n"); return 1; }

    shared_t *shm = mmap(NULL, SHM_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (shm == MAP_FAILED) { put_str(2, "Error: mmap child\n"); return 1; }
    close(fd);

    sem_t *sem_req = sem_open(sem_req_name, 0);
    if (sem_req == SEM_FAILED) { put_str(2, "Error: sem_open(req)\n"); return 1; }
    sem_t *sem_ans = sem_open(sem_ans_name, 0);
    if (sem_ans == SEM_FAILED) { put_str(2, "Error: sem_open(ans)\n"); return 1; }

    int out = open(fileName, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out == -1) { put_str(2, "Error: open output\n"); return 1; }

    while (1) {
        sem_wait(sem_req);

        if (shm->done) {
            shm->done = 0;
            sem_post(sem_ans);
            break;
        }

        const char *p = shm->line;
        long long sum = 0;
        int cnt = 0;
        while (*p) {
            while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
            if (*p == '\0') break;
            int v;
            if (!parse_int(&p, &v)) { p++; continue; }
            sum += v;
            cnt++;
        }

        if (cnt > 0) {
            shm->sum = (int)sum;
            char buf[32];
            int_to_str(shm->sum, buf);
            write(out, buf, my_strlen(buf));
        }
        sem_post(sem_ans);
    }

    close(out);
    munmap(shm, SHM_SIZE);
    sem_close(sem_req);
    sem_close(sem_ans);
    return 0;
}