// SPDX-License-Identifier: GPL-3.0-only
// Superfast / Essplode guest agent for Haiku (64-bit).
// Talks the COM2 guest-tools framing protocol (src/guest.h) on /dev/ports/pc_serial1.
//
// Supported:
// - Bidirectional UTF-8 text clipboard via BClipboard (GUEST_TYPE_CLIP = 1,
//   GUEST_TYPE_CLIPCHG = 18 when the Haiku clipboard becomes empty or non-text).
// - Images both ways: a PNG to the Mac (GUEST_TYPE_CLIPIMG = 11), and from the Mac one fetched over
//   HTTP (GUEST_TYPE_IMGSHARE = 17), as the "image/bitmap" that Haiku's programs use.
// - Copied files both ways, as Tracker's Copy and Paste keep them: from the Mac (GUEST_TYPE_CLIPFILES
//   = 12) into a cache folder first, to the Mac (GUEST_TYPE_FILES = 13) as soon as they are copied.
// - Display resize (GUEST_TYPE_SIZE = 10) with the virtio_gpu driver (VGPU=1): the desktop
//   takes the window's size. The UEFI framebuffer driver has one fixed mode, so there the
//   agent never asks for sizes.
// - Files dropped on the window (GUEST_TYPE_DROP = 2) go to the Tracker folder under the pointer,
//   else the Desktop; files dragged out of the window (GUEST_TYPE_DRAG = 14) go to the Mac.
//   The contents move over HTTP (sfdrop.h).
//
// Intentionally omitted:
// - Every 3 s it sends GUEST_TYPE_ALIVE (20), so the host knows the tools run without
//   giving them the pointer.
// - Pointer placement (GUEST_TYPE_POS): with XHCI=1, Haiku's inbox USB HID tablet
//   already provides accurate absolute pointer placement with no capture.
// - Shared folder mount (GUEST_TYPE_SHARE): Haiku R1~beta6 has no built-in WebDAV
//   filesystem client (see README.md for options).

#include <Application.h>
#include <Bitmap.h>
#include <BitmapStream.h>
#include <Clipboard.h>
#include <DataIO.h>
#include <Directory.h>
#include <Entry.h>
#include <FindDirectory.h>
#include <InterfaceDefs.h>
#include <MediaRoster.h>
#include <Message.h>
#include <MessageRunner.h>
#include <Messenger.h>
#include <Mime.h>
#include <Notification.h>
#include <OS.h>
#include <Path.h>
#include <Roster.h>
#include <Screen.h>
#include <TimeSource.h>
#include <TranslationUtils.h>
#include <TranslatorFormats.h>
#include <TranslatorRoster.h>
#include <View.h>
#include <Window.h>

#include <dirent.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include <condition_variable>
#include <deque>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <vector>

#include "sfdrop.h"

// The window list, as Deskbar reads it. libbe exports these, but their header (WindowInfo.h) is private.
struct client_window_info {
    team_id team;
    int32 server_token, thread, client_token, client_port;
    uint32 workspaces;
    int32 layer; // 0 hidden, 1 on another workspace, 2 the Desktop, 3 normal, 4 floating or modal
    uint32 feel, flags;
    int32 left, top, right, bottom; // without the border and tab
    int32 show_hide_level;
    bool is_mini;
    float tab_height, border_size;
    char name[0];
} _PACKED;
client_window_info* get_window_info(int32 token);
namespace BPrivate {
status_t get_window_order(int32 workspace, int32** _tokens, int32* _count); // front to back
}

namespace {

static const uint8_t kTypeClip = 1;
static const uint8_t kTypeDrop = 2;    // "x y\nbatch\nnames": files dropped on the window, at 0..65535 across it
static const uint8_t kTypeDone = 3;    // the batch is copied, the Mac can delete it
static const uint8_t kTypeSize = 10; // "R" each second asks for the window's size; the answer is "width height"
static const uint8_t kTypeDrag = 14;   // from the host an id (a held drag left the window) or nothing (it came back);
                                       // the answer is the id and the names
static const uint8_t kTypeReady = 15, kTypeFailed = 16; // the id: its files are all on the Mac, or will not be
static const uint8_t kTypeShare = 4;    // asked once: the host then says with kTypeFiles whether files may be copied
static const uint8_t kTypeClipImg = 11;
static const uint8_t kTypeClipFiles = 12; // "batch\nnames": files copied on the Mac
static const uint8_t kTypeFiles = 13;   // from the host "1" or "0"; to it "id\nnames", all uploaded
static const uint8_t kTypeImgShare = 17; // empty: images can be fetched; from the host "batch\nimage.png"
static const uint8_t kTypeClipChg = 18;
static const uint8_t kTypeAlive = 20; // GUEST_TYPE_ALIVE: the tools run, without pointer placement
static const size_t kClipLimit = 1u << 20; // 1 MiB, matches GUEST_CLIP_MAX in src/guest.h
static const size_t kImageLimit = 32u << 20; // GUEST_CLIPIMG_MAX
static const size_t kTxLimit = kImageLimit + 2u * kClipLimit + 4096;
static const uint32_t kMsgHostClip = 'SFcp';
static const uint32_t kMsgRun = 'SFrn'; // "job", a std::function<void()>* to run on the main thread
static const uint32_t kMsgHostSize = 'SFsz';
static const uint32_t kMsgHostDrag = 'SFdg'; // "id"
static const uint32_t kMsgDragged = 'SFdr';  // "refs", from an edge strip
static const uint32_t kMsgDragTick = 'SFdt';
static const char* kTrackerSignature = "application/x-vnd.Be-TRAK";
static const int32 kTrackerCopy = 'Tcsl'; // what Tracker's Paste does with a file on the clipboard
// Haiku's virtio_gpu driver gives every mode the same 3240x2160 framebuffer and checks nothing.
static const int kMaxWidth = 3240, kMaxHeight = 2160;
static const char* kAppSignature = "application/x-vnd.Superfast-sfagent";
static const char* kDefaultDevice = "/dev/ports/pc_serial1";

static volatile sig_atomic_t gStop = 0;
static int gWakePipe[2] = {-1, -1};

static void
WakeSerial()
{
    int fd = gWakePipe[1];
    if (fd >= 0) {
        char b = 1;
        ssize_t r;
        do {
            r = write(fd, &b, 1);
        } while (r < 0 && errno == EINTR);
        (void)r;
    }
}

static void
HandleSignal(int)
{
    gStop = 1;
    WakeSerial();
}

static void
DrainPipe(int fd)
{
    char buf[128];
    while (read(fd, buf, sizeof(buf)) > 0) {
    }
}

static bool
SetNonBlockCloExec(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
        return false;
    int fdFlags = fcntl(fd, F_GETFD, 0);
    if (fdFlags >= 0)
        fcntl(fd, F_SETFD, fdFlags | FD_CLOEXEC);
    return true;
}

static int
OpenSerial(const char* path, bool verbose)
{
    int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        if (verbose)
            fprintf(stderr, "sfagent: open %s: %s\n", path, strerror(errno));
        return -1;
    }
#ifdef TIOCEXCL
    (void)ioctl(fd, TIOCEXCL);
#endif
    struct termios tty;
    if (tcgetattr(fd, &tty) != 0) {
        if (verbose)
            fprintf(stderr, "sfagent: tcgetattr %s: %s\n", path, strerror(errno));
        close(fd);
        return -1;
    }
    cfmakeraw(&tty);
    tty.c_cflag = (tty.c_cflag & ~(CSTOPB | CRTSCTS)) | CLOCAL | CREAD;
    cfsetispeed(&tty, B115200);
    cfsetospeed(&tty, B115200);
    if (tcsetattr(fd, TCSANOW, &tty) != 0) {
        if (verbose)
            fprintf(stderr, "sfagent: tcsetattr %s: %s\n", path, strerror(errno));
        close(fd);
        return -1;
    }
    if (verbose)
        fprintf(stderr, "sfagent: opened %s (115200 8N1 raw)\n", path);
    return fd;
}

