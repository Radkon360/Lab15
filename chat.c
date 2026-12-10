/**********************************************
*  Filename: chat.c
*  Description: two-terminal chat program using POSIX message queues
*  Author: Konrad Swierczek
*  Assignment: CPE-2600 Lab 15 - Final Project (mqchat)
*  Section: 111
*  Note: make
*        ./chat -n alice -p bob      (terminal 1)
*        ./chat -n bob -p alice      (terminal 2)
*
*  Each user owns an "inbox", a POSIX message queue named /chat_<name>.
*  To talk to someone you send messages to THEIR inbox with mq_send(), and
*  you read your own inbox with mq_timedreceive(). Message queues are the
*  new IPC technique in this project (not used in earlier labs). Their
*  priority feature is used for urgent messages: a message sent with a
*  leading '!' has a higher priority, so the queue delivers it before any
*  normal messages that are still waiting.
*
*  Other pieces: getopt for the command line, a receiver thread (pthreads)
*  plus a mutex so the screen and history are never mixed up, poll() to wait
*  for the keyboard, sigaction() for a clean Ctrl+C, a growing message
*  history in dynamic memory (history.c), and a transcript written to a
*  log file.
*
*  Messages in the queues are short text packets:
*      M:<sender>:<text>   a chat message
*      J:<sender>          "I joined"
*      A:<sender>          "I am here too" (reply to a join)
*      B:<sender>          "I left"
***********************************************/
#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <mqueue.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "history.h"

#define MAX_NAME        16      // longest user name
#define MAX_TEXT        200     // longest chat message
#define MQ_MAXMSG       10      // messages a queue holds before senders wait
#define MQ_MSGSIZE      256     // largest packet in the queue
#define PRIO_NORMAL     0
#define PRIO_URGENT     5
#define QUEUE_PREFIX    "/chat_"
#define LINE_LEN        1024
#define SEND_TIMEOUT_MS 1000
#define RECV_TIMEOUT_MS 500
#define POLL_MS         200

// Everything about one running chat
typedef struct {
    char me[MAX_NAME + 1];
    char peer[MAX_NAME + 1];
    char my_queue[MAX_NAME + 8];      // "/chat_<me>"
    char peer_queue[MAX_NAME + 8];    // "/chat_<peer>"
    mqd_t inbox;                      // I read from this queue
    mqd_t outbox;                     // I write to the peer's queue (-1 = closed)
    long msgsize;                     // real packet size of my inbox
    history_t history;                // every message of this session
    FILE *log;                        // transcript file
    pthread_mutex_t lock;             // protects history, log and the screen
    int interactive;                  // 1 when stdin and stdout are a terminal
    int warned;                       // told the user the peer is offline
} chat_t;

// Flags shared by the main thread, the receiver thread and the signal handler
static atomic_int running = 1;        // 0 = time to shut down
static atomic_int peer_online = 0;    // we have heard from the peer recently
static atomic_int outbox_stale = 0;   // peer restarted, reopen its queue
static atomic_int need_ack = 0;       // peer joined, answer with an "A" packet

static void handle_signal(int sig);
static int valid_name(const char *name);
static void deadline_from_now(struct timespec *ts, long ms);
static mqd_t open_queue(const char *name, int flags);
static int ensure_outbox(chat_t *c, int create);
static int send_packet(chat_t *c, char type, const char *text, unsigned prio,
                       int create);
static void *receiver(void *arg);
static void handle_packet(chat_t *c, char *buf, unsigned prio);
static int handle_line(chat_t *c, char *line);
#ifdef __GNUC__
__attribute__((format(printf, 2, 3)))
#endif
static void say(chat_t *c, const char *fmt, ...);
static void show_message(chat_t *c, const char *from, const char *text,
                         int urgent);
static void show_history(chat_t *c);
static void show_help(chat_t *c);
static void store_message(chat_t *c, const char *from, const char *text,
                          int urgent);
static void log_line(chat_t *c, const char *who, const char *text);
static void prompt(const chat_t *c);
static void clear_line(const chat_t *c);
static void format_time(time_t t, char *buf, size_t len);
static void usage(const char *prog);

