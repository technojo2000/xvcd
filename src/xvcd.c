#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <time.h>
#include <signal.h>
#include <stdarg.h>
#include <errno.h>

#include <sys/types.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/tcp.h>
#include <netinet/in.h>
#include <ifaddrs.h>

#include "io_wiringpi.h"

#define STRINGIFY(x) #x
#define TOSTRING(x) STRINGIFY(x)

// Maximum input vector size in bytes for a single shift operation.
// TMS and TDI vectors are each this size (combined = 2x this value).
#define VECTOR_IN_SZ 2048

static int vlevel = 0;
static volatile int running = 1;
static int32_t saved_client_period = 0;

static void handle_signal(int sig)
{
	(void)sig;
	running = 0;
}

//
// JTAG state machine.
//

enum
{
	test_logic_reset,
	run_test_idle,

	select_dr_scan,
	capture_dr,
	shift_dr,
	exit1_dr,
	pause_dr,
	exit2_dr,
	update_dr,

	select_ir_scan,
	capture_ir,
	shift_ir,
	exit1_ir,
	pause_ir,
	exit2_ir,
	update_ir,

	num_states
};

static int jtag_state = test_logic_reset;

static int jtag_step(int state, int tms)
{
	static const int next_state[num_states][2] =
		{
			[test_logic_reset] = {run_test_idle, test_logic_reset},
			[run_test_idle] = {run_test_idle, select_dr_scan},

			[select_dr_scan] = {capture_dr, select_ir_scan},
			[capture_dr] = {shift_dr, exit1_dr},
			[shift_dr] = {shift_dr, exit1_dr},
			[exit1_dr] = {pause_dr, update_dr},
			[pause_dr] = {pause_dr, exit2_dr},
			[exit2_dr] = {shift_dr, update_dr},
			[update_dr] = {run_test_idle, select_dr_scan},

			[select_ir_scan] = {capture_ir, test_logic_reset},
			[capture_ir] = {shift_ir, exit1_ir},
			[shift_ir] = {shift_ir, exit1_ir},
			[exit1_ir] = {pause_ir, update_ir},
			[pause_ir] = {pause_ir, exit2_ir},
			[exit2_ir] = {shift_ir, update_ir},
			[update_ir] = {run_test_idle, select_dr_scan}};

	return next_state[state][tms];
}

static const char *jtag_state_name(int state)
{
	switch (state)
	{
	case test_logic_reset: return "test_logic_reset";
	case run_test_idle:    return "run_test_idle";
	case select_dr_scan:   return "select_dr_scan";
	case capture_dr:       return "capture_dr";
	case shift_dr:         return "shift_dr";
	case exit1_dr:         return "exit1_dr";
	case pause_dr:         return "pause_dr";
	case exit2_dr:         return "exit2_dr";
	case update_dr:        return "update_dr";
	case select_ir_scan:   return "select_ir_scan";
	case capture_ir:       return "capture_ir";
	case shift_ir:         return "shift_ir";
	case exit1_ir:         return "exit1_ir";
	case pause_ir:         return "pause_ir";
	case exit2_ir:         return "exit2_ir";
	case update_ir:        return "update_ir";
	default:               return "unknown";
	}
}

int32_t getInt32(unsigned char *data)
{
	// Return an int32_t from the received byte string, data. data is
	// expected to be 4 bytes long.
	int32_t num;

	// The int32 in data is sent little endian
	num = data[3];
	num = (num << 8) | data[2];
	num = (num << 8) | data[1];
	num = (num << 8) | data[0];

	return num;
}

void putInt32(unsigned char *data, int32_t num)
{
	// Convert the int32_t number, num, into a 4-byte, little endian
	// string pointed to by data

	data[0] = num & 0x00ff;
	num >>= 8;
	data[1] = num & 0x00ff;
	num >>= 8;
	data[2] = num & 0x00ff;
	num >>= 8;
	data[3] = num & 0x00ff;
	num >>= 8;
}

