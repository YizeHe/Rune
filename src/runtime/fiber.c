/*=== fiber.c — M:N fiber scheduler implementation ===*/

#include "fiber.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/*=== Platform detection and includes ===*/
#ifdef _WIN32
  #define WIN32_LEAN_AND_MEAN
  #include <windows.h>
#else
  #define _XOPEN_SOURCE 700
  #include <ucontext.h>
  #include <unistd.h>
  #include <sys/time.h>
#endif

/*=== Constants ===*/
#define FIBER_STACK_SIZE     (64 * 1024)   /* 64 KB default stack */
#define MAX_READY_QUEUE       256
#define MAX_WAITING_FIBERS    64

/*=== Fiber states ===*/
typedef enum {
    FIBER_READY,
    FIBER_RUNNING,
    FIBER_BLOCKED,
    FIBER_SLEEPING,
    FIBER_DONE,
} FiberState;

/*=== Fiber structure ===*/
struct RuneFiber {
    int             id;
    FiberState      state;
    RuneFiberFn     fn;
    void           *arg;

#ifdef _WIN32
    LPVOID          win_fiber;    /* Windows fiber handle */
    LPVOID          parent_fiber; /* saved main fiber */
#else
    ucontext_t      ctx;          /* POSIX user context */
    char           *stack;        /* allocated stack memory */
    size_t          stack_size;
#endif

    /* For scheduler queues */
    RuneFiber      *next;

    /* For sleeping */
    int64_t         wake_time_ms;

    /* For channel blocking */
    RuneChannel    *waiting_channel;
    void           *channel_data;  /* data being sent (for blocked sender) */
    bool            channel_is_send;
};

/*=== Channel structure ===*/
struct RuneChannel {
    void       **buffer;
    size_t       capacity;
    size_t       head;
    size_t       tail;
    size_t       count;
    bool         closed;

    /* Waiting fibers */
    RuneFiber   *waiting_senders;
    RuneFiber   *waiting_receivers;
};

/*=== Global scheduler state ===*/
static struct {
    bool          initialized;

    /* Fiber list */
    RuneFiber    *fibers;         /* all fibers, linked list */
    RuneFiber    *current;        /* currently running fiber */
    int           next_id;

    /* Ready queue (simple circular array) */
    RuneFiber    *ready_queue[MAX_READY_QUEUE];
    int           ready_head;
    int           ready_tail;
    int           ready_count;

    /* Sleeping fibers */
    RuneFiber    *sleeping_fibers;

    /* Main fiber (scheduler context) */
#ifdef _WIN32
    LPVOID        main_fiber;
#else
    ucontext_t    main_ctx;
#endif
    RuneFiber    *main_fiber_obj;  /* placeholder for "don't yield the scheduler" checks */

    bool          running;
} g_sched;

/*=== Forward declarations ===*/
static void fiber_enqueue_ready(RuneFiber *f);
static RuneFiber *fiber_dequeue_ready(void);
static int64_t get_time_ms(void);

#ifdef _WIN32
static void WINAPI fiber_entry_point(LPVOID arg);
#else
static void fiber_trampoline(void);
#endif

/*=== Time helpers ===*/

static int64_t get_time_ms(void) {
#ifdef _WIN32
    /* Use GetTickCount64 for monotonic milliseconds on Windows */
    return (int64_t)GetTickCount64();
#else
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
#endif
}

/*=== Ready queue ===*/

static void fiber_enqueue_ready(RuneFiber *f) {
    if (!f || f->state == FIBER_DONE) return;
    if (g_sched.ready_count >= MAX_READY_QUEUE) return;

    f->state = FIBER_READY;
    g_sched.ready_queue[g_sched.ready_tail] = f;
    g_sched.ready_tail = (g_sched.ready_tail + 1) % MAX_READY_QUEUE;
    g_sched.ready_count++;
}