static bool
HasVirtioGpu()
{
    DIR* dir = opendir("/dev/graphics");
    if (dir == nullptr)
        return false;
    bool found = false;
    while (struct dirent* e = readdir(dir))
        found = found || strncmp(e->d_name, "virtio", 6) == 0;
    closedir(dir);
    return found;
}

// While a drag is held outside the window, the pointer stays on the edge of Haiku's screen. Four strips there read what
// is being dragged, which Haiku tells any view the pointer enters, and swallow the drop once the Mac has taken over:
// it would otherwise land in whatever window is below and move the files there.
class EdgeView : public BView {
public:
    explicit EdgeView(BRect frame) : BView(frame, "edge", B_FOLLOW_ALL, 0) { SetViewColor(80, 80, 80); }
    void MouseMoved(BPoint, uint32, const BMessage* drag) override
    {
        if (drag == nullptr || !drag->HasRef("refs"))
            return;
        BMessage msg(kMsgDragged);
        entry_ref ref;
        for (int32 i = 0; drag->FindRef("refs", i, &ref) == B_OK; i++)
            msg.AddRef("refs", &ref);
        be_app->PostMessage(&msg);
    }
    void MessageReceived(BMessage* msg) override
    {
        if (!msg->WasDropped())
            BView::MessageReceived(msg);
    }
};

class EdgeWindow : public BWindow {
public:
    explicit EdgeWindow(BRect frame)
        : BWindow(frame, "sfagent edge", B_NO_BORDER_WINDOW_LOOK, B_FLOATING_ALL_WINDOW_FEEL,
                  B_AVOID_FOCUS | B_NOT_MOVABLE | B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_NOT_MINIMIZABLE, B_ALL_WORKSPACES)
    {
        AddChild(new EdgeView(Bounds()));
    }
    void MessageReceived(BMessage* msg) override
    {
        if (!msg->WasDropped())
            BWindow::MessageReceived(msg);
    }
};

static bool
LeftButtonDown()
{
    BPoint where;
    uint32 buttons = 0;
    return get_mouse(&where, &buttons) == B_OK && (buttons & B_PRIMARY_MOUSE_BUTTON) != 0;
}

static void
Notify(const char* title, const std::string& text, bool error = false)
{
    BNotification n(error ? B_ERROR_NOTIFICATION : B_INFORMATION_NOTIFICATION);
    n.SetGroup("Essplode");
    n.SetTitle(title);
    n.SetContent(text.c_str());
    n.Send();
}

static bool
AskTracker(BMessage* ask, BMessage* reply)
{
    BMessenger tracker(kTrackerSignature);
    return tracker.SendMessage(ask, reply, 1000000, 1000000) == B_OK && reply->what != B_MESSAGE_NOT_UNDERSTOOD;
}

// Runs jobs one after the other on a thread of its own, which ends with the program.
class JobQueue {
public:
    void Start()
    {
        pthread_t thread;
        if (pthread_create(&thread, nullptr, &JobQueue::Run, this) == 0)
            pthread_detach(thread);
    }
    void Add(std::function<void()> job)
    {
        {
            std::lock_guard<std::mutex> lock(fMu);
            fJobs.push_back(std::move(job));
        }
        fCv.notify_one();
    }

private:
    static void* Run(void* arg)
    {
        JobQueue* q = static_cast<JobQueue*>(arg);
        for (;;) {
            std::unique_lock<std::mutex> lock(q->fMu);
            q->fCv.wait(lock, [q] { return !q->fJobs.empty(); });
            std::function<void()> job = std::move(q->fJobs.front());
            q->fJobs.pop_front();
            lock.unlock();
            job();
        }
        return nullptr;
    }
    std::mutex fMu;
    std::condition_variable fCv;
    std::deque<std::function<void()>> fJobs;
};

// "b" and six letters or digits: a batch of files that waits on the Mac.
static bool
IsBatch(const std::string& id)
{
    if (id.size() != 7 || id[0] != 'b')
        return false;
    for (char c : id)
        if (!isalnum((unsigned char)c))
            return false;
    return true;
}

static std::vector<std::string>
Lines(const std::string& text, size_t from)
{
    std::vector<std::string> lines;
    while (from < text.size()) {
        size_t end = std::min(text.find('\n', from), text.size());
        if (end > from)
            lines.push_back(text.substr(from, end - from));
        from = end + 1;
    }
    return lines;
}

static std::string
Items(size_t n)
{
    return std::to_string(n) + (n == 1 ? " item" : " items");
}

static std::string
DesktopFolder()
{
    BPath path;
    if (find_directory(B_DESKTOP_DIRECTORY, &path) == B_OK)
        return path.Path();
    return "/boot/home/Desktop";
}

