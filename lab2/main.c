#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <time.h>
#include <sys/sysctl.h>
#include <stdint.h>

#define MAX_THREADS 1024
#define INSERTION_CUTOFF 64

static int *arr = 0;
static int *tmp = 0;
static long n = 1000000;
static int max_threads = 1;

static int active = 0;
static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;

static size_t my_strlen(const char *s) {
    size_t len = 0;
    while (s[len]) len++;
    return len;
}

static void put_str(int fd, const char *s) {
    size_t len = my_strlen(s), off = 0;
    while (off < len) {
        ssize_t w = write(fd, s + off, len - off);
        if (w <= 0) return;
        off += (size_t)w;
    }
}

static void put_int(int fd, long v) {
    char buf[32];
    int pos = 0;
    if (v == 0) buf[pos++] = '0';
    else {
        if (v < 0) { buf[pos++] = '-'; v = -v; }
        char tmpb[32];
        int t = 0;
        while (v > 0) { tmpb[t++] = (char)('0' + v % 10); v /= 10; }
        while (t > 0) buf[pos++] = tmpb[--t];
    }
    write(fd, buf, (size_t)pos);
}

static void put_double(int fd, double v) {
    if (v < 0) { put_str(fd, "-"); v = -v; }
    long long ip = (long long)v;
    long long fp = (long long)((v - (double)ip) * 1000.0 + 0.5);
    if (fp >= 1000) { ip++; fp -= 1000; }
    put_int(fd, ip);
    put_str(fd, ".");
    if (fp < 100) put_str(fd, "0");
    if (fp < 10) put_str(fd, "0");
    put_int(fd, fp);
}

static long parse_long(const char *s) {
    long v = 0;
    int neg = 0;
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '-') { neg = 1; s++; }
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); s++; }
    return neg ? -v : v;
}

// Генератор случайных чисел (xorshift)
static unsigned long long rng_state = 123456789ULL;
static unsigned int rng(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return (unsigned int)(rng_state >> 16);
}

// Алгоритм: сортировка слиянием
static void insertion_sort(int *a, long lo, long hi) {
    for (long i = lo + 1; i <= hi; i++) {
        int v = a[i];
        long j = i - 1;
        while (j >= lo && a[j] > v) { a[j + 1] = a[j]; j--; }
        a[j + 1] = v;
    }
}

// Слияние двух отсортированных участков a[lo..mid] и a[mid+1..hi] во временный буфер
static void merge(int *a, int *temp, long lo, long mid, long hi) {
    long i = lo, j = mid + 1, k = lo;
    while (i <= mid && j <= hi) {
        if (a[i] <= a[j]) temp[k++] = a[i++];
        else temp[k++] = a[j++];
    }
    while (i <= mid) temp[k++] = a[i++];
    while (j <= hi) temp[k++] = a[j++];
    for (long p = lo; p <= hi; p++) a[p] = temp[p];
}

// Последовательная сортировка слиянием
static void merge_sort_seq(int *a, int *temp, long lo, long hi) {
    if (hi - lo + 1 <= INSERTION_CUTOFF) {
        insertion_sort(a, lo, hi);
        return;
    }
    long mid = lo + (hi - lo) / 2;
    merge_sort_seq(a, temp, lo, mid);
    merge_sort_seq(a, temp, mid + 1, hi);
    merge(a, temp, lo, mid, hi);
}

// Параллельная сортировка слиянием
typedef struct {
    int *a;
    int *temp;
    long lo, hi;
} task_t;

static int try_acquire(void) {
    int ok = 0;
    pthread_mutex_lock(&mtx);
    if (active < max_threads) {
        active++;
        ok = 1;
    }
    pthread_mutex_unlock(&mtx);
    return ok;
}

static void release_thread(void) {
    pthread_mutex_lock(&mtx);
    active--;
    pthread_mutex_unlock(&mtx);
}

static void merge_sort_par(int *a, int *temp, long lo, long hi);

static void *thread_main(void *arg) {
    task_t *t = (task_t *)arg;
    int *a = t->a;
    int *tmp = t->temp;
    long lo = t->lo, hi = t->hi;
    merge_sort_par(a, tmp, lo, hi);
    release_thread();
    return 0;
}