static int sread(int fd, void *target, int len)
{
	unsigned char *t = target;
	while (len)
	{
		int r = read(fd, t, len);
		if (r <= 0)
			return r;
		t += r;
		len -= r;
	}
	return 1;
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

// At -vvvv log a one line preview, at -vvvvv log every byte, 32 per line
// prefixed with the offset.
static void log_hex(const char *name, const unsigned char *data, int len)
{
	int i = 0;

	do
	{
		char hex[256];
		int pos = 0;
		int end = len;

		if (vlevel > 4)
		{
			pos = snprintf(hex, sizeof(hex), "%s# [%04x]", name, i);
			if (end > i + 32)
				end = i + 32;
		}
		else
			pos = snprintf(hex, sizeof(hex), "%s#", name);

		// leave room for the truncation marker
		for (; i < end && pos < (int)sizeof(hex) - 32; ++i)
			pos += snprintf(hex + pos, sizeof(hex) - pos, " %02x", data[i]);

		if (vlevel <= 4 && i < len)
			snprintf(hex + pos, sizeof(hex) - pos, " ... (%d bytes total)", len);

		log_write("DEBUG", "%s", hex);
	} while (vlevel > 4 && i < len);
}

//
// handle_data(fd) handles JTAG shift instructions.
//   To allow multiple programs to access the JTAG chain
//   at the same time, we only allow switching between
//   different clients only when we're in run_test_idle
//   after going test_logic_reset. This ensures that one
//   client can't disrupt the other client's IR or state.
//
int handle_data(int fd, unsigned long frequency)
{
	int i;
	int seen_tlr = 0;

	const char xvcInfo[] = "xvcServer_v1.0:" TOSTRING(VECTOR_IN_SZ) "\n";

	do
	{
		char cmd[16];
		unsigned char buffer[VECTOR_IN_SZ], result[VECTOR_IN_SZ / 2];
		memset(cmd, 0, 16);

		if (sread(fd, cmd, 2) != 1)
			return 1;

		if (memcmp(cmd, "ge", 2) == 0)
		{
			if (sread(fd, cmd, 6) != 1)
				return 1;
			memcpy(result, xvcInfo, strlen(xvcInfo));
			if (write(fd, result, strlen(xvcInfo)) != strlen(xvcInfo))
			{
				log_write("ERROR", "write: %s", strerror(errno));
				return 1;
			}
			if (vlevel > 0)
			{
				log_write("INFO", "Received command: 'getinfo'");
				log_write("INFO", "Replied with %s", xvcInfo);
			}
			break;
		}
		else if (memcmp(cmd, "se", 2) == 0)
		{
			if (sread(fd, cmd, 9) != 1)
				return 1;

			// Convert the 4-byte little endian integer after "settck:" to be an integer
			int32_t period, actPeriod;

			period = getInt32((unsigned char *)cmd + 5);

			if (frequency == 0)
			{
				actPeriod = io_set_period((unsigned int)period);
				if (vlevel > 0 && actPeriod > period)
					log_write("INFO", "settck: %d ns requested, limited to %d ns (fastest the GPIO allows)", period, actPeriod);

				if (actPeriod < 0)
				{
					log_write("ERROR", "Error while setting the JTAG TCK period");
					actPeriod = period;
				}
			}
			else
			{
				saved_client_period = period;
				actPeriod = io_get_period();
				log_write("DEBUG", "TCK period overridden (%d ns), client requested %d ns", actPeriod, period);
			}

			putInt32(result, actPeriod);

			if (write(fd, result, 4) != 4)
			{
				log_write("ERROR", "write: %s", strerror(errno));
				return 1;
			}
			if (vlevel > 0)
			{
				log_write("INFO", "Received command: 'settck'");
				log_write("INFO", "Replied with '%d'", actPeriod);
			}
			break;
		}
		else if (memcmp(cmd, "sh", 2) == 0)
		{
			if (sread(fd, cmd, 4) != 1)
				return 1;
			if (vlevel > 1)
			{
				log_write("DEBUG", "Received command: 'shift'");
			}
		}
		else
		{

			log_write("ERROR", "invalid cmd '%s'", cmd);
			return 1;
		}

		if (sread(fd, cmd + 6, 4) != 1)
		{
			log_write("ERROR", "reading length failed");
			return 1;
		}

		int32_t len;
		len = getInt32((unsigned char *)cmd + 6);

		int nr_bytes = (len + 7) / 8;
		if (nr_bytes * 2 > sizeof(buffer))
		{
			log_write("ERROR", "buffer size exceeded");
			return 1;
		}

		if (sread(fd, buffer, nr_bytes * 2) != 1)
		{
			log_write("ERROR", "reading data failed");
			return 1;
		}

		memset(result, 0, nr_bytes);

		if (vlevel > 2)
		{
			log_write("DEBUG", "Number of Bits  : %d", len);
			log_write("DEBUG", "Number of Bytes : %d", nr_bytes);

			if (vlevel > 3)
			{
				log_hex("TMS", buffer, nr_bytes);
				log_hex("TDI", buffer + nr_bytes, nr_bytes);
			}
		}

		//
		// Only allow exiting if the state is rti and the IR
		// has the default value (IDCODE) by going through test_logic_reset.
		// As soon as going through capture_dr or capture_ir no exit is
		// allowed as this will change DR/IR.
		//
		seen_tlr = (seen_tlr || jtag_state == test_logic_reset) && (jtag_state != capture_dr) && (jtag_state != capture_ir);

		//
		// Due to a weird bug(??) xilinx impacts goes through another "capture_ir"/"capture_dr" cycle after
		// reading IR/DR which unfortunately sets IR to the read-out IR value.
		// Just ignore these transactions.
		//

		if ((jtag_state == exit1_ir && len == 5 && buffer[0] == 0x17) || (jtag_state == exit1_dr && len == 4 && buffer[0] == 0x0b))
		{
			if (vlevel > 0)
				log_write("DEBUG", "ignoring bogus jtag state movement in jtag_state %d (%s)", jtag_state, jtag_state_name(jtag_state));
		}
		else
		{
			for (i = 0; i < len; ++i)
			{
				//
				// Do the actual cycle.
				//

				int tms = !!(buffer[i / 8] & (1 << (i & 7)));
				//
				// Track the state.
				//
				jtag_state = jtag_step(jtag_state, tms);
			}
			if (io_scan(buffer, buffer + nr_bytes, result, len) < 0)
			{
				log_write("ERROR", "io_scan failed");
				exit(1);
			}

			if (vlevel > 3)
				log_hex("TDO", result, nr_bytes);
		}

		if (write(fd, result, nr_bytes) != nr_bytes)
		{
			log_write("ERROR", "write: %s", strerror(errno));
			return 1;
		}

		if (vlevel > 1)
		{
			log_write("DEBUG", "jtag state %d (%s)", jtag_state, jtag_state_name(jtag_state));
		}
	} while (!(seen_tlr && jtag_state == run_test_idle));
	return 0;
}

int main(int argc, char **argv)
{
	int i;
	int s;
	int c;
	int port = 2542;
	int clear_only = 0;
	unsigned long frequency = 0;
	jtag_pins_t pins = {.tck = -1, .tdi = -1, .tdo = -1, .tms = -1, .trstb = -1};
	struct sockaddr_in address;

	opterr = 0;

	while ((c = getopt(argc, argv, "vp:f:c:d:o:m:t:r")) != -1)
		switch (c)
		{
		case 'p':
			port = strtoul(optarg, NULL, 0);
			break;
		case 'v':
			vlevel++;
			break;
		case 'f':
			frequency = strtoul(optarg, NULL, 0);
			break;
		case 'c':
			pins.tck = strtoul(optarg, NULL, 0);
			break;
		case 'd':
			pins.tdi = strtoul(optarg, NULL, 0);
			break;
		case 'o':
			pins.tdo = strtoul(optarg, NULL, 0);
			break;
		case 'm':
			pins.tms = strtoul(optarg, NULL, 0);
			break;
		case 't':
			pins.trstb = strtoul(optarg, NULL, 0);
			break;
		case 'r':
			clear_only = 1;
			break;
		case '?':
			fprintf(stderr, "usage: %s [-v] [-f frequency] [-p port] [-c tck] [-d tdi] [-o tdo] [-m tms] [-t trstb] [-r]\n\n", *argv);
			fprintf(stderr, "          -v: verbosity, repeat for more, each level includes the ones before\n");
			fprintf(stderr, "              -v     connections, getinfo and settck commands\n");
			fprintf(stderr, "              -vv    shift commands and JTAG state\n");
			fprintf(stderr, "              -vvv   bit and byte count of each shift\n");
			fprintf(stderr, "              -vvvv  preview of TMS, TDI and TDO data\n");
			fprintf(stderr, "              -vvvvv full TMS, TDI and TDO data (very large and slow)\n");
			fprintf(stderr, "          -f: frequency in Hz, force TCK frequency. Set to 0 to use client settck commands. (default = 0)\n");
			fprintf(stderr, "          -p: TCP port, TCP port to listen for connections from client (default = %d)\n", port);
			fprintf(stderr, "          -c: BCM GPIO pin for TCK (default = %d)\n", DEFAULT_TCK);
			fprintf(stderr, "          -d: BCM GPIO pin for TDI (default = %d)\n", DEFAULT_TDI);
			fprintf(stderr, "          -o: BCM GPIO pin for TDO (default = %d)\n", DEFAULT_TDO);
			fprintf(stderr, "          -m: BCM GPIO pin for TMS (default = %d)\n", DEFAULT_TMS);
			fprintf(stderr, "          -t: BCM GPIO pin for TRSTB (active-low TRST, default = %d)\n", DEFAULT_TRSTB);
			fprintf(stderr, "          -r: reset all pins to tristate (input) and exit\n\n");
			return 1;
		}

	if (vlevel > 0)
	{
		log_write("INFO", "verbosity level is %d", vlevel);
	}

	if (io_init(&pins, frequency, vlevel))
	{
		log_write("ERROR", "io_init failed");
		return 1;
	}

	if (frequency != 0)
		log_write("INFO", "TCK frequency forced to %lu Hz, client settck commands will be ignored", frequency);

	if (clear_only)
	{
		log_write("INFO", "Resetting all pins to tristate...");
		io_close();
		return 0;
	}

	signal(SIGINT, handle_signal);
	signal(SIGTERM, handle_signal);

	//
	// Listen for XVC client connections (e.g. OpenOCD, Vivado).
	//

	s = socket(AF_INET, SOCK_STREAM, 0);

	if (s < 0)
	{
		log_write("ERROR", "socket: %s", strerror(errno));
		return 1;
	}

	i = 1;
	setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &i, sizeof i);

	address.sin_addr.s_addr = INADDR_ANY;
	address.sin_port = htons(port);
	address.sin_family = AF_INET;

	if (bind(s, (struct sockaddr *)&address, sizeof(address)) < 0)
	{
		log_write("ERROR", "bind: %s", strerror(errno));
		return 1;
	}

	if (listen(s, 0) < 0)
	{
		log_write("ERROR", "listen: %s", strerror(errno));
		return 1;
	}

	fd_set conn;
	int maxfd = 0;

	FD_ZERO(&conn);
	FD_SET(s, &conn);

	maxfd = s;

	if (vlevel > 0)
		log_write("INFO", "waiting for connection on port %d...", port);

	while (running)
	{
		fd_set read = conn, except = conn;
		int fd;

		//
		// Look for work to do.
		//

		if (select(maxfd + 1, &read, 0, &except, 0) < 0)
		{
			if (!running)
				break;
			log_write("ERROR", "select: %s", strerror(errno));
			break;
		}

		for (fd = 0; fd <= maxfd; ++fd)
		{
			if (FD_ISSET(fd, &read))
			{
				//
				// Readable listen socket? Accept connection.
				//

				if (fd == s)
				{
					int newfd;
					socklen_t nsize = sizeof(address);

					newfd = accept(s, (struct sockaddr *)&address, &nsize);
					if (vlevel > 0)
						log_write("INFO", "connection accepted - fd %d", newfd);
					if (newfd < 0)
					{
						log_write("ERROR", "accept: %s", strerror(errno));
					}
					else
					{
						if (vlevel > 0)
							log_write("INFO", "setting TCP_NODELAY to 1");
						int flag = 1;
						int optResult = setsockopt(newfd,
												   IPPROTO_TCP,
												   TCP_NODELAY,
												   (char *)&flag,
												   sizeof(int));
						if (optResult < 0)
							log_write("ERROR", "TCP_NODELAY: %s", strerror(errno));
						if (newfd > maxfd)
						{
							maxfd = newfd;
						}
						FD_SET(newfd, &conn);
						io_deassert_trst();
						usleep(10000); // 10ms settle after TRST release
						io_tap_reset();
						jtag_state = test_logic_reset;
						if (vlevel > 0)
							log_write("INFO", "TAP reset via TMS sequence");
					}
				}
				//
				// Otherwise, do work.
				//
				else if (handle_data(fd, frequency))
				{
					//
					// Close connection when required.
					//

					if (vlevel > 0)
						log_write("INFO", "connection closed - fd %d", fd);
					close(fd);
					FD_CLR(fd, &conn);
					io_tap_reset();
					io_assert_trst();
					jtag_state = test_logic_reset;
				}
			}
			//
			// Abort connection?
			//
			else if (FD_ISSET(fd, &except))
			{
				if (vlevel > 0)
					log_write("INFO", "connection aborted - fd %d", fd);
				close(fd);
				FD_CLR(fd, &conn);
				io_tap_reset();
				io_assert_trst();
				jtag_state = test_logic_reset;
				if (fd == s)
					break;
			}
		}
	}

	//
	// Close all open connections on exit.
	//
	for (i = 0; i <= maxfd; ++i)
	{
		if (FD_ISSET(i, &conn))
			close(i);
	}

	//
	// Set all GPIO pins to tristate (input) on exit.
	//
	io_close();

	return 0;
}