static RuneFiber *fiber_dequeue_ready(void) {
    if (g_sched.ready_count == 0) return NULL;

    RuneFiber *f = g_sched.ready_queue[g_sched.ready_head];
    g_sched.ready_head = (g_sched.ready_head + 1) % MAX_READY_QUEUE;
    g_sched.ready_count--;
    return f;
}

/*=== Fiber creation / destruction ===*/

#ifdef _WIN32

static void WINAPI fiber_entry_point(LPVOID arg) {
    RuneFiber *f = (RuneFiber *)arg;
    f->fn(f->arg);
    f->state = FIBER_DONE;
    /* Switch back to scheduler */
    SwitchToFiber(g_sched.main_fiber);
}

static RuneFiber *fiber_alloc(RuneFiberFn fn, void *arg) {
    RuneFiber *f = (RuneFiber *)calloc(1, sizeof(RuneFiber));
    if (!f) return NULL;

    f->id    = g_sched.next_id++;
    f->state = FIBER_READY;
    f->fn    = fn;
    f->arg   = arg;

    f->win_fiber = CreateFiber(FIBER_STACK_SIZE, fiber_entry_point, f);
    if (!f->win_fiber) {
        free(f);
        return NULL;
    }

    return f;
}

static void fiber_free(RuneFiber *f) {
    if (!f) return;
    if (f->win_fiber) {
        DeleteFiber(f->win_fiber);
    }
    free(f);
}

static void fiber_switch_to(RuneFiber *from, RuneFiber *to) {
    (void)from;
    SwitchToFiber(to->win_fiber);
}

#else /* POSIX */

static void fiber_trampoline(void) {
    RuneFiber *f = g_sched.current;
    if (f && f->fn) {
        f->fn(f->arg);
    }
    f->state = FIBER_DONE;
    /* Yield back to scheduler */
    setcontext(&g_sched.main_ctx);
}

static RuneFiber *fiber_alloc(RuneFiberFn fn, void *arg) {
    RuneFiber *f = (RuneFiber *)calloc(1, sizeof(RuneFiber));
    if (!f) return NULL;

    f->id         = g_sched.next_id++;
    f->state      = FIBER_READY;
    f->fn         = fn;
    f->arg        = arg;
    f->stack_size = FIBER_STACK_SIZE;
    f->stack      = (char *)malloc(FIBER_STACK_SIZE);
    if (!f->stack) {
        free(f);
        return NULL;
    }

    if (getcontext(&f->ctx) == -1) {
        free(f->stack);
        free(f);
        return NULL;
    }

    f->ctx.uc_stack.ss_sp    = f->stack;
    f->ctx.uc_stack.ss_size  = FIBER_STACK_SIZE;
    f->ctx.uc_link           = &g_sched.main_ctx;

    makecontext(&f->ctx, (void (*)(void))fiber_trampoline, 0);

    return f;
}

static void fiber_free(RuneFiber *f) {
    if (!f) return;
    free(f->stack);
    free(f);
}

static void fiber_switch_to(RuneFiber *from, RuneFiber *to) {
    (void)from;
    if (swapcontext(&g_sched.main_ctx, &to->ctx) == -1) {
        /* Error in swapcontext — mark fiber as done */
        to->state = FIBER_DONE;
    }
}

#endif

/*=== Public API: Fiber lifecycle ===*/

void fiber_init(void) {
    if (g_sched.initialized) return;

    memset(&g_sched, 0, sizeof(g_sched));
    g_sched.initialized = true;
    g_sched.running = true;

#ifdef _WIN32
    g_sched.main_fiber = ConvertThreadToFiber(NULL);
    if (!g_sched.main_fiber) {
        /* Already a fiber? Try GetCurrentFiber */
        g_sched.main_fiber = GetCurrentFiber();
    }
#endif

    /* Create a dummy main fiber object for tracking (both platforms) */
    g_sched.main_fiber_obj = (RuneFiber *)calloc(1, sizeof(RuneFiber));
    g_sched.main_fiber_obj->id = -1;
    g_sched.main_fiber_obj->state = FIBER_RUNNING;
    g_sched.current = g_sched.main_fiber_obj;
}

