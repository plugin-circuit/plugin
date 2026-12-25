#pragma once
// Notes as they arrive: CLAP note events or MIDI, read into one form. Audio thread safe.
#include <clap/clap.h>

#include <algorithm>
#include <array>
#include <optional>

namespace plugincircuit {

struct NoteChange {
	int channel, key; // -1: all of them
	float velocity;   // 0: the note ends
};

inline std::optional<NoteChange> noteOf(const clap_event_header *h) {
	if (h->space_id != CLAP_CORE_EVENT_SPACE_ID) return {};
	if (h->type == CLAP_EVENT_NOTE_ON || h->type == CLAP_EVENT_NOTE_OFF || h->type == CLAP_EVENT_NOTE_CHOKE) {
		auto *n = reinterpret_cast<const clap_event_note *>(h);
		return NoteChange{n->channel, n->key, h->type == CLAP_EVENT_NOTE_ON ? std::max(float(n->velocity), 1.0f / 127) : 0};
	}
	if (h->type == CLAP_EVENT_MIDI) {
		auto *m = reinterpret_cast<const clap_event_midi *>(h);
		const int status = m->data[0] & 0xf0, channel = m->data[0] & 0x0f;
		if (status == 0x90) return NoteChange{channel, m->data[1] & 0x7f, float(m->data[2] & 0x7f) / 127};
		if (status == 0x80) return NoteChange{channel, m->data[1] & 0x7f, 0};
		if (status == 0xb0 && (m->data[1] == 120 || m->data[1] == 123)) return NoteChange{channel, -1, 0};
	}
	return {};
}

// The velocity of each sounding note, 0 for none
struct NoteTable {
	std::array<std::array<float, 128>, 16> velocity{};

	void apply(const NoteChange &n) {
		for (int c = n.channel < 0 ? 0 : n.channel; c <= (n.channel < 0 ? 15 : n.channel) && c < 16; ++c)
			for (int k = n.key < 0 ? 0 : n.key; k <= (n.key < 0 ? 127 : n.key) && k < 128; ++k) velocity[size_t(c)][size_t(k)] = n.velocity;
	}
	void clear() {
		for (auto &channel : velocity) channel.fill(0);
	}
	template <typename F>
	void each(F &&f) const {
		for (int c = 0; c < 16; ++c)
			for (int k = 0; k < 128; ++k)
				if (const float v = velocity[size_t(c)][size_t(k)]; v > 0) f(c, k, v);
	}
};

inline clap_event_note noteEvent(int channel, int key, float velocity) {
	clap_event_note n{};
	n.header = {sizeof(n), 0, CLAP_CORE_EVENT_SPACE_ID, uint16_t(velocity > 0 ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF), 0};
	n.note_id = -1;
	n.channel = int16_t(channel);
	n.key = int16_t(key);
	n.velocity = velocity;
	return n;
}

} // namespace plugincircuit
