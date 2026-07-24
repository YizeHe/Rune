/*=== fiber.h — M:N fiber/coroutine scheduler (Rune concurrency core) ===*/

#ifndef RUNE_FIBER_H
#define RUNE_FIBER_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

/* Forward declarations */
typedef struct RuneFiber   RuneFiber;
typedef struct RuneChannel RuneChannel;

/* Fiber entry function */
typedef void (*RuneFiberFn)(void *arg);

/*=== Fiber lifecycle ===*/

/* Initialize the fiber scheduler. Must be called once before any fiber ops. */
void         fiber_init(void);

/* Spawn a new fiber. Returns immediately; the fiber runs when scheduled. */
RuneFiber   *fiber_spawn(RuneFiberFn fn, void *arg);

/* Yield the current fiber back to the scheduler. */
void         fiber_yield(void);

/* Sleep the current fiber for at least `ms` milliseconds. */
void         fiber_sleep_ms(int ms);

/* Run the scheduler loop. Returns when all fibers have completed. */
void         fiber_scheduler_run(void);

/* Return the currently executing fiber (or NULL if called from main thread). */
RuneFiber   *fiber_current(void);

/*=== Channel operations ===*/

/* Create a buffered channel. capacity=0 means unbuffered (rendezvous). */
RuneChannel *channel_create(size_t capacity);

/* Send data on a channel. Blocks if the channel is full. */
void         channel_send(RuneChannel *ch, void *data);

/* Receive data from a channel. Blocks if the channel is empty. */
void        *channel_recv(RuneChannel *ch);

/* Non-blocking send. Returns true if the send succeeded. */
bool         channel_try_send(RuneChannel *ch, void *data);

/* Non-blocking receive. Returns NULL and sets *ok=false if empty. */
void        *channel_try_recv(RuneChannel *ch, bool *ok);

/* Close the channel. Sends on a closed channel panic. Receives drain remaining. */
void         channel_close(RuneChannel *ch);

/* Returns true if the channel has been closed. */
bool         channel_is_closed(RuneChannel *ch);

/*=== Mutex ===*/

typedef struct {
    bool        locked;
    RuneFiber  *owner;
} RuneMutex;

void mutex_init(RuneMutex *m);
void mutex_lock(RuneMutex *m);
void mutex_unlock(RuneMutex *m);

/*=== Cancellation ===*/

typedef struct {
    bool cancelled;
} RuneCancelToken;

void cancel_token_init(RuneCancelToken *ct);
void cancel_token_cancel(RuneCancelToken *ct);
bool cancel_token_is_cancelled(RuneCancelToken *ct);

/*=== Select — wait on multiple channel operations ===*/

typedef struct {
    RuneChannel *ch;
    bool         is_recv;    /* true = recv, false = send */
    void        *send_data;  /* data to send (for send arm) */
    int          index;      /* filled by fiber_select: which arm matched */
} SelectCase;

/* Wait on multiple channel operations. timeout_ms < 0 means block forever.
   Returns the index of the matched case, or -1 on timeout.
   For a receive arm that matched, the received value is stored in cases[i].send_data. */
int  fiber_select(SelectCase *cases, int case_count, int timeout_ms);

#endif /* RUNE_FIBER_H */