// The folder shown by the topmost window at a screen position, or "" when that is not a Tracker folder.
static std::string
TrackerFolderAt(BPoint at)
{
    int32* tokens = nullptr;
    int32 count = 0;
    if (BPrivate::get_window_order(-1, &tokens, &count) != B_OK)
        return "";
    team_id tracker = be_roster->TeamFor(kTrackerSignature);
    BRect frame;
    std::string title;
    for (int32 i = 0; i < count; i++) {
        client_window_info* w = get_window_info(tokens[i]);
        if (w == nullptr)
            continue;
        BRect inside(w->left, w->top, w->right, w->bottom), whole = inside.InsetByCopy(-w->border_size, -w->border_size);
        bool here = w->layer >= 2 && w->show_hide_level <= 0 && !w->is_mini && whole.Contains(at);
        if (here && w->team == tracker && w->layer == 3) {
            frame = inside;
            title = w->name;
        }
        free(w);
        if (here)
            break;
    }
    free(tokens);
    if (!frame.IsValid())
        return "";
    // Tracker numbers its windows its own way: find the one with this frame and title.
    for (int32 i = 0; i < 200; i++) {
        BMessage ask(B_GET_PROPERTY), reply;
        BRect r;
        ask.AddSpecifier("Frame");
        ask.AddSpecifier("Window", i);
        if (!AskTracker(&ask, &reply) || reply.FindRect("result", &r) != B_OK)
            break;
        if (floorf(r.left) != frame.left || floorf(r.top) != frame.top || floorf(r.right) != frame.right
            || floorf(r.bottom) != frame.bottom)
            continue;
        BMessage askTitle(B_GET_PROPERTY), titleReply, askPath(B_GET_PROPERTY), pathReply;
        const char* name;
        askTitle.AddSpecifier("Title");
        askTitle.AddSpecifier("Window", i);
        if (!AskTracker(&askTitle, &titleReply) || titleReply.FindString("result", &name) != B_OK || title != name)
            continue;
        askPath.AddSpecifier("Path");
        askPath.AddSpecifier("Poses");
        askPath.AddSpecifier("Window", i);
        entry_ref ref;
        if (!AskTracker(&askPath, &pathReply) || pathReply.FindRef("result", &ref) != B_OK)
            break;
        BEntry entry(&ref, true);
        BPath path;
        if (entry.IsDirectory() && entry.GetPath(&path) == B_OK)
            return path.Path();
        break;
    }
    return "";
}

class SfAgentApp : public BApplication {
public:
    SfAgentApp(const char* device, bool verbose)
        : BApplication(kAppSignature),
          fDevice(device),
          fVerbose(verbose),
          fThreadStarted(false),
          fHasLastText(false),
          fHasOurCommit(false),
          fOurCommitCount(0),
          fTxOff(0),
          fHasPendingHostClip(false),
          fPendingHostClipNo(0),
          fHostClipPosted(false),
          fWantSize(0),
          fSeenSize(0),
          fSizePosted(false),
          fCourier(sf::Options()),
          fDragTick(nullptr),
          fDragEnds(0),
          fEdges(),
          fClip(0),
          fQuitting(false),
          fFilesOn(false),
          fClipCourier(sf::Options()),
          fSentClip(0),
          fSentStamp(0),
          fRxState(kRxHdr),
          fRxHdrGot(0),
          fRxType(0),
          fRxPayLen(0),
          fRxPayGot(0),
          fRxSkipLeft(0)
    {
        memset(fRxHdr, 0, sizeof(fRxHdr));
    }

    ~SfAgentApp() override
    {
        StopSerialThread();
    }

    void ReadyToRun() override
    {
        fFileJobs.Start();
        fClipJobs.Start();
        fClipJobs.Add([] { sf::remove_tree(PasteFolder()); }); // from before a restart, when the clipboard was lost too
        // Snapshot the existing clipboard so launching sfagent never overwrites
        // the Mac clipboard with stale guest contents.
        bool hasText = false;
        std::string text;
        uint32 count = 0;
        if (ReadClipboard(&hasText, &text, &count)) {
            if (hasText) {
                fLastText = std::move(text);
                fHasLastText = true;
            }
        }

        status_t st = be_clipboard->StartWatching(be_app_messenger);
        if (st != B_OK && fVerbose)
            fprintf(stderr, "sfagent: StartWatching failed: %s\n", strerror(st));

        if (pthread_create(&fThread, nullptr, &SfAgentApp::SerialThreadEntry, this) == 0) {
            fThreadStarted = true;
        } else {
            fprintf(stderr, "sfagent: pthread_create failed: %s\n", strerror(errno));
            PostMessage(B_QUIT_REQUESTED);
        }
    }

    bool QuitRequested() override
    {
        be_clipboard->StopWatching(be_app_messenger);
        StopSerialThread();
        // A copy still running ends with the program (main() leaves through _exit): take its unfinished part away.
        fCourier.stop = true;
        fQuitting = true;
        NewClip();
        // With stop set the copy adds one more item at most, so a second try gets everything.
        std::lock_guard<std::mutex> lock(fFilesMu);
        struct stat st;
        for (int i = 0; i < 20 && !fStage.empty() && lstat(fStage.c_str(), &st) == 0; i++) {
            if (i > 0)
                snooze(50000);
            sf::remove_tree(fStage);
        }
        return true;
    }

    void MessageReceived(BMessage* msg) override
    {
        switch (msg->what) {
            case B_CLIPBOARD_CHANGED:
                HandleClipboardChanged();
                break;
            case kMsgHostClip:
                ApplyPendingHostClip();
                break;
            case kMsgRun: {
                void* job = nullptr;
                if (!msg->IsSourceRemote() && msg->FindPointer("job", &job) == B_OK) {
                    std::unique_ptr<std::function<void()>> run(static_cast<std::function<void()>*>(job));
                    (*run)();
                }
                break;
            }
            case kMsgHostSize:
                ApplyHostSize();
                break;
            case kMsgHostDrag:
                ArmDrag(msg->GetString("id", ""));
                break;
            case kMsgDragged:
                HandleDragged(msg);
                break;
            case kMsgDragTick:
                if (!LeftButtonDown() || (fDragEnds != 0 && system_time() >= fDragEnds))
                    RemoveEdges();
                break;
            default:
                BApplication::MessageReceived(msg);
                break;
        }
    }

private:
    enum RxState { kRxHdr, kRxPay, kRxSkip };

    void StopSerialThread()
    {
        gStop = 1;
        WakeSerial();
        if (fThreadStarted) {
            pthread_join(fThread, nullptr);
            fThreadStarted = false;
        }
    }

    // Main thread: the display takes the window's size. Not saved as the default, so a
    // resolution kept in Screen preferences survives.
    void ApplyHostSize()
    {
        uint32_t wh;
        {
            std::lock_guard<std::mutex> lock(fRxMu);
            fSizePosted = false;
            wh = fWantSize;
        }
        int w = (int)(wh >> 16), h = (int)(wh & 0xffff);
        BScreen screen;
        display_mode mode;
        status_t st = screen.GetMode(&mode);
        if (st == B_OK && (mode.virtual_width != w || mode.virtual_height != h)) {
            mode.virtual_width = (uint16)w;
            mode.virtual_height = (uint16)h;
            mode.h_display_start = mode.v_display_start = 0;
            mode.space = B_RGB32;
            display_timing& t = mode.timing; // 60 Hz with short blanking; the driver does not use it
            t.h_display = (uint16)w;
            t.h_sync_start = (uint16)(w + 48);
            t.h_sync_end = (uint16)(w + 80);
            t.h_total = (uint16)(w + 160);
            t.v_display = (uint16)h;
            t.v_sync_start = (uint16)(h + 3);
            t.v_sync_end = (uint16)(h + 8);
            t.v_total = (uint16)(h + 40);
            t.pixel_clock = (uint32)t.h_total * t.v_total * 60 / 1000;
            st = screen.SetMode(&mode, false);
        }
        if (fVerbose)
            fprintf(stderr, "sfagent: display %dx%d: %s\n", w, h, strerror(st));
    }

