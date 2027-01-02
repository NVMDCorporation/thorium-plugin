// The window on a Mac, drawn with Metal.
#import <Cocoa/Cocoa.h>
#import <MetalKit/MetalKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <utility>

#include "app.h"
#include "imgui.h"
#include "imgui_impl_metal.h"
#include "imgui_impl_osx.h"
#include "setup.h"

namespace fs = std::filesystem;
using Files = std::vector<fs::path>;

static fs::path support() {
    return NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES).firstObject.fileSystemRepresentation;
}
static NSURL* url(const fs::path& p) { return [NSURL fileURLWithFileSystemRepresentation:p.c_str() isDirectory:NO relativeToURL:nil]; }

@interface PhotoView : MTKView
@end
@implementation PhotoView
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent*)event { return YES; }
// the window reads these keys itself; saying so keeps the Mac from beeping
- (BOOL)performKeyEquivalent:(NSEvent*)event {
    NSString* k = event.charactersIgnoringModifiers.lowercaseString;
    if ((event.modifierFlags & NSEventModifierFlagCommand) && k.length && [@"zsyacvx" containsString:k]) return YES;
    return [super performKeyEquivalent:event];
}
@end

@interface PhotoApp : NSObject <NSApplicationDelegate, NSWindowDelegate, MTKViewDelegate> {
    std::unique_ptr<photo::App> app_;
    Files waiting_;                     // came in before the window, or during a frame or a dialog
    bool drawing_, asked_, inMenu_;
    NSTimeInterval lively_;             // draw at full speed until then
}
@property(strong) NSWindow* window;
@property(strong) PhotoView* view;
@property(strong) id<MTLCommandQueue> queue;
@property(strong) NSTimer* timer;
@end

@implementation PhotoApp

- (instancetype)initWithFiles:(const Files&)files inMenu:(bool)in {
    if ((self = [super init])) { waiting_ = files; inMenu_ = in; }
    return self;
}

- (void)stir { lively_ = NSProcessInfo.processInfo.systemUptime + 0.4; }

- (void)application:(NSApplication*)app openFiles:(NSArray<NSString*>*)names {
    for (NSString* n in names) waiting_.push_back(n.fileSystemRepresentation);
    [app replyToOpenOrPrint:NSApplicationDelegateReplySuccess];
    [self.window makeKeyAndOrderFront:nil];
    [self stir];
}

- (void)menu {
    NSMenu* bar = [NSMenu new];
    NSMenuItem* one = [bar addItemWithTitle:@"" action:nil keyEquivalent:@""];
    NSMenu* m = [NSMenu new];
    [m addItemWithTitle:@"About " PRODUCT_NAME action:@selector(orderFrontStandardAboutPanel:) keyEquivalent:@""];
    [m addItem:NSMenuItem.separatorItem];
    [m addItemWithTitle:@"Hide " PRODUCT_NAME action:@selector(hide:) keyEquivalent:@"h"];
    [m addItem:NSMenuItem.separatorItem];
    [m addItemWithTitle:@"Quit " PRODUCT_NAME action:@selector(terminate:) keyEquivalent:@"q"];
    one.submenu = m;
    NSMenuItem* two = [bar addItemWithTitle:@"" action:nil keyEquivalent:@""];
    NSMenu* w = [[NSMenu alloc] initWithTitle:@"Window"];
    [w addItemWithTitle:@"Minimize" action:@selector(performMiniaturize:) keyEquivalent:@"m"];
    [w addItemWithTitle:@"Zoom" action:@selector(performZoom:) keyEquivalent:@""];
    [w addItemWithTitle:@"Close" action:@selector(performClose:) keyEquivalent:@"w"];
    two.submenu = w;
    NSApp.mainMenu = bar;
    NSApp.windowsMenu = w;
}

