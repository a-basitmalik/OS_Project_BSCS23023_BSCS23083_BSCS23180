#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>   // for strcasecmp(), strncasecmp()
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <pthread.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <sqlite3.h>

#define BACKLOG 16
#define DEFAULT_PORT 9000
#define MAX_LINE 1024
#define CLIENT_POOL_SIZE 4
#define WORKER_POOL_SIZE 4
#define STORE_DIR "store"

/* =============== User management =============== */

typedef struct user {
    char *username;
    char *password;        // NOTE: demo only — store hashes in real app
    long used_bytes;       // total bytes used by user's files
    long quota_bytes;      // max quota (e.g., 10 MB)
    pthread_mutex_t lock;  // protects used_bytes and serializes per-user ops
    struct user *next;
} user_t;

static user_t *users_head = NULL;
static pthread_mutex_t users_mutex = PTHREAD_MUTEX_INITIALIZER;

/* SQLite DB */
static sqlite3 *g_db = NULL;
static pthread_mutex_t db_mutex = PTHREAD_MUTEX_INITIALIZER;

/* create tables if needed */
static int init_db(const char *fname) {
    int rc = sqlite3_open(fname, &g_db);
    if (rc != SQLITE_OK) {
        fprintf(stderr, "Cannot open sqlite db: %s\n", sqlite3_errmsg(g_db));
        return 0;
    }
    const char *sql_users =
        "CREATE TABLE IF NOT EXISTS users ("
        " username TEXT PRIMARY KEY,"
        " password TEXT,"
        " used_bytes INTEGER DEFAULT 0,"
        " quota_bytes INTEGER DEFAULT 10485760"
        ");";
    const char *sql_log =
        "CREATE TABLE IF NOT EXISTS login_log ("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " username TEXT,"
        " ts INTEGER,"
        " ip TEXT"
        ");";
    char *err = NULL;
    pthread_mutex_lock(&db_mutex);
    rc = sqlite3_exec(g_db, sql_users, 0, 0, &err);
    if (rc != SQLITE_OK) {
        fprintf(stderr, "SQL error users: %s\n", err);
        sqlite3_free(err);
        pthread_mutex_unlock(&db_mutex);
        return 0;
    }
    rc = sqlite3_exec(g_db, sql_log, 0, 0, &err);
    if (rc != SQLITE_OK) {
        fprintf(stderr, "SQL error log: %s\n", err);
        sqlite3_free(err);
        pthread_mutex_unlock(&db_mutex);
        return 0;
    }
    pthread_mutex_unlock(&db_mutex);
    return 1;
}

/* load users from DB into memory (for quota usage & locks) */
static void load_users_from_db() {
    const char *sql = "SELECT username, password, used_bytes, quota_bytes FROM users;";
    sqlite3_stmt *stmt = NULL;
    pthread_mutex_lock(&db_mutex);
    if (sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        pthread_mutex_unlock(&db_mutex);
        return;
    }
    pthread_mutex_lock(&users_mutex);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const unsigned char *u = sqlite3_column_text(stmt, 0);
        const unsigned char *p = sqlite3_column_text(stmt, 1);
        long used = sqlite3_column_int64(stmt, 2);
        long quota = sqlite3_column_int64(stmt, 3);
        user_t *nu = malloc(sizeof(*nu));
        nu->username = strdup((const char*)u);
        nu->password = strdup((const char*)p);
        nu->used_bytes = used;
        nu->quota_bytes = quota;
        pthread_mutex_init(&nu->lock, NULL);
        nu->next = users_head;
        users_head = nu;
    }
    pthread_mutex_unlock(&users_mutex);
    sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
}

int user_exists(const char *username) {
    pthread_mutex_lock(&users_mutex);
    user_t *cur = users_head;
    while (cur) {
        if (strcmp(cur->username, username) == 0) {
            pthread_mutex_unlock(&users_mutex);
            return 1;
        }
        cur = cur->next;
    }
    pthread_mutex_unlock(&users_mutex);
    return 0;
}

