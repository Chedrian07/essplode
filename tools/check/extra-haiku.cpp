// SPDX-License-Identifier: GPL-3.0-only
// The part of extra-guest.sh that needs Haiku's API: show | setimg | setfiles PATH... | dragwin PATH
#include <Application.h>
#include <Bitmap.h>
#include <Clipboard.h>
#include <Entry.h>
#include <Node.h>
#include <Path.h>
#include <View.h>
#include <Window.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static entry_ref dragged;

struct DragView : BView {
    DragView(BRect r) : BView(r, "drag", B_FOLLOW_ALL, B_WILL_DRAW) { SetViewColor(220, 120, 40); }
    void MouseDown(BPoint) override
    {
        BMessage m(B_SIMPLE_DATA);
        m.AddRef("refs", &dragged);
        DragMessage(&m, BRect(0, 0, 31, 31));
    }
};

int main(int argc, char** argv)
{
    BApplication app("application/x-vnd.sf-extra-test");
    const char* step = argc > 1 ? argv[1] : "";
    if (!strcmp(step, "dragwin") && argc > 2) {
        get_ref_for_path(argv[2], &dragged);
        BWindow* w = new BWindow(BRect(400, 250, 600, 450), "drag", B_TITLED_WINDOW, 0);
        w->AddChild(new DragView(w->Bounds()));
        w->Show();
        sleep(25);
        return 0;
    }
    if (!be_clipboard->Lock())
        return 1;
    if (!strcmp(step, "show")) {
        BMessage* c = be_clipboard->Data();
        const void* d;
        ssize_t n;
        if (c->FindData("text/plain", B_MIME_TYPE, &d, &n) == B_OK)
            printf("text %.*s\n", (int)n, (const char*)d);
        BMessage a;
        if (c->FindMessage("image/bitmap", &a) == B_OK) {
            BBitmap b(&a);
            const uint8* p = (const uint8*)b.Bits() + 5 * b.BytesPerRow() + 20;
            printf("image %dx%d\n", b.Bounds().IntegerWidth() + 1, b.Bounds().IntegerHeight() + 1);
            printf("pixel %d %d %d\n", p[2], p[1], p[0]); // B_RGB32
        }
        char* name;
        type_code t;
        entry_ref r;
        for (int32 i = 0; c->GetInfo(B_REF_TYPE, i, &name, &t) == B_OK; i++)
            if (c->FindRef(name, &r) == B_OK)
                printf("path %s\n", BPath(&r).Path());
    } else {
        be_clipboard->Clear();
        BMessage* c = be_clipboard->Data();
        if (!strcmp(step, "setimg")) {
            BBitmap b(BRect(0, 0, 319, 199), B_RGB32);
            uint8* p = (uint8*)b.Bits();
            for (int32 i = 0; i + 3 < b.BitsLength(); i += 4)
                p[i] = 220, p[i + 1] = 160, p[i + 2] = 40, p[i + 3] = 255;
            BMessage a;
            b.Archive(&a);
            c->AddMessage("image/bitmap", &a);
        } else
            for (int i = 2; i < argc; i++) { // as Tracker does it
                BEntry e(argv[i]);
                entry_ref r;
                node_ref n;
                char key[64];
                e.GetRef(&r);
                e.GetNodeRef(&n);
                snprintf(key, sizeof key, "r%d_%lld", (int)n.device, (long long)n.node);
                c->AddRef(key, &r);
                key[0] = 'm';
                c->AddInt32(key, 'Tcsl');
            }
        be_clipboard->Commit();
    }
    be_clipboard->Unlock();
    return 0;
}
