/* The media service as asteroid-btsyncd has it: the phone writes title
 * (7001), album (7002), artist (7003) as UTF-8, playing (7004) and volume
 * 0-100 (7006) as one byte; the watch asks for previous, next, play, pause
 * (one byte) or a volume (command 4 and the new volume) by notifying 7005.
 * Volume up and down step the last known volume by 10. */
#include <string.h>
#include "asteroid.h"
#include "bt/bt.h"
#include "lib/utf8.h"
#include "media.h"

#define VOLUME_STEP    10
#define VOLUME_SEND_MS 100

static struct media state = { .volume = -1 };
static uint32_t serial, volume_sent;
static int volume_held = -1;

/* The phone can send the same state many times a second while a video
 * plays; only a change wakes the UI. */
void media_write(uint16_t chr, const uint8_t *p, unsigned n)
{
	struct media was = state;
	switch (chr) {
	case 0x7001:
		utf8_copy(state.title, sizeof state.title, p, n);
		break;
	case 0x7002:
		utf8_copy(state.album, sizeof state.album, p, n);
		break;
	case 0x7003:
		utf8_copy(state.artist, sizeof state.artist, p, n);
		break;
	case 0x7004:
		if (!n)
			return;
		state.playing = p[0] != 0;
		break;
	case 0x7006:
		if (!n)
			return;
		state.volume = p[0] > 100 ? 100 : p[0];
		break;
	default:
		return;
	}
	if (!strcmp(was.title, state.title) && !strcmp(was.album, state.album) &&
	    !strcmp(was.artist, state.artist) && was.playing == state.playing &&
	    was.volume == state.volume)
		return;
	serial++;
	log_printf("media: \"%s\" by \"%s\", %s, volume %d\n", state.title, state.artist,
		   state.playing ? "playing" : "paused", state.volume);
}

const struct media *media_get(void)
{
	return &state;
}

uint32_t media_get_serial(void)
{
	return serial;
}

bool media_take(uint32_t *seen, bool awake)
{
	if (!awake || *seen == serial)
		return false;
	*seen = serial;
	return true;
}

bool media_command(unsigned command)
{
	uint8_t v[2] = { (uint8_t)command, 0 };
	if (command == MEDIA_VOLUME_UP || command == MEDIA_VOLUME_DOWN) {
		int vol = state.volume < 0 ? 50 : state.volume;
		vol += command == MEDIA_VOLUME_UP ? VOLUME_STEP : -VOLUME_STEP;
		state.volume = vol < 0 ? 0 : vol > 100 ? 100 : vol;
		serial++;
		v[0] = MEDIA_VOLUME;
		v[1] = (uint8_t)state.volume;
	} else if (command > MEDIA_PAUSE) {
		return false;
	}
	bool sent = !bt_gatt_media_command(v, v[0] == MEDIA_VOLUME ? 2 : 1);
	log_printf("media: command %u%s\n", v[0], sent ? "" : " not sent (not subscribed)");
	return sent;
}

static bool volume_send(uint8_t volume)
{
	uint8_t v[2] = { MEDIA_VOLUME, volume };
	volume_sent = time_ms();
	bool sent = !bt_gatt_media_command(v, 2);
	log_printf("media: volume %u%s\n", volume, sent ? "" : " not sent (not subscribed)");
	return sent;
}

/* The link gets at most one volume every VOLUME_SEND_MS, the latest. */
bool media_volume(unsigned percent)
{
	state.volume = percent > 100 ? 100 : (int)percent;
	serial++;
	if (time_ms() - volume_sent < VOLUME_SEND_MS) {
		volume_held = state.volume;
		return false;
	}
	volume_held = -1;
	return volume_send((uint8_t)state.volume);
}

void media_poll(uint32_t now)
{
	if (volume_held < 0 || now - volume_sent < VOLUME_SEND_MS)
		return;
	uint8_t volume = (uint8_t)volume_held;
	volume_held = -1;
	volume_send(volume);
}

uint32_t media_get_next_ms(uint32_t now)
{
	if (volume_held < 0)
		return UINT32_MAX;
	uint32_t elapsed = now - volume_sent;
	return elapsed >= VOLUME_SEND_MS ? 0 : VOLUME_SEND_MS - elapsed;
}
