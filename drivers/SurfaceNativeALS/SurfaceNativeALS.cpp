//
//  SurfaceNativeALS.cpp
//  SurfaceNativeALS
//
//  Copyright © 2018 usrsse2. All rights reserved.
//

#include "SurfaceNativeALS.hpp"
#include "../SurfaceALS/SurfaceALSMessage.h"
#include <libkern/c++/OSNumber.h>

OSDefineMetaClassAndStructors(SurfaceNativeALS, IOService)

bool ADDPR(debugEnabled) = true;
uint32_t ADDPR(debugPrintDelay) = 0;

bool SurfaceNativeALS::init(OSDictionary *dict) {
	if (!IOService::init(dict)) {
		SYSLOG("alsd", "failed to init the parent");
		return false;
	}

	atomic_init(&currentLux, UINT32_MAX);
	atomic_init(&forceBits, 0);
	atomic_init(&submissionAttempted, false);
	sampleLock = IOLockAlloc();
	return sampleLock != nullptr;
}

void SurfaceNativeALS::free() {
	if (sampleLock) IOLockFree(sampleLock);
	IOService::free();
}

IOService *SurfaceNativeALS::probe(IOService *provider, SInt32 *score) {
	if (!provider || !provider->metaCast("SurfaceALS"))
		return nullptr;
	return IOService::probe(provider, score);
}

bool SurfaceNativeALS::initializeKeys() {
	ALSSensor sensor {ALSSensor::Type::Unknown7, false, 6, false};
	ALSSensor noSensor {ALSSensor::Type::NoSensor, false, 0, false};
	SMCAmbientLightValue::Value emptyValue;
	lkb backlight;
	lks backlightStatus;
	auto &keys = vsmcPlugin.data;
	constexpr auto readWrite = SMC_KEY_ATTRIBUTE_READ | SMC_KEY_ATTRIBUTE_WRITE;
	constexpr auto readConstant = SMC_KEY_ATTRIBUTE_CONST | SMC_KEY_ATTRIBUTE_READ;

	// VirtualSMC owns each heap value once it is passed into the key API.
	auto forceValue = new ALSForceBits(&forceBits);
	if (!forceValue || !VirtualSMCAPI::addKey(KeyAL, keys,
			VirtualSMCAPI::valueWithUint16(0, forceValue, readWrite)))
		return false;
	if (!VirtualSMCAPI::addKey(KeyALI0, keys, VirtualSMCAPI::valueWithData(
			reinterpret_cast<const SMC_DATA *>(&sensor), sizeof(sensor), SmcKeyTypeAli, nullptr, readConstant)) ||
		!VirtualSMCAPI::addKey(KeyALI1, keys, VirtualSMCAPI::valueWithData(
			reinterpret_cast<const SMC_DATA *>(&noSensor), sizeof(noSensor), SmcKeyTypeAli, nullptr, readConstant)) ||
		!VirtualSMCAPI::addKey(KeyALRV, keys, VirtualSMCAPI::valueWithUint16(1, nullptr, readConstant)))
		return false;

	auto lightValue = new SMCAmbientLightValue(&currentLux, &forceBits);
	return lightValue &&
		VirtualSMCAPI::addKey(KeyALV0, keys, VirtualSMCAPI::valueWithData(
			reinterpret_cast<const SMC_DATA *>(&emptyValue), sizeof(emptyValue), SmcKeyTypeAlv, lightValue, readWrite)) &&
		VirtualSMCAPI::addKey(KeyALV1, keys, VirtualSMCAPI::valueWithData(
			reinterpret_cast<const SMC_DATA *>(&emptyValue), sizeof(emptyValue), SmcKeyTypeAlv, nullptr, readWrite)) &&
		VirtualSMCAPI::addKey(KeyLKSB, keys, VirtualSMCAPI::valueWithData(
			reinterpret_cast<const SMC_DATA *>(&backlight), sizeof(backlight), SmcKeyTypeLkb, nullptr, readWrite)) &&
		VirtualSMCAPI::addKey(KeyLKSS, keys, VirtualSMCAPI::valueWithData(
			reinterpret_cast<const SMC_DATA *>(&backlightStatus), sizeof(backlightStatus), SmcKeyTypeLks, nullptr, readWrite)) &&
		VirtualSMCAPI::addKey(KeyMSLD, keys, VirtualSMCAPI::valueWithUint8(0));
}

