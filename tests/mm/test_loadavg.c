#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "../../src/kernel/sched/loadavg.h"

static void
second(struct load_meter *m, unsigned runnable)
{
	for (unsigned tick = 0; tick < TIMER_TICK_HZ; tick++)
		load_sample(m, runnable);
}

int
main(void)
{
	struct load_meter meter = {0};
	struct os_loadavg value;
	const double window[] = {60, 300, 900};
	load_read(&meter, &value);
	assert(value.fscale && !value.ldavg[0] && !value.ldavg[1] && !value.ldavg[2]);
	for (int time = 1; time <= 1800; time++) {
		second(&meter, time <= 900 ? 4 : 0);
		load_read(&meter, &value);
		for (int i = 0; i < 3; i++) {
			double expected = 4 * (1 - exp(-(time <= 900 ? time : 900) / window[i]));
			if (time > 900)
				expected *= exp(-(time - 900) / window[i]);
			assert(fabs(expected - (double)value.ldavg[i] / value.fscale) < 0.0001);
		}
		if (time == 60 || time == 300 || time == 900 || time == 1800)
			printf("%4ds: %.4f %.4f %.4f\n", time,
			    (double)value.ldavg[0] / value.fscale,
			    (double)value.ldavg[1] / value.fscale,
			    (double)value.ldavg[2] / value.fscale);
	}
	struct load_meter burst = {0}, steady = {0};
	for (unsigned tick = 0; tick < TIMER_TICK_HZ; tick++)
		load_sample(&burst, tick < TIMER_TICK_HZ / 2 ? 2 : 0);
	second(&steady, 1);
	for (int i = 0; i < 3; i++)
		assert(steady.average[i] == burst.average[i]);
	for (int time = 0; time < 20000; time++)
		second(&meter, 0);
	load_read(&meter, &value);
	assert(!value.ldavg[0] && !value.ldavg[1] && !value.ldavg[2]);
	puts("loadavg: all three time constants, bursts and decay passed");
}