RuneFiber *fiber_spawn(RuneFiberFn fn, void *arg) {
    if (!g_sched.initialized) fiber_init();

    RuneFiber *f = fiber_alloc(fn, arg);
    if (!f) return NULL;

    /* Add to global fiber list */
    f->next = g_sched.fibers;
    g_sched.fibers = f;

    /* Put in ready queue */
    fiber_enqueue_ready(f);

    return f;
}

void fiber_yield(void) {
    RuneFiber *cur = g_sched.current;
    if (!cur || cur == g_sched.main_fiber_obj) return;

    /* Put current fiber back in ready queue */
    fiber_enqueue_ready(cur);

    /* Switch to main scheduler */
#ifdef _WIN32
    SwitchToFiber(g_sched.main_fiber);
#else
    swapcontext(&cur->ctx, &g_sched.main_ctx);
#endif
}

void fiber_sleep_ms(int ms) {
    RuneFiber *cur = g_sched.current;
    if (!cur || cur == g_sched.main_fiber_obj || ms <= 0) return;

    cur->state       = FIBER_SLEEPING;
    cur->wake_time_ms = get_time_ms() + ms;

    /* Insert into sleeping list (sorted by wake time) */
    RuneFiber **pp = &g_sched.sleeping_fibers;
    while (*pp && (*pp)->wake_time_ms <= cur->wake_time_ms) {
        pp = &(*pp)->next;
    }
    cur->next = *pp;
    *pp = cur;

    /* Switch to main scheduler */
#ifdef _WIN32
    SwitchToFiber(g_sched.main_fiber);
#else
    swapcontext(&cur->ctx, &g_sched.main_ctx);
#endif
}

RuneFiber *fiber_current(void) {
    return g_sched.current;
}

static void wake_sleeping_fibers(void) {
    int64_t now = get_time_ms();

    while (g_sched.sleeping_fibers && g_sched.sleeping_fibers->wake_time_ms <= now) {
        RuneFiber *f = g_sched.sleeping_fibers;
        g_sched.sleeping_fibers = f->next;
        f->next = NULL;
        fiber_enqueue_ready(f);
    }
}

void fiber_scheduler_run(void) {
    if (!g_sched.initialized) fiber_init();

    while (g_sched.running) {
        /* Wake any sleeping fibers whose time has come */
        wake_sleeping_fibers();

        /* Dequeue next ready fiber */
        RuneFiber *next = fiber_dequeue_ready();
        if (!next) {
            /* No ready fibers — check if there are sleeping fibers */
            if (g_sched.sleeping_fibers) {
                /* Could do a minimal sleep, but for simplicity, just busy-loop.
                   In a real implementation we'd use a condition variable. */
                int64_t wait_ms = g_sched.sleeping_fibers->wake_time_ms - get_time_ms();
                if (wait_ms > 0) {
#ifdef _WIN32
                    Sleep((DWORD)(wait_ms > 50 ? 50 : wait_ms));
#else
                    usleep((useconds_t)(wait_ms > 50000 ? 50000 : (int)(wait_ms * 1000)));
#endif
                }
                continue;
            }
            /* All fibers done */
            break;
        }

        /* Run the fiber */
        next->state = FIBER_RUNNING;
        g_sched.current = next;

#ifdef _WIN32
        SwitchToFiber(next->win_fiber);
#else
        swapcontext(&g_sched.main_ctx, &next->ctx);
#endif

        /* Fiber returned — clean up if done */
        if (next->state == FIBER_DONE) {
            /* Remove from global fiber list */
            RuneFiber **pp = &g_sched.fibers;
            while (*pp) {
                if (*pp == next) {
                    *pp = next->next;
                    break;
                }
                pp = &(*pp)->next;
            }
            fiber_free(next);
        }

        g_sched.current = NULL;
    }

    g_sched.running = false;
}

/*=== Channel operations ===*/

