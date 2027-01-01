//----------------------------------------------------------------------------------------------------------------------
/// @file App.mm
/// @brief Hosts the UIKit triangle renderer in a scene-based UIKit application under ARC.
//----------------------------------------------------------------------------------------------------------------------

#include "Renderer.h"

#import <QuartzCore/QuartzCore.h>
#import <UIKit/UIKit.h>

#include <cmath>
#include <cstdio>
#include <optional>
#include <string>

namespace {
    enum class AppStatus
    {
        Uninitialized,
        Running,
        Unsupported,
        Failed,
        TornDown,
    };

    const char* statusName(AppStatus status) noexcept
    {
        switch (status)
        {
        case AppStatus::Running: return "running";
        case AppStatus::Unsupported: return "unsupported";
        case AppStatus::Failed: return "failed";
        case AppStatus::TornDown: return "torndown";
        case AppStatus::Uninitialized: return "uninitialized";
        }
        return "uninitialized";
    }

    NSString* toNSString(const std::string& text)
    {
        NSString* result = [[NSString alloc] initWithBytes:text.data() length:text.size() encoding:NSUTF8StringEncoding];
        return result != nil ? result : @"";
    }
} // namespace

@interface RojoRHIMetalView : UIView
- (CAMetalLayer*)metalLayer;
- (rojoRHI::Extent2D)readPixelExtentAndScale;
- (rojoRHI::Extent2D)prepareForSwapchain;
@end

@implementation RojoRHIMetalView

+ (Class)layerClass
{
    return CAMetalLayer.class;
}

- (CAMetalLayer*)metalLayer
{
    return static_cast<CAMetalLayer*>(self.layer);
}

- (CGFloat)currentScale
{
    UIWindowScene* scene = self.window.windowScene;
    if (scene != nil && scene.screen.nativeScale > 0.0)
    {
        return scene.screen.nativeScale;
    }
    const CGFloat traitScale = self.traitCollection.displayScale;
    return traitScale > 0.0 ? traitScale : 1.0;
}

- (rojoRHI::Extent2D)readPixelExtentAndScale
{
    const CGFloat scale = [self currentScale];
    CAMetalLayer* layer = self.metalLayer;
    if (layer.contentsScale != scale)
    {
        layer.contentsScale = scale;
    }
    const CGSize size = self.bounds.size;
    const long width = std::lround(size.width * scale);
    const long height = std::lround(size.height * scale);
    if (width <= 0 || height <= 0)
    {
        return { 0, 0 };
    }
    return { static_cast<uint32_t>(width), static_cast<uint32_t>(height) };
}

- (rojoRHI::Extent2D)prepareForSwapchain
{
    CAMetalLayer* layer = self.metalLayer;
    layer.opaque = YES;
    const rojoRHI::Extent2D extent = [self readPixelExtentAndScale];
    // Set drawableSize only before createSwapchain; Swapchain::resize owns it afterwards.
    layer.drawableSize = CGSizeMake(extent.width, extent.height);
    return extent;
}

@end

@interface RojoRHIViewController : UIViewController
- (void)sceneDidBecomeActive;
- (void)sceneWillResignActive;
- (void)sceneDidEnterBackground;
- (void)tearDown;
@end

@implementation RojoRHIViewController
{
    uikitExample::TriangleRenderer _renderer;
    RojoRHIMetalView* _metalView;
    CADisplayLink* _displayLink;
    CFTimeInterval _startTime;
    // willConnectToSession attaches this controller before the scene appears. viewIsAppearing sets _status once,
    // sceneDidBecomeActive sets _active, and either may arrive first. viewDidAppear reports ready once after
    // viewIsAppearing; sceneWillResignActive clears _active before backgrounding, and sceneDidDisconnect sets
    // _status to TornDown once.
    AppStatus _status;
    BOOL _active;
    BOOL _reportedReady;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor colorWithRed:0.02 green:0.02 blue:0.03 alpha:1.0];

    _metalView = [[RojoRHIMetalView alloc] initWithFrame:self.view.bounds];
    _metalView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    [self.view addSubview:_metalView];
}

- (void)viewIsAppearing:(BOOL)animated
{
    [super viewIsAppearing:animated];
    [self.view layoutIfNeeded];
    if (_status != AppStatus::Uninitialized)
    {
        return;
    }

    const rojoRHI::Extent2D initialExtent = [_metalView prepareForSwapchain];
    const std::optional<uikitExample::CreateFailure> failure = _renderer.create((__bridge void*)_metalView.metalLayer, initialExtent);
    if (!failure)
    {
        _status = AppStatus::Running;
        std::fprintf(stderr, "rojorhi-uikit: createDevice ok: %s\n", _renderer.adapterDescription().c_str());
        std::fflush(stderr);
        if (_active)
        {
            [self startDisplayLink];
        }
        return;
    }

    _metalView.hidden = YES;

    const char* category = uikitExample::errorCategoryName(failure->category);
    std::fprintf(stderr, "rojorhi-uikit: %s %s: %s\n", failure->stage.c_str(), category, failure->message.c_str());
    std::fflush(stderr);

    if (failure->stage == "createDevice" && failure->category == rojoRHI::ErrorCategory::Unsupported)
    {
        _status = AppStatus::Unsupported;
        NSString* text = [NSString stringWithFormat:@"RojoRHI (Metal 4) unavailable\n\n%@", toNSString(failure->message)];
        if (failure->message.find("GPUFamilyMetal4") != std::string::npos)
        {
            text = [text stringByAppendingString:@"\n\nThis example needs an iPhone or iPad whose GPU supports Metal 4; the simulator has none."];
        }
        [self showStatusText:text];
    }
    else
    {
        _status = AppStatus::Failed;
        [self showStatusText:[NSString stringWithFormat:@"RojoRHI failed (%s)\n\n%@", category, toNSString(failure->message)]];
    }
}