- (void)applicationDidFinishLaunching:(NSNotification*)note {
    [self menu];
    NSRect room = NSScreen.mainScreen.visibleFrame;
    if (room.size.width < 1000 || room.size.height < 600) room = NSMakeRect(0, 0, 1440, 928);      // the lid is closed
    const NSRect r = NSMakeRect(0, 0, MIN(1440, room.size.width), MIN(900, room.size.height - 28));
    self.window = [[NSWindow alloc] initWithContentRect:r
        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
        backing:NSBackingStoreBuffered defer:NO];
    self.window.releasedWhenClosed = NO;
    self.window.title = @PRODUCT_NAME;
    self.window.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    self.window.contentMinSize = NSMakeSize(1000, 600);
    self.window.delegate = self;
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    self.queue = [device newCommandQueue];
    self.view = [[PhotoView alloc] initWithFrame:r device:device];
    self.view.colorPixelFormat = MTLPixelFormatBGRA8Unorm;
    self.view.clearColor = MTLClearColorMake(0.04, 0.04, 0.05, 1);
    self.view.paused = YES;
    self.view.enableSetNeedsDisplay = NO;
    self.view.delegate = self;
    // the pictures are handed over in Display P3, and the Mac brings them to its screen
    CGColorSpaceRef p3 = CGColorSpaceCreateWithName(kCGColorSpaceDisplayP3);
    self.view.colorspace = p3;
    NSData* icc = CFBridgingRelease(CGColorSpaceCopyICCData(p3));
    CGColorSpaceRelease(p3);
    self.window.contentView = self.view;
    [self.window center];

    ImGui::CreateContext();
    photo::App::style(1);
    ImGui_ImplMetal_Init(device);
    ImGui_ImplOSX_Init(self.view);

    __weak PhotoApp* me = self;
    photo::System s;
    s.memory = support() / PRODUCT_NAME;
    s.resources = NSBundle.mainBundle.resourcePath.fileSystemRepresentation;
    const photo::Words say = photo::words(inMenu_);
    s.how = say.how; s.hint = say.hint;
    s.wake = [me] { dispatch_async(dispatch_get_main_queue(), ^{ [me stir]; }); };
    s.open = [me]() -> Files {
        NSOpenPanel* p = [NSOpenPanel openPanel];
        p.allowsMultipleSelection = YES;
        p.allowedContentTypes = @[UTTypeTIFF, UTTypeJPEG, UTTypePNG];
        Files r;
        if ([p runModal] == NSModalResponseOK) for (NSURL* u in p.URLs) r.push_back(u.fileSystemRepresentation);
        [me stir];
        return r;
    };
    s.saveAs = [me](const fs::path& like) -> fs::path {
        NSSavePanel* p = [NSSavePanel savePanel];
        p.directoryURL = url(like.parent_path());
        p.nameFieldStringValue = url(like).lastPathComponent;
        if (UTType* t = [UTType typeWithFilenameExtension:url(like).pathExtension]) p.allowedContentTypes = @[t];
        const bool yes = [p runModal] == NSModalResponseOK;
        [me stir];
        return yes ? fs::path(p.URL.fileSystemRepresentation) : fs::path();
    };
    app_ = std::make_unique<photo::App>(s);
    app_->screen(photo::Bytes(static_cast<const uint8_t*>(icc.bytes), static_cast<const uint8_t*>(icc.bytes) + icc.length));

    [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskAny handler:^(NSEvent* e) { [me stir]; return e; }];
    self.timer = [NSTimer timerWithTimeInterval:1 / 60.0 repeats:YES block:^(NSTimer*) { [me tick]; }];
    [NSRunLoop.mainRunLoop addTimer:self.timer forMode:NSRunLoopCommonModes];       // also while the window is resized
    [self stir];
    [self.window makeKeyAndOrderFront:nil];
    [self.window makeFirstResponder:self.view];
    [NSApp activateIgnoringOtherApps:YES];
}

- (void)tick {
    if (!app_ || drawing_) return;
    if (app_->done()) { [self finish]; return; }
    if (waiting_.empty() && !asked_ && !app_->moving() && NSProcessInfo.processInfo.systemUptime > lively_) return;
    [self.view draw];
}