/* insert to both DB and in-memory; returns 1 on success */
int user_add(const char *username, const char *password) {
    if (user_exists(username)) return 0;

    const char *sql = "INSERT INTO users(username, password, used_bytes, quota_bytes) VALUES (?, ?, 0, 10485760);";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        pthread_mutex_unlock(&db_mutex);
        return 0;
    }
    sqlite3_bind_text(stmt, 1, username, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, password, -1, SQLITE_STATIC); // store plaintext for demo; hash in prod
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    pthread_mutex_unlock(&db_mutex);
    if (rc != SQLITE_DONE) return 0;

    user_t *u = malloc(sizeof(*u));
    if (!u) return 0;
    u->username = strdup(username);
    u->password = strdup(password);
    u->used_bytes = 0;
    u->quota_bytes = 10 * 1024 * 1024; // 10 MB quota
    pthread_mutex_init(&u->lock, NULL);

    pthread_mutex_lock(&users_mutex);
    u->next = users_head;
    users_head = u;
    pthread_mutex_unlock(&users_mutex);

    char path[256];
    snprintf(path, sizeof(path), "%s/%s", STORE_DIR, username);
    mkdir(STORE_DIR, 0755);
    mkdir(path, 0755);
    return 1;
}

/* Authenticate via DB (so it remains authoritative) */
int user_auth(const char *username, const char *password) {
    const char *sql = "SELECT password FROM users WHERE username = ?;";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    int ok = 0;
    if (sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, username, -1, SQLITE_STATIC);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            const unsigned char *pw = sqlite3_column_text(stmt, 0);
            if (pw && strcmp((const char*)pw, password) == 0) ok = 1; // demo: plain-check
        }
        sqlite3_finalize(stmt);
    }
    pthread_mutex_unlock(&db_mutex);
    return ok;
}

user_t* find_user(const char *username) {
    pthread_mutex_lock(&users_mutex);
    user_t *cur = users_head;
    while (cur) {
        if (strcmp(cur->username, username) == 0) {
            pthread_mutex_unlock(&users_mutex);
            return cur;
        }
        cur = cur->next;
    }
    pthread_mutex_unlock(&users_mutex);
    return NULL;
}

/* update used_bytes in DB (atomic-ish) */
void db_update_used_bytes(const char *username, long used_bytes) {
    const char *sql = "UPDATE users SET used_bytes = ? WHERE username = ?;";
    pthread_mutex_lock(&db_mutex);
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, used_bytes);
        sqlite3_bind_text(stmt, 2, username, -1, SQLITE_STATIC);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);
    }
    pthread_mutex_unlock(&db_mutex);
}

/* add login_log entry */
void db_log_login(const char *username, const char *ip) {
    const char *sql = "INSERT INTO login_log(username, ts, ip) VALUES (?, ?, ?);";
    sqlite3_stmt *stmt = NULL;
    time_t now = time(NULL);
    pthread_mutex_lock(&db_mutex);
    if (sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, username, -1, SQLITE_STATIC);
        sqlite3_bind_int64(stmt, 2, (sqlite3_int64)now);
        sqlite3_bind_text(stmt, 3, ip ? ip : "unknown", -1, SQLITE_STATIC);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);
    }
    pthread_mutex_unlock(&db_mutex);
}

/* =============== Client Session (worker→client delivery) =============== */

typedef struct client_session {
    int fd;
    char *response; /* single response buffer (signal-based). could be queue expansion */
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    struct client_session *next;
} client_session_t;

static client_session_t *sessions_head = NULL;
static pthread_mutex_t sessions_mutex = PTHREAD_MUTEX_INITIALIZER;

client_session_t *session_create(int fd) {
    client_session_t *s = malloc(sizeof(*s));
    s->fd = fd;
    s->response = NULL;
    pthread_mutex_init(&s->mutex, NULL);
    pthread_cond_init(&s->cond, NULL);
    pthread_mutex_lock(&sessions_mutex);
    s->next = sessions_head; sessions_head = s;
    pthread_mutex_unlock(&sessions_mutex);
    return s;
}

void session_destroy(int fd) {
    pthread_mutex_lock(&sessions_mutex);
    client_session_t **pp = &sessions_head;
    while (*pp) {
        if ((*pp)->fd == fd) {
            client_session_t *old = *pp;
            *pp = old->next;
            pthread_mutex_unlock(&sessions_mutex);
            pthread_mutex_destroy(&old->mutex);
            pthread_cond_destroy(&old->cond);
            free(old->response);
            free(old);
            return;
        }
        pp = &(*pp)->next;
    }
    pthread_mutex_unlock(&sessions_mutex);
}