- (void)viewDidAppear:(BOOL)animated
{
    [super viewDidAppear:animated];
    if (!_reportedReady)
    {
        _reportedReady = YES;
        std::fprintf(stderr, "rojorhi-uikit: ready status=%s\n", statusName(_status));
        std::fflush(stderr);
    }
}

- (void)showStatusText:(NSString*)text
{
    UILabel* label = [[UILabel alloc] init];
    label.translatesAutoresizingMaskIntoConstraints = NO;
    label.numberOfLines = 0;
    label.textAlignment = NSTextAlignmentCenter;
    label.font = [UIFont preferredFontForTextStyle:UIFontTextStyleBody];
    label.textColor = UIColor.whiteColor;
    label.adjustsFontForContentSizeCategory = YES;
    label.accessibilityIdentifier = @"rojorhi.status";
    label.text = text;
    [self.view addSubview:label];

    UILayoutGuide* safeArea = self.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [label.leadingAnchor constraintGreaterThanOrEqualToAnchor:safeArea.leadingAnchor constant:24.0],
        [label.trailingAnchor constraintLessThanOrEqualToAnchor:safeArea.trailingAnchor constant:-24.0],
        [label.topAnchor constraintGreaterThanOrEqualToAnchor:safeArea.topAnchor constant:24.0],
        [label.bottomAnchor constraintLessThanOrEqualToAnchor:safeArea.bottomAnchor constant:-24.0],
        [label.centerXAnchor constraintEqualToAnchor:safeArea.centerXAnchor],
        [label.centerYAnchor constraintEqualToAnchor:safeArea.centerYAnchor],
    ]];
}

- (void)startDisplayLink
{
    if (_displayLink == nil)
    {
        _displayLink = [CADisplayLink displayLinkWithTarget:self selector:@selector(renderTick:)];
        [_displayLink addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
    }
    _displayLink.paused = NO;
}

- (void)renderTick:(CADisplayLink*)sender
{
    if (!_active || _status != AppStatus::Running)
    {
        return;
    }
    const rojoRHI::Extent2D extent = [_metalView readPixelExtentAndScale];
    if (_startTime == 0.0)
    {
        _startTime = sender.timestamp;
    }
    _renderer.drawFrame(sender.timestamp - _startTime, extent);
}

- (void)sceneDidBecomeActive
{
    if (_status == AppStatus::TornDown)
    {
        return;
    }
    _active = YES;
    if (_status == AppStatus::Running)
    {
        [self startDisplayLink];
    }
}

- (void)sceneWillResignActive
{
    _active = NO;
    _displayLink.paused = YES;
}

- (void)sceneDidEnterBackground
{
    [self sceneWillResignActive];
    _renderer.drain();
}

- (void)tearDown
{
    if (_status == AppStatus::TornDown)
    {
        return;
    }
    _status = AppStatus::TornDown;
    _active = NO;
    // CADisplayLink retains its target until invalidated, so break the cycle explicitly before releasing the view.
    [_displayLink invalidate];
    _displayLink = nil;
    _renderer.destroy();
}

@end

@interface RojoRHISceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow* window;
@property(nonatomic, strong) RojoRHIViewController* viewController;
@end

@implementation RojoRHISceneDelegate

- (void)scene:(UIScene*)scene willConnectToSession:(UISceneSession*)session options:(UISceneConnectionOptions*)connectionOptions
{
    (void)session;
    (void)connectionOptions;
    if (![scene isKindOfClass:UIWindowScene.class])
    {
        return;
    }
    RojoRHIViewController* controller = [[RojoRHIViewController alloc] init];
    UIWindow* window = [[UIWindow alloc] initWithWindowScene:static_cast<UIWindowScene*>(scene)];
    window.rootViewController = controller;
    self.viewController = controller;
    self.window = window;
    [window makeKeyAndVisible];
}

- (void)sceneDidBecomeActive:(UIScene*)scene
{
    (void)scene;
    [self.viewController sceneDidBecomeActive];
}

- (void)sceneWillResignActive:(UIScene*)scene
{
    (void)scene;
    [self.viewController sceneWillResignActive];
}

- (void)sceneDidEnterBackground:(UIScene*)scene
{
    (void)scene;
    [self.viewController sceneDidEnterBackground];
}

- (void)sceneDidDisconnect:(UIScene*)scene
{
    (void)scene;
    // Destroy the swapchain and device before releasing the window so CAMetalLayer outlives them.
    [self.viewController tearDown];
    self.viewController = nil;
    self.window = nil;
}

@end

@interface RojoRHIAppDelegate : UIResponder <UIApplicationDelegate>
@end

@implementation RojoRHIAppDelegate
@end

int main(int argc, char* argv[])
{
    @autoreleasepool
    {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass(RojoRHIAppDelegate.class));
    }
}
