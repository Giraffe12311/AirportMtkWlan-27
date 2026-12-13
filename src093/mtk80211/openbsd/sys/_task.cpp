// Modified 2026-10-24: SleepProbe5 experimental sleep/diagnostic build.
//
//  _task.cpp
//  SimpleMtkWlan
//
//  Created by laobamac (王孝慈) on 2026/4/15.
//  Copyright © 2026 laobamac (王孝慈). All rights reserved.
//

//
//  _task.cpp
//  SimpleMtkWlan
//
//  Created by qcwap on 2020/3/1.
//  Copyright © 2020 钟先耀. All rights reserved.
//

/*
* Copyright (C) 2020  钟先耀
*
* This program is free software; you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation; either version 2 of the License, or
* (at your option) any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
* GNU General Public License for more details.
*/

#include <sys/_task.h>
#include <IOKit/IOLib.h>
#include <kern/thread_call.h>

/*
 * Diagnostic log.  Plain printf() only reaches kprintf, which macOS 27 no
 * longer exposes (no dmesg, empty "log show"), so route through smtw_log(),
 * whose copy is published as the PCI nub property readable with ioreg.
 */
extern "C" void smtw_log(const char *fmt, ...);
#define tqlog(...) smtw_log("SimpleMtkWlan-taskq: " __VA_ARGS__)

/* The HAL owns each queue. Quiesce before destroying callback arguments.
 * No producer may use a queue after taskq_destroy().
 */
struct taskq {
    IORecursiveLock *lock;
    thread_call_t call;
    struct task_list work;
    bool stopping;
};
static struct taskq system_queue;
struct taskq *const systq = &system_queue;

static void taskq_run(thread_call_param_t arg, thread_call_param_t)
{
    struct taskq *q = (struct taskq *)arg;
    for (;;) {
        IORecursiveLockLock(q->lock);
        struct task *item = TAILQ_FIRST(&q->work);
        if (q->stopping || item == NULL) {
            IORecursiveLockUnlock(q->lock);
            return;
        }
        TAILQ_REMOVE(&q->work, item, t_entry);
        item->t_flags &= ~TASK_ONQUEUE;
        struct task work = *item;
        IORecursiveLockUnlock(q->lock);
        work.t_func(work.t_arg);
    }
}

static bool taskq_setup(struct taskq *q)
{
    q->lock = IORecursiveLockAlloc();
    if (!q->lock) {
        /* Early-boot lock allocation on 27 can come up empty once; retry. */
        tqlog("lock alloc failed, retrying\n");
        IOSleep(10);
        q->lock = IORecursiveLockAlloc();
    }
    tqlog("setup lock=%p\n", q->lock);
    if (!q->lock) return false;
    TAILQ_INIT(&q->work);
    q->stopping = false;
    q->call = thread_call_allocate_with_options(taskq_run, q,
        THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_OPTIONS_ONCE);
    tqlog("setup call(opts)=%p\n", q->call);
    if (!q->call) {
        /* 27 may refuse the options variant; try the plain allocators. */
        q->call = thread_call_allocate_with_priority(taskq_run, q,
            THREAD_CALL_PRIORITY_KERNEL_HIGH);
        tqlog("setup call(prio)=%p\n", q->call);
    }
    if (!q->call) {
        q->call = thread_call_allocate(taskq_run, q);
        tqlog("setup call(basic)=%p\n", q->call);
    }
    if (!q->call) {
        /* No thread call at all: keep the queue but run tasks on the
         * caller (see task_add) so bring-up can continue. */
        tqlog("setup no thread_call, falling back to inline tasks\n");
    }
    return true;
}

bool taskq_init(void)
{
    /* Attach may be retried; a live queue is reused, never recreated. */
    if (systq->lock != NULL) {
        tqlog("init queue already live, reusing\n");
        return true;
    }
    tqlog("init begin\n");
    return taskq_setup(systq);
}

struct taskq *taskq_create(const char *, unsigned int nthreads, int, unsigned int)
{
    if (nthreads != 1) return NULL;
    struct taskq *q = (struct taskq *)IOMalloc(sizeof(*q));
    if (!q) return NULL;
    bzero(q, sizeof(*q));
    if (!taskq_setup(q)) { IOFree(q, sizeof(*q)); return NULL; }
    return q;
}

void taskq_quiesce(struct taskq *q)
{
    if (!q || !q->lock) return;
    IORecursiveLockLock(q->lock);
    q->stopping = true;
    struct task *item;
    while ((item = TAILQ_FIRST(&q->work)) != NULL) {
        TAILQ_REMOVE(&q->work, item, t_entry);
        item->t_flags &= ~TASK_ONQUEUE;
    }
    IORecursiveLockUnlock(q->lock);
    /* task_add and resubmission are now rejected under the same lock. */
    thread_call_cancel(q->call);  /* 诊断构建：wait 版不导出 */
}

void taskq_destroy(struct taskq *q)
{
    if (!q || !q->lock) return;
    taskq_quiesce(q);
    thread_call_free(q->call);
    q->call = NULL;
    IORecursiveLockFree(q->lock);
    q->lock = NULL;
    if (q != systq) IOFree(q, sizeof(*q));
}

// Only the power-management thread may resume a fully drained live queue.
void taskq_resume(struct taskq *q)
{
    if (!q || !q->lock) return;
    IORecursiveLockLock(q->lock);
    q->stopping = false;
    IORecursiveLockUnlock(q->lock);
}

void task_set(struct task *t, void (*fn)(void *), void *arg, const char *name)
{
    t->t_func = fn;
    t->t_arg = arg;
    t->t_flags = 0;
    strlcpy(t->name, name, sizeof(t->name));
}

int task_add(struct taskq *q, struct task *t)
{
    bool run_inline = false;

    if (!q || !q->lock) return 0;
    IORecursiveLockLock(q->lock);
    if (q->stopping || (t->t_flags & TASK_ONQUEUE)) {
        IORecursiveLockUnlock(q->lock);
        return 0;
    }
    t->t_flags |= TASK_ONQUEUE;
    if (q->call == NULL) {
        /* Degraded mode (no thread call): run on the caller instead of
         * dropping the work, so the driver still makes progress. */
        run_inline = true;
    } else {
        TAILQ_INSERT_TAIL(&q->work, t, t_entry);
        /* Submit while locked, so shutdown cannot miss a late submission. */
        thread_call_enter(q->call);
    }
    IORecursiveLockUnlock(q->lock);
    if (run_inline) {
        struct task work = *t;
        t->t_flags &= ~TASK_ONQUEUE;
        work.t_func(work.t_arg);
    }
    return 1;
}

int task_del(struct taskq *q, struct task *t)
{
    if (!q || !q->lock) return 0;
    IORecursiveLockLock(q->lock);
    /* Validate membership rather than trusting a flag from another queue. */
    struct task *item;
    TAILQ_FOREACH(item, &q->work, t_entry) {
        if (item == t) {
            TAILQ_REMOVE(&q->work, t, t_entry);
            t->t_flags &= ~TASK_ONQUEUE;
            IORecursiveLockUnlock(q->lock);
            return 1;
        }
    }
    IORecursiveLockUnlock(q->lock);
    return 0;
}
