// The pictures of consoles linked here, for netplay. They stay out of its states: each player's device
// draws them in its own colors, or not at all in the frames it hurries through, and netplay compares
// the states' bytes. A frame's run can end partway into drawing the next, though, so the pictures at
// each of the last few states are kept here, and put back when a rollback loads that point again.
// (state.c does the same for a Game Boy Advance alone.)

#pragma once

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { NET_PICTURES_KEPT = 32, NET_PICTURES_KEY = 8 };

struct NetPictures {
	// The size of one state's pictures, and where the next go.
	size_t size;
	unsigned next;
	// When each was drawn: two times per console.
	uint32_t keys[NET_PICTURES_KEPT][NET_PICTURES_KEY];
	uint8_t* data;
};

static inline void netPicturesFree(struct NetPictures* n) {
	free(n->data);
	memset(n, 0, sizeof(*n));
}

// Where to copy the pictures for this point, or NULL without the memory: a rollback then goes on
// with what is on screen.
static inline uint8_t* netPicturesKeep(struct NetPictures* n, const uint32_t key[NET_PICTURES_KEY], size_t size) {
	if (n->size != size) {
		netPicturesFree(n);
		n->data = calloc(NET_PICTURES_KEPT, size);
		if (!n->data) {
			return NULL;
		}
		n->size = size;
		memset(n->keys, 0xFF, sizeof(n->keys));
	}
	unsigned const at = n->next++ % NET_PICTURES_KEPT;
	memcpy(n->keys[at], key, sizeof(n->keys[at]));
	return n->data + at * size;
}

// The pictures last kept for this point, or NULL.
static inline const uint8_t* netPicturesFind(const struct NetPictures* n, const uint32_t key[NET_PICTURES_KEY], size_t size) {
	for (unsigned i = 1; n->size == size && i <= NET_PICTURES_KEPT; ++i) {
		unsigned const at = (n->next - i) % NET_PICTURES_KEPT;
		if (!memcmp(n->keys[at], key, sizeof(n->keys[at]))) {
			return n->data + at * size;
		}
	}
	return NULL;
}
