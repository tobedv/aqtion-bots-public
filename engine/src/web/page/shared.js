// Words of web_shared_t (inc/system/web.h), by number.
export const WORD = {
  wake: 0, render: 1, packetsIn: 2, packetsRead: 3, packetsOut: 4, packetsSent: 5, in: 6, out: 7, packets: 8, stride: 9,
  width: 10, height: 11, dpiScale: 12, withScreen: 13, pause: 14, wanted: 15, drawing: 16, soundRate: 17, soundPlayed: 18,
  saved: 19, savedText: 20, stopped: 21, pictures: 22, drawn: 23, busy: 24, netLeft: 25,
}
// a packet in the queues: length, time made, newest input in it, bytes
export const PACKET = { length: 0, time: 8, input: 16, data: 24, most: 4096 }