    // Serial thread: "width height" from the host. Only a size the host has not sent before
    // counts, so a resolution picked in Haiku stays until the window changes again.
    void HandleHostSize(const char* text)
    {
        int w = 0, h = 0;
        if (sscanf(text, "%d %d", &w, &h) != 2 || w <= 0 || h <= 0 || w > 65535 || h > 65535)
            return;
        if (w > kMaxWidth || h > kMaxHeight) { // too big for the driver: the largest of the same shape
            double f = (double)kMaxWidth / w, g = (double)kMaxHeight / h;
            f = f < g ? f : g;
            w = (int)(w * f);
            h = (int)(h * f);
        }
        if (w < 320 || h < 200)
            return;
        uint32_t wh = (uint32_t)w << 16 | (uint32_t)h;
        if (wh == fSeenSize)
            return;
        fSeenSize = wh;
        std::lock_guard<std::mutex> lock(fRxMu);
        fWantSize = wh;
        if (!fSizePosted)
            fSizePosted = PostMessage(kMsgHostSize) == B_OK;
    }

    // ---- Files ----

    void ArmDrag(const std::string& id)
    {
        if (id.empty() || !LeftButtonDown()) {
            // The pointer is back in the window, or the button is being let go outside it, and then this comes first:
            // the strips stay a moment to swallow that drop.
            fDragId.clear();
            fDragEnds = system_time() + 300000;
            return;
        }
        RemoveEdges();
        fDragId = id;
        BMessage tick(kMsgDragTick);
        fDragTick = new BMessageRunner(be_app_messenger, &tick, 100000);
        BRect s = BScreen().Frame();
        const float t = 2; // 3 pixels
        const BRect at[4] = {BRect(s.left, s.top, s.right, s.top + t), BRect(s.left, s.bottom - t, s.right, s.bottom),
                             BRect(s.left, s.top, s.left + t, s.bottom), BRect(s.right - t, s.top, s.right, s.bottom)};
        for (int i = 0; i < 4; i++) {
            fEdges[i] = new EdgeWindow(at[i]);
            fEdges[i]->Show();
        }
    }

    void RemoveEdges()
    {
        fDragId.clear();
        fDragEnds = 0;
        delete fDragTick;
        fDragTick = nullptr;
        for (EdgeWindow*& w : fEdges) { // made afresh each time: the screen's size changes
            if (w != nullptr && w->Lock())
                w->Quit();
            w = nullptr;
        }
    }

    // The strips stay until the button is up, so that they get the drop.
    void HandleDragged(BMessage* msg)
    {
        if (fDragId.empty())
            return;
        std::string id = fDragId;
        fDragId.clear();
        std::vector<std::string> paths;
        entry_ref ref;
        for (int32 i = 0; msg->FindRef("refs", i, &ref) == B_OK; i++) {
            BPath path(&ref);
            if (path.InitCheck() != B_OK)
                return;
            paths.push_back(path.Path());
        }
        std::string lines, problem;
        {
            sf::Courier look((sf::Options())); // fCourier may be busy on the other thread
            int r = look.describe(paths, lines);
            if (r != 0) {
                Notify("Files to the Mac", look.problem + (r == sf::fail(EINVAL)
                    ? " cannot go to the Mac: it is a link, or its name is not possible there." : " cannot go to the Mac."), true);
                return;
            }
        }
        std::string frame = id + lines;
        EnqueueFrame(kTypeDrag, frame.data(), frame.size());
        fFileJobs.Add([this, id, paths] {
            int r = fCourier.send(id, paths);
            EnqueueFrame(r == 0 ? kTypeReady : kTypeFailed, id.data(), id.size());
            if (fVerbose)
                fprintf(stderr, "sfagent: %zu dragged items to the Mac: %s\n", paths.size(), sf::error_text(r));
        });
    }

    // Files thread. text is "x y\nbatch\nname\nname...", the batch "b" and six letters or digits.
    void ReceiveDrop(const std::string& text)
    {
        int x = 0, y = 0;
        size_t a = text.find('\n'), b = a == std::string::npos ? a : text.find('\n', a + 1);
        if (b == std::string::npos || sscanf(text.c_str(), "%d %d", &x, &y) != 2)
            return;
        std::string id = text.substr(a + 1, b - a - 1);
        if (!IsBatch(id))
            return;
        BRect s = BScreen().Frame();
        BPoint at(floorf(s.Width() * x / 65535), floorf(s.Height() * y / 65535));
        std::string desktop = DesktopFolder(), dir = TrackerFolderAt(at);
        if (dir.empty() || !MakeStage(dir, id)) { // no folder there, or one that cannot be written
            dir = desktop;
            if (!MakeStage(dir, id)) {
                Notify("Files from the Mac", "Nothing was copied: " + dir + " cannot be written.", true);
                EnqueueFrame(kTypeDone, id.data(), id.size());
                return;
            }
        }
        int ok = 0, total = 0;
        std::string problem;
        for (const std::string& name : Lines(text, b + 1)) {
            std::string placed;
            total++;
            std::string local = fStage + "/" + name;
            int r = sf::plain_name(name) ? fCourier.fetch("/_drop/" + id + "/" + name, local) : sf::fail(EINVAL);
            if (r == 0) {
                std::lock_guard<std::mutex> lock(fFilesMu); // not while quitting takes the stage apart
                r = fCourier.stop ? sf::fail(EINTR) : sf::place_unique(local, dir, name, placed);
            }
            if (r == 0) {
                ok++;
                update_mime_info(placed.c_str(), 1, 0, 0); // so that Tracker shows the right icons
            } else if (problem.empty())
                problem = name + ": " + sf::error_text(r);
        }
        {
            std::lock_guard<std::mutex> lock(fFilesMu);
            sf::remove_tree(fStage);
            fStage.clear();
        }
        EnqueueFrame(kTypeDone, id.data(), id.size());
        std::string where = dir == desktop ? "the Desktop" : dir;
        if (ok == total)
            Notify("Files from the Mac", Items(ok) + " copied to " + where + ".");
        else
            Notify("Files from the Mac", std::to_string(ok) + " of " + std::to_string(total) + " items copied to " + where + ". "
                + problem, true);
    }

    bool MakeStage(const std::string& dir, const std::string& id)
    {
        std::lock_guard<std::mutex> lock(fFilesMu);
        if (fCourier.stop)
            return false;
        fStage = dir + "/.superfast-" + id; // in the same folder, so that the finished items only need a rename
        if (mkdir(fStage.c_str(), 0700) == 0)
            return true;
        fStage.clear();
        return false;
    }