/* find session by fd (returns with no locks held) */
client_session_t *session_find(int fd) {
    pthread_mutex_lock(&sessions_mutex);
    client_session_t *cur = sessions_head;
    while (cur) {
        if (cur->fd == fd) { pthread_mutex_unlock(&sessions_mutex); return cur; }
        cur = cur->next;
    }
    pthread_mutex_unlock(&sessions_mutex);
    return NULL;
}

/* workers call this to deliver a text response to the client thread */
void send_response_to_client(int fd, const char *msg) {
    client_session_t *s = session_find(fd);
    if (!s) {
        // client not present (maybe disconnected) - try direct send fallback
        if (fd >= 0) {
            send(fd, msg, strlen(msg), 0);
            send(fd, "\n", 1, 0);
        }
        return;
    }
    pthread_mutex_lock(&s->mutex);
    if (s->response) free(s->response); // replace previous if any
    s->response = strdup(msg);
    pthread_cond_signal(&s->cond);
    pthread_mutex_unlock(&s->mutex);
}

/* Helper used by client-thread to wait for a response */
char *session_wait_for_response(client_session_t *s) {
    pthread_mutex_lock(&s->mutex);
    while (!s->response) {
        pthread_cond_wait(&s->cond, &s->mutex);
    }
    char *r = strdup(s->response);
    free(s->response);
    s->response = NULL;
    pthread_mutex_unlock(&s->mutex);
    return r;
}

/* =============== Client Queue =============== */

typedef struct client_node {
    int client_fd;
    struct client_node *next;
} client_node_t;

typedef struct {
    client_node_t *head, *tail;
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    int closed;
} client_queue_t;

void client_queue_init(client_queue_t *q) {
    q->head = q->tail = NULL;
    pthread_mutex_init(&q->mutex, NULL);
    pthread_cond_init(&q->cond, NULL);
    q->closed = 0;
}

void client_queue_push(client_queue_t *q, int fd) {
    client_node_t *n = malloc(sizeof(*n));
    n->client_fd = fd;
    n->next = NULL;
    pthread_mutex_lock(&q->mutex);
    if (q->tail) q->tail->next = n;
    else q->head = n;
    q->tail = n;
    pthread_cond_signal(&q->cond);
    pthread_mutex_unlock(&q->mutex);
}

int client_queue_pop(client_queue_t *q) {
    pthread_mutex_lock(&q->mutex);
    while (!q->head && !q->closed)
        pthread_cond_wait(&q->cond, &q->mutex);
    if (!q->head && q->closed) {
        pthread_mutex_unlock(&q->mutex);
        return -1;
    }
    client_node_t *n = q->head;
    q->head = n->next;
    if (!q->head) q->tail = NULL;
    pthread_mutex_unlock(&q->mutex);
    int fd = n->client_fd;
    free(n);
    return fd;
}

void client_queue_close(client_queue_t *q) {
    pthread_mutex_lock(&q->mutex);
    q->closed = 1;
    pthread_cond_broadcast(&q->cond);
    pthread_mutex_unlock(&q->mutex);
}

/* =============== Task Queue =============== */

typedef enum { TASK_UPLOAD, TASK_DOWNLOAD, TASK_DELETE, TASK_LIST } task_type_t;

typedef struct task {
    task_type_t type;
    char *filename;
    char *username;
    int client_fd;
    struct task *next;
} task_t;

typedef struct {
    task_t *head, *tail;
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    int closed;
} task_queue_t;

void task_queue_init(task_queue_t *q) {
    q->head = q->tail = NULL;
    pthread_mutex_init(&q->mutex, NULL);
    pthread_cond_init(&q->cond, NULL);
    q->closed = 0;
}

void task_queue_push(task_queue_t *q, task_t *t) {
    pthread_mutex_lock(&q->mutex);
    t->next = NULL;
    if (q->tail) q->tail->next = t;
    else q->head = t;
    q->tail = t;
    pthread_cond_signal(&q->cond);
    pthread_mutex_unlock(&q->mutex);
}

task_t *task_queue_pop(task_queue_t *q) {
    pthread_mutex_lock(&q->mutex);
    while (!q->head && !q->closed)
        pthread_cond_wait(&q->cond, &q->mutex);
    if (!q->head && q->closed) {
        pthread_mutex_unlock(&q->mutex);
        return NULL;
    }
    task_t *t = q->head;
    q->head = t->next;
    if (!q->head) q->tail = NULL;
    pthread_mutex_unlock(&q->mutex);
    return t;
}

