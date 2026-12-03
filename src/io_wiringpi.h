#ifndef IO_WIRINGPI_H
#define IO_WIRINGPI_H

// Default BCM GPIO pins for JTAG
#define DEFAULT_TCK 26
#define DEFAULT_TDI 5
#define DEFAULT_TDO 6
#define DEFAULT_TMS 22
#define DEFAULT_TRSTB 27  // -1 = Disabled (active-low TRST)

typedef struct {
	int tck;
	int tdi;
	int tdo;
	int tms;
	int trstb;
} jtag_pins_t;

void io_close(void);
int io_init(jtag_pins_t *pins, unsigned long frequency, int verbosity);
int io_scan(const unsigned char *TMS, const unsigned char *TDI, unsigned char *TDO, int bits);
int io_set_period(unsigned int period);
int io_get_period(void);
void io_assert_trst(void);
void io_deassert_trst(void);
void io_tap_reset(void);

#endif
