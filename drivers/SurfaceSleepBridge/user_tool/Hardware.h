#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
io_connect_t openService(const char *name);
id registryValue(io_service_t service, NSString *key);
id serviceValue(const char *name, NSString *key);
NSDictionary *surfaceBatterySnapshot(void);
NSDictionary *cpuSnapshot(void);
BOOL applyAutomaticPowerProfile(BOOL onBattery);
BOOL cpuApply(NSDictionary *snapshot, BOOL restore);
NSDictionary *processIdentity(pid_t pid);
BOOL sameProcess(NSDictionary *record, NSDictionary *current);
BOOL stopped(pid_t pid);
NSArray<NSDictionary *> *candidates(NSArray<NSDictionary *> *paused);