/* =============== Globals =============== */

static client_queue_t client_q;
static task_queue_t task_q;
static pthread_t client_threads[CLIENT_POOL_SIZE];
static pthread_t worker_threads[WORKER_POOL_SIZE];
static int server_fd = -1;

/* =============== Helpers =============== */

void send_line_direct(int fd, const char *s) {
    send(fd, s, strlen(s), 0);
    send(fd, "\n", 1, 0);
}

/* safe readline used for socket reads (client-side) */
ssize_t safe_readline(int fd, char *buf, size_t maxlen) {
    size_t i = 0;
    while (i + 1 < maxlen) {
        char c;
        ssize_t n = recv(fd, &c, 1, 0);
        if (n <= 0) break;
        if (c == '\r') continue;
        if (c == '\n') break;
        buf[i++] = c;
    }
    buf[i] = '\0';
    return (ssize_t)i;
}

/* =============== Worker Thread Functionality =============== */

void do_upload(task_t *t) {
    /* In Phase2, UPLOAD is done inline in client thread to avoid two threads reading same socket.
       This function should not be called for upload in this implementation. */
    send_response_to_client(t->client_fd, "UPLOAD_NOT_SUPPORTED_IN_WORKER");
}

void do_download(task_t *t) {
    char path[512] = {0};
    if (t->username[0] == '\0' || t->filename[0] == '\0') {
        send_line_direct(t->client_fd, "ERROR: Missing username or filename");
        return;
    }
    snprintf(path, sizeof(path)-1, "%s/%s/%s", STORE_DIR, t->username, t->filename);
    path[sizeof(path)-1] = '\0';
    FILE *f = fopen(path, "r");
    if (!f) { send_line_direct(t->client_fd, "DOWNLOAD_FAIL"); return; }

    char line[MAX_LINE];
    while (fgets(line, sizeof(line), f))
        send(t->client_fd, line, strlen(line), 0);
    send_line_direct(t->client_fd, "EOF");
    fclose(f);
}

void do_list(task_t *t) {
    char path[512] = {0};
    if (t->username[0] == '\0') {
        send_line_direct(t->client_fd, "ERROR: Missing username");
        return;
    }
    snprintf(path, sizeof(path)-1, "%s/%s", STORE_DIR, t->username);
    path[sizeof(path)-1] = '\0';
    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "ls -1 %s 2>/dev/null", path);
    FILE *fp = popen(cmd, "r");
    if (!fp) { send_line_direct(t->client_fd, "LIST_FAIL"); return; }

    char line[MAX_LINE];
    while (fgets(line, sizeof(line), fp))
        send(t->client_fd, line, strlen(line), 0);
    pclose(fp);
    send_line_direct(t->client_fd, "END_LIST");
}

void do_delete(task_t *t) {
    user_t *u = find_user(t->username);
    if (!u) { send_response_to_client(t->client_fd, "USER_NOT_FOUND"); return; }

    char path[512] = {0};
    if (t->username[0] == '\0' || t->filename[0] == '\0') {
        send_response_to_client(t->client_fd, "ERROR: Missing username or filename");
        return;
    }
    snprintf(path, sizeof(path)-1, "%s/%s/%s", STORE_DIR, t->username, t->filename);
    path[sizeof(path)-1] = '\0';

    struct stat st;
    if (stat(path, &st) == 0) {
        pthread_mutex_lock(&u->lock);
        if (u->used_bytes >= st.st_size)
            u->used_bytes -= st.st_size;
        db_update_used_bytes(u->username, u->used_bytes);
        pthread_mutex_unlock(&u->lock);
    }

    if (unlink(path) == 0)
        send_response_to_client(t->client_fd, "DELETE_OK");
    else
        send_response_to_client(t->client_fd, "DELETE_FAIL");
}

void *worker_fn(void *arg) {
    (void)arg;
    while (1) {
        task_t *t = task_queue_pop(&task_q);
        if (!t) break;
        switch (t->type) {
            case TASK_UPLOAD: do_upload(t); break;
            case TASK_DOWNLOAD: do_download(t); break;
            case TASK_DELETE: do_delete(t); break;
            case TASK_LIST: do_list(t); break;
        }
        free(t->filename);
        free(t->username);
        free(t);
    }
    return NULL;
}

/* =============== Client Threads =============== */

