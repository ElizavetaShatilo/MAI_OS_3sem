#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <pthread.h>
#include <errno.h>

#define MAX_JOBS 128
#define MAX_DEPS 32
#define MAX_MUTEX 32
#define CMD_LEN 512
#define NAME_LEN 64

typedef struct {
    int id;
    char cmd[CMD_LEN];
    int deps[MAX_DEPS];
    int dep_count;
    char mutex_name[NAME_LEN];
    int mutex_idx;      //-1 если нет
    int state;          // 0=ожидает, 1=выполняется, 2=готово, 3=ошибка
} job_t;

typedef struct {
    char name[NAME_LEN];
    pthread_mutex_t mtx;
} named_mutex_t;

static job_t jobs[MAX_JOBS];
static int job_count = 0;
static int max_parallel = 4;

static named_mutex_t mutexes[MAX_MUTEX];
static int mutex_count = 0;

static pthread_mutex_t sched_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  sched_cond = PTHREAD_COND_INITIALIZER;

static int running = 0;
static int failed = 0;
static int done_count = 0;

static int find_job(int id) {
    for (int i = 0; i < job_count; i++)
        if (jobs[i].id == id) return i;
    return -1;
}

static int find_or_add_mutex(const char *name) {
    for (int i = 0; i < mutex_count; i++)
        if (strcmp(mutexes[i].name, name) == 0) return i;
    if (mutex_count >= MAX_MUTEX) return -1;
    strncpy(mutexes[mutex_count].name, name, NAME_LEN - 1);
    pthread_mutex_init(&mutexes[mutex_count].mtx, NULL);
    return mutex_count++;
}

static void trim(char *s) {
    char *p = s;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t len = strlen(s);
    while (len > 0 && (s[len-1] == ' ' || s[len-1] == '\t' ||
                       s[len-1] == '\r' || s[len-1] == '\n')) {
        s[--len] = '\0';
    }
}

static int parse_ini(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) { perror("fopen ini"); return -1; }

    char line[1024];
    int cur = -1;
    while (fgets(line, sizeof(line), f)) {
        trim(line);
        if (line[0] == '\0' || line[0] == '#' || line[0] == ';') continue;

        if (line[0] == '[') {
            if (strncmp(line, "[global]", 8) == 0) {
                cur = -2;
            } else if (strncmp(line, "[job:", 5) == 0) {
                int id = atoi(line + 5);
                if (job_count >= MAX_JOBS) { fclose(f); return -1; }
                cur = job_count++;
                memset(&jobs[cur], 0, sizeof(job_t));
                jobs[cur].id = id;
                jobs[cur].mutex_idx = -1;
            } else {
                cur = -1;
            }
            continue;
        }

        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = line;
        char *val = eq + 1;
        trim(key); trim(val);

        if (cur == -2) {
            if (strcmp(key, "max_parallel") == 0) max_parallel = atoi(val);
        } else if (cur >= 0) {
            if (strcmp(key, "cmd") == 0) {
                strncpy(jobs[cur].cmd, val, CMD_LEN - 1);
            } else if (strcmp(key, "mutex") == 0) {
                strncpy(jobs[cur].mutex_name, val, NAME_LEN - 1);
                jobs[cur].mutex_idx = find_or_add_mutex(jobs[cur].mutex_name);
            } else if (strcmp(key, "deps") == 0) {
                char *tok = strtok(val, ",");
                while (tok) {
                    trim(tok);
                    if (jobs[cur].dep_count < MAX_DEPS)
                        jobs[cur].deps[jobs[cur].dep_count++] = atoi(tok);
                    tok = strtok(NULL, ",");
                }
            }
        }
    }
    fclose(f);
    return 0;
}

