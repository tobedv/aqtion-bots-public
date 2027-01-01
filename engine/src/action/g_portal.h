// Portal hosting hooks: bot_teamfill, sv_matchexit, sv_portalwait, aqtoken, PORTALSTATE, sv msg/center, !report.
// The helpers below are pure, so they can be checked without the game.
#ifndef G_PORTAL_H
#define G_PORTAL_H

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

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

// Hexadecimal digits as the bytes they stand for, at most size - 1 of them. False for anything else
static inline bool Portal_Unhex(char *out, size_t size, const char *in)
{
	size_t n = 0;
	for (; in[0] && in[1] && n + 1 < size; in += 2) {
		int v = 0;
		for (int i = 0; i < 2; i++) {
			char c = in[i];
			int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
			if (d < 0)
				return false;
			v = v << 4 | d;
		}
		if (!v)
			return false;
		out[n++] = (char)v;
	}
	out[n] = 0;
	return n > 0 && !*in;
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

// The bytes of one UTF-8 character of two or more at s, 0 when there is none
static inline int Portal_Utf8(const unsigned char *s, unsigned *cp)
{
	int n = s[0] >= 0xc2 && s[0] <= 0xdf ? 2 : (s[0] & 0xf0) == 0xe0 ? 3 : s[0] >= 0xf0 && s[0] <= 0xf4 ? 4 : 0;
	if (!n)
		return 0;
	*cp = s[0] & (0xff >> (n + 1));
	for (int i = 1; i < n; i++) {
		if ((s[i] & 0xc0) != 0x80)
			return 0;
		*cp = *cp << 6 | (s[i] & 0x3f);
	}
	if (*cp < (n == 2 ? 0xa0u : n == 3 ? 0x800u : 0x10000u) || *cp > 0x10ffff || (*cp >= 0xd800 && *cp < 0xe000))
		return 0;
	return n;
}

// A player's words as they go between two '"' on a log line: one line of plain ASCII. Quake's coloured letters lose their
// colour, control characters go, '"' becomes "'". With escape on, '\' doubles and other letters print as \uXXXX (the server's
// console would strip their high bits); a text that is not all UTF-8 is taken as coloured.
static inline void Portal_Clean(char *out, size_t size, const char *in, bool escape)
{
	static const char hex[] = "0123456789abcdef";
	const unsigned char *s = (const unsigned char *)in;
	size_t n = 0;
	unsigned cp;
	bool utf8 = escape;

	for (const unsigned char *p = s; utf8 && *p;) {
		int k = *p < 0x80 ? 1 : Portal_Utf8(p, &cp);
		utf8 = k > 0;
		p += k;
	}
	while (*s && n + 13 < size) {
		int k = utf8 && *s >= 0x80 ? Portal_Utf8(s, &cp) : 0;
		if (k) {
			unsigned u[2] = { cp, 0 };
			if (cp > 0xffff) {
				u[0] = 0xd800 + ((cp - 0x10000) >> 10);
				u[1] = 0xdc00 + ((cp - 0x10000) & 0x3ff);
			}
			for (int i = 0; i < 2 && u[i]; i++) {
				out[n++] = '\\';
				out[n++] = 'u';
				for (int b = 12; b >= 0; b -= 4)
					out[n++] = hex[u[i] >> b & 15];
			}
			s += k;
			continue;
		}
		unsigned char c = *s++ & 0x7f;
		if (c == 16 || c == 17)
			c = c == 16 ? '[' : ']';
		else if (c == '\n' || c == '\r' || c == '\t')
			c = ' ';
		if (c < 32 || c == 127)
			continue;
		if (c == '\\' && escape)
			out[n++] = c;
		out[n++] = c == '"' ? '\'' : c;
	}
	out[n] = 0;
}

// Do two names read the same in the game? Case, colour and spaces do not tell people apart
static inline bool Portal_SameName(const char *a, const char *b)
{
	char x[64], y[64];
	const char *p = x, *q = y;

	Portal_Clean(x, sizeof(x), a, false);
	Portal_Clean(y, sizeof(y), b, false);
	for (;; p++, q++) {
		while (*p == ' ')
			p++;
		while (*q == ' ')
			q++;
		if ((*p >= 'A' && *p <= 'Z' ? *p + 32 : *p) != (*q >= 'A' && *q <= 'Z' ? *q + 32 : *q))
			return false;
		if (!*p)
			return true;
	}
}

// The words after "!report" in a chat text (as gi.args() has it, quotes around it or not), or NULL when it is something else
static inline const char *Portal_ReportWords(const char *s)
{
	static const char word[] = "!report";
	while (*s == '"' || *s == ' ')
		s++;
	for (int i = 0; word[i]; i++, s++) {
		char c = *s & 0x7f;
		if ((c >= 'A' && c <= 'Z' ? c + 32 : c) != word[i])
			return NULL;
	}
	if (*s && *s != ' ' && *s != '"')
		return NULL;
	while (*s == ' ')
		s++;
	return s;
}
#endif