    bool ReadClipboard(bool* hasText, std::string* out, uint32* outCount)
    {
        *hasText = false;
        out->clear();
        if (!be_clipboard->Lock())
            return false;
        *outCount = be_clipboard->SystemCount();
        BMessage* clip = be_clipboard->Data();
        const void* data = nullptr;
        ssize_t len = 0;
        status_t st = clip != nullptr
            ? clip->FindData("text/plain", B_MIME_TYPE, &data, &len)
            : B_ERROR;
        if (st == B_OK && data != nullptr && len >= 0) {
            size_t n = (size_t)len;
            const char* p = static_cast<const char*>(data);
            if (n > 0 && p[n - 1] == '\0')
                --n;
            if (n <= kClipLimit && memchr(p, 0, n) == nullptr) {
                out->assign(p, n);
                *hasText = true;
            }
        }
        be_clipboard->Unlock();
        return true;
    }

    // With clip, only if that copy is still the newest. NewClip comes before the newer copy's own frame, so an old one can
    // never follow it.
    bool EnqueueFrame(uint8_t type, const void* data, size_t len, const unsigned* clip = nullptr)
    {
        if (len > (type == kTypeClipImg ? kImageLimit : kClipLimit))
            return false;
        std::lock_guard<std::mutex> lock(fTxMu);
        if (clip != nullptr && !IsCurrent(*clip))
            return false;
        size_t pending = fTxBuf.size() - fTxOff;
        if (pending + 5 + len > kTxLimit) {
            if (fVerbose)
                fprintf(stderr, "sfagent: tx queue full, dropping type %u (%zu bytes)\n",
                        (unsigned)type, len);
            return false;
        }
        if (fTxOff > 0 && (fTxOff == fTxBuf.size() || fTxOff >= 65536)) {
            fTxBuf.erase(fTxBuf.begin(), fTxBuf.begin() + (ptrdiff_t)fTxOff);
            fTxOff = 0;
        }
        uint8_t hdr[5];
        hdr[0] = (uint8_t)(len & 0xff);
        hdr[1] = (uint8_t)((len >> 8) & 0xff);
        hdr[2] = (uint8_t)((len >> 16) & 0xff);
        hdr[3] = (uint8_t)((len >> 24) & 0xff);
        hdr[4] = type;
        fTxBuf.insert(fTxBuf.end(), hdr, hdr + 5);
        if (len > 0) {
            const uint8_t* bytes = static_cast<const uint8_t*>(data);
            fTxBuf.insert(fTxBuf.end(), bytes, bytes + len);
        }
        WakeSerial();
        return true;
    }

    // ---- Clipboard ----
    // Every copy, here or on the Mac, gets a new number. Work for an older one stops, and its result is dropped.

    unsigned NewClip()
    {
        unsigned clip = ++fClip;
        fClipCourier.stop = true;
        return clip;
    }

    bool IsCurrent(unsigned clip) { return !fQuitting && clip == fClip; }

    // Clipboard thread: false if the copy is out of date already.
    bool BeginClip(unsigned clip)
    {
        fClipCourier.stop = false;
        if (!IsCurrent(clip))
            fClipCourier.stop = true;
        return !fClipCourier.stop;
    }

    void RunOnMain(std::function<void()> job)
    {
        std::unique_ptr<std::function<void()>> run(new std::function<void()>(std::move(job)));
        BMessage msg(kMsgRun);
        msg.AddPointer("job", run.get());
        if (PostMessage(&msg) == B_OK)
            run.release();
    }

    // Main thread. Replaces the clipboard, and remembers that this change is ours.
    status_t SetClipboard(const std::function<status_t(BMessage*)>& fill)
    {
        if (!be_clipboard->Lock())
            return B_ERROR;
        status_t st = be_clipboard->Clear();
        BMessage* clip = be_clipboard->Data();
        if (st == B_OK)
            st = clip != nullptr ? fill(clip) : B_ERROR;
        if (st == B_OK)
            st = be_clipboard->Commit();
        else
            be_clipboard->Revert();
        if (st == B_OK) {
            fOurCommitCount = be_clipboard->SystemCount();
            fHasOurCommit = true;
            fHasLastText = false;
            fLastText.clear();
        } else if (fVerbose)
            fprintf(stderr, "sfagent: BClipboard commit failed: %s\n", strerror(st));
        be_clipboard->Unlock();
        return st;
    }

    // Tracker keeps a copied file as the pair "r<device>_<node>", its entry_ref, and "m<device>_<node>", an int32
    // that says copy or move.
    static status_t AddTrackerFile(BMessage* clip, const std::string& path)
    {
        BEntry entry(path.c_str());
        entry_ref ref;
        node_ref node;
        status_t st = entry.GetRef(&ref);
        if (st == B_OK)
            st = entry.GetNodeRef(&node);
        if (st != B_OK)
            return st;
        char name[64];
        snprintf(name, sizeof(name), "m%" B_PRIdDEV "_%" B_PRIdINO, node.device, node.node);
        st = clip->AddInt32(name, kTrackerCopy);
        name[0] = 'r';
        return st == B_OK ? clip->AddRef(name, &ref) : st;
    }

    // The files Tracker copied or cut.
    static std::vector<std::string> TrackerFiles(BMessage* clip)
    {
        std::vector<std::string> paths;
        char* name;
        type_code type;
        entry_ref ref;
        for (int32 i = 0; clip->GetInfo(B_REF_TYPE, i, &name, &type) == B_OK; i++) {
            std::string mode = name;
            int32 value;
            if (mode[0] != 'r' || clip->FindRef(name, &ref) != B_OK)
                continue;
            mode[0] = 'm';
            BPath path(&ref);
            if (clip->FindInt32(mode.c_str(), &value) != B_OK || path.InitCheck() != B_OK)
                continue;
            paths.push_back(path.Path());
        }
        return paths;
    }

    void HandleClipboardChanged()
    {
        bool hasText = false;
        std::string text;
        uint32 count = 0;
        if (!ReadClipboard(&hasText, &text, &count))
            return;
        if (fHasOurCommit && count == fOurCommitCount)
            return;
        fHasOurCommit = false;

        std::vector<std::string> files;
        std::shared_ptr<BMessage> image;
        if (be_clipboard->Lock()) {
            BMessage* clip = be_clipboard->Data();
            if (clip != nullptr && !hasText) {
                files = TrackerFiles(clip);
                image.reset(new BMessage);
                if (!files.empty() || clip->FindMessage("image/bitmap", image.get()) != B_OK)
                    image.reset();
            }
            be_clipboard->Unlock();
        }
        // Tracker puts the files on the clipboard anew after each Paste. Those from the Mac do not go back there.
        std::string cache = PasteFolder() + "/";
        if (!files.empty() && files[0].compare(0, cache.size(), cache) == 0)
            return;
        unsigned clip = NewClip();

        if (hasText) {
            if (fHasLastText && text == fLastText)
                return;
            EnqueueFrame(kTypeClip, text.data(), text.size());
            if (fVerbose)
                fprintf(stderr, "sfagent: guest->host CLIP (%zu bytes)\n", text.size());
            fLastText = std::move(text);
            fHasLastText = true;
            return;
        }
        // Notify the host so clearing or copying non-text resets its
        // duplicate cache without overwriting the Mac clipboard with "".
        fLastText.clear();
        fHasLastText = false;
        EnqueueFrame(kTypeClipChg, nullptr, 0);
        if (fVerbose)
            fprintf(stderr, "sfagent: guest->host CLIPCHG (%zu files, %s)\n", files.size(), image ? "image" : "no image");
        if (!files.empty() && fFilesOn)
            fClipJobs.Add([this, clip, files] { SendFiles(clip, files); });
        else if (image)
            fClipJobs.Add([this, clip, image] { SendImage(clip, *image); });
    }

