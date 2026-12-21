#include <unistd.h>
#include <fcntl.h>
#include <string.h>

static void put_str(int fd, const char *s) {
    size_t len = strlen(s);
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, s + off, len - off);
        if (n <= 0) return;
        off += (size_t)n;
    }
}

static ssize_t read_line(int fd, char *buf, size_t maxlen) {
    size_t i = 0;
    while (i < maxlen - 1) {
        char c;
        ssize_t n = read(fd, &c, 1);
        if (n < 0) {
            if (i == 0) return -1;
            break;
        }
        if (n == 0) {
            if (i == 0) return 0;
            break;
        }
        buf[i++] = c;
        if (c == '\n') break;
    }
    buf[i] = '\0';
    return (ssize_t)i;
}

static int parse_int(const char **p, int *out) {
    const char *s = *p;
    while (*s == ' ' || *s == '\t') s++;
    int sign = 1;
    if (*s == '-') { sign = -1; s++; }
    else if (*s == '+') { s++; }
    if (*s < '0' || *s > '9') return 0;
    long long val = 0;
    while (*s >= '0' && *s <= '9') {
        val = val * 10 + (*s - '0');
        s++;
    }
    *out = (int)(sign * val);
    *p = s;
    return 1;
}

static int int_to_str(int v, char *out, size_t outsz) {
    size_t pos = 0;
    if (outsz < 16) return -1;
    if (v < 0) {
        out[pos++] = '-';
        v = -v;
    }
    char tmp[16];
    int t = 0;
    if (v == 0) {
        tmp[t++] = '0';
    } else {
        while (v > 0) {
            tmp[t++] = (char)('0' + (v % 10));
            v /= 10;
        }
    }
    while (t > 0) out[pos++] = tmp[--t];
    out[pos++] = '\n';
    out[pos] = '\0';
    return (int)pos;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        put_str(STDERR_FILENO, "Error: file name argument required\n");
        return 1;
    }
    const char *fileName = argv[1];
    int fd = open(fileName, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd == -1) {
        put_str(STDERR_FILENO, "Error: cannot open file for writing\n");
        return 1;
    }
    char line[4096];
    while (1) {
        ssize_t n = read_line(STDIN_FILENO, line, sizeof(line));
        if (n <= 0) break;
        const char *p = line;
        long long sum = 0;
        int count = 0;
        while (*p) {
            while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
            if (*p == '\0') break;
            int val;
            if (!parse_int(&p, &val)) {
                p++;
                continue;
            }
            sum += val;
            count++;
        }
        if (count == 0) continue;

        int s_int = (int)sum;
        char outbuf[64];
        int m = int_to_str(s_int, outbuf, sizeof(outbuf));
        if (m > 0) {
            ssize_t off = 0;
            while (off < m) {
                ssize_t w = write(fd, outbuf + off, (size_t)(m - off));
                if (w <= 0) break;
                off += w;
            }
        }
        char msg[64];
        int k = int_to_str(s_int, msg, sizeof(msg));
        if (k > 0) {
            ssize_t off = 0;
            while (off < k) {
                ssize_t w = write(STDOUT_FILENO, msg + off, (size_t)(k - off));
                if (w <= 0) break;
                off += w;
            }
        }
    }
    close(fd);
    put_str(STDOUT_FILENO, "Child: done, results written to file\n");
    return 0;
}