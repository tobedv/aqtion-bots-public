// Portal hosting hooks: bot_teamfill, sv_matchexit, sv_portalwait, aqtoken, PORTALSTATE, sv msg/center.
// The helpers below are pure, so they can be checked without the game.
#ifndef G_PORTAL_H
#define G_PORTAL_H

#include <stdbool.h>
#include <stddef.h>

#define AQTOKEN_MIN 4
#define AQTOKEN_MAX 16

// true for 4-16 characters of [A-Za-z0-9]
static inline bool Portal_TokenValid(const char *s)
{
	size_t n = 0;
	if (!s)
		return false;
	for (; s[n]; n++) {
		char c = s[n];
		if (n >= AQTOKEN_MAX || !((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')))
			return false;
	}
	return n >= AQTOKEN_MIN;
}

// bot_teamfill: bots to add (> 0) or remove (< 0) so a team with these humans and bots has n players;
// never below 0 bots, so more than n humans just means no bots
static inline int Portal_TeamfillDelta(int n, int humans, int bots)
{
	int want = n - humans;
	if (want < 0)
		want = 0;
	return want - bots;
}
#endif