int main(int argc, char *argv[])
{
    chat_t chat;
    memset(&chat, 0, sizeof(chat));
    chat.inbox = (mqd_t)-1;
    chat.outbox = (mqd_t)-1;

    const char *me = NULL;
    const char *peer = NULL;
    const char *logname = NULL;
    char default_log[MAX_NAME + 16];
    int clear_old = 0;
    int opt;

    // Read the command line
    while ((opt = getopt(argc, argv, "n:p:l:ch")) != -1) {
        switch (opt) {
        case 'n': me = optarg; break;
        case 'p': peer = optarg; break;
        case 'l': logname = optarg; break;
        case 'c': clear_old = 1; break;
        case 'h': usage(argv[0]); return 0;
        default:  usage(argv[0]); return 1;
        }
    }
    if (me == NULL || peer == NULL || optind != argc) {
        usage(argv[0]);
        return 1;
    }
    if (!valid_name(me) || !valid_name(peer)) {
        fprintf(stderr, "chat: names must be 1 to %d letters, digits, '_' or '-'\n",
                MAX_NAME);
        return 1;
    }
    if (strcmp(me, peer) == 0) {
        fprintf(stderr, "chat: your name and your peer's name must be different\n");
        return 1;
    }

    snprintf(chat.me, sizeof(chat.me), "%s", me);
    snprintf(chat.peer, sizeof(chat.peer), "%s", peer);
    snprintf(chat.my_queue, sizeof(chat.my_queue), QUEUE_PREFIX "%s", me);
    snprintf(chat.peer_queue, sizeof(chat.peer_queue), QUEUE_PREFIX "%s", peer);
    if (logname == NULL) {
        snprintf(default_log, sizeof(default_log), "chat_%s.log", me);
        logname = default_log;
    }
    chat.interactive = isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
    pthread_mutex_init(&chat.lock, NULL);
    history_init(&chat.history);

    int status = 1;
    int receiver_started = 0;
    pthread_t rx;

    // Open the transcript (added to, so earlier chats are kept)
    chat.log = fopen(logname, "a");
    if (chat.log == NULL) {
        perror(logname);
        goto cleanup;
    }

    // A crashed run can leave an old queue behind; -c removes it first
    if (clear_old) {
        mq_unlink(chat.my_queue);
    }

    // Create (or open) my inbox
    chat.inbox = open_queue(chat.my_queue, O_RDONLY | O_CREAT);
    if (chat.inbox == (mqd_t)-1) {
        perror("mq_open (inbox)");
        fprintf(stderr, "chat: POSIX message queues are not available here "
                        "(is /dev/mqueue present?)\n");
        goto cleanup;
    }
    struct mq_attr attr;
    if (mq_getattr(chat.inbox, &attr) == -1 || attr.mq_msgsize <= 0) {
        perror("mq_getattr");
        goto cleanup;
    }
    chat.msgsize = attr.mq_msgsize;

    // Clean shutdown on Ctrl+C or kill. No SA_RESTART, so poll() wakes up.
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    // Greet the user (before the receiver thread can print anything)
    fprintf(chat.log, "--- chat started: %s talking to %s ---\n", chat.me, chat.peer);
    fflush(chat.log);
    pthread_mutex_lock(&chat.lock);
    printf("Chatting as %s with %s. Type /help for commands, /quit to leave.\n",
           chat.me, chat.peer);
    prompt(&chat);
    pthread_mutex_unlock(&chat.lock);

    // Start the thread that waits for incoming messages
    if (pthread_create(&rx, NULL, receiver, &chat) != 0) {
        perror("pthread_create");
        goto cleanup;
    }
    receiver_started = 1;

    // Tell the peer we are here (only if their queue already exists)
    send_packet(&chat, 'J', "", PRIO_NORMAL, 0);

    // Main loop: read lines from the keyboard and handle them
    char inbuf[LINE_LEN];
    size_t used = 0;
    int finished = 0;

    while (atomic_load(&running) && !finished) {
        // Answer a "J" packet from the peer (the receiver thread only sets
        // a flag, because this thread owns the outbox)
        if (atomic_exchange(&need_ack, 0)) {
            send_packet(&chat, 'A', "", PRIO_NORMAL, 0);
        }

        // Wait a short time for the keyboard so we notice a Ctrl+C
        struct pollfd pfd = { STDIN_FILENO, POLLIN, 0 };
        if (poll(&pfd, 1, POLL_MS) <= 0) {
            continue;
        }

        ssize_t n = read(STDIN_FILENO, inbuf + used, sizeof(inbuf) - used - 1);
        if (n <= 0) {                       // Ctrl+D or end of piped input
            if (used > 0) {
                inbuf[used] = '\0';
                handle_line(&chat, inbuf);
            }
            break;
        }
        used += (size_t)n;
        inbuf[used] = '\0';

        // Handle every complete line we have received
        char *start = inbuf;
        char *newline;
        while ((newline = memchr(start, '\n', (size_t)(inbuf + used - start))) != NULL) {
            *newline = '\0';
            if (!handle_line(&chat, start)) {
                finished = 1;
                break;
            }
            start = newline + 1;
        }
        used -= (size_t)(start - inbuf);
        memmove(inbuf, start, used);

        if (used >= sizeof(inbuf) - 1) {    // one huge line with no end
            used = 0;
            say(&chat, "That line was too long and was ignored.");
        }
    }
    status = 0;

cleanup:
    // Tell the peer we left (only if their queue exists), then stop the thread
    if (receiver_started) {
        send_packet(&chat, 'B', "", PRIO_NORMAL, 0);
        atomic_store(&running, 0);
        pthread_join(rx, NULL);
    }
    if (chat.inbox != (mqd_t)-1) {
        mq_close(chat.inbox);
        mq_unlink(chat.my_queue);           // only MY queue is removed
    }
    if (chat.outbox != (mqd_t)-1) {
        mq_close(chat.outbox);
    }
    if (chat.log != NULL) {
        fprintf(chat.log, "--- chat ended ---\n");
        fclose(chat.log);
    }
    history_free(&chat.history);
    pthread_mutex_destroy(&chat.lock);
    printf("%sGoodbye.\n", chat.interactive ? "\n" : "");
    return status;
}

