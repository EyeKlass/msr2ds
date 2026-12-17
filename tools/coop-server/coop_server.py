#!/usr/bin/env python3
"""The connection server for msr2ds's online co-op: one UDP port, nothing but Python 3.8 or newer.

Two players with the same join code find each other through it, then play directly; where their networks do not let them,
it passes their datagrams on. It knows a pair only by a number made from the code: the code, and so the encryption's key,
cannot be told from it, and what it passes on it cannot read. It keeps nothing on disk.

    python3 coop_server.py [--port 47801]

--loss <percent>, --delay <ms> and --jitter <ms> spoil what it passes on, to test a bad network.

The datagrams (native/runtime/msr/coop_net.cpp has the other side), all numbers big-endian:
  player -> server  "MSCR" 1 1  room(8) role(1) local ip(4) local port(2), filled to 64 bytes   every few seconds
  server -> player  "MSCR" 1 2  ip(4) port(2)  state(1)  the other's ip(4) port(2) local ip(4) local port(2)
                                state: 0 nobody there yet, 1 the other is there, 2 the place is taken
  player -> server  "MSCR" 1 4  room(8) data     to pass on
  server -> player  "MSCR" 1 5  data             passed on
"""
import argparse
import heapq
import random
import socket
import struct
import time

MAGIC = b'MSCR\x01'
PLACE_KEPT = 20          # seconds without a word: the place is free again
MOST_ROOMS = 5000
MOST_ROOMS_OF_ONE = 16   # of one address
BYTES_A_SECOND = 300000  # passed on for a pair
LONGEST = 1300


class Place:
    def __init__(self, address, local, now):
        self.address, self.local, self.seen = address, local, now


class Room:
    def __init__(self):
        self.places = [None, None]   # the host, the one who joins
        self.room_left, self.last = BYTES_A_SECOND, time.monotonic()

    def may_pass(self, size, now):
        self.room_left = min(BYTES_A_SECOND, self.room_left + (now - self.last) * BYTES_A_SECOND)
        self.last = now
        if self.room_left < size:
            return False
        self.room_left -= size
        return True


class Server:
    def __init__(self, loss=0.0, delay=0.0, jitter=0.0):
        self.rooms, self.loss, self.delay, self.jitter = {}, loss, delay, jitter
        self.later, self.count = [], 0   # (tests: what is passed on late)
        self.passed = 0

    def forget(self, now):
        for key in [k for k, r in self.rooms.items() if all(p is None or now - p.seen > PLACE_KEPT for p in r.places)]:
            del self.rooms[key]

    def here(self, data, address, now):
        """A player says it is there; the answer, never longer than the question."""
        if len(data) < 64:
            return None
        key, role = data[6:14], data[14]
        if role > 1:
            return None
        room = self.rooms.get(key)
        if room is None:
            if len(self.rooms) >= MOST_ROOMS or sum(any(p and p.address[0] == address[0] for p in r.places) for r in self.rooms.values()) >= MOST_ROOMS_OF_ONE:
                return None
            room = self.rooms[key] = Room()
        place = room.places[role]
        me = socket.inet_aton(address[0]) + struct.pack('>H', address[1])
        if place and place.address != address and now - place.seen <= PLACE_KEPT / 2 and place.address[0] != address[0]:
            return MAGIC + b'\x02' + me + b'\x02' + bytes(12)
        room.places[role] = Place(address, data[15:21], now)
        other = room.places[1 - role]
        if other is None or now - other.seen > PLACE_KEPT:
            return MAGIC + b'\x02' + me + b'\x00' + bytes(12)
        return MAGIC + b'\x02' + me + b'\x01' + socket.inet_aton(other.address[0]) + struct.pack('>H', other.address[1]) + other.local

    def relay(self, data, address, now):
        """Data for the other player of the sender's room: (data, address) or None."""
        room = self.rooms.get(data[6:14])
        if room is None:
            return None
        for role, place in enumerate(room.places):
            if place and place.address == address:
                place.seen = now
                other = room.places[1 - role]
                if other and now - other.seen <= PLACE_KEPT and room.may_pass(len(data), now):
                    return MAGIC + b'\x05' + data[14:], other.address
        return None

    def take(self, data, address, now):
        """What to send for a datagram: a list of (when, data, address)."""
        if len(data) < 14 or len(data) > LONGEST or data[:5] != MAGIC:
            return []
        if data[5] == 1:
            answer = self.here(data, address, now)
            return [(now, answer, address)] if answer else []
        if data[5] == 4:
            out = self.relay(data, address, now)
            if out is None or random.random() * 100 < self.loss:
                return []
            self.passed += 1
            return [(now + (self.delay + random.random() * self.jitter) / 1000, out[0], out[1])]
        return []

    def run(self, port, address='0.0.0.0'):
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.bind((address, port))
        print('co-op connection server on UDP port %d' % port, flush=True)
        cleaned = time.monotonic()
        while True:
            now = time.monotonic()
            while self.later and self.later[0][0] <= now:
                _, _, data, to = heapq.heappop(self.later)
                self.send(sock, data, to)
            if now - cleaned > 5:
                cleaned = now
                self.forget(now)
            sock.settimeout(max(0.0005, min(1.0, self.later[0][0] - now)) if self.later else 1.0)
            try:
                data, sender = sock.recvfrom(2048)
            except (socket.timeout, ConnectionError, BlockingIOError):   # (Windows tells of an address that is gone)
                continue
            for when, out, to in self.take(data, sender, time.monotonic()):
                if when <= now:
                    self.send(sock, out, to)
                else:
                    self.count += 1
                    heapq.heappush(self.later, (when, self.count, out, to))

    @staticmethod
    def send(sock, data, to):
        try:
            sock.sendto(data, to)
        except OSError:
            pass


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='Connection server for the online co-op of msr2ds')
    parser.add_argument('--port', type=int, default=47801)
    parser.add_argument('--address', default='0.0.0.0', help='the address to listen on (all)')
    parser.add_argument('--loss', type=float, default=0, help='tests: percent of what is passed on that gets lost')
    parser.add_argument('--delay', type=float, default=0, help='tests: milliseconds it is held')
    parser.add_argument('--jitter', type=float, default=0, help='tests: up to so many more')
    a = parser.parse_args()
    try:
        Server(a.loss, a.delay, a.jitter).run(a.port, a.address)
    except KeyboardInterrupt:
        pass
