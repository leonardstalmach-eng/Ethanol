/* ethanol_boost: raises the two macOS helpers every Windows thread waits on.
 *
 * 1. wineserver: one thread that answers every Wine server call. macOS runs it
 *    at priority 31 while the game's threads run at 45-63, so on a busy M-series
 *    CPU each call waits 0.3-0.6 ms for a core instead of a few microseconds.
 * 2. com.apple.rosetta.exceptionserver: one thread per translated process that
 *    delivers every memory fault (Wine's write watches, vodka's guards). It also
 *    runs at 31, and the threads it serves preempt it.
 *
 * 3. In the game (the process whose arguments name vodka.exe), ETHANOL_THREADS is a
 *    comma-separated table "name-prefix=level": every thread so named gets that
 *    macOS priority (1-63, fixed, top latency and throughput tier), or with
 *    "rt" a real-time slot, which macOS runs on a fast core whenever one exists.
 *
 * Loaded with DYLD_INSERT_LIBRARIES. ETHANOL_BOOST=0 turns it off;
 * ETHANOL_BOOST_LOG=<file> appends what was done. */
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static void note(const char *what, kern_return_t a, kern_return_t b, int pri) {
    const char *f = getenv("ETHANOL_BOOST_LOG");
    if (!f) return;
    FILE *o = fopen(f, "a");
    if (!o) return;
    fprintf(o, "%s[%d] %s: extended=%d precedence=%d priority now %d\n", getprogname(), getpid(), what, a, b, pri);
    fclose(o);
}

static int priority(thread_t t) {
    struct thread_extended_info i;
    mach_msg_type_number_t n = THREAD_EXTENDED_INFO_COUNT;
    return thread_info(t, THREAD_EXTENDED_INFO, (thread_info_t)&i, &n) == KERN_SUCCESS ? i.pth_curpri : -1;
}

/* Fixed priority (no decay with use) at the top of the user range. */
static void raise_thread(thread_t t, const char *what) {
    thread_extended_policy_data_t ext = { .timeshare = FALSE };
    thread_precedence_policy_data_t pre = { .importance = 63 };
    kern_return_t a = thread_policy_set(t, THREAD_EXTENDED_POLICY, (thread_policy_t)&ext, THREAD_EXTENDED_POLICY_COUNT);
    kern_return_t b = thread_policy_set(t, THREAD_PRECEDENCE_POLICY, (thread_policy_t)&pre, THREAD_PRECEDENCE_POLICY_COUNT);
    note(what, a, b, priority(t));
}

static int raise_exception_server(void) {
    thread_act_array_t list;
    mach_msg_type_number_t n;
    int found = 0;
    if (task_threads(mach_task_self(), &list, &n) != KERN_SUCCESS) return 0;
    for (mach_msg_type_number_t i = 0; i < n; i++) {
        struct thread_extended_info x;
        mach_msg_type_number_t c = THREAD_EXTENDED_INFO_COUNT;
        if (!found && thread_info(list[i], THREAD_EXTENDED_INFO, (thread_info_t)&x, &c) == KERN_SUCCESS &&
            strstr(x.pth_name, "rosetta.exceptionserver")) {
            raise_thread(list[i], "rosetta exception thread");
            found = 1;
        }
        mach_port_deallocate(mach_task_self(), list[i]);
    }
    vm_deallocate(mach_task_self(), (vm_address_t)list, n * sizeof(*list));
    return found;
}

struct want { char name[32]; int level, off; }; /* off: the level in the off phases of ETHANOL_AB */
static struct want wants[32];
static int nwants;

static void read_table(void) {
    const char *t = getenv("ETHANOL_THREADS");
    while (t && *t && nwants < 32) {
        const char *end = strchr(t, ','), *eq = strchr(t, '=');
        if (!end) end = t + strlen(t);
        if (eq && eq < end && eq > t && (size_t)(eq - t) < sizeof wants[0].name) {
            memcpy(wants[nwants].name, t, eq - t);
            const char *slash = memchr(eq, '/', end - eq);
            wants[nwants].off = slash ? atoi(slash + 1) : 0;
            wants[nwants++].level = strncmp(eq + 1, "rt", 2) ? atoi(eq + 1) : -1;
        }
        t = *end ? end + 1 : end;
    }
}

