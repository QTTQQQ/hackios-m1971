#ifndef _LX_PRINTK_REDIRECT_H
#define _LX_PRINTK_REDIRECT_H
#include <linux/kernel.h>
#include <stdarg.h>
#ifdef printk
#undef printk
#endif
void lx_printk_log(const char *fmt, ...);
#define printk(...) lx_printk_log(__VA_ARGS__)
#endif
