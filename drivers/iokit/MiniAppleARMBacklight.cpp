/*
 * MiniAppleARMBacklight: a stand-in for Apple's AppleARMBacklight, the service CoreBrightness sets the
 * built-in display's brightness through (the brightness slider of Control Center and of Settings).
 *
 * backboardd's CoreBrightness takes the service that matches {IOPropertyMatch: {backlight-control: true}},
 * reads its IODisplayParameters (brightness, rawBrightness and BrightnessMilliNits, each {min, max, value}),
 * its backlight-calibration-parameters and backlight-marketing-table (without them backboardd reads address 0
 * and is started again, in a loop: nothing of them may be left out), and from then on sets brightness,
 * brightness-nits (nits, 16.16 fixed point) or DisplayBrightness {NitsPhysical, Nits, DisplayBrightnessSliderPosition}
 * on it, and IOMFBBrightnessLevel (nits, 16.16) on the IOMobileFramebuffer, which hands it on to here
 * (MiniAppleARMBacklightFramebufferProperties).
 *
 * The light itself is the kernel's backlight (bsd/dev/board/backlight.c, boot-arg backlight=2): here a request becomes
 * the slider of hw.backlight.level (0 to 1000, hakios_backlight_set_level) and, for a dark panel, hw.backlight.power.
 * The service is made only where that light exists (hakios_backlight_is_active). Boot-arg bl_iokit=0: no service
 * (as before it was here; the libhakios-brightness.dylib of user space then does what it did).
 * Boot-arg bl_trace=1: every request, with the key, the millinits it means and the level it became, with kprintf.
 */

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>

#include "MiniDrivers.h"

extern "C" {
bool hakios_backlight_is_active(void);                  /* bsd/dev/board/backlight.c */
void hakios_backlight_set_level(uint32_t level);
void hakios_backlight_set_power(uint32_t power_state);
}

/*
 * brightness: the panel's own range as the loader's DCS 0x51 sees it (what the kernel's backlight really sends is its
 * own: these are the numbers CoreBrightness reads). BrightnessMilliNits: what CoreBrightness assumes of a display
 * without calibration, 5 to 400 nits. The two are mapped onto each other linearly, as the slider's 0 to 65536 onto the
 * marketing table below.
 */
#define kBLValueMin             5u
#define kBLValueMax             0x1a5eu
#define kBLMilliNitsMin         5000u
#define kBLMilliNitsMid         140000u
#define kBLMilliNitsMax         400000u

/* the nits at evenly spaced points of the slider, 0 to 1: 5 + 395 x^1.55 (through 5, 140 and 400 nits at 0, 0.5 and 1) */
static const uint32_t kBLMarketingMilliNits[] = {
	5000, 16160, 37660, 66190, 100550, 140000, 184050, 232340, 284570, 340520, 400000,
};

static uint64_t
fixed_nits(uint64_t millinits)
{
	return (millinits << 16) / 1000;
}

/* the inverse of CoreBrightness's interpolation of the table: millinits to the slider, 0 to 65536 */
static uint32_t
millinits_to_slider16(uint32_t millinits)
{
	const unsigned segments = sizeof(kBLMarketingMilliNits) / sizeof(kBLMarketingMilliNits[0]) - 1;

	if (millinits <= kBLMarketingMilliNits[0]) {
		return 0;
	}
	if (millinits >= kBLMarketingMilliNits[segments]) {
		return 65536u;
	}
	for (unsigned i = 0; i < segments; i++) {
		uint32_t lo = kBLMarketingMilliNits[i];
		uint32_t hi = kBLMarketingMilliNits[i + 1];

		if (millinits <= hi && hi > lo) {
			uint64_t span = hi - lo;
			uint64_t num = ((uint64_t) i * span + (millinits - lo)) * 65536ULL;
			uint64_t den = (uint64_t) segments * span;

			return (uint32_t) ((num + den / 2) / den);
		}
	}
	return 65536u;
}

static void
set_number(OSDictionary * dict, const char * key, uint64_t value)
{
	OSNumber * number = OSNumber::withNumber(value, 64);

	if (number != NULL) {
		dict->setObject(key, number);
		number->release();
	}
}