// Signal handler: just ask everything to stop
static void handle_signal(int sig)
{
    (void)sig;
    atomic_store(&running, 0);
}

// Names are used in queue names, so keep them simple
static int valid_name(const char *name)
{
    size_t len = strlen(name);
    if (len == 0 || len > MAX_NAME) {
        return 0;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)name[i];
        if (!isalnum(ch) && ch != '_' && ch != '-') {
            return 0;
        }
    }
    return 1;
}

// Fill in an absolute time 'ms' milliseconds from now (for the timed calls)
static void deadline_from_now(struct timespec *ts, long ms)
{
    clock_gettime(CLOCK_REALTIME, ts);
    ts->tv_sec += ms / 1000;
    ts->tv_nsec += (ms % 1000) * 1000000L;
    if (ts->tv_nsec >= 1000000000L) {
        ts->tv_sec += 1;
        ts->tv_nsec -= 1000000000L;
    }
}

// Open a message queue. If O_CREAT is in flags it is created with our
// standard size settings (otherwise the settings are ignored).
static mqd_t open_queue(const char *name, int flags)
{
    struct mq_attr attr;
    memset(&attr, 0, sizeof(attr));
    attr.mq_maxmsg = MQ_MAXMSG;
    attr.mq_msgsize = MQ_MSGSIZE;
    return mq_open(name, flags, 0600, &attr);
}

// Make sure we have the peer's queue open for writing.
// create = 1: make the queue if it is missing (so a message can wait there
//             for a peer who is not online yet)
// create = 0: only open it if it already exists
// Returns 0 on success, -1 on failure (errno says why).
static int ensure_outbox(chat_t *c, int create)
{
    // The peer restarted or left: our old handle points at a dead queue
    if (atomic_exchange(&outbox_stale, 0) && c->outbox != (mqd_t)-1) {
        mq_close(c->outbox);
        c->outbox = (mqd_t)-1;
    }
    if (c->outbox != (mqd_t)-1) {
        return 0;
    }
    c->outbox = open_queue(c->peer_queue, O_WRONLY | (create ? O_CREAT : 0));
    return (c->outbox == (mqd_t)-1) ? -1 : 0;
}

// Send one packet to the peer. Returns 0 if sent, 1 if it was skipped
// because the peer's queue does not exist (only when create = 0), and -1 on error.
static int send_packet(chat_t *c, char type, const char *text, unsigned prio,
                       int create)
{
    if (ensure_outbox(c, create) == -1) {
        return (errno == ENOENT && !create) ? 1 : -1;
    }

    char packet[MQ_MSGSIZE];
    int len;
    if (type == 'M') {
        len = snprintf(packet, sizeof(packet), "M:%s:%s", c->me, text);
    } else {
        len = snprintf(packet, sizeof(packet), "%c:%s", type, c->me);
    }
    if (len < 0 || (size_t)len >= sizeof(packet)) {
        return -1;
    }

    // Wait at most a second if the peer's queue is full
    struct timespec deadline;
    deadline_from_now(&deadline, SEND_TIMEOUT_MS);
    if (mq_timedsend(c->outbox, packet, (size_t)len, prio, &deadline) == -1) {
        if (type == 'M') {
            if (errno == ETIMEDOUT) {
                say(c, "%s is not reading messages (queue full). Not sent.", c->peer);
            } else if (errno == EMSGSIZE) {
                say(c, "The queue was made with other settings. Restart both "
                       "programs with -c.");
            } else {
                say(c, "Could not send: %s", strerror(errno));
            }
        }
        return -1;
    }
    return 0;
}