RuneChannel *channel_create(size_t capacity) {
    RuneChannel *ch = (RuneChannel *)calloc(1, sizeof(RuneChannel));
    if (!ch) return NULL;

    if (capacity == 0) {
        /* Unbuffered — use a 1-slot buffer for rendezvous */
        ch->buffer   = (void **)calloc(1, sizeof(void *));
        ch->capacity = 1;
    } else {
        ch->buffer   = (void **)calloc(capacity, sizeof(void *));
        ch->capacity = capacity;
    }

    if (!ch->buffer) {
        free(ch);
        return NULL;
    }

    ch->head             = 0;
    ch->tail             = 0;
    ch->count            = 0;
    ch->closed           = false;
    ch->waiting_senders  = NULL;
    ch->waiting_receivers = NULL;

    return ch;
}

void channel_send(RuneChannel *ch, void *data) {
    if (!ch) return;

    while (true) {
        /* If closed, panic */
        if (ch->closed) {
            fprintf(stderr, "rune panic: send on closed channel\n");
            abort();
        }

        /* If there's a waiting receiver, hand off directly */
        if (ch->waiting_receivers) {
            RuneFiber *recv = ch->waiting_receivers;
            ch->waiting_receivers = recv->next;
            recv->channel_data = data;
            recv->next = NULL;
            fiber_enqueue_ready(recv);
            return;
        }

        /* If buffer has space, put it in */
        if (ch->count < ch->capacity) {
            ch->buffer[ch->tail] = data;
            ch->tail = (ch->tail + 1) % ch->capacity;
            ch->count++;
            return;
        }

        /* Buffer full — block the sender */
        RuneFiber *cur = g_sched.current;
        if (!cur || cur == g_sched.main_fiber_obj) {
            /* Called from outside a fiber — this shouldn't happen */
            return;
        }

        cur->state           = FIBER_BLOCKED;
        cur->waiting_channel = ch;
        cur->channel_data    = data;
        cur->channel_is_send = true;

        /* Add to waiting senders */
        RuneFiber **pp = &ch->waiting_senders;
        while (*pp) pp = &(*pp)->next;
        *pp = cur;
        cur->next = NULL;

        /* Yield to scheduler */
#ifdef _WIN32
        SwitchToFiber(g_sched.main_fiber);
#else
        swapcontext(&cur->ctx, &g_sched.main_ctx);
#endif

        /* We're back — check if channel closed while we waited */
        if (ch->closed) {
            fprintf(stderr, "rune panic: send on closed channel\n");
            abort();
        }
        return;
    }
}

void *channel_recv(RuneChannel *ch) {
    if (!ch) return NULL;

    while (true) {
        /* If there's a waiting sender, hand off directly */
        if (ch->waiting_senders && ch->count == 0) {
            RuneFiber *sender = ch->waiting_senders;
            ch->waiting_senders = sender->next;
            void *data = sender->channel_data;
            sender->next = NULL;
            fiber_enqueue_ready(sender);
            return data;
        }

        /* Try to get from buffer */
        if (ch->count > 0) {
            void *data = ch->buffer[ch->head];
            ch->head = (ch->head + 1) % ch->capacity;
            ch->count--;

            /* Wake a waiting sender now that there's space */
            if (ch->waiting_senders) {
                RuneFiber *sender = ch->waiting_senders;
                ch->waiting_senders = sender->next;
                /* Put the sender's data in the buffer */
                ch->buffer[ch->tail] = sender->channel_data;
                ch->tail = (ch->tail + 1) % ch->capacity;
                ch->count++;
                sender->next = NULL;
                fiber_enqueue_ready(sender);
            }

            return data;
        }

        /* Channel closed and empty */
        if (ch->closed) {
            return NULL;
        }

        /* Empty — block the receiver */
        RuneFiber *cur = g_sched.current;
        if (!cur || cur == g_sched.main_fiber_obj) {
            return NULL;
        }

        cur->state           = FIBER_BLOCKED;
        cur->waiting_channel = ch;
        cur->channel_is_send = false;

        RuneFiber **pp = &ch->waiting_receivers;
        while (*pp) pp = &(*pp)->next;
        *pp = cur;
        cur->next = NULL;

#ifdef _WIN32
        SwitchToFiber(g_sched.main_fiber);
#else
        swapcontext(&cur->ctx, &g_sched.main_ctx);
#endif

        /* We're back with data in channel_data */
        void *data = cur->channel_data;
        return data;
    }
}