    // Clipboard thread. A copy may be meant for Haiku alone, so what cannot go to the Mac is no reason for a message.
    void SendFiles(unsigned clip, const std::vector<std::string>& paths)
    {
        std::string lines, id;
        if (!BeginClip(clip) || fClipCourier.describe(paths, lines, false) != 0)
            return;
        uint64_t stamp = 0;
        for (const std::string& path : paths)
            stamp = sf::tree_stamp(path, stamp);
        if (clip == fSentClip + 1 && stamp == fSentStamp) {
            fSentClip = clip; // only Tracker's Paste again: the Mac has them
            return;
        }
        std::random_device random;
        for (int i = 0; i < 8; i++)
            id += "0123456789abcdef"[random() & 15];
        bigtime_t start = system_time();
        int r = fClipCourier.send(id, paths);
        std::string frame = id + lines;
        bool ok = r == 0 && EnqueueFrame(kTypeFiles, frame.data(), frame.size(), &clip);
        if (ok)
            fSentStamp = stamp, fSentClip = clip;
        else
            EnqueueFrame(kTypeFailed, id.data(), id.size());
        if (fVerbose)
            fprintf(stderr, "sfagent: %zu copied items to the Mac: %s\n", paths.size(), sf::error_text(r));
        if (ok && system_time() - start > 3000000)
            Notify("Files to the Mac", Items(paths.size()) + " can now be pasted on the Mac.");
    }

    void SendImage(unsigned clip, BMessage& archive)
    {
        BBitmap* bitmap = new BBitmap(&archive);
        if (bitmap->InitCheck() != B_OK || !bitmap->IsValid() || !IsCurrent(clip)) {
            delete bitmap;
            return;
        }
        BBitmapStream in(bitmap); // owns it
        BMallocIO png;
        BTranslatorRoster* roster = BTranslatorRoster::Default();
        status_t st = roster != nullptr ? roster->Translate(&in, nullptr, nullptr, &png, B_PNG_FORMAT) : B_ERROR;
        if (st == B_OK)
            EnqueueFrame(kTypeClipImg, png.Buffer(), png.BufferLength(), &clip);
        if (fVerbose)
            fprintf(stderr, "sfagent: guest->host image, %zu bytes: %s\n", (size_t)png.BufferLength(), strerror(st));
    }

    static std::string PasteFolder()
    {
        BPath path;
        if (find_directory(B_USER_CACHE_DIRECTORY, &path) == B_OK)
            return std::string(path.Path()) + "/superfast-paste";
        return "/boot/home/config/cache/superfast-paste";
    }

    // Clipboard thread. text is "batch\nname\nname...". Paste copies out of the cache folder, so the files of the copy
    // before this one stay too: they may still be on their way.
    void ReceiveClipFiles(unsigned clip, const std::string& text, bool image)
    {
        std::string id = text.substr(0, text.find('\n')), base = PasteFolder(), dir = base + "/" + id, problem;
        if (!IsBatch(id))
            return;
        std::vector<std::string> names = image ? std::vector<std::string>{"image.png"} : Lines(text, 8), paths;
        bigtime_t start = system_time();
        int r = 0;
        if (BeginClip(clip)) {
            create_directory(base.c_str(), 0700);
            if (DIR* d = opendir(base.c_str())) {
                std::vector<std::string> old;
                while (struct dirent* e = readdir(d))
                    if (e->d_name[0] == 'b' && fLastBatch != e->d_name)
                        old.push_back(base + "/" + e->d_name);
                closedir(d);
                for (const std::string& path : old)
                    sf::remove_tree(path);
            }
            if (mkdir(dir.c_str(), 0700) != 0)
                r = sf::fail(errno);
            for (size_t i = 0; r == 0 && i < names.size(); i++) {
                std::string path = dir + "/" + names[i];
                problem = names[i];
                r = sf::plain_name(names[i]) ? fClipCourier.fetch("/_drop/" + id + "/" + names[i], path) : sf::fail(EINVAL);
                paths.push_back(path);
            }
        }
        EnqueueFrame(kTypeDone, id.data(), id.size());
        std::shared_ptr<BBitmap> bitmap;
        if (image && r == 0 && !paths.empty())
            bitmap.reset(BTranslationUtils::GetBitmapFile(paths[0].c_str()));
        if (image || r != 0 || !IsCurrent(clip))
            sf::remove_tree(dir);
        if (!IsCurrent(clip) || (r == 0 && paths.empty()))
            return;
        if (r != 0 || (image && !bitmap)) {
            Notify("Copied on the Mac", image ? "The picture could not be fetched, so there is nothing to paste."
                : "Nothing to paste: " + (problem.empty() ? "" : problem + ": ") + sf::error_text(r), true);
            return;
        }
        if (!image) {
            fLastBatch = id;
            for (const std::string& path : paths)
                update_mime_info(path.c_str(), 1, 0, 0);
        }
        bool slow = system_time() - start > 3000000;
        RunOnMain([this, clip, paths, bitmap, slow] {
            if (!IsCurrent(clip))
                return;
            status_t st = SetClipboard([&](BMessage* data) {
                status_t st = B_OK;
                if (bitmap) {
                    BMessage archive;
                    st = bitmap->Archive(&archive);
                    return st == B_OK ? data->AddMessage("image/bitmap", &archive) : st;
                }
                for (size_t i = 0; st == B_OK && i < paths.size(); i++)
                    st = AddTrackerFile(data, paths[i]);
                return st;
            });
            if (fVerbose)
                fprintf(stderr, "sfagent: host->guest %s: %s\n", bitmap ? "image" : "files", strerror(st));
            if (st == B_OK && slow)
                Notify("Copied on the Mac", bitmap ? "The picture can now be pasted." : Items(paths.size()) + " can now be pasted.");
        });
    }