/* {min, max, value} */
static OSDictionary *
range(uint64_t min, uint64_t max, uint64_t value)
{
	OSDictionary * dict = OSDictionary::withCapacity(3);

	if (dict != NULL) {
		set_number(dict, "min", min);
		set_number(dict, "max", max);
		set_number(dict, "value", value);
	}
	return dict;
}

class AppleARMBacklight : public IOService
{
	OSDeclareDefaultStructors(AppleARMBacklight);

public:
	virtual IOReturn setProperties(OSObject * properties) APPLE_KEXT_OVERRIDE;
	void publish(uint64_t value, uint64_t millinits);
};

OSDefineMetaClassAndStructors(AppleARMBacklight, IOService);

static struct {
	AppleARMBacklight *     service;
	IOLock *                lock;
	uint64_t                last_millinits;
	uint32_t                last_level;     /* 0: none given yet */
	bool                    service_active; /* the service has asked for a positive brightness: it alone sets the level (IOMFBBrightnessLevel only follows) */
	bool                    we_darkened;    /* the panel is dark by our word (and only then is it ours to light again) */
	bool                    trace;
} bl;

/* IODisplayParameters, whole and new each time: user space may be reading the one before */
void
AppleARMBacklight::publish(uint64_t value, uint64_t millinits)
{
	OSDictionary * parameters = OSDictionary::withCapacity(3);
	OSDictionary * brightness = range(0, 65536u, millinits_to_slider16((uint32_t) millinits));
	OSDictionary * raw = range(kBLValueMin, kBLValueMax, value);
	OSDictionary * nits = range(kBLMilliNitsMin, kBLMilliNitsMax, millinits);

	if (parameters != NULL && brightness != NULL && raw != NULL && nits != NULL) {
		parameters->setObject("brightness", brightness);
		parameters->setObject("rawBrightness", raw);
		parameters->setObject("BrightnessMilliNits", nits);
		setProperty("IODisplayParameters", parameters);
	}
	OSSafeReleaseNULL(nits);
	OSSafeReleaseNULL(raw);
	OSSafeReleaseNULL(brightness);
	OSSafeReleaseNULL(parameters);
}

/* backlight-calibration-parameters, backlight-marketing-table and the three switches, once: they do not change */
static void
publish_calibration(IOService * service)
{
	OSDictionary * calibration = OSDictionary::withCapacity(9);
	uint32_t table[sizeof(kBLMarketingMilliNits) / sizeof(kBLMarketingMilliNits[0])];
	uint32_t zero = 0;
	OSData * marketing;
	OSData * zero_data = OSData::withBytes(&zero, sizeof(zero));

	for (unsigned i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
		table[i] = (uint32_t) fixed_nits(kBLMarketingMilliNits[i]);
	}
	marketing = OSData::withBytes(table, sizeof(table));
	if (calibration != NULL) {
		set_number(calibration, "lMinPanel", fixed_nits(kBLMilliNitsMin));
		set_number(calibration, "lMidPanel", fixed_nits(kBLMilliNitsMid));
		set_number(calibration, "lMaxPanel", fixed_nits(kBLMilliNitsMax));
		set_number(calibration, "lMinProduct", fixed_nits(kBLMilliNitsMin));
		set_number(calibration, "lMidProduct", fixed_nits(kBLMilliNitsMid));
		set_number(calibration, "lMaxProduct", fixed_nits(kBLMilliNitsMax));
		set_number(calibration, "current-for-max-backlight", 0);
		set_number(calibration, "current-for-mid-backlight", 0);
		set_number(calibration, "hardware-max-current-limit", 0);
		service->setProperty("backlight-calibration-parameters", calibration);
	}
	if (marketing != NULL) {
		service->setProperty("backlight-marketing-table", marketing);
	}
	if (zero_data != NULL) {
		service->setProperty("use-AAP", zero_data);
		service->setProperty("use-cabal", zero_data);
		service->setProperty("use-new-AAP-ramp", zero_data);
	}
	OSSafeReleaseNULL(zero_data);
	OSSafeReleaseNULL(marketing);
	OSSafeReleaseNULL(calibration);
}

