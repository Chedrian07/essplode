// SPDX-License-Identifier: GPL-3.0-only
// The Mac's game controllers, read with the GameController framework and handed to the virtual ones in xhci.c. macOS keeps the
// real ones, so this needs no permission and works over Bluetooth too.
#import <Foundation/Foundation.h>
#import <GameController/GameController.h>
#include "pads.h"
#include "pc.h"
#include "usb.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static PadPlace places[XHCI_PADS]; // this and the rest on queue
static NSMutableSet<GCController *> *known; // keeps every id in places alive
static dispatch_queue_t queue;
static int active = 1;

static short stick(float v) { return v <= -1 ? -32768 : v >= 1 ? 32767 : (short)(v * 32767); }
static XhciPad state_of(GCExtendedGamepad *g) {
    struct { GCControllerButtonInput *b; int bit; } map[] = {
        {g.dpad.up, PAD_UP}, {g.dpad.down, PAD_DOWN}, {g.dpad.left, PAD_LEFT}, {g.dpad.right, PAD_RIGHT},
        {g.buttonMenu, PAD_START}, {g.buttonOptions, PAD_BACK}, {g.buttonHome, PAD_GUIDE},
        {g.leftThumbstickButton, PAD_L3}, {g.rightThumbstickButton, PAD_R3}, {g.leftShoulder, PAD_LB}, {g.rightShoulder, PAD_RB},
        {g.buttonA, PAD_A}, {g.buttonB, PAD_B}, {g.buttonX, PAD_X}, {g.buttonY, PAD_Y}};
    XhciPad s = {0};
    for (size_t i = 0; i < sizeof map / sizeof *map; i++)
        if (map[i].b.pressed) s.buttons |= map[i].bit;
    s.lt = g.leftTrigger.value * 255 + 0.5f, s.rt = g.rightTrigger.value * 255 + 0.5f;
    s.lx = stick(g.leftThumbstick.xAxis.value), s.ly = stick(g.leftThumbstick.yAxis.value);
    s.rx = stick(g.rightThumbstick.xAxis.value), s.ry = stick(g.rightThumbstick.yAxis.value);
    return s;
}
static int held(const XhciPad *s) {
    enum { FAR = 12000 };
    return s->buttons || s->lt > 60 || s->rt > 60 || abs(s->lx) > FAR || abs(s->ly) > FAR || abs(s->rx) > FAR || abs(s->ry) > FAR;
}
static void changed(GCController *c) {
    if (!active || ![known containsObject:c]) return;
    const void *id = (__bridge const void *)c;
    XhciPad s = state_of(c.extendedGamepad);
    int was = pads_find(places, id);
    int i = pads_input(places, id, (int)c.productCategory.hash, held(&s), clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000);
    if (i < 0) return;
    if (was < 0) fprintf(stderr, "pad: %s is controller %d\n", c.vendorName.UTF8String ?: "a controller", i + 1);
    xhci_pad(i, 1, &s);
    pc_kick();
}
static void added(GCController *c) {
    if (!c.extendedGamepad) return; // a remote, or a single Joy-Con
    c.handlerQueue = queue;
    c.extendedGamepad.buttonHome.preferredSystemGestureState = GCSystemGestureStateDisabled; // the guest's, while we are in front
    __weak GCController *w = c;
    c.extendedGamepad.valueChangedHandler = ^(GCExtendedGamepad *g, GCControllerElement *e) {
        (void)g, (void)e;
        GCController *s = w;
        if (s) changed(s);
    };
    dispatch_async(queue, ^{
        [known addObject:c];
        int i = pads_add(places, (__bridge const void *)c, (int)c.productCategory.hash);
        if (i < 0) return;
        fprintf(stderr, "pad: %s is controller %d\n", c.vendorName.UTF8String ?: "a controller", i + 1);
        xhci_pad(i, 1, NULL);
        pc_kick();
    });
}
static void removed(GCController *c) {
    dispatch_async(queue, ^{
        int i = pads_find(places, (__bridge const void *)c);
        pads_remove(places, (__bridge const void *)c);
        [known removeObject:c];
        if (i < 0) return;
        fprintf(stderr, "pad: controller %d is gone\n", i + 1);
        xhci_pad(i, 0, NULL);
        pc_kick();
    });
}
void pads_start(void) {
    if (!usb_pads_enabled()) return;
    queue = dispatch_queue_create("pads", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
    known = [NSMutableSet set];
    NSNotificationCenter *nc = NSNotificationCenter.defaultCenter;
    [nc addObserverForName:GCControllerDidConnectNotification object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *n) { added(n.object); }];
    [nc addObserverForName:GCControllerDidDisconnectNotification object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *n) { removed(n.object); }];
    for (GCController *c in GCController.controllers) added(c); // usually none yet: they are announced once the app runs
}
void pads_active(int on) {
    if (!queue) return;
    dispatch_async(queue, ^{
        active = on;
        for (int i = 0; i < XHCI_PADS; i++)
            if (places[i].id) {
                XhciPad s = {0};
                if (on) s = state_of(((__bridge GCController *)places[i].id).extendedGamepad);
                places[i].held = held(&s); // let go of behind our back, perhaps
                xhci_pad(i, 1, &s);
            }
        pc_kick();
    });
}
void pads_control(const char *a) { // for tests: a controller without a real one
    static const struct { const char *name; int bit; } names[] = {
        {"up", PAD_UP}, {"down", PAD_DOWN}, {"left", PAD_LEFT}, {"right", PAD_RIGHT}, {"start", PAD_START}, {"back", PAD_BACK},
        {"l3", PAD_L3}, {"r3", PAD_R3}, {"lb", PAD_LB}, {"rb", PAD_RB}, {"guide", PAD_GUIDE}, {"a", PAD_A}, {"b", PAD_B}, {"x", PAD_X}, {"y", PAD_Y}};
    char buttons[128] = "";
    int i = 0, v[6] = {0}, n = sscanf(a, "%d %127s %d %d %d %d %d %d", &i, buttons, v, v + 1, v + 2, v + 3, v + 4, v + 5);
    if (!usb_pads_enabled()) { fprintf(stderr, "pad: no USB controller (XHCI=1 or UHCI=1)\n"); return; }
    if (n < 2 || i < 1 || i > XHCI_PADS) goto usage;
    if (!strcmp(buttons, "off")) xhci_pad(i - 1, 0, NULL);
    else {
        XhciPad s = {.lx = v[0], .ly = v[1], .rx = v[2], .ry = v[3], .lt = v[4], .rt = v[5]};
        for (char *save, *t = strtok_r(buttons, "+", &save); t; t = strtok_r(NULL, "+", &save)) {
            size_t k = 0;
            while (k < sizeof names / sizeof *names && strcmp(names[k].name, t)) k++;
            if (k < sizeof names / sizeof *names) s.buttons |= names[k].bit;
            else if (strcmp(t, "none")) goto usage;
        }
        xhci_pad(i - 1, 1, &s);
    }
    pc_kick();
    usleep(100000);
    fprintf(stderr, "pad: controller %d %s\n", i, xhci_pad_ready(i - 1) ? "in use by the guest" : "not in use by the guest");
    return;
usage:
    fprintf(stderr, "pad: usage: pad 1-4 off | pad 1-4 none|a+b+x+y+lb+rb+l3+r3+up+down+left+right+start+back+guide [LX LY RX RY LT RT]\n");
}
