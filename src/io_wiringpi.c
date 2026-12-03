#include <stdio.h>
#include <string.h>
#include <time.h>
#include <dlfcn.h>
#include <unistd.h>
#include <stdarg.h>
#include <stdint.h>
#include <sys/time.h>

#include "io_wiringpi.h"

// Active pin assignments
static int pin_tck;
static int pin_tdi;
static int pin_tdo;
static int pin_tms;
static int pin_trstb;

// WiringPi constants
#define WPI_OUTPUT 1
#define WPI_INPUT  0
#define HIGH       1
#define LOW        0

// Function pointers for wiringPi
static void *wpi_handle = NULL;

typedef int  (*wiringPiSetupGpio_t)(void);
typedef void (*pinMode_t)(int pin, int mode);
typedef void (*digitalWrite_t)(int pin, int value);
typedef int  (*digitalRead_t)(int pin);

static wiringPiSetupGpio_t wp_setupGpio;
static pinMode_t wp_pinMode;
static digitalWrite_t wp_digitalWrite;
static digitalRead_t wp_digitalRead;

static int vlevel = 0;
static unsigned int half_period_ns = 0; // requested TCK half-period
static unsigned int min_period_ns = 0;  // fastest full TCK period, from calibration
static unsigned int period_ns = 0;      // TCK period in use

// Delays at least this long sleep for most of the wait to save CPU; the
// rest is always spun, because nanosleep usually overshoots by tens of us.
#define SLEEP_THRESHOLD_NS 100000
#define SPIN_MARGIN_NS     80000

static inline uint64_t now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

// Wait until the absolute time deadline. Deadlines are advanced from the
// previous edge, not from "now", so time spent in GPIO calls is absorbed
// into the delay instead of being added to it.
static inline void wait_until(uint64_t deadline)
{
	uint64_t t = now_ns();

	if (t >= deadline)
		return;
	if (deadline - t >= SLEEP_THRESHOLD_NS) {
		uint64_t sleep = deadline - t - SPIN_MARGIN_NS;
		struct timespec ts = { sleep / 1000000000ULL, sleep % 1000000000ULL };
		nanosleep(&ts, NULL);
	}
	while (now_ns() < deadline)
		;
}

static void log_write(const char *level, const char *fmt, ...)
{
	char timestamp[32];
	struct timeval tv;
	struct tm tm;

	gettimeofday(&tv, NULL);
	localtime_r(&tv.tv_sec, &tm);
	strftime(timestamp, sizeof(timestamp), "%Y-%m-%dT%H:%M:%S", &tm);

	fprintf(stderr, "[%s.%03ld] [%s] ", timestamp, tv.tv_usec / 1000, level);

	va_list args;
	va_start(args, fmt);
	vfprintf(stderr, fmt, args);
	va_end(args);

	fprintf(stderr, "\n");
}

// Measure the time one TCK cycle takes with no delay: the GPIO calls of
// io_scan (4 writes and a read) plus its two clock reads. TDI is written instead of TCK, so the target sees no clock
// edges and its TAP state is not disturbed.
static unsigned int calibrate(void)
{
	const int cycles = 20000;
	uint64_t best = UINT64_MAX;
	int run, i;

	for (run = 0; run < 3; run++) {
		uint64_t start = now_ns();
		for (i = 0; i < cycles; i++) {
			wp_digitalWrite(pin_tdi, i & 1);
			wp_digitalWrite(pin_tdi, i & 1);
			wait_until(0);
			wp_digitalWrite(pin_tdi, i & 1);
			wait_until(0);
			(void)wp_digitalRead(pin_tdo);
			wp_digitalWrite(pin_tdi, LOW);
		}
		uint64_t elapsed = now_ns() - start;
		if (elapsed < best)
			best = elapsed;
	}
	return (unsigned int)((best + cycles - 1) / cycles);
}

