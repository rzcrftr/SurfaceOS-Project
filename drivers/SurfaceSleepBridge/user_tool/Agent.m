#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <IOKit/IOMessage.h>
#import <IOKit/pwr_mgt/IOPM.h>
#import <IOKit/pwr_mgt/IOPMLib.h>
#import <sys/sysctl.h>
#import <IOKit/ps/IOPowerSources.h>
#import <sys/file.h>
#import <sys/stat.h>
#import <dlfcn.h>
#import "Hardware.h"

extern IOReturn IOPMSleepSystemWithOptions(io_connect_t, CFDictionaryRef);
static const NSTimeInterval awakePollInterval = 1;
static const NSTimeInterval savingPollInterval = 2;
static NSTimeInterval now(void) { return NSProcessInfo.processInfo.systemUptime; }
static NSString *bootID(void) {
    char idbuf[80] = {};
    size_t n = sizeof idbuf;
    if (sysctlbyname("kern.bootsessionuuid", idbuf, &n, NULL, 0) != 0) return nil;
    return [NSString stringWithUTF8String:idbuf];
}
static NSDictionary *session(void) { return CFBridgingRelease(CGSessionCopyCurrentDictionary()); }
static NSString *directory(void) {
    return [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Application Support/SurfaceSoftSleep"];
}
static BOOL writeState(NSDictionary *d, NSString *name) {
    return [d writeToFile:[directory() stringByAppendingPathComponent:name] atomically:YES];
}
static NSString *journalPath(void) { return [directory() stringByAppendingPathComponent:@"restore.plist"]; }
static BOOL runPM(NSString *argument) {
    NSTask *task = [NSTask new];
    task.executableURL = [NSURL fileURLWithPath:@"/usr/bin/pmset"];
    task.arguments = @[argument];
    if (![task launchAndReturnError:nil]) return NO;
    [task waitUntilExit];
    return task.terminationStatus == 0;
}
static void wakeDisplay(void) {
    IOPMAssertionID tickle;
    IOPMAssertionDeclareUserActivity(CFSTR("Surface soft sleep ended"), kIOPMUserActiveLocal, &tickle);
}
static void recordDischarge(NSMutableDictionary *cycle, NSTimeInterval elapsed) {
    cycle[@"seconds"] = @(elapsed);
    NSDictionary *start = cycle[@"startBattery"], *end = cycle[@"endBattery"];
    if (elapsed < 300 || [cycle[@"powerSourceChanged"] boolValue] ||
        ![start[@"externalPower"] isEqual:@NO] || ![end[@"externalPower"] isEqual:@NO]) return;
    NSNumber *maximum = start[@"maximum"];
    if (maximum.doubleValue <= 0 || ![maximum isEqual:end[@"maximum"]] ||
        !start[@"capacity"] || !end[@"capacity"]) return;
    double from = [start[@"capacity"] doubleValue], to = [end[@"capacity"] doubleValue];
    if (from < 0 || from > maximum.doubleValue || to < 0 || to > from) return;
    double perHour = (from - to) * 3600 / elapsed;
    cycle[@"batteryPercentPerHour"] = @(100 * perHour / maximum.doubleValue);
    double startVoltage = [start[@"millivolts"] doubleValue], endVoltage = [end[@"millivolts"] doubleValue];
    if (startVoltage >= 5000 && startVoltage <= 10000 && endVoltage >= 5000 && endVoltage <= 10000)
        cycle[@"estimatedMeanWatts"] = @(perHour * (startVoltage + endVoltage) / 2000000);
}
static BOOL keySince(NSTimeInterval start) {
    double age = now() - start;
    const CGEventType kinds[] = {kCGEventKeyDown, kCGEventFlagsChanged};
    for (size_t i = 0; i < sizeof kinds / sizeof kinds[0]; ++i) {
        double idle = CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateHIDSystemState, kinds[i]);
        if (idle >= 0 && idle < age) return YES;
    }
    return NO;
}
@interface Agent : NSObject <NSApplicationDelegate>
@end
@interface Agent (PowerSource)
- (void)powerSourceChanged;
- (void)systemPowerMessage:(natural_t)message argument:(void *)argument;
- (void)lidChanged:(BOOL)closed;
@end
static void powerChanged(void *context) {
    [(__bridge Agent *)context powerSourceChanged];
}
static void systemPowerChanged(void *context, io_service_t service, natural_t message, void *argument) {
    [(__bridge Agent *)context systemPowerMessage:message argument:argument];
}
static void lidStateChanged(void *context, io_service_t service, natural_t message, void *argument) {
    if (message == kIOPMMessageClamshellStateChange)
        [(__bridge Agent *)context lidChanged:((uintptr_t)argument & kClamshellStateBit) != 0];
}
@implementation Agent {
    NSStatusItem *item;
    NSMenuItem *bridgeStatus;
    NSMutableDictionary *journal;
    NSString *boot;
    io_connect_t bridge;
    uint64_t sequence;
    BOOL hasSequence, ready, lockedNotice, hibernateAttempted, systemSleeping;
    NSNumber *lastLid, *lastButton;
    NSMutableDictionary *measurement;
    NSTimeInterval locking, entered, lastBridgeTry, lastRecoveryTry, hibernatePending, ignoreSleepRequestsUntil;
    IOPMAssertionID idleAssertion;
    dispatch_source_t quitSource;
    CFRunLoopSourceRef powerSource;
    IONotificationPortRef systemPowerPort;
    io_connect_t systemPowerConnection;
    io_object_t systemPowerNotifier, lidNotifier;
    io_service_t rootDomain, powerButton;
    NSTimer *timer;
    NSTimeInterval hibernateAfter;
    NSDictionary *cpuFrequencies;
    NSString *cpuPolicy;
    BOOL cppcMinimumRequested;
    NSTimeInterval lastMinimumRequest;
    NSTimeInterval lastPowerCheck, nextPowerRetry;
    NSNumber *appliedExternalPower;
    int instanceLock;
}
- (void)publish {
    NSString *phase = systemSleeping ? @"system-sleep" : hibernatePending ? @"hibernate-requested" :
        entered ? @"saving" : locking ? @"locking" : journal ? @"recovering" : @"awake";
    bridgeStatus.title = ready ? @"Меню  і кнопка підключені" : @"Меню  і кнопка ще не підключені";
    writeState(@{@"phase":phase, @"nativeMenuAndButton":@(ready), @"boot":boot,
                 @"agentPID":@(getpid()), @"hibernateAfterSeconds":@(hibernateAfter),
                 @"systemPowerNotifications":@(systemPowerConnection != 0), @"lidNotifications":@(lidNotifier != 0),
                 @"cpuFrequenciesMHz":cpuFrequencies ?: @{}, @"cpuPolicy":cpuPolicy ?: @"unavailable", @"version":@2}, @"status.plist");
}
- (void)setPollInterval:(NSTimeInterval)interval {
    [timer invalidate];
    timer = [NSTimer timerWithTimeInterval:interval repeats:YES block:^(NSTimer *t) { [self tick]; }];
    timer.tolerance = interval * 0.2;
    [NSRunLoop.mainRunLoop addTimer:timer forMode:NSRunLoopCommonModes];
}
- (BOOL)recover {
    if (!journal) return YES;
    NSMutableArray *pending = [NSMutableArray new];
    for (NSDictionary *r in [journal[@"processes"] reverseObjectEnumerator]) {
        pid_t pid = [r[@"pid"] intValue];
        // PID plus start time also identifies a process that survived hibernation.
        if (sameProcess(r, processIdentity(pid)) && kill(pid, SIGCONT) < 0 && errno != ESRCH)
            [pending addObject:r];
    }
    journal[@"processes"] = [[[pending reverseObjectEnumerator] allObjects] mutableCopy];
    BOOL cpuRestored = ![journal[@"boot"] isEqual:boot] || cpuApply(journal[@"cpu"], YES);
    if (cpuRestored) [journal removeObjectForKey:@"cpu"];
    BOOL done = cpuRestored && !pending.count;
    if (!done) writeState(journal, @"restore.plist");
    if (done && ![NSFileManager.defaultManager removeItemAtPath:journalPath() error:nil] &&
        [NSFileManager.defaultManager fileExistsAtPath:journalPath()]) done = NO;
    if (done) {
        journal = nil;
        appliedExternalPower = nil;
        nextPowerRetry = 0;
        [self powerSourceChanged];
    }
    return done;
}
- (void)finishMeasurement {
    if (measurement) {
        measurement[@"end"] = [NSDate date];
        measurement[@"endBattery"] = surfaceBatterySnapshot();
        recordDischarge(measurement, now() - entered);
        writeState(measurement, @"last-cycle.plist");
        measurement = nil;
    }
}
- (BOOL)requestCPPCMinimum {
    if (![cpuPolicy isEqual:@"CPPC autonomous"] || !bridge) return NO;
    lastMinimumRequest = now();
    const BOOL applied = IOConnectCallScalarMethod(bridge, 2, NULL, 0, NULL, NULL) == KERN_SUCCESS;
    cppcMinimumRequested = cppcMinimumRequested || applied;
    return applied;
}
- (void)releaseCPPCMinimum {
    if (cppcMinimumRequested && bridge)
        IOConnectCallScalarMethod(bridge, 3, NULL, 0, NULL, NULL);
    cppcMinimumRequested = NO;
    lastMinimumRequest = 0;
}
- (void)finish:(BOOL)light {
    [self releaseCPPCMinimum];
    [self finishMeasurement];
    locking = entered = hibernatePending = 0;
    [self setPollInterval:awakePollInterval];
    [self recover];
    if (idleAssertion) { IOPMAssertionRelease(idleAssertion); idleAssertion = 0; }
    if (light) wakeDisplay();
    [self publish];
}
- (BOOL)consoleUser {
    struct stat st;
    return stat("/dev/console", &st) == 0 && st.st_uid == getuid();
}
- (void)begin:(id)sender {
    if (systemSleeping || locking || entered || hibernatePending || journal || ![self consoleUser]) return;
    typedef void (*LockFn)(void);
    static void *login;
    if (!login) login = dlopen("/System/Library/PrivateFrameworks/login.framework/Versions/A/login", RTLD_LAZY);
    LockFn lockScreen = login ? (LockFn)dlsym(login, "SACLockScreenImmediate") : NULL;
    if (!lockScreen) { NSLog(@"Lock Screen API unavailable"); return; }
    if (IOPMAssertionCreateWithName(kIOPMAssertionTypePreventUserIdleSystemSleep, kIOPMAssertionLevelOn,
        CFSTR("Surface soft sleep"), &idleAssertion) != kIOReturnSuccess) return;
    locking = now();
    lastLid = registryValue(rootDomain, @"AppleClamshellState") ?: serviceValue("IOPMrootDomain", @"AppleClamshellState");
    hibernateAttempted = NO;
    lockScreen();
    [self publish];
}
- (BOOL)applySaving {
    NSDictionary *cpu = cpuSnapshot();
    journal = [@{@"boot":boot, @"processes":[NSMutableArray new]} mutableCopy];
    if (cpu && !cpu[@"policy"]) journal[@"cpu"] = cpu;
    else if (cpu[@"policy"]) journal[@"cpuPolicy"] = cpu[@"policy"];
    if (!writeState(journal, @"restore.plist")) { journal = nil; return NO; }
    if (![self pauseApplications] || !cpuApply(cpu, NO)) return NO;
    return runPM(@"displaysleepnow");
}
- (BOOL)pauseApplications {
    NSMutableArray *owned = journal[@"processes"];
    for (NSDictionary *r in candidates(owned)) {
        pid_t pid = [r[@"pid"] intValue];
        if (!sameProcess(r, processIdentity(pid)) || stopped(pid)) continue;
        BOOL added = ![owned containsObject:r];
        if (added) {
            [owned addObject:r];
            if (!writeState(journal, @"restore.plist")) { [owned removeLastObject]; return NO; }
        }
        if (kill(pid, SIGSTOP) != 0 && added) {
            [owned removeLastObject];
            if (!writeState(journal, @"restore.plist")) return NO;
        }
    }
    return YES;
}
- (void)enterLocked {
    entered = now();
    locking = 0;
    if (![self applySaving]) { [self finish:YES]; return; }
    if ([self requestCPPCMinimum]) journal[@"cpuPolicy"] = @"CPPC soft-sleep minimum";
    measurement = [@{@"start":[NSDate date], @"startBattery":surfaceBatterySnapshot(),
                      @"pausedProcesses":@([journal[@"processes"] count]),
                      @"cpuPolicy":journal[@"cpuPolicy"] ?: @"legacy P-state"} mutableCopy];
    if (journal[@"cpu"][@"MHz"]) measurement[@"cpuTargetMHz"] = journal[@"cpu"][@"MHz"];
    [self setPollInterval:savingPollInterval];
    NSLog(@"Soft sleep active. Paused %@ apps, CPU policy %@",
          @([journal[@"processes"] count]), measurement[@"cpuPolicy"]);
    [self publish];
}
- (void)hibernate {
    [self releaseCPPCMinimum];
    hibernateAttempted = YES;
    if (!ready) return;
    io_connect_t pm = IOPMFindPowerManagement(kIOMainPortDefault);
    if (!pm) return;
    [self finishMeasurement];
    // Resume processes before XNU writes the image, including in case of a cold restart.
    if (![self recover]) { IOServiceClose(pm); [self finish:YES]; return; }
    if (idleAssertion) { IOPMAssertionRelease(idleAssertion); idleAssertion = 0; }
    IOReturn rc = KERN_SUCCESS;
    if (bridge) rc = IOConnectCallScalarMethod(bridge, 1, NULL, 0, NULL, NULL);
    if (rc == KERN_SUCCESS)
        rc = IOPMSleepSystemWithOptions(pm, (__bridge CFDictionaryRef)@{@"Hibernate Mode":@25});
    IOServiceClose(pm);
    NSLog(@"Hibernate request returned 0x%x", rc);
    if (rc == KERN_SUCCESS) { hibernatePending = now(); [self publish]; }
    else [self fallbackAfterHibernate];
}
- (void)fallbackAfterHibernate {
    BOOL stillLocked = [session()[@"CGSSessionScreenIsLocked"] boolValue] || lockedNotice;
    [self finish:!stillLocked];
    if (stillLocked && IOPMAssertionCreateWithName(kIOPMAssertionTypePreventUserIdleSystemSleep, kIOPMAssertionLevelOn,
        CFSTR("Surface soft sleep"), &idleAssertion) == kIOReturnSuccess) [self enterLocked];
}
- (BOOL)pollBridge {
    if (!bridge && now() - lastBridgeTry > 5 && [self consoleUser]) {
        lastBridgeTry = now();
        bridge = openService("SurfaceSleepBridge");
    }
    BOOL before = ready;
    uint64_t value = 0;
    uint32_t count = 1;
    if (bridge && ![self consoleUser]) { IOServiceClose(bridge); bridge = 0; }
    ready = bridge && IOConnectCallScalarMethod(bridge, 0, NULL, 0, &value, &count) == KERN_SUCCESS && count == 1;
    BOOL changed = ready && hasSequence && value != sequence;
    hasSequence = ready;
    sequence = value;
    if (!ready && bridge) { IOServiceClose(bridge); bridge = 0; }
    if (before != ready) [self publish];
    return changed;
}
- (void)powerSourceChanged {
    lastPowerCheck = now();
    if (systemSleeping || locking || (journal && !entered) || ![self consoleUser]) return;
    NSNumber *external = serviceValue("SurfaceBattery", @"ExternalConnected");
    if (entered) {
        NSNumber *initial = measurement[@"startBattery"][@"externalPower"];
        if (initial && external && ![initial isEqual:external]) measurement[@"powerSourceChanged"] = @YES;
        return;
    }
    if (lastPowerCheck < nextPowerRetry) return;
    nextPowerRetry = 0;
    if (![external isKindOfClass:NSNumber.class] || [appliedExternalPower isEqual:external]) return;
    if (applyAutomaticPowerProfile(!external.boolValue)) {
        appliedExternalPower = external;
        nextPowerRetry = 0;
    } else {
        appliedExternalPower = nil;
        nextPowerRetry = lastPowerCheck + 5;
    }
}
- (void)lidChanged:(BOOL)closed {
    BOOL opened = lastLid.boolValue && !closed;
    lastLid = @(closed);
    if (opened && (locking || entered)) [self finish:YES];
}
- (void)systemDidWake {
    systemSleeping = NO;
    appliedExternalPower = nil;
    nextPowerRetry = 0;
    if (entered || locking || journal) [self finish:YES];
    [self powerSourceChanged];
    [self publish];
}
- (void)systemPowerMessage:(natural_t)message argument:(void *)argument {
    if (message == kIOMessageSystemWillSleep) {
        systemSleeping = YES;
        if (entered || locking || journal) [self finish:NO];
        else [self publish];
    }
    if (systemPowerConnection && (message == kIOMessageCanSystemSleep || message == kIOMessageSystemWillSleep))
        IOAllowPowerChange(systemPowerConnection, (long)argument);
    if (message == kIOMessageSystemHasPoweredOn || (message == kIOMessageSystemWillNotSleep && systemSleeping))
        [self systemDidWake];
}
- (void)tick {
    if (systemSleeping) return;
    NSTimeInterval time = now();
    if (time - lastPowerCheck >= 30 || (nextPowerRetry && time >= nextPowerRetry))
        [self powerSourceChanged];
    BOOL request = [self pollBridge];
    BOOL buttonPressed = NO;
    if (ready) {
        if (!powerButton) powerButton = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("SurfacePowerButton"));
        NSNumber *button = registryValue(powerButton, @"NativePowerButtonNotifications");
        if (!button && powerButton) { IOObjectRelease(powerButton); powerButton = 0; }
        buttonPressed = button && lastButton && ![lastButton isEqual:button];
        lastButton = button;
    }
    if (!locking && !entered) {
        if (journal && now() - lastRecoveryTry > 5) { lastRecoveryTry = now(); [self recover]; [self publish]; }
        if (time >= ignoreSleepRequestsUntil && (request || buttonPressed)) [self begin:nil];
        return;
    }
    if (![self consoleUser]) { [self finish:NO]; return; }
    if (!lidNotifier) {
        NSNumber *lid = registryValue(rootDomain, @"AppleClamshellState") ?: serviceValue("IOPMrootDomain", @"AppleClamshellState");
        if (lid) [self lidChanged:lid.boolValue];
        if (!locking && !entered) return;
    }
    if (locking) {
        if (lockedNotice || [session()[@"CGSSessionScreenIsLocked"] boolValue]) [self enterLocked];
        else if (now() - locking > 8) { NSLog(@"Lock Screen did not confirm"); [self finish:NO]; }
        return;
    }
    if (hibernatePending) {
        if (buttonPressed || keySince(hibernatePending)) {
            if (buttonPressed) ignoreSleepRequestsUntil = time + 2 * awakePollInterval;
            [self finish:YES];
        }
        else if (now() - hibernatePending > 90) [self fallbackAfterHibernate];
        return;
    }
    if (measurement && !measurement[@"gpuSampleAfter15s"] && now() - entered >= 15) {
        NSDictionary *stats = serviceValue("AMDRadeonX5000_AMDVega10GraphicsAccelerator", @"PerformanceStatistics");
        measurement[@"gpuSampleAfter15s"] = stats[@"Core Clock(MHz)"] ?: @"unavailable";
    }
    if ((buttonPressed && time - entered >= savingPollInterval) || keySince(entered)) {
        if (buttonPressed) ignoreSleepRequestsUntil = time + 2 * awakePollInterval;
        [self finish:YES];
        return;
    }
    if ([cpuPolicy isEqual:@"CPPC autonomous"] && time - lastMinimumRequest >= 10 &&
        [self requestCPPCMinimum])
        measurement[@"cpuPolicy"] = @"CPPC soft-sleep minimum";
    if (hibernateAfter > 0 && !hibernateAttempted && now() - entered >= hibernateAfter) [self hibernate];
}
- (void)applicationDidFinishLaunching:(NSNotification *)note {
    boot = bootID();
    if (!boot || ![NSFileManager.defaultManager createDirectoryAtPath:directory() withIntermediateDirectories:YES
        attributes:@{NSFilePosixPermissions:@0700} error:nil]) { [NSApp terminate:nil]; return; }
    instanceLock = open([[directory() stringByAppendingPathComponent:@"instance.lock"] fileSystemRepresentation],
                        O_RDWR|O_CREAT|O_CLOEXEC, 0600);
    if (instanceLock < 0 || flock(instanceLock, LOCK_EX|LOCK_NB)) { [NSApp terminate:nil]; return; }
    journal = [NSMutableDictionary dictionaryWithContentsOfFile:journalPath()];
    hibernateAfter = [NSUserDefaults.standardUserDefaults doubleForKey:@"HibernateAfterSeconds"];
    NSDictionary *cpu = cpuSnapshot();
    cpuFrequencies = cpu[@"frequenciesMHz"];
    cpuPolicy = cpu[@"policy"] ?: (cpu ? @"legacy P-state" : @"unavailable");
    [self recover];
    item = [NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
    item.button.image = [NSImage imageWithSystemSymbolName:@"moon.zzz" accessibilityDescription:@"Сон Surface"];
    item.button.toolTip = @"Сон Surface";
    NSMenu *menu = [NSMenu new];
    [menu addItemWithTitle:@"Увімкнути сон Surface" action:@selector(begin:) keyEquivalent:@""].target = self;
    bridgeStatus = [menu addItemWithTitle:@"" action:NULL keyEquivalent:@""];
    item.menu = menu;
    NSOperationQueue *main = NSOperationQueue.mainQueue;
    NSDistributedNotificationCenter *distributed = NSDistributedNotificationCenter.defaultCenter;
    [distributed addObserverForName:@"com.apple.screenIsLocked" object:nil queue:main usingBlock:^(NSNotification *n) {
        self->lockedNotice = YES;
    }];
    [distributed addObserverForName:@"com.apple.screenIsUnlocked" object:nil queue:main usingBlock:^(NSNotification *n) {
        self->lockedNotice = NO;
        if (self->entered || self->locking) [self finish:NO];
    }];
    NSNotificationCenter *workspace = NSWorkspace.sharedWorkspace.notificationCenter;
    [workspace addObserverForName:NSWorkspaceWillSleepNotification object:nil queue:main usingBlock:^(NSNotification *n) {
        if (!self->systemPowerConnection) [self systemPowerMessage:kIOMessageSystemWillSleep argument:NULL];
    }];
    [workspace addObserverForName:NSWorkspaceDidWakeNotification object:nil
        queue:main usingBlock:^(NSNotification *n) { [self systemDidWake]; }];
    [workspace addObserverForName:NSWorkspaceScreensDidWakeNotification object:nil
        queue:main usingBlock:^(NSNotification *n) { if (self->entered && !self->hibernatePending) [self finish:NO]; }];
    [workspace addObserverForName:NSWorkspaceDidLaunchApplicationNotification object:nil queue:main usingBlock:^(NSNotification *n) {
        if (!self->entered || self->hibernatePending || !self->journal) return;
        if ([self pauseApplications]) self->measurement[@"pausedProcesses"] = @([self->journal[@"processes"] count]);
        else [self finish:YES];
    }];
    signal(SIGTERM, SIG_IGN);
    quitSource = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGTERM, 0, dispatch_get_main_queue());
    dispatch_source_set_event_handler(quitSource, ^{ [NSApp terminate:nil]; });
    dispatch_resume(quitSource);
    powerSource = IOPSNotificationCreateRunLoopSource(powerChanged, (__bridge void *)self);
    if (powerSource) CFRunLoopAddSource(CFRunLoopGetMain(), powerSource, kCFRunLoopCommonModes);
    systemPowerConnection = IORegisterForSystemPower((__bridge void *)self, &systemPowerPort,
        systemPowerChanged, &systemPowerNotifier);
    rootDomain = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IOPMrootDomain"));
    CFRunLoopSourceRef notifications = systemPowerPort ? IONotificationPortGetRunLoopSource(systemPowerPort) : NULL;
    if (notifications) {
        CFRunLoopAddSource(CFRunLoopGetMain(), notifications, kCFRunLoopCommonModes);
        if (rootDomain)
            IOServiceAddInterestNotification(systemPowerPort, rootDomain, kIOGeneralInterest,
                lidStateChanged, (__bridge void *)self, &lidNotifier);
    }
    [self powerSourceChanged];
    [self tick];
    [self publish];
    [self setPollInterval:awakePollInterval];
}
- (void)applicationWillTerminate:(NSNotification *)note {
    if (powerSource) {
        CFRunLoopSourceInvalidate(powerSource);
        CFRelease(powerSource);
    }
    if (locking || entered || journal) [self finish:YES];
    [timer invalidate];
    if (lidNotifier) IOObjectRelease(lidNotifier);
    if (systemPowerNotifier) IODeregisterForSystemPower(&systemPowerNotifier);
    if (systemPowerConnection) IOServiceClose(systemPowerConnection);
    if (systemPowerPort) IONotificationPortDestroy(systemPowerPort);
    if (rootDomain) IOObjectRelease(rootDomain);
    if (powerButton) IOObjectRelease(powerButton);
    if (bridge) IOServiceClose(bridge);
}
@end
int main(int argc, const char **argv) {
    @autoreleasepool {
        if (argc == 2 && !strcmp(argv[1],"status")) {
            NSDictionary *s = [NSDictionary dictionaryWithContentsOfFile:[directory() stringByAppendingPathComponent:@"status.plist"]];
            NSLog(@"Agent %@; CPU %@; eligible apps %@", s, cpuSnapshot(), candidates(nil));
            return 0;
        }
        NSApplication *app = NSApplication.sharedApplication;
        [app setActivationPolicy:NSApplicationActivationPolicyAccessory];
        __attribute__((objc_precise_lifetime)) Agent *delegate = [Agent new];
        app.delegate = delegate;
        [app run];
        (void)delegate;
    }
}