static void merge_sort_par(int *a, int *temp, long lo, long hi) {
    if (hi - lo + 1 <= INSERTION_CUTOFF) {
        insertion_sort(a, lo, hi);
        return;
    }
    long mid = lo + (hi - lo) / 2;

    if (hi - lo + 1 >= 50000 && try_acquire()) {
        // Создаём поток для левой половины, правую сортируем сами
        task_t *t = (task_t *)malloc(sizeof(task_t));
        if (!t) {
            release_thread();
            merge_sort_par(a, temp, lo, mid);
            merge_sort_par(a, temp, mid + 1, hi);
            merge(a, temp, lo, mid, hi);
            return;
        }
        t->a = a; t->temp = temp; t->lo = lo; t->hi = mid;
        pthread_t th;
        if (pthread_create(&th, 0, thread_main, t) == 0) {
            merge_sort_par(a, temp, mid + 1, hi);
            pthread_join(th, 0);
            merge(a, temp, lo, mid, hi);
            return;
        }
        free(t);
        release_thread();
    }
    merge_sort_par(a, temp, lo, mid);
    merge_sort_par(a, temp, mid + 1, hi);
    merge(a, temp, lo, mid, hi);
}

// Замер времени
static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

// Проверка корректности
static int is_sorted(int *a, long len) {
    for (long i = 1; i < len; i++)
        if (a[i - 1] > a[i]) return 0;
    return 1;
}

static int get_logical_cores(void) {
    int cores = 1;
    size_t size = sizeof(cores);
    if (sysctlbyname("hw.logicalcpu", &cores, &size, 0, 0) != 0) cores = 4;
    return cores;
}

int main(int argc, char **argv) {
    const char *mode = "par";
    int repeats = 3;
    unsigned long long seed = 12345;

    for (int i = 1; i < argc; i++) {
        if (my_strlen(argv[i]) == 2 && argv[i][0] == '-' && argv[i][1] == 't') {
            if (i + 1 < argc) max_threads = (int)parse_long(argv[++i]);
        } else if (my_strlen(argv[i]) == 2 && argv[i][0] == '-' && argv[i][1] == 'n') {
            if (i + 1 < argc) n = parse_long(argv[++i]);
        } else if (my_strlen(argv[i]) == 2 && argv[i][0] == '-' && argv[i][1] == 'm') {
            if (i + 1 < argc) mode = argv[++i];
        } else if (my_strlen(argv[i]) == 2 && argv[i][0] == '-' && argv[i][1] == 'r') {
            if (i + 1 < argc) repeats = (int)parse_long(argv[++i]);
        } else if (my_strlen(argv[i]) == 2 && argv[i][0] == '-' && argv[i][1] == 's') {
            if (i + 1 < argc) seed = (unsigned long long)parse_long(argv[++i]);
        }
    }

    arr = (int *)malloc((size_t)n * sizeof(int));
    tmp = (int *)malloc((size_t)n * sizeof(int));
    if (!arr || !tmp) { put_str(2, "malloc failed\n"); return 1; }

    int is_par = (mode[0] == 'p' && mode[1] == 'a');
    if (is_par && (max_threads < 1 || max_threads > MAX_THREADS)) {
        put_str(2, "Invalid threads\n"); return 1;
    }

    int cores = get_logical_cores();
    put_str(1, "Logical cores: "); put_int(1, cores); put_str(1, "\n");

    double total = 0.0;
    for (int r = 0; r < repeats; r++) {
        rng_state = seed + (unsigned long long)r;
        for (long i = 0; i < n; i++) arr[i] = (int)(rng() % 1000000);

        active = is_par ? 1 : 0;
        double t0 = now_sec();
        if (is_par) merge_sort_par(arr, tmp, 0, n - 1);
        else merge_sort_seq(arr, tmp, 0, n - 1);
        double dt = now_sec() - t0;

        if (!is_sorted(arr, n)) { put_str(2, "Sort failed\n"); return 2; }
        total += dt;
    }

    double avg = total / (double)repeats;
    put_str(1, "RESULT mode=");
    put_str(1, mode);
    put_str(1, " threads=");
    put_int(1, is_par ? max_threads : 1);
    put_str(1, " n=");
    put_int(1, n);
    put_str(1, " avg_time=");
    put_double(1, avg * 1000.0);
    put_str(1, " ms\n");

    free(arr);
    free(tmp);
    return 0;
}