// Receiver thread: wait for packets in my inbox and show them
static void *receiver(void *arg)
{
    chat_t *c = (chat_t *)arg;
    char *buf = malloc((size_t)c->msgsize + 1);
    if (buf == NULL) {
        fprintf(stderr, "chat: out of memory\n");
        atomic_store(&running, 0);
        return NULL;
    }

    while (atomic_load(&running)) {
        // Wake up every half second so we notice when we are told to stop
        struct timespec deadline;
        deadline_from_now(&deadline, RECV_TIMEOUT_MS);

        unsigned prio = 0;
        ssize_t n = mq_timedreceive(c->inbox, buf, (size_t)c->msgsize, &prio,
                                    &deadline);
        if (n == -1) {
            if (errno == ETIMEDOUT || errno == EINTR) {
                continue;
            }
            perror("mq_timedreceive");
            atomic_store(&running, 0);
            break;
        }
        buf[n] = '\0';
        handle_packet(c, buf, prio);
    }

    free(buf);
    return NULL;
}

// Work out what a received packet means
static void handle_packet(chat_t *c, char *buf, unsigned prio)
{
    if (buf[0] == '\0' || buf[1] != ':') {
        return;                             // not one of ours
    }
    char type = buf[0];
    char *rest = buf + 2;

    if (type == 'M') {                      // M:<sender>:<text>
        char *sep = strchr(rest, ':');
        if (sep == NULL) {
            return;
        }
        *sep = '\0';
        if (!valid_name(rest)) {
            return;
        }
        atomic_store(&peer_online, 1);
        show_message(c, rest, sep + 1, prio >= PRIO_URGENT);
        return;
    }

    if (!valid_name(rest)) {
        return;
    }
    if (type == 'J') {                      // peer joined (maybe restarted)
        atomic_store(&peer_online, 1);
        atomic_store(&outbox_stale, 1);
        atomic_store(&need_ack, 1);
        say(c, "*** %s joined the chat", rest);
    } else if (type == 'A') {               // peer answered our join
        atomic_store(&peer_online, 1);
        say(c, "*** %s is online", rest);
    } else if (type == 'B') {               // peer left
        atomic_store(&peer_online, 0);
        atomic_store(&outbox_stale, 1);
        say(c, "*** %s left the chat", rest);
    }
}

// Handle one line typed by the user. Returns 0 when the user wants to quit.
static int handle_line(chat_t *c, char *line)
{
    size_t len = strlen(line);
    if (len > 0 && line[len - 1] == '\r') {
        line[--len] = '\0';
    }
    while (*line == ' ') {
        line++;
    }

    if (*line == '\0') {                    // empty line: just show the prompt
        pthread_mutex_lock(&c->lock);
        prompt(c);
        pthread_mutex_unlock(&c->lock);
        return 1;
    }

    if (line[0] == '/') {                   // a command
        if (strcmp(line, "/quit") == 0 || strcmp(line, "/exit") == 0) {
            return 0;
        }
        if (strcmp(line, "/help") == 0) {
            show_help(c);
        } else if (strcmp(line, "/history") == 0) {
            show_history(c);
        } else {
            say(c, "Unknown command '%s'. Type /help.", line);
        }
        return 1;
    }

    // A leading '!' makes the message urgent (higher queue priority)
    unsigned prio = PRIO_NORMAL;
    const char *text = line;
    if (line[0] == '!') {
        prio = PRIO_URGENT;
        text = line + 1;
        while (*text == ' ') {
            text++;
        }
        if (*text == '\0') {
            say(c, "There is no message after the '!'.");
            return 1;
        }
    }
    if (strlen(text) > MAX_TEXT) {
        say(c, "That message is too long (the limit is %d characters). Not sent.",
            MAX_TEXT);
        return 1;
    }

    // Warn once if nobody is there yet; the message waits in their queue
    if (atomic_load(&peer_online)) {
        c->warned = 0;
    } else if (!c->warned) {
        say(c, "(%s is not online. Your messages will wait in their queue.)",
            c->peer);
        c->warned = 1;
    }

    if (send_packet(c, 'M', text, prio, 1) == 0) {
        pthread_mutex_lock(&c->lock);
        store_message(c, c->me, text, prio >= PRIO_URGENT);
        prompt(c);
        pthread_mutex_unlock(&c->lock);
    } else {
        say(c, "Message not sent.");
    }
    return 1;
}

