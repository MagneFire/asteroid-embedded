/* Heart rate from a 25 Hz PPG signal. Two Butterworth sections make a
 * 0.6-3.5 Hz band-pass. A pulse is a hump of the filtered signal above
 * a threshold that follows the pulses' height, ended by the signal
 * going below zero; its time is the top of the hump, interpolated
 * between samples. Intervals outside 40-200 bpm are dropped; a reading
 * is the mean of the last intervals that lie near their median, once
 * enough of them do. A clipped sample starts it all over. */
#include "sensors/hr.h"

#define IVS     12
#define MIN_IV  (HR_HZ * 60.0f / 200)
#define MAX_IV  (HR_HZ * 60.0f / 40)
#define LOST    (3 * HR_HZ)
#define MIN_AMP 20.0f

/* 0.6 Hz high-pass and 3.5 Hz low-pass at 25 Hz; b1 and b2 follow from b0. */
#define HP_B0 0.89884553f
#define HP_A1 -1.78743252f
#define HP_A2 0.80794959f
#define LP_B0 0.11735104f
#define LP_A1 -0.82523238f
#define LP_A2 0.29463653f

static struct {
	uint32_t n_samples;
	int32_t in_prev, in_prev2;
	float high_prev, high_prev2, low_prev, low_prev2;
	float amp, top, top_t, last_t;
	bool hump, have_last;
	float intervals[IVS];
	uint8_t ivn, ivi, quality;
	unsigned bpm;
} detector;

void hr_reset(void)
{
	detector = (typeof(detector)){ 0 };
}

static float fabsf_(float v)
{
	return v < 0 ? -v : v;
}

static bool estimate(void)
{
	if (detector.ivn < 5)
		return false;
	float v[IVS];
	unsigned n = detector.ivn;
	for (unsigned i = 0; i < n; i++) {
		unsigned j = i;
		for (; j && v[j - 1] > detector.intervals[i]; j--)
			v[j] = v[j - 1];
		v[j] = detector.intervals[i];
	}
	float m = v[n / 2], sum = 0;
	unsigned k = 0;
	for (unsigned i = 0; i < n; i++)
		if (fabsf_(v[i] - m) < 0.12f * m) {
			sum += v[i];
			k++;
		}
	if (k < 5 || 4 * k < 3 * n)
		return false;
	detector.bpm = (unsigned)(HR_HZ * 60.0f * (float)k / sum + 0.5f);
	detector.quality = k == n ? 2 : 1;
	return true;
}

static bool pulse(float top, float t)
{
	detector.amp = detector.amp < top ? (detector.amp + top) / 2 : (3 * detector.amp + top) / 4;
	if (!detector.have_last) {
		detector.have_last = true;
		detector.last_t = t;
		return false;
	}
	float iv = t - detector.last_t;
	if (iv < MIN_IV)
		return false;
	detector.last_t = t;
	if (iv > MAX_IV)
		return false;
	detector.intervals[detector.ivi] = iv;
	detector.ivi = (uint8_t)((detector.ivi + 1) % IVS);
	if (detector.ivn < IVS)
		detector.ivn++;
	return estimate();
}

bool hr_add(int32_t x)
{
	if (x >= HR_CLIP || x <= -HR_CLIP) {
		hr_reset();
		return false;
	}
	if (!detector.n_samples)
		detector.in_prev = detector.in_prev2 = x;
	float t = (float)detector.n_samples++;
	float h = HP_B0 * (float)(x - 2 * detector.in_prev + detector.in_prev2) -
		  HP_A1 * detector.high_prev - HP_A2 * detector.high_prev2;
	float y = LP_B0 * (h + 2 * detector.high_prev + detector.high_prev2) -
		  LP_A1 * detector.low_prev - LP_A2 * detector.low_prev2;
	detector.in_prev2 = detector.in_prev;
	detector.in_prev = x;
	detector.high_prev2 = detector.high_prev;
	detector.high_prev = h;
	bool fresh = false;
	if (detector.low_prev > detector.low_prev2 && detector.low_prev >= y &&
	    detector.low_prev > 0.4f * detector.amp && detector.low_prev > MIN_AMP) {
		if (!detector.hump || detector.low_prev > detector.top) {
			float d = detector.low_prev2 - 2 * detector.low_prev + y;
			detector.hump = true;
			detector.top = detector.low_prev;
			detector.top_t = t - 1 + (d < 0 ? 0.5f * (detector.low_prev2 - y) / d : 0);
		}
	} else if (detector.hump && y < 0) {
		detector.hump = false;
		fresh = pulse(detector.top, detector.top_t);
	}
	detector.low_prev2 = detector.low_prev;
	detector.low_prev = y;
	detector.amp *= 0.985f;
	if (detector.have_last && t - detector.last_t > LOST) {
		detector.have_last = false;
		detector.ivn = 0;
		detector.bpm = 0;
	}
	return fresh;
}

unsigned hr_get_bpm(uint8_t *quality)
{
	if (quality)
		*quality = detector.bpm ? detector.quality : 0;
	return detector.bpm;
}