    void ApplyPendingHostClip()
    {
        std::string text;
        {
            std::lock_guard<std::mutex> lock(fRxMu);
            fHostClipPosted = false;
            if (!fHasPendingHostClip)
                return;
            text = std::move(fPendingHostClip);
            fPendingHostClip.clear();
            fHasPendingHostClip = false;
            if (!IsCurrent(fPendingHostClipNo))
                return;
        }
        status_t st = SetClipboard([&](BMessage* clip) {
            return text.empty() ? B_OK : clip->AddData("text/plain", B_MIME_TYPE, text.data(), (ssize_t)text.size());
        });
        if (st == B_OK) {
            fLastText = std::move(text);
            fHasLastText = true;
            if (fVerbose)
                fprintf(stderr, "sfagent: host->guest CLIP (%zu bytes)\n", fLastText.size());
        }
    }

    void ResetParser()
    {
        fRxState = kRxHdr;
        fRxHdrGot = 0;
        fRxType = 0;
        fRxPayLen = 0;
        fRxPayGot = 0;
        fRxSkipLeft = 0;
    }

    void DeliverFrame()
    {
        if (fRxType == kTypeSize && fRxPayLen > 0 && fRxPayLen < 32) {
            HandleHostSize(std::string(reinterpret_cast<const char*>(fRxPay.data()), fRxPayLen).c_str());
            return;
        }
        if (fRxType == kTypeDrag && (fRxPayLen == 0 || fRxPayLen == 8)) {
            BMessage msg(kMsgHostDrag);
            msg.AddString("id", std::string(reinterpret_cast<const char*>(fRxPay.data()), fRxPayLen).c_str());
            PostMessage(&msg);
            return;
        }
        if (fRxType == kTypeDrop && fRxPayLen > 0) {
            std::string text(reinterpret_cast<const char*>(fRxPay.data()), fRxPayLen);
            fFileJobs.Add([this, text] { ReceiveDrop(text); });
            return;
        }
        if (fRxType == kTypeFiles && fRxPayLen == 1) {
            fFilesOn = fRxPay[0] == '1';
            return;
        }
        if ((fRxType == kTypeClipFiles || fRxType == kTypeImgShare) && fRxPayLen > 0) {
            std::string text(reinterpret_cast<const char*>(fRxPay.data()), fRxPayLen);
            unsigned clip = NewClip();
            bool image = fRxType == kTypeImgShare;
            fClipJobs.Add([this, clip, text, image] { ReceiveClipFiles(clip, text, image); });
            return;
        }
        if (fRxType != kTypeClip)
            return;
        if (fRxPayLen > 0 && memchr(fRxPay.data(), 0, fRxPayLen) != nullptr) {
            if (fVerbose)
                fprintf(stderr, "sfagent: dropping CLIP with embedded NUL (%u bytes)\n",
                        fRxPayLen);
            return;
        }
        bool needPost = false;
        unsigned clip = NewClip();
        {
            std::lock_guard<std::mutex> lock(fRxMu);
            fPendingHostClip.assign(reinterpret_cast<const char*>(fRxPay.data()), fRxPayLen);
            fHasPendingHostClip = true;
            fPendingHostClipNo = clip;
            if (!fHostClipPosted) {
                fHostClipPosted = true;
                needPost = true;
            }
        }
        if (needPost)
            PostMessage(kMsgHostClip);
    }

    void Feed(const uint8_t* data, size_t n)
    {
        while (n > 0) {
            if (fRxState == kRxHdr) {
                fRxHdr[fRxHdrGot++] = *data++;
                --n;
                if (fRxHdrGot < 5)
                    continue;
                fRxPayLen = (uint32_t)fRxHdr[0] | ((uint32_t)fRxHdr[1] << 8) |
                            ((uint32_t)fRxHdr[2] << 16) | ((uint32_t)fRxHdr[3] << 24);
                fRxType = fRxHdr[4];
                fRxHdrGot = 0;
                fRxPayGot = 0;
                if (fRxPayLen == 0) {
                    DeliverFrame();
                } else if (fRxPayLen > kClipLimit) {
                    fRxSkipLeft = fRxPayLen;
                    fRxState = kRxSkip;
                } else {
                    if (fRxPay.size() < fRxPayLen)
                        fRxPay.resize(fRxPayLen);
                    fRxState = kRxPay;
                }
            } else if (fRxState == kRxSkip) {
                size_t take = fRxSkipLeft < n ? fRxSkipLeft : n;
                data += take;
                n -= take;
                fRxSkipLeft -= (uint32_t)take;
                if (fRxSkipLeft == 0)
                    fRxState = kRxHdr;
            } else {
                size_t take = (fRxPayLen - fRxPayGot) < n ? (fRxPayLen - fRxPayGot) : n;
                memcpy(fRxPay.data() + fRxPayGot, data, take);
                data += take;
                n -= take;
                fRxPayGot += (uint32_t)take;
                if (fRxPayGot == fRxPayLen) {
                    DeliverFrame();
                    fRxState = kRxHdr;
                }
            }
        }
    }

    bool HasTxPending()
    {
        std::lock_guard<std::mutex> lock(fTxMu);
        return fTxOff < fTxBuf.size();
    }