static uint64_t
clamp_millinits(uint64_t millinits)
{
	return millinits < kBLMilliNitsMin ? kBLMilliNitsMin : millinits > kBLMilliNitsMax ? kBLMilliNitsMax : millinits;
}

/* With bl.lock held: a brightness, in millinits (0: the panel off), from KEY of a request; from_service: not IOMFBBrightnessLevel. */
static void
bl_apply(const char * key, uint64_t millinits, bool from_service)
{
	uint32_t level = 0;

	if (!from_service && bl.service_active) {
		if (bl.trace) {
			kprintf("MiniAppleARMBacklight: %s %llu.%03llu nits: not taken (the service's requests rule)\n", key,
			    millinits / 1000, millinits % 1000);
		}
		return;
	}
	if (millinits == 0) {
		hakios_backlight_set_power(0);
		bl.we_darkened = true;
		if (bl.trace) {
			kprintf("MiniAppleARMBacklight: %s 0: panel off\n", key);
		}
		return;
	}
	millinits = clamp_millinits(millinits);
	level = (uint32_t) ((uint64_t) millinits_to_slider16((uint32_t) millinits) * 1000 / 65536);
	level = level < 1 ? 1 : level > 1000 ? 1000 : level;
	if (from_service) {
		bl.service_active = true;
	}
	if (bl.we_darkened) {
		hakios_backlight_set_power(1);
		bl.we_darkened = false;
	}
	if (level != bl.last_level) {
		hakios_backlight_set_level(level);
		bl.last_level = level;
	}
	bl.last_millinits = millinits;
	if (bl.service != NULL) {
		bl.service->publish(kBLValueMin + (millinits - kBLMilliNitsMin) * (kBLValueMax - kBLValueMin) /
		    (kBLMilliNitsMax - kBLMilliNitsMin), millinits);
	}
	if (bl.trace) {
		kprintf("MiniAppleARMBacklight: %s %llu.%03llu nits -> level %u\n", key, millinits / 1000, millinits % 1000, level);
	}
}

static uint64_t
number_of(OSDictionary * dict, const char * key, bool * found)
{
	OSNumber * number = OSDynamicCast(OSNumber, dict->getObject(key));

	*found = number != NULL;
	return number != NULL ? number->unsigned64BitValue() : 0;
}

/* nits in 16.16 to millinits (a negative one: 0, the panel off) */
static uint64_t
millinits_of_fixed(uint64_t n16)
{
	return (int64_t) n16 <= 0 ? 0 : (n16 * 1000) >> 16;
}

/*
 * brightness (the panel's value, kBLValueMin to kBLValueMax), brightness-nits (16.16), and DisplayBrightness
 * {NitsPhysical, Nits (whole nits), DisplayBrightnessSliderPosition (0 to 65536)}.
 */