bool channel_try_send(RuneChannel *ch, void *data) {
    if (!ch) return false;
    if (ch->closed) {
        fprintf(stderr, "rune panic: send on closed channel\n");
        abort();
    }

    if (ch->waiting_receivers) {
        RuneFiber *recv = ch->waiting_receivers;
        ch->waiting_receivers = recv->next;
        recv->channel_data = data;
        recv->next = NULL;
        fiber_enqueue_ready(recv);
        return true;
    }

    if (ch->count < ch->capacity) {
        ch->buffer[ch->tail] = data;
        ch->tail = (ch->tail + 1) % ch->capacity;
        ch->count++;
        return true;
    }

    return false;
}

void *channel_try_recv(RuneChannel *ch, bool *ok) {
    if (!ch) {
        if (ok) *ok = false;
        return NULL;
    }

    if (ch->waiting_senders && ch->count == 0) {
        RuneFiber *sender = ch->waiting_senders;
        ch->waiting_senders = sender->next;
        void *data = sender->channel_data;
        sender->next = NULL;
        fiber_enqueue_ready(sender);
        if (ok) *ok = true;
        return data;
    }

    if (ch->count > 0) {
        void *data = ch->buffer[ch->head];
        ch->head = (ch->head + 1) % ch->capacity;
        ch->count--;

        if (ch->waiting_senders) {
            RuneFiber *sender = ch->waiting_senders;
            ch->waiting_senders = sender->next;
            ch->buffer[ch->tail] = sender->channel_data;
            ch->tail = (ch->tail + 1) % ch->capacity;
            ch->count++;
            sender->next = NULL;
            fiber_enqueue_ready(sender);
        }
        if (ok) *ok = true;
        return data;
    }

    if (ch->closed) {
        if (ok) *ok = true;
        return NULL;
    }

    if (ok) *ok = false;
    return NULL;
}

void channel_close(RuneChannel *ch) {
    if (!ch) return;
    ch->closed = true;

    /* Wake all waiting receivers (they'll get NULL) */
    while (ch->waiting_receivers) {
        RuneFiber *r = ch->waiting_receivers;
        ch->waiting_receivers = r->next;
        r->channel_data = NULL;
        r->next = NULL;
        fiber_enqueue_ready(r);
    }

    /* Wake all waiting senders (they'll panic on re-check if closed) */
    while (ch->waiting_senders) {
        RuneFiber *s = ch->waiting_senders;
        ch->waiting_senders = s->next;
        s->next = NULL;
        fiber_enqueue_ready(s);
    }
}

bool channel_is_closed(RuneChannel *ch) {
    return ch ? ch->closed : true;
}

/*=== Mutex ===*/

void mutex_init(RuneMutex *m) {
    if (!m) return;
    m->locked = false;
    m->owner  = NULL;
}

void mutex_lock(RuneMutex *m) {
    if (!m) return;

    RuneFiber *cur = g_sched.current;

    /* Simple spin-then-yield lock since fibers are cooperative */
    while (true) {
        if (!m->locked) {
            m->locked = true;
            m->owner  = cur;
            return;
        }
        /* If we already own it, that's a problem (would deadlock) */
        if (m->owner == cur) {
            fprintf(stderr, "rune panic: mutex deadlock (re-entrant lock)\n");
            abort();
        }
        /* Yield and try again */
        fiber_yield();
    }
}

void mutex_unlock(RuneMutex *m) {
    if (!m) return;
    if (!m->locked) {
        fprintf(stderr, "rune panic: unlock of unlocked mutex\n");
        abort();
    }
    if (m->owner != g_sched.current) {
        fprintf(stderr, "rune panic: mutex unlock from non-owner\n");
        abort();
    }
    m->locked = false;
    m->owner  = NULL;
}

