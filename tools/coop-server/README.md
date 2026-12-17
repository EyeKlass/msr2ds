# The connection server for online co-op

Two players with the same join code find each other through this server and then play directly. Where their networks do
not let them (some mobile and office networks, some providers), it passes their data on.

It is one Python file and needs nothing but Python 3.8 or newer. Any small computer that both players can reach over the
internet will do: a rented server, or one at home with the port forwarded.

```
python3 coop_server.py              # UDP port 47801
python3 coop_server.py --port 5000  # another port
```

Open that UDP port in the firewall. In msr2ds, both players enter the server's address on the CO-OP tab, under
**Connection server** (`example.org`, or `example.org:5000` for another port). A build can have one set from the start:
`cmake -DMSR_COOP_SERVER=example.org`.

## As a service (Linux, systemd)

`/etc/systemd/system/msr2ds-coop.service`:

```
[Unit]
Description=msr2ds co-op connection server
After=network-online.target

[Service]
ExecStart=/usr/bin/python3 /opt/msr2ds/coop_server.py
DynamicUser=yes
Restart=always

[Install]
WantedBy=multi-user.target
```

```
sudo systemctl enable --now msr2ds-coop
```

## What it sees

- The two players' internet addresses, as any server does, for as long as they play and 20 seconds more. Nothing is
  written to disk.
- A number made from the join code, never the code. Everything the players send is encrypted with a key made from the
  code, so the server cannot read or change it.

It passes on at most 300 kB a second for a pair; co-op uses up to about 90, and only while the two cannot reach each other
directly.

## To test a bad network

`--loss 5 --delay 40 --jitter 30` drops 5% of what it passes on and holds the rest 40 to 70 ms. With `PWR_COOP_RELAY=1` the
game uses only the server. `tools/dev/coop_net_test.py` runs the link itself through that and every other way two players
can meet.