- (void)finish {
    [self.timer invalidate];
    [self.window orderOut:nil];
    app_.reset();
    ImGui_ImplOSX_Shutdown();
    ImGui_ImplMetal_Shutdown();
    ImGui::DestroyContext();
    [NSApp terminate:nil];
}

- (void)mtkView:(MTKView*)view drawableSizeWillChange:(CGSize)size { [self stir]; }

- (void)drawInMTKView:(MTKView*)view {
    if (!app_ || drawing_ || app_->done()) return;
    MTLRenderPassDescriptor* pass = view.currentRenderPassDescriptor;
    if (!pass) return;
    drawing_ = true;
    if (!waiting_.empty()) app_->open(std::exchange(waiting_, {}));
    if (std::exchange(asked_, false)) app_->askToClose();
    ImGui_ImplMetal_NewFrame(pass);
    ImGui_ImplOSX_NewFrame(view);
    ImGui::NewFrame();
    app_->frame();
    ImGui::Render();
    id<MTLCommandBuffer> work = [self.queue commandBuffer];
    id<MTLRenderCommandEncoder> to = [work renderCommandEncoderWithDescriptor:pass];
    ImGui_ImplMetal_RenderDrawData(ImGui::GetDrawData(), work, to);
    [to endEncoding];
    [work presentDrawable:view.currentDrawable];
    [work commit];
    self.window.title = @(app_->title().c_str());
    drawing_ = false;
}

- (BOOL)windowShouldClose:(NSWindow*)w { asked_ = true; [self stir]; return NO; }
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*)app {
    if (!app_) return NSTerminateNow;
    asked_ = true;
    [self stir];
    return NSTerminateCancel;
}
@end

int main(int argc, char** argv) {
    @autoreleasepool {
        const fs::path adobe = support() / "Adobe";
        const std::string first = argc > 1 ? argv[1] : "";
        if (first == "--remove") { if (photo::kForLightroom) photo::removeFromLightroom(adobe); return 0; }
        const bool in = photo::kForLightroom && photo::addToLightroom(adobe, NSBundle.mainBundle.bundlePath.fileSystemRepresentation);
        if (first == "--setup") return 0;               // the installer
        Files files;
        std::error_code e;
        for (int i = 1; i < argc; i++) if (argv[i][0] != '-' && fs::is_regular_file(argv[i], e)) files.push_back(fs::absolute(argv[i], e));

        // started directly while the window is already open: give the photos to that one
        for (NSRunningApplication* other in [NSRunningApplication runningApplicationsWithBundleIdentifier:NSBundle.mainBundle.bundleIdentifier ?: @""]) {
            if ([other isEqual:NSRunningApplication.currentApplication] || !other.bundleURL) continue;
            NSMutableArray<NSURL*>* all = [NSMutableArray new];
            for (auto& f : files) [all addObject:url(f)];
            const dispatch_semaphore_t sent = dispatch_semaphore_create(0);
            void (^after)(NSRunningApplication*, NSError*) = ^(NSRunningApplication*, NSError*) { dispatch_semaphore_signal(sent); };
            NSWorkspaceOpenConfiguration* how = [NSWorkspaceOpenConfiguration configuration];
            if (all.count) [NSWorkspace.sharedWorkspace openURLs:all withApplicationAtURL:other.bundleURL configuration:how completionHandler:after];
            else [NSWorkspace.sharedWorkspace openApplicationAtURL:other.bundleURL configuration:how completionHandler:after];
            dispatch_semaphore_wait(sent, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC));
            return 0;
        }

        NSApplication* app = NSApplication.sharedApplication;
        [NSUserDefaults.standardUserDefaults registerDefaults:@{@"NSTreatUnknownArgumentsAsOpen": @"NO", @"ApplePressAndHoldEnabled": @NO}];
        app.activationPolicy = NSApplicationActivationPolicyRegular;
        PhotoApp* it = [[PhotoApp alloc] initWithFiles:files inMenu:in];
        app.delegate = it;
        [app run];
    }
    return 0;
}
