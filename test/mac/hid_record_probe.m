// Apple's CoreGraphics takes the records of src/evrec.c with an attached IOHIDEvent (macOS only; ci.yml)
#include <ApplicationServices/ApplicationServices.h>
#include <mach/mach_time.h>
#include <stdio.h>
#include "ws_evrec.h"
typedef const struct __IOHIDEvent *IOHIDEventRef;
extern IOHIDEventRef IOHIDEventCreateScrollEvent(CFAllocatorRef, uint64_t, double, double, double, uint32_t);
extern CFDataRef IOHIDEventCreateData(CFAllocatorRef, IOHIDEventRef);
extern IOHIDEventRef CGEventCopyIOHIDEvent(CGEventRef);
extern uint32_t IOHIDEventGetType(IOHIDEventRef);
extern double IOHIDEventGetFloatValue(IOHIDEventRef, uint32_t);
static void check(const char *name, uint8_t *rec, size_t n, IOHIDEventRef h)
{
	CFDataRef hd = IOHIDEventCreateData(NULL, h);
	n = ws_evrec_attach_hid(rec, n, 1024, CFDataGetBytePtr(hd), CFDataGetLength(hd));
	CFDataRef d = CFDataCreate(NULL, rec, n);
	CGEventRef e = CGEventCreateFromData(NULL, d);
	if (!e) { printf("%s: refused (%zu bytes)\n", name, n); return; }
	IOHIDEventRef got = CGEventCopyIOHIDEvent(e);
	printf("%s: type %d phase %lld momentum %lld dy %lld hid %s type %u y %.2f\n", name, (int)CGEventGetType(e), CGEventGetIntegerValueField(e, 99),
	    CGEventGetIntegerValueField(e, 123), CGEventGetIntegerValueField(e, 96), got ? "yes" : "NO", got ? IOHIDEventGetType(got) : 0, got ? IOHIDEventGetFloatValue(got, 6 << 16 | 1) : 0);
}
int main(void)
{
	uint8_t rec[1024];
	uint64_t ts = mach_absolute_time();
	size_t n = ws_evrec_make_scroll(rec, sizeof rec, 100, 100, 0, 0, -20, 1, ts);
	ws_evrec_set_scroll_phase(rec, n, 2, 0);
	check("scroll", rec, n, IOHIDEventCreateScrollEvent(NULL, ts, 0, 2, 0, 0));
	n = ws_evrec_make_gesture(rec, sizeof rec, 100, 100, 0, 8, 2, 0.25f, ts);
	check("zoom", rec, n, IOHIDEventCreateScrollEvent(NULL, ts, 0, 0, 0, 0));
	return 0;
}