// Проверка DAG: отсутствие циклов, одна компонента связности, наличие стартовых/завершающих
static int check_dag(void) {
    // Проверка ссылок на существующие ID
    for (int i = 0; i < job_count; i++) {
        for (int k = 0; k < jobs[i].dep_count; k++) {
            if (find_job(jobs[i].deps[k]) < 0) {
                fprintf(stderr, "Unknown dependency %d in job %d\n",
                        jobs[i].deps[k], jobs[i].id);
                return -1;
            }
        }
    }
    // Топологическая сортировка (Kahn) для проверки циклов
    int indeg[MAX_JOBS] = {0};
    for (int i = 0; i < job_count; i++)
        indeg[i] = jobs[i].dep_count;

    int q[MAX_JOBS], qh = 0, qt = 0;
    for (int i = 0; i < job_count; i++)
        if (indeg[i] == 0) q[qt++] = i;

    int visited = 0;
    while (qh < qt) {
        int u = q[qh++];
        visited++;
        for (int v = 0; v < job_count; v++) {
            for (int k = 0; k < jobs[v].dep_count; k++) {
                if (jobs[v].deps[k] == jobs[u].id) {
                    indeg[v]--;
                    if (indeg[v] == 0) q[qt++] = v;
                }
            }
        }
    }
    if (visited != job_count) {
        fprintf(stderr, "Cycle detected in DAG\n");
        return -1;
    }
    // Наличие стартовых и завершающих
    int has_start = 0, has_finish = 0;
    for (int i = 0; i < job_count; i++) {
        if (jobs[i].dep_count == 0) has_start = 1;
        int is_dep = 0;
        for (int v = 0; v < job_count; v++)
            for (int k = 0; k < jobs[v].dep_count; k++)
                if (jobs[v].deps[k] == jobs[i].id) is_dep = 1;
        if (!is_dep) has_finish = 1;
    }
    if (!has_start || !has_finish) {
        fprintf(stderr, "DAG has no start or finish jobs\n");
        return -1;
    }
    return 0;
}

/* Проверка готовности джобы: все deps в состоянии 2 (готово) */
static int deps_ready(int idx) {
    for (int k = 0; k < jobs[idx].dep_count; k++) {
        int j = find_job(jobs[idx].deps[k]);
        if (j < 0 || jobs[j].state != 2) return 0;
    }
    return 1;
}

static void *job_thread(void *arg) {
    int idx = *(int *)arg;
    free(arg);

    if (jobs[idx].mutex_idx >= 0)
        pthread_mutex_lock(&mutexes[jobs[idx].mutex_idx].mtx);

    pid_t pid = fork();
    int status = 0;
    if (pid == 0) {
        execl("/bin/sh", "sh", "-c", jobs[idx].cmd, (char *)NULL);
        _exit(127);
    } else if (pid > 0) {
        waitpid(pid, &status, 0);
    }

    if (jobs[idx].mutex_idx >= 0)
        pthread_mutex_unlock(&mutexes[jobs[idx].mutex_idx].mtx);

    pthread_mutex_lock(&sched_mtx);
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        jobs[idx].state = 2;
    } else {
        jobs[idx].state = 3;
        failed = 1;
    }
    running--;
    done_count++;
    pthread_cond_broadcast(&sched_cond);
    pthread_mutex_unlock(&sched_mtx);
    return NULL;
}

int main(int argc, char **argv) {
    const char *ini = (argc > 1) ? argv[1] : "dag.ini";
    if (parse_ini(ini) != 0) return 1;
    if (check_dag() != 0) return 1;

    printf("DAG loaded: %d jobs, max_parallel=%d, mutexes=%d\n",
           job_count, max_parallel, mutex_count);

    pthread_t threads[MAX_JOBS];

    while (1) {
        pthread_mutex_lock(&sched_mtx);

        while (!failed) {
            if (done_count == job_count) break;

            int launched = 0;
            for (int i = 0; i < job_count; i++) {
                if (jobs[i].state == 0 && deps_ready(i) && running < max_parallel) {
                    jobs[i].state = 1;
                    running++;
                    int *arg = malloc(sizeof(int));
                    *arg = i;
                    pthread_create(&threads[i], NULL, job_thread, arg);
                    launched = 1;
                }
            }
            if (launched) continue;
            pthread_cond_wait(&sched_cond, &sched_mtx);
        }

        if (failed || done_count == job_count) {
            pthread_mutex_unlock(&sched_mtx);
            break;
        }
        pthread_mutex_unlock(&sched_mtx);
    }

    for (int i = 0; i < job_count; i++)
        if (jobs[i].state == 2) pthread_join(threads[i], NULL);

    if (failed) printf("DAG aborted due to job failure\n");
    else        printf("All jobs completed successfully\n");

    for (int i = 0; i < mutex_count; i++)
        pthread_mutex_destroy(&mutexes[i].mtx);

    return failed ? 2 : 0;
}