static void apply(thread_t t, const char *name, int level) {
    if (level < 0) {
        mach_timebase_info_data_t tb;
        mach_timebase_info(&tb);
        double ms = 1e6 * tb.denom / tb.numer;
        thread_time_constraint_policy_data_t rt = {
            .period = 0, .computation = (uint32_t)(8 * ms), .constraint = (uint32_t)(16 * ms), .preemptible = TRUE };
        kern_return_t r = thread_policy_set(t, THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&rt, THREAD_TIME_CONSTRAINT_POLICY_COUNT);
        note(name, r, 0, priority(t));
        return;
    }
    thread_latency_qos_policy_data_t lat = { LATENCY_QOS_TIER_0 };
    thread_throughput_qos_policy_data_t thr = { THROUGHPUT_QOS_TIER_0 };
    thread_extended_policy_data_t ext = { .timeshare = FALSE };
    thread_precedence_policy_data_t pre = { .importance = level - 31 };
    thread_policy_set(t, THREAD_LATENCY_QOS_POLICY, (thread_policy_t)&lat, THREAD_LATENCY_QOS_POLICY_COUNT);
    thread_policy_set(t, THREAD_THROUGHPUT_QOS_POLICY, (thread_policy_t)&thr, THREAD_THROUGHPUT_QOS_POLICY_COUNT);
    kern_return_t a = thread_policy_set(t, THREAD_EXTENDED_POLICY, (thread_policy_t)&ext, THREAD_EXTENDED_POLICY_COUNT);
    kern_return_t b = thread_policy_set(t, THREAD_PRECEDENCE_POLICY, (thread_policy_t)&pre, THREAD_PRECEDENCE_POLICY_COUNT);
    note(name, a, b, priority(t));
}

/* Looks for newly named threads twice a second. A thread is set once. */
static void *keep_table(void *unused) {
    (void)unused;
    static uint64_t done[1024];
    int ndone = 0, on = 1;
    /* ETHANOL_AB=<seconds>: for comparing within one run, the table applies in every other span of that length. */
    int span = getenv("ETHANOL_AB") ? atoi(getenv("ETHANOL_AB")) : 0;
    pthread_setname_np("ethanol-threads");
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
    for (;;) {
        thread_act_array_t list;
        mach_msg_type_number_t n;
        if (span > 0 && on != !(time(NULL) / span & 1)) {
            on = !on;
            ndone = 0;
            note(on ? "table on" : "table off", 0, 0, (int)time(NULL));
        }
        if (task_threads(mach_task_self(), &list, &n) == KERN_SUCCESS) {
            for (mach_msg_type_number_t i = 0; i < n; i++) {
                struct thread_extended_info x;
                struct thread_identifier_info id;
                mach_msg_type_number_t c = THREAD_EXTENDED_INFO_COUNT, d = THREAD_IDENTIFIER_INFO_COUNT;
                if (ndone < 1024 && thread_info(list[i], THREAD_IDENTIFIER_INFO, (thread_info_t)&id, &d) == KERN_SUCCESS) {
                    int k = 0;
                    while (k < ndone && done[k] != id.thread_id) k++;
                    if (k == ndone && thread_info(list[i], THREAD_EXTENDED_INFO, (thread_info_t)&x, &c) == KERN_SUCCESS)
                        for (int w = 0; w < nwants; w++)
                            if (!strncmp(x.pth_name, wants[w].name, strlen(wants[w].name))) {
                                if (on || wants[w].off) apply(list[i], x.pth_name, on ? wants[w].level : wants[w].off);
                                done[ndone++] = id.thread_id;
                                break;
                            }
                }
                mach_port_deallocate(mach_task_self(), list[i]);
            }
            vm_deallocate(mach_task_self(), (vm_address_t)list, n * sizeof(*list));
        }
        usleep(500000);
    }
    return NULL;
}

/* The thread can start, or get its name, after us. */
static void *look(void *unused) {
    (void)unused;
    pthread_setname_np("ethanol-boost");
    for (int i = 0; i < 100; i++) {
        if (raise_exception_server()) return NULL;
        usleep(50000);
    }
    note("rosetta exception thread not found", 0, 0, 0);
    return NULL;
}

/* wineserver forks into the background after it starts; the copy begins at the default priority. */
static void raise_server(void) {
    thread_t self = mach_thread_self();
    raise_thread(self, "wineserver");
    mach_port_deallocate(mach_task_self(), self);
}

__attribute__((constructor)) static void start(int argc, char **argv) {
    const char *on = getenv("ETHANOL_BOOST");
    const char *name = getprogname();
    if (on && !strcmp(on, "0")) return;
    if (name && strstr(name, "wineserver")) {
        raise_server();
        pthread_atfork(NULL, NULL, raise_server);
        return;
    }
    if (!name || !strstr(name, "wine")) return;
    pthread_t t;
    int game = 0;
    for (int i = 1; i < argc; i++) game |= strstr(argv[i], "vodka.exe") != NULL;
    if (game) read_table();
    if (nwants && !pthread_create(&t, NULL, keep_table, NULL)) pthread_detach(t);
    if (raise_exception_server()) return;
    if (!pthread_create(&t, NULL, look, NULL)) pthread_detach(t);
}
