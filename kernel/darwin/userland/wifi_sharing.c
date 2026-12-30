/* WiFiSettingsKit (24B119) asks about nearby password sharing synchronously
 * on each layout of the password sheet. With no Bluetooth controller, return
 * Sharing's own timeout result immediately. The sheet handles manual entry. */
#include <fcntl.h>
#include <objc/runtime.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

typedef unsigned int (*availability_fn)(id, SEL);
static availability_fn original_availability;
static atomic_bool installed, reported;

static unsigned int
sharing_availability(id self, SEL sel)
{
	int state;
	size_t size = sizeof(state);

	/* bt_wcn6750.c: 0 off, -1 failed, 3 identified only. Forward other states. */
	if (sysctlbyname("kern.darwin.bt_state", &state, &size, NULL, 0) != 0 || size != sizeof(state) ||
	    (state != 0 && state != -1 && state != 3)) {
		return original_availability(self, sel);
	}
	if (!atomic_exchange(&reported, true)) {
		int fd = open("/dev/console", O_WRONLY | O_NOCTTY);
		if (fd >= 0) {
			dprintf(fd, "darwin: Preferences: nearby Wi-Fi sharing unavailable (bt_state %d)\n", state);
			close(fd);
		}
	}
	return 1;    /* +[SFPasswordSharingService passwordSharingAvailability] timeout on 24B119 */
}

/* As in cb_barrier.c, the framework can arrive after the constructor. */
static void
sharing_image_added(const struct mach_header *header)
{
	(void)header;
	if (atomic_load(&installed)) return;
	Class cls = objc_getClass("SFPasswordSharingService");
	if (cls == Nil) return;
	SEL sel = sel_registerName("passwordSharingAvailability");
	Method method = class_getClassMethod(cls, sel);
	if (method == NULL || method == class_getClassMethod(class_getSuperclass(cls), sel)) return;
	const char *types = method_getTypeEncoding(method);
	if (types == NULL || strcmp(types, "I16@0:8") != 0 || atomic_exchange(&installed, true)) return;
	original_availability = (availability_fn)method_getImplementation(method);
	method_setImplementation(method, (IMP)sharing_availability);
}

__attribute__((constructor))
static void
sharing_init(void)
{
	char board[32] = "";
	size_t size = sizeof(board);

	if (strcmp(getprogname(), "Preferences") != 0 ||
	    sysctlbyname("hw.board.name", board, &size, NULL, 0) != 0 ||
	    size != sizeof("m1971") || memcmp(board, "m1971", sizeof("m1971")) != 0) return;
	sharing_image_added(NULL);
	if (!atomic_load(&installed)) objc_addLoadImageFunc(sharing_image_added);
}