int io_init(jtag_pins_t *pins, unsigned long frequency, int verbosity)
{
	vlevel = verbosity;

	// Set pin assignments (use defaults if not specified)
	pin_tck = (pins && pins->tck >= 0) ? pins->tck : DEFAULT_TCK;
	pin_tdi = (pins && pins->tdi >= 0) ? pins->tdi : DEFAULT_TDI;
	pin_tdo = (pins && pins->tdo >= 0) ? pins->tdo : DEFAULT_TDO;
	pin_tms = (pins && pins->tms >= 0) ? pins->tms : DEFAULT_TMS;
	pin_trstb = (pins && pins->trstb >= 0) ? pins->trstb : DEFAULT_TRSTB;

	// Load libwiringPi dynamically
	wpi_handle = dlopen("libwiringPi.so", RTLD_NOW);
	if (!wpi_handle) {
		log_write("ERROR", "Failed to load libwiringPi.so: %s", dlerror());
		return 1;
	}

	// Resolve functions
	wp_setupGpio = (wiringPiSetupGpio_t)dlsym(wpi_handle, "wiringPiSetupGpio");
	wp_pinMode = (pinMode_t)dlsym(wpi_handle, "pinMode");
	wp_digitalWrite = (digitalWrite_t)dlsym(wpi_handle, "digitalWrite");
	wp_digitalRead = (digitalRead_t)dlsym(wpi_handle, "digitalRead");

	if (!wp_setupGpio || !wp_pinMode || !wp_digitalWrite || !wp_digitalRead) {
		log_write("ERROR", "Failed to resolve wiringPi symbols: %s", dlerror());
		dlclose(wpi_handle);
		wpi_handle = NULL;
		return 1;
	}

	// Initialize wiringPi with BCM GPIO numbering
	if (wp_setupGpio() == -1) {
		log_write("ERROR", "wiringPiSetupGpio failed");
		dlclose(wpi_handle);
		wpi_handle = NULL;
		return 1;
	}

	// Configure pins
	wp_pinMode(pin_tck, WPI_OUTPUT);
	wp_pinMode(pin_tdi, WPI_OUTPUT);
	wp_pinMode(pin_tdo, WPI_INPUT);
	wp_pinMode(pin_tms, WPI_OUTPUT);

	// Configure TRSTB if enabled (active-low: HIGH = deasserted)
	if (pin_trstb >= 0) {
		wp_pinMode(pin_trstb, WPI_OUTPUT);
		// Assert TRST (LOW) on init - will be deasserted when a connection is made
		wp_digitalWrite(pin_trstb, LOW);
	}

	// Set initial state
	wp_digitalWrite(pin_tck, LOW);
	wp_digitalWrite(pin_tdi, LOW);
	wp_digitalWrite(pin_tms, HIGH);

	min_period_ns = calibrate();
	if (min_period_ns == 0)
		min_period_ns = 1;
	if (vlevel > 0)
		log_write("INFO", "GPIO calibration: fastest TCK cycle is %u ns, max TCK ~%.1f kHz",
		          min_period_ns, 1e6 / min_period_ns);

	// Forced frequency, or 1 kHz until the client sends settck:
	io_set_period(frequency > 0 ? (unsigned int)(1000000000UL / frequency) : 1000000);
	if (frequency > 0 && vlevel > 0)
		log_write("INFO", "TCK period %u ns requested, %u ns achievable", (unsigned int)(1000000000UL / frequency), period_ns);

	if (vlevel > 0) {
		char msg[128];
		int pos;
		pos = snprintf(msg, sizeof(msg), "wiringPi JTAG initialized: TCK=GPIO%d TDI=GPIO%d TDO=GPIO%d TMS=GPIO%d",
		               pin_tck, pin_tdi, pin_tdo, pin_tms);
		if (pin_trstb >= 0)
			pos += snprintf(msg + pos, sizeof(msg) - pos, " TRSTB=GPIO%d", pin_trstb);
		else
			pos += snprintf(msg + pos, sizeof(msg) - pos, " TRSTB=disabled");
		log_write("INFO", "%s", msg);
	}

	return 0;
}

// period - desired JTAG TCK period in ns
//
// return: if error, return an error code < 0
//         if success, return the actual period in ns
//
//         which is never shorter than the calibrated minimum
//
int io_set_period(unsigned int period)
{
	if (period < min_period_ns)
		period = min_period_ns;
	if (period > 0x7fffffff)
		period = 0x7fffffff;
	period_ns = period;
	half_period_ns = period / 2;
	return (int)period;
}

int io_get_period(void)
{
	return (int)period_ns;
}

int io_scan(const unsigned char *TMS, const unsigned char *TDI, unsigned char *TDO, int bits)
{
	int i;

	uint64_t t;

	memset(TDO, 0, (bits + 7) / 8);

	t = now_ns();
	for (i = 0; i < bits; i++) {
		int tms = !!(TMS[i / 8] & (1 << (i & 7)));
		int tdi = !!(TDI[i / 8] & (1 << (i & 7)));

		// Set TMS and TDI before rising clock edge
		wp_digitalWrite(pin_tms, tms);
		wp_digitalWrite(pin_tdi, tdi);

		t += half_period_ns;
		wait_until(t);

		// Rising edge of TCK
		wp_digitalWrite(pin_tck, HIGH);

		t += half_period_ns;
		wait_until(t);

		// Read TDO on rising edge
		if (wp_digitalRead(pin_tdo))
			TDO[i / 8] |= (1 << (i & 7));

		// Falling edge of TCK
		wp_digitalWrite(pin_tck, LOW);
	}

	return 0;
}

void io_tap_reset(void)
{
	int i;
	uint64_t t = now_ns();

	for (i = 0; i < 5; i++) {
		wp_digitalWrite(pin_tms, HIGH);
		wp_digitalWrite(pin_tdi, LOW);

		t += half_period_ns;
		wait_until(t);
		wp_digitalWrite(pin_tck, HIGH);
		t += half_period_ns;
		wait_until(t);
		wp_digitalWrite(pin_tck, LOW);
	}
}

void io_assert_trst(void)
{
	if (pin_trstb >= 0 && wp_digitalWrite)
		wp_digitalWrite(pin_trstb, LOW); // Active-low: LOW = asserted
}

void io_deassert_trst(void)
{
	if (pin_trstb >= 0 && wp_digitalWrite)
		wp_digitalWrite(pin_trstb, HIGH); // Active-low: HIGH = deasserted
}

void io_close(void)
{
	if (wpi_handle) {
		// Set all pins to input (tristate/high-impedance)
		if (wp_pinMode) {
			wp_pinMode(pin_tck, WPI_INPUT);
			wp_pinMode(pin_tdi, WPI_INPUT);
			wp_pinMode(pin_tms, WPI_INPUT);
			if (pin_trstb >= 0)
				wp_pinMode(pin_trstb, WPI_INPUT);
		}
		dlclose(wpi_handle);
		wpi_handle = NULL;
	}
}
