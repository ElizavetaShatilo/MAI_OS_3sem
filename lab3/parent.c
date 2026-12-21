#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <semaphore.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "common.h"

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

static void put_int(int fd, int v) {
    char buf[16]; int pos = 0;
    if (v == 0) buf[pos++] = '0';
    else {
        if (v < 0) { buf[pos++] = '-'; v = -v; }
        char t[16]; int k = 0;
        while (v > 0) { t[k++] = (char)('0' + v % 10); v /= 10; }
        while (k > 0) buf[pos++] = t[--k];
    }
    write(fd, buf, (size_t)pos);
}

static void int_to_str(int v, char *out) {
    int pos = 0;
    if (v < 0) { out[pos++] = '-'; v = -v; }
    char tmp[16]; int t = 0;
    if (v == 0) tmp[t++] = '0';
    else while (v > 0) { tmp[t++] = (char)('0' + v % 10); v /= 10; }
    while (t > 0) out[pos++] = tmp[--t];
    out[pos] = '\0';
}

static ssize_t read_line(int fd, char *buf, size_t maxlen) {
    size_t i = 0;
    while (i < maxlen - 1) {
        char c;
        ssize_t n = read(fd, &c, 1);
        if (n < 0) { if (i == 0) return -1; break; }
        if (n == 0) { if (i == 0) return 0; break; }
        buf[i++] = c;
        if (c == '\n') break;
    }
    buf[i] = '\0';
    return (ssize_t)i;
}

int main(void) {
    char fileName[1024];
    put_str(STDOUT_FILENO, "Enter file name: ");
    ssize_t rl = read_line(STDIN_FILENO, fileName, sizeof(fileName));
    if (rl <= 0) { put_str(2, "Error: cannot read file name\n"); return 1; }
    size_t len = my_strlen(fileName);
    if (len > 0 && fileName[len - 1] == '\n') fileName[len - 1] = '\0';
    if (my_strlen(fileName) == 0) { put_str(2, "Error: empty file name\n"); return 1; }

    pid_t pid = getpid();
    char shm_name[64], sem_req_name[64], sem_ans_name[64];

    /* Уникальные имена (привязаны к PID) */
    char pidbuf[16];
    int_to_str(pid, pidbuf);

    /* shm_name = "/shm_os_lab3_" + pid */
    strcpy(shm_name, "/shm_os_lab3_");
    strcat(shm_name, pidbuf);

    /* sem_req_name = "/sem_req_" + pid */
    strcpy(sem_req_name, "/sem_req_");
    strcat(sem_req_name, pidbuf);

    /* sem_ans_name = "/sem_ans_" + pid */
    strcpy(sem_ans_name, "/sem_ans_");
    strcat(sem_ans_name, pidbuf);

    shm_unlink(shm_name);
    sem_unlink(sem_req_name);
    sem_unlink(sem_ans_name);

    int fd = shm_open(shm_name, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd == -1) { put_str(2, "Error: shm_open failed\n"); return 1; }

    if (ftruncate(fd, SHM_SIZE) == -1) {
        put_str(2, "Error: ftruncate failed\n");
        shm_unlink(shm_name);
        return 1;
    }

    shared_t *shm = mmap(NULL, SHM_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (shm == MAP_FAILED) {
        put_str(2, "Error: mmap failed\n");
        shm_unlink(shm_name);
        return 1;
    }
    close(fd);

    shm->done = 0;
    shm->sum = 0;
    shm->line[0] = '\0';

    sem_t *sem_req = sem_open(sem_req_name, O_CREAT | O_EXCL, 0600, 0);
    if (sem_req == SEM_FAILED) { put_str(2, "Error: sem_open(req)\n"); return 1; }
    sem_t *sem_ans = sem_open(sem_ans_name, O_CREAT | O_EXCL, 0600, 0);
    if (sem_ans == SEM_FAILED) { put_str(2, "Error: sem_open(ans)\n"); return 1; }

    pid_t child = fork();
    if (child == -1) { put_str(2, "Error: fork failed\n"); return 1; }

    if (child == 0) {
        char *argv[] = { (char*)"./child", shm_name, sem_req_name, sem_ans_name,
                         fileName, NULL };
        execv("./child", argv);
        put_str(2, "Error: execv failed\n");
        _exit(1);
    }

    put_str(STDOUT_FILENO, "Enter numbers (e.g. '10 20 30'), empty line to exit:\n");
    char line[LINE_MAX];
    while (1) {
        put_str(STDOUT_FILENO, "> ");
        ssize_t n = read_line(STDIN_FILENO, line, sizeof(line));
        if (n <= 0) break;

        int empty = 1;
        for (ssize_t i = 0; i < n; i++) {
            if (line[i] != ' ' && line[i] != '\t' && line[i] != '\n') { empty = 0; break; }
        }
        if (empty) break;

        if (n >= LINE_MAX) n = LINE_MAX - 1;
        memcpy(shm->line, line, (size_t)n);
        shm->line[n] = '\0';
        shm->done = 0;

        sem_post(sem_req);
        sem_wait(sem_ans);

        put_str(STDOUT_FILENO, "sum = ");
        put_int(STDOUT_FILENO, shm->sum);
        put_str(STDOUT_FILENO, "\n");
    }

    /* Завершение */
    shm->line[0] = '\0';
    shm->done = 1;
    sem_post(sem_req);
    sem_wait(sem_ans);

    int status;
    waitpid(child, &status, 0);

    munmap(shm, SHM_SIZE);
    sem_close(sem_req);
    sem_close(sem_ans);
    sem_unlink(sem_req_name);
    sem_unlink(sem_ans_name);
    shm_unlink(shm_name);

    if (WIFEXITED(status)) {
        put_str(STDOUT_FILENO, "Child exited with code ");
        put_int(STDOUT_FILENO, WEXITSTATUS(status));
        put_str(STDOUT_FILENO, "\n");
    }
    return 0;
}