task_type_t parse_type(const char *cmd) {
    if (!strcasecmp(cmd, "UPLOAD")) return TASK_UPLOAD;
    if (!strcasecmp(cmd, "DOWNLOAD")) return TASK_DOWNLOAD;
    if (!strcasecmp(cmd, "DELETE")) return TASK_DELETE;
    if (!strcasecmp(cmd, "LIST")) return TASK_LIST;
    return -1;
}

/* send a line (client thread) - uses send_line_direct */
void send_line(int fd, const char *s) {
    send_line_direct(fd, s);
}

/* get peer ip string given fd */
void get_peer_ip(int fd, char *buf, size_t bufsz) {
    struct sockaddr_storage addr;
    socklen_t len = sizeof(addr);
    if (getpeername(fd, (struct sockaddr*)&addr, &len) == 0) {
        if (addr.ss_family == AF_INET) {
            struct sockaddr_in *a = (struct sockaddr_in*)&addr;
            inet_ntop(AF_INET, &a->sin_addr, buf, bufsz);
        } else {
            strncpy(buf, "unknown", bufsz);
        }
    } else {
        strncpy(buf, "unknown", bufsz);
    }
}

void handle_client(int fd) {
    char line[MAX_LINE], username[MAX_LINE] = {0};
    int logged_in = 0;

    /* register session for worker->client responses */
    client_session_t *sess = session_create(fd);

    send_line(fd, "Welcome to SimpleDrop Phase2");
    send_line(fd, "Use SIGNUP or LOGIN");

    while (1) {
        ssize_t n = safe_readline(fd, line, sizeof(line));
        if (n <= 0) break;

        if (!logged_in) {
            if (!strncasecmp(line, "SIGNUP ", 7)) {
                char u[64], p[64];
                if (sscanf(line + 7, "%63s %63s", u, p) == 2 && user_add(u, p))
                    send_line(fd, "SIGNUP_OK");
                else
                    send_line(fd, "SIGNUP_FAIL");
                continue;
            }
            if (!strncasecmp(line, "LOGIN ", 6)) {
                char u[64], p[64];
                if (sscanf(line + 6, "%63s %63s", u, p) == 2 && user_auth(u, p)) {
                    strcpy(username, u);
                    logged_in = 1;
                    send_line(fd, "LOGIN_OK");
                    char ip[64];
                    get_peer_ip(fd, ip, sizeof(ip));
                    db_log_login(username, ip);
                } else
                    send_line(fd, "LOGIN_FAIL");
                continue;
            }
            send_line(fd, "Please LOGIN first");
            continue;
        }

        if (!strncasecmp(line, "QUIT", 4)) {
            send_line(fd, "BYE");
            break;
        }

        char cmd[64], arg[256] = {0};
        int count = sscanf(line, "%63s %255s", cmd, arg);
        task_type_t type = parse_type(cmd);

        if (type == -1) { send_line(fd, "UNKNOWN_CMD"); continue; }
        if (!strcasecmp(cmd, "QUOTA")) {
            user_t *u = find_user(username);
            if (u) {
                pthread_mutex_lock(&u->lock);
                char msg[128];
                snprintf(msg, sizeof(msg),
                         "USED: %ld / %ld bytes", u->used_bytes, u->quota_bytes);
                pthread_mutex_unlock(&u->lock);
                send_line(fd, msg);
            } else {
                send_line(fd, "USER_NOT_FOUND");
            }
            continue;
        }

        /* Handle UPLOAD inline in client thread (so only this thread reads socket) */
        if (type == TASK_UPLOAD) {
            if (count != 2) { send_line(fd, "UPLOAD_MISSING_FILENAME"); continue; }
            /* create task container for upload but handle immediately */
            user_t *u = find_user(username);
            if (!u) { send_line(fd, "USER_NOT_FOUND"); continue; }

            char path[512] = {0};
            if (username[0] == '\0' || arg[0] == '\0') {
                send_line(fd, "ERROR: Missing username or filename");
                continue;
            }
            snprintf(path, sizeof(path)-1, "%s/%s/%s", STORE_DIR, username, arg);
            path[sizeof(path)-1] = '\0';
            FILE *f = fopen(path, "w");
            if (!f) { send_line(fd, "UPLOAD_FAIL"); continue; }

            send_line(fd, "READY_FOR_DATA");
            char buffer[MAX_LINE];
            ssize_t rn;
            long bytes_written = 0;
            int quota_exceeded = 0;
            while ((rn = safe_readline(fd, buffer, sizeof(buffer))) > 0) {
                if (strcmp(buffer, "EOF") == 0) break;
                int len = fprintf(f, "%s\n", buffer);
                bytes_written += len;
                pthread_mutex_lock(&u->lock);
                if (u->used_bytes + bytes_written > u->quota_bytes) {
                    pthread_mutex_unlock(&u->lock);
                    quota_exceeded = 1;
                    break;
                }
                pthread_mutex_unlock(&u->lock);
            }
            fclose(f);
            if (quota_exceeded) {
                unlink(path);
                send_line(fd, "UPLOAD_FAIL: QUOTA_EXCEEDED");
            } else {
                pthread_mutex_lock(&u->lock);
                u->used_bytes += bytes_written;
                db_update_used_bytes(u->username, u->used_bytes);
                pthread_mutex_unlock(&u->lock);
                send_line(fd, "UPLOAD_DONE");
            }
            continue;
        }

        /* For other tasks, enqueue a task and then wait for worker response via session */
        task_t *t = calloc(1, sizeof(*t));
        t->type = type;
        t->client_fd = fd;
        t->username = strdup(username);
        if (count == 2) t->filename = strdup(arg);
        else t->filename = NULL;
        task_queue_push(&task_q, t);
// No waiting needed for LIST/DOWNLOAD because worker sends directly

    }

    /* cleanup */
    session_destroy(fd);
    close(fd);
}

