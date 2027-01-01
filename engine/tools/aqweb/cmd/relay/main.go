// Command relay carries a browser's game packets to the game servers beside
// it, over WebTransport datagrams or a WebSocket, and nothing else: it reads
// of a packet only what tells whether an old one may be dropped.
package main

import (
	"bytes"
	"crypto/tls"
	"encoding/json"
	"flag"
	"fmt"
	"log"
	"net"
	"net/http"
	"net/http/pprof"
	"net/netip"
	"net/url"
	"os"
	"os/signal"
	"runtime"
	"strings"
	"syscall"
	"time"
)

func pairs(s string) map[string]string {
	m := map[string]string{}
	for _, p := range strings.Split(s, ",") {
		if k, v, ok := strings.Cut(p, "="); ok {
			m[k] = v
		}
	}
	return m
}

func main() {
	listen := flag.String("listen", "127.0.0.1:29101", "address for browsers, TCP (WebSocket)")
	udpListen := flag.String("quic", "", "address for browsers, UDP (WebTransport), if not -listen; systemd: the socket it hands over; off: none")
	admin := flag.String("admin", "127.0.0.1:29102", "address for /info and /metrics")
	public := flag.String("public", "", "host:port browsers use, if not -listen")
	behind := flag.Bool("behind", false, "a web server on this machine is in front of -listen and says who asks (X-Forwarded-For)")
	ports := flag.String("ports", "", "first-last port of the game servers on 127.0.0.1 that a ticket may name")
	far := flag.String("far", "", "first-last port of the site's game servers on other machines, for tickets of that kind")
	most := flag.Int("max", 200, "players at once")
	origins := flag.String("origins", "http://127.0.0.1:29100", "pages that may use the relay, by comma")
	keyFile := flag.String("key", "", "file with the key shared with the site")
	games := flag.String("games", "", "id=address,id=address")
	from := flag.String("from", "", "range for one source address a player, such as 127.1.0.0/16 (Linux)")
	cert := flag.String("cert", "", "certificate file; without one the relay makes its own")
	certKey := flag.String("certkey", "", "the certificate's key file")
	name := flag.String("name", "", "the only name asked for in the handshake that is answered")
	each := flag.Int("each", 8, "sessions from one real address")
	batch := flag.Bool("batch", false, "many packets a system call and one loop for all games (Linux, needs -from)")
	profile := flag.Bool("pprof", false, "profiles on the -admin address")
	test := flag.Bool("test", false, "let the browser ask for a bad line (loss, delay, jitter, burst)")
	udp := flag.String("udp", "", "with -test: address=id, a plain UDP way in, to compare with")
	udpLine := flag.String("udpline", "", "with -test: the line on it, such as delay=20&loss=1")
	release := flag.String("release", "", "said in /health")
	flag.Parse()

	key, err := os.ReadFile(*keyFile)
	if err != nil || len(key) < 16 {
		log.Fatal("no key: ", err)
	}
	key = bytes.TrimSpace(key)
	h := newHub(key, pairs(*games), strings.Split(*origins, ","))
	h.test, h.each, h.max, h.behind = *test, *each, *most, *behind
	for _, r := range []struct {
		said string
		to   *[2]uint16
	}{{*ports, &h.ports}, {*far, &h.far}} {
		if r.said == "" {
			continue
		}
		if n, err := fmt.Sscanf(r.said, "%d-%d", &r.to[0], &r.to[1]); n != 2 || err != nil {
			log.Fatal("-ports and -far want first-last")
		}
	}
	if *from != "" {
		if h.from, err = netip.ParsePrefix(*from); err != nil {
			log.Fatal(err)
		}
	}
	if *batch {
		if !h.from.IsValid() {
			log.Fatal("-batch needs -from")
		}
		// one thread wakes no others: a third less processor time than on all
		if os.Getenv("GOMAXPROCS") == "" {
			runtime.GOMAXPROCS(1)
		}
		if h.back, err = newBack(h); err != nil {
			log.Fatal(err)
		}
	}
	if *public == "" {
		*public = *listen
	}

	config, hash := &tls.Config{MinVersion: tls.VersionTLS12}, ""
	if *cert != "" {
		files := &certFiles{cert: *cert, key: *certKey, name: *name}
		if _, err := files.get(nil); err != nil {
			log.Fatal(err)
		}
		config.GetCertificate = files.get
	} else {
		pair, sum, err := ownCert()
		if err != nil {
			log.Fatal(err)
		}
		config.Certificates, hash = []tls.Certificate{pair}, sum
	}

	if *udpListen == "" {
		*udpListen = *listen
	}
	if *udpListen != "off" {
		pc, err := socket(*udpListen)
		if err != nil {
			log.Fatal(err)
		}
		if *batch {
			pc = newBatchedConn(pc.(*net.UDPConn))
		}
		var lossy *lossyConn
		if *test {
			lossy = newLossyConn(pc)
			pc = lossy
		}
		go func() { log.Fatal("WebTransport: ", h.serveQUIC(h.webTransport(config, lossy), pc)) }()
	}

	scheme := "ws"
	web := http.NewServeMux()
	web.HandleFunc("GET /aq-relay", h.serveWebSocket)
	ws := &http.Server{Addr: *listen, Handler: web, ReadHeaderTimeout: 5 * time.Second}
	go func() {
		if *cert != "" && !*behind {
			ws.TLSConfig = config
			log.Fatal("WebSocket: ", ws.ListenAndServeTLS("", ""))
		}
		log.Fatal("WebSocket: ", ws.ListenAndServe())
	}()
	if *cert != "" || *behind {
		scheme = "wss"
	}

	if *test && *udp != "" {
		for addr, game := range pairs(*udp) {
			a, err := net.ResolveUDPAddr("udp", addr)
			if err != nil {
				log.Fatal(err)
			}
			c, err := net.ListenUDP("udp", a)
			if err != nil {
				log.Fatal(err)
			}
			options, _ := url.ParseQuery(*udpLine)
			go h.serveUDP(c, game, options)
		}
	}

	adm := http.NewServeMux()
	adm.HandleFunc("GET /info", func(w http.ResponseWriter, _ *http.Request) {
		json.NewEncoder(w).Encode(map[string]any{
			"wt": "https://" + *public + "/aq-relay", "ws": scheme + "://" + *public + "/aq-relay", "hash": hash,
			"players": h.m.sessions.Load(), "max": h.max,
		})
	})
	adm.HandleFunc("GET /health", h.health(*release))
	adm.Handle("GET /metrics", &h.m)
	if *profile {
		adm.HandleFunc("GET /debug/pprof/profile", pprof.Profile)
		adm.Handle("GET /debug/pprof/allocs", pprof.Handler("allocs"))
	}
	log.Printf("relay on %s, %d games, test line %v", *listen, len(h.games), *test)
	go func() { log.Fatal(http.ListenAndServe(*admin, adm)) }()

	stop := make(chan os.Signal, 1)
	signal.Notify(stop, syscall.SIGTERM, os.Interrupt)
	<-stop
	n := h.stop()
	log.Printf("stopping, %d players told", n)
	time.Sleep(500 * time.Millisecond) // for the last packets
}
