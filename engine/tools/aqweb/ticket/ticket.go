// Package ticket makes and checks the short text that lets one browser onto
// one game. The site signs it, the relay checks it; they share only the key.
package ticket

import (
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"encoding/base64"
	"encoding/json"
	"errors"
	"strings"
	"time"
)

type Ticket struct {
	Game    string `json:"g"`
	Address string `json:"a,omitempty"` // of the game server; the relay has its own word on which it takes
	Kind    string `json:"k,omitempty"` // "" for a game beside the relay, Far for one on another machine
	Person  string `json:"p,omitempty"` // whose places are counted together
	ID      string `json:"i"`
	Expires int64  `json:"e"`
}

// Far is the kind for a game server that the site runs on another machine.
const Far = "r"

var (
	ErrBad     = errors.New("bad ticket")
	ErrExpired = errors.New("expired ticket")
	enc        = base64.RawURLEncoding
)

func sum(key []byte, body string) []byte {
	m := hmac.New(sha256.New, key)
	m.Write([]byte(body))
	return m.Sum(nil)
}

func New(key []byte, game string, life time.Duration) string {
	return Sign(key, Ticket{Game: game}, life)
}

func Sign(key []byte, t Ticket, life time.Duration) string {
	id := make([]byte, 12)
	rand.Read(id)
	t.ID, t.Expires = enc.EncodeToString(id), time.Now().Add(life).Unix()
	b, _ := json.Marshal(t)
	body := enc.EncodeToString(b)
	return body + "." + enc.EncodeToString(sum(key, body))
}

func Check(key []byte, s string, now time.Time) (Ticket, error) {
	var t Ticket
	body, mac, ok := strings.Cut(s, ".")
	if !ok || len(s) > 512 {
		return t, ErrBad
	}
	m, err := enc.DecodeString(mac)
	if err != nil || !hmac.Equal(m, sum(key, body)) {
		return t, ErrBad
	}
	b, err := enc.DecodeString(body)
	if err != nil || json.Unmarshal(b, &t) != nil || t.ID == "" {
		return t, ErrBad
	}
	if now.Unix() > t.Expires {
		return t, ErrExpired
	}
	return t, nil
}
