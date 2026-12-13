// Modified 2026-10-24: SleepProbe5 experimental sleep/diagnostic build.
//
//  MtkHalService.cpp
//  SimpleMtkWlan
//
//  Created by laobamac (王孝慈) on 2026/3/18.
//  Copyright © 2026 laobamac (王孝慈). All rights reserved.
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

#include "MtkHalService.hpp"

#define super OSObject
OSDefineMetaClassAndAbstractStructors(MtkHalService, OSObject)

bool MtkHalService::
initWithController(IOEthernetController *controller, IOWorkLoop *workloop, IOCommandGate *commandGate)
{
    if (!controller || !workloop || !commandGate) return false;
    this->controller = controller;
    this->controller->retain();
    this->mainWorkLoop = workloop;
    this->mainWorkLoop->retain();
    this->mainCommandGate = commandGate;
    this->mainCommandGate->retain();
    this->inner_attr = lck_attr_alloc_init();
    this->inner_gp_attr = lck_grp_attr_alloc_init();
    if (!this->inner_attr || !this->inner_gp_attr) return false;
    this->inner_gp = lck_grp_alloc_init("simplemtkwlan_tsleep", this->inner_gp_attr);
    if (!this->inner_gp) return false;
    this->inner_lock = lck_mtx_alloc_init(this->inner_gp, this->inner_attr);
    return this->inner_lock != nullptr;
}

IOEthernetController *MtkHalService::
getController()
{
    return this->controller;
}

IOCommandGate *MtkHalService::
getMainCommandGate()
{
    return this->mainCommandGate;
}

IOWorkLoop *MtkHalService::
getMainWorkLoop()
{
    return this->mainWorkLoop;
}

void MtkHalService::
wakeupOn(void *ident)
{
//    XYLog("%s\n", __FUNCTION__);
    wakeup(ident);
}

int MtkHalService::
tsleep_nsec(void *ident, int priority, const char *wmesg, uint64_t timo)
{
//    XYLog("%s %s\n", __FUNCTION__, wmesg);
    struct timespec ts;
    int err;

    /*
     * Called inside the workloop gate (e.g. the native layer restarting
     * the HAL to apply a private address), msleep() would keep the gate
     * and the interrupt event source that delivers the MCU reply could not
     * run, so every command timed out. Sleep on the command gate instead,
     * which releases it while waiting (the AirportItlwm HALs do the same).
     * wakeupOn()'s wakeup() wakes either kind of sleeper on the same ident.
     */
    if (this->mainWorkLoop && this->mainCommandGate &&
        this->mainWorkLoop->inGate()) {
        IOReturn r;
        if (timo) {
            AbsoluteTime deadline;
            clock_interval_to_deadline(timo, kNanosecondScale, &deadline);
            r = this->mainCommandGate->commandSleep(ident, deadline,
                THREAD_INTERRUPTIBLE);
        } else {
            r = this->mainCommandGate->commandSleep(ident,
                THREAD_INTERRUPTIBLE);
        }
        if (r == THREAD_AWAKENED)
            return 0;
        return r == THREAD_TIMED_OUT ? EWOULDBLOCK : EINTR;
    }

    memset(&ts, 0, sizeof(struct timespec));
    ts.tv_sec = timo / 1000000000ULL;
    ts.tv_nsec = timo % 1000000000ULL;
    lck_mtx_lock(this->inner_lock);
    err = msleep(ident, this->inner_lock, priority, wmesg, &ts);
    lck_mtx_unlock(this->inner_lock);
    return err;
}

void MtkHalService::unbindController()
{
    IOEthernetController *c = controller;
    IOWorkLoop *w = mainWorkLoop;
    IOCommandGate *g = mainCommandGate;
    controller = nullptr;
    mainWorkLoop = nullptr;
    mainCommandGate = nullptr;
    if (g) g->release();
    if (w) w->release();
    if (c) c->release();
}

void MtkHalService::free()
{
    unbindController();
    if (inner_lock) lck_mtx_free(inner_lock, inner_gp);
    if (inner_gp) lck_grp_free(inner_gp);
    if (inner_gp_attr) lck_grp_attr_free(inner_gp_attr);
    if (inner_attr) lck_attr_free(inner_attr);
    inner_lock = nullptr;
    inner_gp = nullptr;
    inner_gp_attr = nullptr;
    inner_attr = nullptr;
    this->controller = NULL;
    super::free();
}