    bool FlushTxOnce(int fd)
    {
        std::lock_guard<std::mutex> lock(fTxMu);
        if (fTxOff >= fTxBuf.size()) {
            fTxBuf.clear();
            fTxOff = 0;
            return true;
        }
        size_t left = fTxBuf.size() - fTxOff;
        if (left > 4096)
            left = 4096;
        ssize_t w = write(fd, fTxBuf.data() + fTxOff, left);
        if (w > 0) {
            fTxOff += (size_t)w;
        } else if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            return true;
        } else {
            if (fVerbose)
                fprintf(stderr, "sfagent: write failed: %s\n", strerror(errno));
            return false;
        }
        if (fTxOff == fTxBuf.size()) {
            fTxBuf.clear();
            fTxOff = 0;
        }
        return true;
    }

    void RunSerial()
    {
        uint8_t rxBuf[16384];
        while (!gStop) {
            ResetParser();
            int fd = OpenSerial(fDevice.c_str(), fVerbose);
            if (fd < 0) {
                struct pollfd wf = {gWakePipe[0], POLLIN, 0};
                poll(&wf, 1, 1000);
                if (wf.revents & POLLIN)
                    DrainPipe(gWakePipe[0]);
                continue;
            }

            bigtime_t nextAlive = 0, nextSize = 0;
            EnqueueFrame(kTypeShare, nullptr, 0);
            bool resizes = HasVirtioGpu();
            while (!gStop) {
                bigtime_t now = system_time();
                if (now >= nextAlive) {
                    EnqueueFrame(kTypeAlive, nullptr, 0);
                    EnqueueFrame(kTypeImgShare, nullptr, 0); // again each time: a reset or resumed host forgets it
                    nextAlive = now + 3000000; // every 3 s; the host's lease is 10 s
                }
                if (resizes && now >= nextSize) {
                    EnqueueFrame(kTypeSize, "R", 1);
                    nextSize = now + 1000000;
                }
                bool wantOut = HasTxPending();
                struct pollfd pf[2];
                pf[0].fd = fd;
                pf[0].events = POLLIN | (wantOut ? POLLOUT : 0);
                pf[0].revents = 0;
                pf[1].fd = gWakePipe[0];
                pf[1].events = POLLIN;
                pf[1].revents = 0;

                bigtime_t next = resizes && nextSize < nextAlive ? nextSize : nextAlive;
                bigtime_t wait = (next - system_time()) / 1000;
                int r = poll(pf, 2, wait < 0 ? 0 : wait > 3000 ? 3000 : (int)wait + 1);
                if (r < 0) {
                    if (errno == EINTR)
                        continue;
                    if (fVerbose)
                        fprintf(stderr, "sfagent: poll failed: %s\n", strerror(errno));
                    break;
                }
                if (pf[1].revents & POLLIN)
                    DrainPipe(gWakePipe[0]);
                if (gStop)
                    break;
                if (pf[0].revents & (POLLHUP | POLLERR | POLLNVAL)) {
                    if (fVerbose)
                        fprintf(stderr, "sfagent: serial hangup/error (revents=%#x)\n",
                                (unsigned)pf[0].revents);
                    break;
                }
                if (pf[0].revents & POLLIN) {
                    // Haiku's pc_serial driver ignores O_NONBLOCK on read(), so
                    // issue exactly one read per POLLIN and let poll() drive the next.
                    ssize_t n = read(fd, rxBuf, sizeof(rxBuf));
                    if (n > 0) {
                        Feed(rxBuf, (size_t)n);
                    } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                        // Try again on next poll.
                    } else {
                        if (fVerbose)
                            fprintf(stderr, "sfagent: read returned %zd (%s)\n",
                                    n, n < 0 ? strerror(errno) : "eof");
                        break;
                    }
                }
                if (wantOut && (pf[0].revents & POLLOUT)) {
                    if (!FlushTxOnce(fd))
                        break;
                }
            }

            close(fd);
            if (!gStop) {
                struct pollfd wf = {gWakePipe[0], POLLIN, 0};
                poll(&wf, 1, 500);
                if (wf.revents & POLLIN)
                    DrainPipe(gWakePipe[0]);
            }
        }
        PostMessage(B_QUIT_REQUESTED);
    }

    static void* SerialThreadEntry(void* arg)
    {
        static_cast<SfAgentApp*>(arg)->RunSerial();
        return nullptr;
    }

    std::string fDevice;
    bool fVerbose;
    pthread_t fThread;
    bool fThreadStarted;

    // Main-thread clipboard state.
    std::string fLastText;
    bool fHasLastText;
    bool fHasOurCommit;
    uint32 fOurCommitCount;

    // Outgoing serial queue.
    std::mutex fTxMu;
    std::vector<uint8_t> fTxBuf;
    size_t fTxOff;

    // Latest incoming host clipboard text.
    std::mutex fRxMu;
    std::string fPendingHostClip;
    bool fHasPendingHostClip;
    unsigned fPendingHostClipNo;
    bool fHostClipPosted;

    // Window size from the host: fWantSize and fSizePosted under fRxMu, fSeenSize on the serial thread.
    uint32_t fWantSize, fSeenSize; // width << 16 | height
    bool fSizePosted;

    // Dragged files: fStage under fFilesMu, fCourier for the jobs' thread, the drag on the main thread.
    JobQueue fFileJobs;
    std::mutex fFilesMu;
    std::string fStage; // where a drop is being copied to, "" for none
    sf::Courier fCourier;
    std::string fDragId; // the drag the Mac waits for
    BMessageRunner* fDragTick;
    bigtime_t fDragEnds; // when the strips go although the button is down, 0 for not yet
    EdgeWindow* fEdges[4];

    // Copied files and images, on a thread of their own: a long copy must not hold up a drop.
    JobQueue fClipJobs;
    std::atomic<unsigned> fClip; // the newest copy, here or on the Mac
    std::atomic<bool> fQuitting, fFilesOn;
    sf::Courier fClipCourier;
    std::string fLastBatch;              // clipboard thread
    unsigned fSentClip;                  // clipboard thread: the files last sent, and their state then
    uint64_t fSentStamp;

    // Serial-thread frame parser state.
    RxState fRxState;
    uint8_t fRxHdr[5];
    uint32_t fRxHdrGot;
    uint8_t fRxType;
    uint32_t fRxPayLen;
    uint32_t fRxPayGot;
    uint32_t fRxSkipLeft;
    std::vector<uint8_t> fRxPay;
};

/* Haiku hands out recorded sound only while the sound card's media node is started. BMediaRecorder means to start it, but the
   node is also a time source, so only that part starts: every program connects to the microphone and then gets nothing. Starting
   the node once is enough, until it is a new one: another input was chosen, or the media services started again. */
void*
MicThread(void*)
{
    port_id started = -1;
    for (;; snooze(10000000)) {
        if (!be_roster->IsRunning("application/x-vnd.Be.media-server") || !be_roster->IsRunning("application/x-vnd.Be.addon-host"))
            continue; // Roster() would start them
        BMediaRoster* media = BMediaRoster::Roster();
        media_node input;
        if (media == nullptr || media->GetAudioInput(&input) != B_OK)
            continue; // still starting, or a machine without sound
        if (input.port != started) {
            BTimeSource* clock = media->MakeTimeSourceFor(input);
            if (media->StartNode(input, clock != nullptr ? clock->Now() : 0) == B_OK)
                started = input.port;
            if (clock != nullptr)
                clock->Release();
        }
        media->ReleaseNode(input);
    }
    return nullptr;
}

} // namespace

int
main(int argc, char** argv)
{
    const char* device = kDefaultDevice;
    bool verbose = getenv("SFAGENT_VERBOSE") != nullptr;

    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--verbose") || !strcmp(argv[i], "-v")) {
            verbose = true;
        } else if ((!strcmp(argv[i], "--device") || !strcmp(argv[i], "-d")) && i + 1 < argc) {
            device = argv[++i];
        } else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            printf("usage: %s [--device PATH] [--verbose]\n", argv[0]);
            return 0;
        } else {
            fprintf(stderr, "usage: %s [--device PATH] [--verbose]\n", argv[0]);
            return 2;
        }
    }

    if (pipe(gWakePipe) != 0 || !SetNonBlockCloExec(gWakePipe[0]) ||
        !SetNonBlockCloExec(gWakePipe[1])) {
        perror("sfagent: pipe");
        return 1;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = HandleSignal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    signal(SIGPIPE, SIG_IGN);

    SfAgentApp app(device, verbose);
    pthread_t mic;
    if (pthread_create(&mic, nullptr, MicThread, nullptr) == 0)
        pthread_detach(mic);
    app.Run();
    fflush(stderr);
    _exit(0); // a file copy may still be running on its thread
}