bool SurfaceNativeALS::start(IOService *provider) {
	DBGLOG("alsd", "start");

	if (!IOService::start(provider)) {
		SYSLOG("asld", "failed to start the parent");
		return false;
	}

	if (!initializeKeys()) {
		vsmcPlugin.data.deinit();
		SYSLOG("alsd", "failed to initialize VirtualSMC keys");
		return false;
	}

	setProperty("VersionInfo", "1.0.4");
	setProperty("AmbientEstimateValid", false);
	IOLockLock(sampleLock);
	alsdDevice = provider;
	IOLockUnlock(sampleLock);

	vsmcNotifier = VirtualSMCAPI::registerHandler(vsmcNotificationHandler, this);
	if (vsmcNotifier) return true;

	IOLockLock(sampleLock);
	alsdDevice = nullptr;
	IOLockUnlock(sampleLock);
	vsmcPlugin.data.deinit();
	return false;
}

bool SurfaceNativeALS::vsmcNotificationHandler(void *sensors, void *refCon, IOService *vsmc, IONotifier *notifier) {
	if (sensors && vsmc) {
		DBGLOG("asld", "got vsmc notification");
		auto self = static_cast<SurfaceNativeALS *>(sensors);
		if (!vsmc->metaCast("VirtualSMC") ||
			atomic_exchange_explicit(&self->submissionAttempted, true, memory_order_acq_rel))
			return false;
		auto ret = vsmc->callPlatformFunction(VirtualSMCAPI::SubmitPlugin, true, sensors, &self->vsmcPlugin, nullptr, nullptr);
		if (ret == kIOReturnSuccess) {
			DBGLOG("asld", "submitted plugin");
            self->setProperty("VirtualSMCRegistered",true);

            // VirtualSMC keeps pointers to the registered keys for the boot.
            self->retain();
			IOLockLock(self->sampleLock);
			if (self->alsdDevice) {
				self->smcRegistered = true;
				self->refreshSensor();
			}
			IOLockUnlock(self->sampleLock);

			return true;
		} else if (ret != kIOReturnUnsupported) {
			SYSLOG("asld", "plugin submission failure %X", ret);
		} else {
			DBGLOG("asld", "plugin submission to non vsmc");
		}
	} else {
		SYSLOG("asld", "got null vsmc notification");
	}

	return false;
}

IOReturn SurfaceNativeALS::message(UInt32 type, IOService *provider, void *argument) {
	if (type != kSurfaceALSMessageSampleChanged)
		return IOService::message(type, provider, argument);

	IOLockLock(sampleLock);
	if (provider && provider == alsdDevice && smcRegistered) refreshSensor();
	IOLockUnlock(sampleLock);
	return kIOReturnSuccess;
}

// Called with sampleLock held. Reading the provider's cached property never
// enters its workloop or triggers a hardware transaction.
void SurfaceNativeALS::refreshSensor() {
	uint32_t lux = UINT32_MAX;
	OSObject *sample = alsdDevice->copyProperty("AmbientIlluminanceLux");
	if (auto illuminance = OSDynamicCast(OSNumber,sample))
		lux = illuminance->unsigned32BitValue();
	OSSafeReleaseNULL(sample);
	uint32_t previous = atomic_exchange_explicit(&currentLux, lux, memory_order_acq_rel);
	if (lux == previous) return;

	setProperty("AmbientEstimateValid", lux != UINT32_MAX);
	if (lux != UINT32_MAX) setProperty("AmbientEstimatedLux", static_cast<unsigned long long>(lux), 32);
	else removeProperty("AmbientEstimatedLux");
	VirtualSMCAPI::postInterrupt(SmcEventALSChange);
}

void SurfaceNativeALS::stop(IOService *provider) {
    if (vsmcNotifier) { vsmcNotifier->remove(); vsmcNotifier=nullptr; }
    IOLockLock(sampleLock);
    smcRegistered = false;
    alsdDevice = nullptr;
    atomic_store_explicit(&currentLux,UINT32_MAX,memory_order_release);
    IOLockUnlock(sampleLock);
    // VirtualSMC can keep the plugin pointer after it attempts submission.
    if (!atomic_load_explicit(&submissionAttempted, memory_order_acquire))
        vsmcPlugin.data.deinit();
    IOService::stop(provider);
}
