/* Linux 7.0 SNOC uses guarded bottom-half locks and initially masked IRQs. */
#pragma once
#include <linux/spinlock.h>
#include <linux/delay.h>

DEFINE_LOCK_GUARD_1(spinlock_bh, spinlock_t,
    spin_lock_bh(_T->lock),
    spin_unlock_bh(_T->lock))

#define IRQF_NO_AUTOEN (1UL << 19)
struct net_device;
void netif_threaded_enable(struct net_device *netdev);
