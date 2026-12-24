#import "Hardware.h"
#import <AppKit/AppKit.h>
#import <libproc.h>
#import <sys/proc.h>
#import <math.h>
#import <dlfcn.h>

io_connect_t openService(const char *name) {
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(name));
    io_connect_t connection = 0;
    if (service) {
        IOServiceOpen(service, mach_task_self(), 0, &connection);
        IOObjectRelease(service);
    }
    return connection;
}
id registryValue(io_service_t service, NSString *key) {
    if (!service) return nil;
    return CFBridgingRelease(IORegistryEntryCreateCFProperty(service, (__bridge CFStringRef)key, NULL, 0));
}
id serviceValue(const char *name, NSString *key) {
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(name));
    if (!service) return nil;
    id value = registryValue(service, key);
    IOObjectRelease(service);
    return value;
}
NSDictionary *surfaceBatterySnapshot(void) {
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("SurfaceBattery"));
    if (!service) return @{};
    CFMutableDictionaryRef properties = NULL;
    kern_return_t result = IORegistryEntryCreateCFProperties(service, &properties, NULL, 0);
    IOObjectRelease(service);
    NSDictionary *values = CFBridgingRelease(properties);
    if (result != KERN_SUCCESS || ![values[@"BatteryInstalled"] boolValue]) return @{};
    NSMutableDictionary *snapshot = [NSMutableDictionary new];
    NSDictionary *keys = @{@"CurrentCapacity":@"capacity", @"MaxCapacity":@"maximum",
                           @"ExternalConnected":@"externalPower", @"Voltage":@"millivolts"};
    for (NSString *key in keys) {
        NSNumber *value = values[key];
        if ([value isKindOfClass:NSNumber.class]) snapshot[keys[key]] = value;
    }
    return snapshot;
}
static BOOL readRyzen(io_connect_t c, unsigned sel, void *out, size_t size) {
    size_t n = size;
    return IOConnectCallStructMethod(c, sel, NULL, 0, out, &n) == KERN_SUCCESS && n == size;
}
static BOOL writeRyzen(io_connect_t c, unsigned sel, uint64_t value) {
    return IOConnectCallScalarMethod(c, sel, &value, 1, NULL, NULL) == KERN_SUCCESS;
}
static BOOL cppcOwnsPerformance(void) {
    return [serviceValue("AMDRyzenCPUPowerManagement", @"SurfaceCPPCOwnsPerformance") isEqual:@YES];
}
NSDictionary *cpuSnapshot(void) {
    if (cppcOwnsPerformance()) {
        NSString *state = serviceValue("SurfaceRenoirPower", @"SurfaceCPPCStatus");
        return @{@"policy":@"CPPC autonomous", @"policyStatus":state ?: @"unavailable"};
    }

    io_connect_t c = openService("AMDRyzenCPUPowerManagement");
    if (!c) return nil;
    uint64_t raw[8], state, automatic, economy, boost[2];
    float mhz[8];
    BOOL ok = readRyzen(c, 0, raw, sizeof raw) && readRyzen(c, 1, mhz, sizeof mhz) &&
              readRyzen(c, 9, &state, sizeof state) && readRyzen(c, 11, boost, sizeof boost) &&
              readRyzen(c, 13, &automatic, sizeof automatic) && readRyzen(c, 18, &economy, sizeof economy);
    IOServiceClose(c);
    if (!ok || state >= 8 || !(raw[state] >> 63)) return nil;
    int lowest = -1;
    NSMutableDictionary *frequencies = [NSMutableDictionary new];
    for (int i = 0; i < 8; ++i) {
        if (!(raw[i] >> 63) || !isfinite(mhz[i]) || mhz[i] <= 0) continue;
        frequencies[[NSString stringWithFormat:@"P%d", i]] = @(mhz[i]);
        if (lowest < 0 || mhz[i] < mhz[lowest]) lowest = i;
    }
    if (lowest < 0) return nil;
    return @{@"previous":@(state), @"auto":@(automatic), @"economy":@(economy),
             @"boostSupported":@(boost[0]), @"boost":@(boost[1]), @"minimum":@(lowest), @"MHz":@(mhz[lowest]),
             @"frequenciesMHz":frequencies};
}
BOOL applyAutomaticPowerProfile(BOOL onBattery) {
    if (cppcOwnsPerformance()) return YES;
    io_connect_t c = openService("AMDRyzenCPUPowerManagement");
    if (!c) return NO;
    uint64_t automatic, economy, boost[2];
    BOOL ok = readRyzen(c, 13, &automatic, sizeof automatic);
    if (ok && automatic) {
        BOOL profileOK = readRyzen(c, 18, &economy, sizeof economy) &&
            ((economy != 0) == onBattery || writeRyzen(c, 19, onBattery));
        BOOL boostOK = readRyzen(c, 11, boost, sizeof boost) &&
            (!boost[0] || (boost[1] != 0) == !onBattery || writeRyzen(c, 12, !onBattery));
        ok = profileOK && boostOK;
    }
    IOServiceClose(c);
    return ok;
}
BOOL cpuApply(NSDictionary *s, BOOL restore) {
    if (!s || cppcOwnsPerformance() || [s[@"policy"] isEqual:@"CPPC autonomous"]) return YES;
    io_connect_t c = openService("AMDRyzenCPUPowerManagement");
    if (!c) return NO;
    BOOL ok = writeRyzen(c, 14, 0);
    if ([s[@"boostSupported"] boolValue] && [s[@"boost"] boolValue])
        ok = writeRyzen(c, 12, restore ? 1 : 0) && ok;
    if (ok) ok = writeRyzen(c, 10, [s[restore ? @"previous" : @"minimum"] unsignedLongLongValue]);
    if (restore && [s[@"auto"] boolValue])
        ok = writeRyzen(c, [s[@"economy"] boolValue] ? 19 : 14, 1) && ok;
    IOServiceClose(c);
    return ok;
}
static BOOL info(pid_t pid, struct proc_bsdinfo *out) {
    return proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, out, sizeof *out) == sizeof *out && out->pbi_uid == getuid();
}
NSDictionary *processIdentity(pid_t pid) {
    struct proc_bsdinfo b;
    if (pid < 2 || pid == getpid() || !info(pid, &b)) return nil;
    return @{@"pid":@(pid), @"s":@(b.pbi_start_tvsec), @"us":@(b.pbi_start_tvusec)};
}
BOOL sameProcess(NSDictionary *a, NSDictionary *b) {
    return a && b && [a[@"pid"] isEqual:b[@"pid"]] && [a[@"s"] isEqual:b[@"s"]] && [a[@"us"] isEqual:b[@"us"]];
}
BOOL stopped(pid_t pid) {
    struct proc_bsdinfo b;
    return info(pid, &b) && b.pbi_status == SSTOP;
}
static NSString *pausableBundle(NSRunningApplication *app) {
    NSString *bundle = app.bundleURL.path.stringByResolvingSymlinksInPath;
    if (!bundle.length || app.activationPolicy == NSApplicationActivationPolicyProhibited) return nil;
    if ([bundle hasPrefix:@"/System/Library/"] || [bundle hasPrefix:@"/Library/Apple/"] ||
        [bundle hasPrefix:@"/System/Cryptexes/App/System/Library/"]) return nil;
    NSArray *critical = @[@"com.apple.finder", @"com.apple.Terminal", @"com.googlecode.iterm2",
                           @"dev.warp.Warp-Stable", @"com.apple.ActivityMonitor"];
    if (app.bundleIdentifier && [critical containsObject:app.bundleIdentifier]) return nil;
    return bundle;
}
NSArray<NSDictionary *> *candidates(NSArray<NSDictionary *> *paused) {
    NSMutableArray *result = [NSMutableArray new];
    NSMutableDictionary<NSNumber *, NSString *> *owners = [NSMutableDictionary new];
    NSMutableDictionary<NSNumber *, NSDictionary *> *pausedByPID = [NSMutableDictionary new];
    NSMutableSet<NSNumber *> *listed = [NSMutableSet new];
    for (NSDictionary *record in paused) pausedByPID[record[@"pid"]] = record;
    for (NSRunningApplication *app in NSWorkspace.sharedWorkspace.runningApplications) {
        NSString *bundle = pausableBundle(app);
        if (!bundle) continue;
        pid_t pid = app.processIdentifier;
        NSDictionary *identity = processIdentity(pid);
        if (!identity || [listed containsObject:@(pid)]) continue;
        [listed addObject:@(pid)];
        if (stopped(pid)) {
            if (!sameProcess(identity, pausedByPID[@(pid)])) continue;
        } else {
            [result addObject:identity];
        }
        owners[@(pid)] = [bundle stringByAppendingString:@"/"];
    }
    if (!owners.count) return result;
    // Include private app helpers, including XPC children whose parent is launchd.
    // Shared macOS daemons and processes in independent shells are outside this scope.
    pid_t (*responsible)(pid_t) = dlsym(RTLD_DEFAULT, "responsibility_get_pid_responsible_for_pid");
    int size = proc_listpids(PROC_UID_ONLY, getuid(), NULL, 0);
    if (size <= 0) return result;
    NSMutableData *storage = [NSMutableData dataWithLength:size + 64 * sizeof(pid_t)];
    pid_t *pids = storage.mutableBytes;
    int bytes = proc_listpids(PROC_UID_ONLY, getuid(), pids, (int)storage.length);
    for (int i = 0; i < bytes / (int)sizeof(pid_t); ++i) {
        pid_t pid = pids[i];
        if (pid < 2 || pid == getpid() || [listed containsObject:@(pid)]) continue;
        struct proc_bsdinfo details;
        if (!info(pid, &details) || details.pbi_status == SSTOP) continue;
        NSString *owner = owners[@(details.pbi_ppid)];
        if (!owner && responsible) owner = owners[@(responsible(pid))];
        if (!owner) continue;
        char path[PROC_PIDPATHINFO_MAXSIZE];
        if (!proc_pidpath(pid, path, sizeof path)) continue;
        NSString *executable = [NSString stringWithUTF8String:path];
        if (![executable hasPrefix:owner] && ![executable.lastPathComponent isEqualToString:@"com.apple.WebKit.WebContent"])
            continue;
        NSDictionary *r = processIdentity(pid);
        if (r) [result addObject:r];
    }
    return result;
}
