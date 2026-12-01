/* layerorder: a window with layers whose contents are CGImages of ONE colour (red 255, green 95, blue 87: the close button of a Mac) in the byte orders AppKit uses: the compositor must show the
 * same colour for all.  From left to right: RGBA (premultiplied last), BGRA (premultiplied first, 32 little), ARGB (premultiplied first, default order), RGBA of a half float context.  Same
 * picture on a Mac:  clang -framework Cocoa -framework QuartzCore layerorder.m -o layerorder */
#import <Foundation/Foundation.h>
#import <objc/message.h>
#import <ApplicationServices/ApplicationServices.h>
#include <dlfcn.h>

#define MSG(ret, ...) ((ret (*)(__VA_ARGS__))objc_msgSend)
#define CLS(n) NSClassFromString(@n)
#define SEL_(n) sel_registerName(n)

static CGImageRef image(uint32_t info, size_t bits)
{
	CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
	CGContextRef c = CGBitmapContextCreate(NULL, 64, 64, bits, 0, cs, info);
	CGFloat comp[4] = { 1.0, 95 / 255.0, 87 / 255.0, 1.0 };
	CGColorRef col = CGColorCreate(cs, comp);
	if (c == NULL) { fprintf(stderr, "layerorder: no context for info %#x bits %zu\n", info, bits); return NULL; }
	CGContextSetFillColorWithColor(c, col);
	CGContextFillRect(c, CGRectMake(0, 0, 64, 64));
	CGImageRef i = CGBitmapContextCreateImage(c);
	CGContextRelease(c);
	return i;
}

int main(void)
{
	@autoreleasepool {
		if (!CLS("NSApplication")) dlopen("/System/Library/Frameworks/AppKit.framework/AppKit", RTLD_LAZY | RTLD_GLOBAL);
		id app = MSG(id, Class, SEL)(CLS("NSApplication"), SEL_("sharedApplication"));
		MSG(BOOL, id, SEL, long)(app, SEL_("setActivationPolicy:"), 1);
		id win = MSG(id, id, SEL, CGRect, unsigned long, unsigned long, BOOL)([CLS("NSWindow") alloc], SEL_("initWithContentRect:styleMask:backing:defer:"), CGRectMake(200, 400, 360, 104), 0, 2, NO);
		MSG(void, id, SEL, long)(win, SEL_("setLevel:"), 8);
		id view = MSG(id, id, SEL, CGRect)([CLS("NSView") alloc], SEL_("initWithFrame:"), CGRectMake(0, 0, 360, 104));
		MSG(void, id, SEL, BOOL)(view, SEL_("setWantsLayer:"), YES);
		MSG(void, id, SEL, id)(win, SEL_("setContentView:"), view);
		id root = MSG(id, id, SEL)(view, SEL_("layer"));
		struct { uint32_t info; size_t bits; } kind[4] = {
			{ kCGImageAlphaPremultipliedLast, 8 },
			{ kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little, 8 },
			{ kCGImageAlphaPremultipliedFirst, 8 },
			{ kCGImageAlphaPremultipliedLast | kCGBitmapFloatComponents | kCGBitmapByteOrder16Little, 16 },
		};
		for (int i = 0; i < 4; i++) {
			id l = MSG(id, Class, SEL)(CLS("CALayer"), SEL_("layer"));
			MSG(void, id, SEL, CGRect)(l, SEL_("setFrame:"), CGRectMake(16 + 88 * i, 20, 64, 64));
			CGImageRef im = image(kind[i].info, kind[i].bits);
			MSG(void, id, SEL, id)(l, SEL_("setContents:"), (__bridge id)im);
			MSG(void, id, SEL, id)(root, SEL_("addSublayer:"), l);
		}
		MSG(void, id, SEL)(win, SEL_("orderFrontRegardless"));
		MSG(void, id, SEL)(app, SEL_("run"));
	}
	return 0;
}