void *client_thread_fn(void *arg) {
    (void)arg;
    while (1) {
        int fd = client_queue_pop(&client_q);
        if (fd == -1) break;
        handle_client(fd);
    }
    return NULL;
}

/* =============== Server setup =============== */

volatile sig_atomic_t stop_flag = 0;
void sigint_handler(int sig) {
    (void)sig;
    stop_flag = 1;
    if (server_fd >= 0) close(server_fd);
    client_queue_close(&client_q);
    /* also signal task queue to break workers */
    pthread_mutex_lock(&task_q.mutex);
    task_q.closed = 1;
    pthread_cond_broadcast(&task_q.cond);
    pthread_mutex_unlock(&task_q.mutex);
}

int main(int argc, char **argv) {
    int port = (argc >= 2) ? atoi(argv[1]) : DEFAULT_PORT;

    mkdir(STORE_DIR, 0755);

    /* init DB */
    if (!init_db("simpledrop.db")) {
        fprintf(stderr, "Failed to init DB\n");
        return 1;
    }
    load_users_from_db();

    signal(SIGINT, sigint_handler);
    client_queue_init(&client_q);
    task_queue_init(&task_q);

    for (int i = 0; i < CLIENT_POOL_SIZE; i++)
        pthread_create(&client_threads[i], NULL, client_thread_fn, NULL);
    for (int i = 0; i < WORKER_POOL_SIZE; i++)
        pthread_create(&worker_threads[i], NULL, worker_fn, NULL);

    struct sockaddr_in serv;
    server_fd = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1; setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    serv.sin_family = AF_INET;
    serv.sin_port = htons(port);
    serv.sin_addr.s_addr = INADDR_ANY;
    if (bind(server_fd, (struct sockaddr*)&serv, sizeof(serv)) < 0) {
        perror("bind");
        return 1;
    }
    if (listen(server_fd, BACKLOG) < 0) {
        perror("listen");
        return 1;
    }
    printf("Server listening on port %d\n", port);

    while (!stop_flag) {
        struct sockaddr_in cli;
        socklen_t len = sizeof(cli);
        int cfd = accept(server_fd, (struct sockaddr*)&cli, &len);
        if (cfd < 0) {
            if (errno == EINTR) break;
            perror("accept");
            continue;
        }
        client_queue_push(&client_q, cfd);
    }

    // Graceful shutdown
    client_queue_close(&client_q);
    for (int i = 0; i < CLIENT_POOL_SIZE; i++)
        pthread_join(client_threads[i], NULL);

    // Signal workers to exit
    pthread_mutex_lock(&task_q.mutex);
    task_q.closed = 1;
    pthread_cond_broadcast(&task_q.cond);
    pthread_mutex_unlock(&task_q.mutex);

    for (int i = 0; i < WORKER_POOL_SIZE; i++)
        pthread_join(worker_threads[i], NULL);

    if (g_db) sqlite3_close(g_db);

    printf("Server shutdown.\n");
    return 0;
}