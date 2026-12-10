# Dial pager relay

Passes "wanna play?" pages between M5 Dials. One Python file, standard library only. Run it on
your home server; a Cloudflare tunnel gives the Dials an HTTPS address for it, so no ports are
opened on your network.

## Run it

Python 3.9+:

```bash
PAGER_GROUPS=yourgroupcode python3 pager_server.py
```

or with Docker:

```bash
docker compose up -d
```

It listens on `127.0.0.1:8787` (set `PAGER_HOST` / `PAGER_PORT` to change that; in Docker it
listens on all interfaces inside the container and compose publishes it on the host's loopback).

`PAGER_GROUPS` is a comma-separated list of the group codes you accept. Leave it empty to accept
any group, which lets anyone who finds the URL use your server.

## Put it behind your Cloudflare tunnel

Add a public hostname to an existing tunnel that points at the service. In `config.yml`:

```yaml
ingress:
  - hostname: pager.example.com
    service: http://localhost:8787
  # ... your other services ...
  - service: http_status:404
```

or in the Zero Trust dashboard: Networks → Tunnels → your tunnel → Public Hostname → add
`pager.example.com` → `HTTP` `localhost:8787`. Don't put Cloudflare Access in front of it (the
Dials can't log in); the group code is the shared secret.

## Trying it on your home network first

Without a tunnel, run it on a PC on the same Wi-Fi as the Dial with `PAGER_HOST=0.0.0.0` (allow
Python through Windows Firewall on private networks), and use `http://<that PC's IP>:8787` as the
server address. The Dials accept plain `http://` addresses for exactly this; friends elsewhere need
the HTTPS tunnel address.

## Point the Dials at it

In the companion app's Settings → Pager: `ServerUrl` = `https://pager.example.com`, and give every
friend the same `Group` code (it's generated on first run; copy yours to your friends, and add it
to `PAGER_GROUPS`). The Dials also need Wi-Fi set in Settings → Wifi.

## API

See the docstring at the top of `pager_server.py`. Pages are kept in memory only (last 50 per
group, one hour); restarting the server drops them.

Each Dial's poll also says who it is, so the server knows who's online (polled in the last 40 s),
whose Dial the latest page reached, and who answered "I'm in" or "not now". Dials from 1.4.8 show
that as a list on their Page screen. Older Dials keep working as before (they don't get the "not
now" answers or the list); update the server first, then the Dials.