IOReturn
AppleARMBacklight::setProperties(OSObject * properties)
{
	OSDictionary * dict = OSDynamicCast(OSDictionary, properties);
	OSDictionary * display;
	bool found;
	uint64_t n;
	IOReturn result = kIOReturnUnsupported;

	if (dict == NULL) {
		return kIOReturnBadArgument;
	}
	IOLockLock(bl.lock);
	display = OSDynamicCast(OSDictionary, dict->getObject("DisplayBrightness"));
	n = number_of(dict, "brightness-nits", &found);
	if (found) {
		bl_apply("brightness-nits", millinits_of_fixed(n), true);
		result = kIOReturnSuccess;
	} else if ((n = number_of(dict, "brightness", &found)), found) {
		if (n == 0) {
			bl_apply("brightness", 0, true);
		} else {
			n = n < kBLValueMin ? kBLValueMin : n > kBLValueMax ? kBLValueMax : n;
			bl_apply("brightness", kBLMilliNitsMin + (n - kBLValueMin) * (kBLMilliNitsMax - kBLMilliNitsMin) /
			    (kBLValueMax - kBLValueMin), true);
		}
		result = kIOReturnSuccess;
	} else if (display != NULL) {
		n = number_of(display, "NitsPhysical", &found);
		if (!found) {
			n = number_of(display, "Nits", &found);
		}
		if (found) {
			bl_apply("DisplayBrightness.Nits", n * 1000, true);
			result = kIOReturnSuccess;
		} else {
			n = number_of(display, "DisplayBrightnessSliderPosition", &found);
			if (found) {
				n = n > 65536 ? 65536 : n;
				/* (the slider position through the table: what CoreBrightness's own mapping would have made of it) */
				const unsigned segments = sizeof(kBLMarketingMilliNits) / sizeof(kBLMarketingMilliNits[0]) - 1;
				uint64_t at = n * segments;
				unsigned i = (unsigned) (at / 65536);
				uint64_t part = at % 65536;
				uint64_t mn = i >= segments ? kBLMarketingMilliNits[segments] :
				    kBLMarketingMilliNits[i] + (kBLMarketingMilliNits[i + 1] - kBLMarketingMilliNits[i]) * part / 65536;

				bl_apply("DisplayBrightness.SliderPosition", n == 0 ? kBLMilliNitsMin : mn, true);
				result = kIOReturnSuccess;
			}
		}
	} else if (bl.trace) {
		kprintf("MiniAppleARMBacklight: setProperties without brightness, brightness-nits or DisplayBrightness: refused\n");
	}
	IOLockUnlock(bl.lock);
	return result;
}

/* IOMobileFramebuffer::setProperties: IOMFBBrightnessLevel (nits, 16.16); anything else is refused, as without this */
IOReturn
MiniAppleARMBacklightFramebufferProperties(OSObject * properties)
{
	OSDictionary * dict = OSDynamicCast(OSDictionary, properties);
	bool found = false;
	uint64_t n16;

	if (dict == NULL || bl.service == NULL) {
		return kIOReturnUnsupported;
	}
	n16 = number_of(dict, "IOMFBBrightnessLevel", &found);
	if (!found) {
		return kIOReturnUnsupported;
	}
	IOLockLock(bl.lock);
	bl_apply("IOMFBBrightnessLevel", millinits_of_fixed(n16), false);
	IOLockUnlock(bl.lock);
	return kIOReturnSuccess;
}

void
MiniAppleARMBacklightStart(IOService * provider)
{
	AppleARMBacklight * backlight;
	uint32_t enable = 1;

	PE_parse_boot_argn("bl_iokit", &enable, sizeof(enable));
	if (enable == 0 || !hakios_backlight_is_active()) {
		return;
	}
	uint32_t trace = 0;
	PE_parse_boot_argn("bl_trace", &trace, sizeof(trace));
	bl.trace = trace != 0;
	backlight = OSTypeAlloc(AppleARMBacklight);
	bl.lock = IOLockAlloc();
	if (bl.lock == NULL || backlight == NULL || !backlight->init()) {
		OSSafeReleaseNULL(backlight);
		IOLog("MiniAppleARMBacklight: cannot create the service\n");
		return;
	}
	/* (the light is where the loader left it: the full brightness, until CoreBrightness says another) */
	bl.last_millinits = kBLMilliNitsMax;
	backlight->setProperty("backlight-control", kOSBooleanTrue);
	backlight->publish(kBLValueMax, kBLMilliNitsMax);
	publish_calibration(backlight);
	if (!backlight->attach(provider)) {
		backlight->release();
		IOLog("MiniAppleARMBacklight: cannot attach the service\n");
		return;
	}
	backlight->setName("backlight");
	if (!backlight->start(provider)) {
		backlight->detach(provider);
		backlight->release();
		return;
	}
	bl.service = backlight;         /* (kept: the requests use it) */
	backlight->registerService();
	IOLog("MiniAppleARMBacklight: brightness %u to %u, %u to %u nits, marketing table of %lu\n", kBLValueMin, kBLValueMax,
	    kBLMilliNitsMin / 1000, kBLMilliNitsMax / 1000, sizeof(kBLMarketingMilliNits) / sizeof(kBLMarketingMilliNits[0]));
}