// Print a note on its own line (and log it). Safe to call from any thread.
static void say(chat_t *c, const char *fmt, ...)
{
    char text[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);

    pthread_mutex_lock(&c->lock);
    log_line(c, NULL, text);
    clear_line(c);
    printf("%s\n", text);
    prompt(c);
    pthread_mutex_unlock(&c->lock);
}

// Show (and remember) a message from the peer
static void show_message(chat_t *c, const char *from, const char *text,
                         int urgent)
{
    char stamp[16];
    format_time(time(NULL), stamp, sizeof(stamp));

    pthread_mutex_lock(&c->lock);
    store_message(c, from, text, urgent);
    clear_line(c);
    if (urgent && c->interactive) {
        putchar('\a');                      // ring the bell
    }
    printf("[%s] %s%s: %s\n", stamp, urgent ? "URGENT " : "", from, text);
    prompt(c);
    pthread_mutex_unlock(&c->lock);
}

// Print every message of this session
static void show_history(chat_t *c)
{
    pthread_mutex_lock(&c->lock);
    clear_line(c);
    if (c->history.count == 0) {
        printf("No messages yet.\n");
    }
    for (size_t i = 0; i < c->history.count; i++) {
        const entry_t *e = &c->history.items[i];
        char stamp[16];
        format_time(e->when, stamp, sizeof(stamp));
        printf("[%s] %s%s: %s\n", stamp, e->urgent ? "URGENT " : "",
               e->from, e->text);
    }
    prompt(c);
    pthread_mutex_unlock(&c->lock);
}

static void show_help(chat_t *c)
{
    pthread_mutex_lock(&c->lock);
    clear_line(c);
    printf("Type a message and press Enter to send it.\n");
    printf("  !message    send it as URGENT (delivered before normal messages)\n");
    printf("  /history    show this session's messages\n");
    printf("  /help       show this help\n");
    printf("  /quit       leave the chat\n");
    prompt(c);
    pthread_mutex_unlock(&c->lock);
}

// Keep a message in the history and the log file. Caller holds c->lock.
static void store_message(chat_t *c, const char *from, const char *text,
                          int urgent)
{
    if (history_add(&c->history, from, text, urgent) == -1) {
        fprintf(stderr, "chat: out of memory, message not kept in history\n");
    }
    char who[MAX_NAME + 16];
    snprintf(who, sizeof(who), "%s%s", urgent ? "URGENT " : "", from);
    log_line(c, who, text);
}

// Write one line to the transcript ("who" is NULL for a system note).
// Caller holds c->lock.
static void log_line(chat_t *c, const char *who, const char *text)
{
    time_t now = time(NULL);
    struct tm tmv;
    char stamp[32];
    localtime_r(&now, &tmv);
    strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &tmv);
    if (who != NULL) {
        fprintf(c->log, "%s %s: %s\n", stamp, who, text);
    } else {
        fprintf(c->log, "%s %s\n", stamp, text);     // a system note
    }
    fflush(c->log);
}

// Print the "> " prompt (only on a terminal). Caller holds c->lock.
static void prompt(const chat_t *c)
{
    if (c->interactive) {
        printf("> ");
    }
    fflush(stdout);
}

// Erase the half-typed line so an incoming message does not mix into it
static void clear_line(const chat_t *c)
{
    if (c->interactive) {
        printf("\r\033[K");
    }
}

static void format_time(time_t t, char *buf, size_t len)
{
    struct tm tmv;
    localtime_r(&t, &tmv);
    strftime(buf, len, "%H:%M:%S", &tmv);
}

static void usage(const char *prog)
{
    printf("Use: %s -n <your name> -p <peer name> [options]\n", prog);
    printf("-n <name>  Your name (letters, digits, _ and -, up to %d characters).\n",
           MAX_NAME);
    printf("-p <name>  The name of the person you want to talk to.\n");
    printf("-l <file>  Transcript file. (default=chat_<your name>.log)\n");
    printf("-c         Remove an old leftover inbox queue of yours before starting.\n");
    printf("-h         Show this help text.\n");
    printf("\nExample (run each line in its own terminal):\n");
    printf("%s -n alice -p bob\n", prog);
    printf("%s -n bob -p alice\n", prog);
}