/*=== Cancellation ===*/

void cancel_token_init(RuneCancelToken *ct) {
    if (!ct) return;
    ct->cancelled = false;
}

void cancel_token_cancel(RuneCancelToken *ct) {
    if (!ct) return;
    ct->cancelled = true;
}

bool cancel_token_is_cancelled(RuneCancelToken *ct) {
    return ct ? ct->cancelled : false;
}

/*=== Select ===*/

int fiber_select(SelectCase *cases, int case_count, int timeout_ms) {
    if (!cases || case_count <= 0) return -1;

    RuneFiber *cur = g_sched.current;
    int64_t deadline = (timeout_ms >= 0) ? get_time_ms() + timeout_ms : INT64_MAX;

    while (true) {
        /* Check each case for immediate readiness */
        for (int i = 0; i < case_count; i++) {
            RuneChannel *ch = cases[i].ch;
            if (!ch) continue;

            if (cases[i].is_recv) {
                /* Try receive */
                bool ok = false;
                void *data = channel_try_recv(ch, &ok);
                if (ok) {
                    cases[i].send_data = data;  /* store received value */
                    cases[i].index = i;
                    return i;
                }
            } else {
                /* Try send — if there's a waiting receiver or buffer space */
                if (ch->waiting_receivers || ch->count < ch->capacity) {
                    channel_send(ch, cases[i].send_data);
                    cases[i].index = i;
                    return i;
                }
            }
        }

        /* Check timeout */
        if (timeout_ms >= 0 && get_time_ms() >= deadline) {
            return -1;
        }

        /* Register this fiber as waiting on all channels */
        for (int i = 0; i < case_count; i++) {
            RuneChannel *ch = cases[i].ch;
            if (!ch) continue;

            cur->waiting_channel = ch;
            cur->channel_data    = cases[i].send_data;
            cur->channel_is_send = !cases[i].is_recv;

            if (cases[i].is_recv) {
                /* Add to waiting receivers */
                RuneFiber **pp = &ch->waiting_receivers;
                while (*pp) pp = &(*pp)->next;
                *pp = cur;
            } else {
                /* Add to waiting senders */
                RuneFiber **pp = &ch->waiting_senders;
                while (*pp) pp = &(*pp)->next;
                *pp = cur;
            }
            /* Only register on first channel match (we can only wait on one) */
            /* For simplicity, we register on ALL channels and remove on wake */
            cur->next = NULL;
        }

        cur->state = FIBER_BLOCKED;

        /* Yield to scheduler */
#ifdef _WIN32
        SwitchToFiber(g_sched.main_fiber);
#else
        swapcontext(&cur->ctx, &g_sched.main_ctx);
#endif

        /* We're back — the channel that woke us stored the result */
        /* Remove ourselves from all channels' wait lists */
        for (int i = 0; i < case_count; i++) {
            RuneChannel *ch = cases[i].ch;
            if (!ch) continue;

            if (cases[i].is_recv) {
                RuneFiber **pp = &ch->waiting_receivers;
                while (*pp) {
                    if (*pp == cur) {
                        *pp = cur->next;
                        break;
                    }
                    pp = &(*pp)->next;
                }
            } else {
                RuneFiber **pp = &ch->waiting_senders;
                while (*pp) {
                    if (*pp == cur) {
                        *pp = cur->next;
                        break;
                    }
                    pp = &(*pp)->next;
                }
            }
        }

        /* Check which arm matched */
        for (int i = 0; i < case_count; i++) {
            if (cases[i].index == i) {
                if (cases[i].is_recv) {
                    cases[i].send_data = cur->channel_data;
                }
                return i;
            }
        }

        /* Timeout or spurious wakeup */
        if (timeout_ms >= 0 && get_time_ms() >= deadline) {
            return -1;
        }

        /* Spurious wakeup — loop and try again */
    }
}
