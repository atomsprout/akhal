# Running it

Akhal runs on Linux, on x86-64 and arm64. What it needs at run time is `libssl`, `liburing` and
`libdeflate`.

## Build

```sh
blood build app.main -o app --opt 3 --lto full
```

## In a container

[`examples/deploy/Dockerfile`](../examples/deploy/Dockerfile) builds an application and makes a small
image of it. Copy it beside your `package.blood`, and:

```sh
docker build -t app .
docker run -p 8080:8080 --security-opt seccomp=unconfined app
```

Docker's default seccomp profile forbids io_uring, and without the `--security-opt` Akhal falls back to
epoll. That is a little slower and as correct; keep the default profile if you prefer it, or add the
three `io_uring_*` calls to a profile of your own. The image preloads `mimalloc`, which makes
JSON cheaper.

## With systemd

```ini
[Service]
ExecStart=/opt/app/app
WorkingDirectory=/opt/app
User=app
Restart=always
LimitNOFILE=1048576
AmbientCapabilities=CAP_NET_BIND_SERVICE

[Install]
WantedBy=multi-user.target
```

Each connection is a file descriptor, hence the limit. The capability is for ports below 1024.

## TLS

Set `tls_port`, `cert` and `key`, or give a port in `Options.listen` its own files. The latter are read
again when they change, which suits certificates that are renewed every few weeks.

Behind a proxy that ends TLS, serve cleartext to it on a port only it can reach. Akhal does not read
`X-Forwarded-For`; `c.header("x-forwarded-for")` does, and only means something when the proxy sets it.

For HTTP/3, the UDP port has to be open as well (`-p 443:443/udp` for a container), and a proxy or load
balancer in front must keep each client's datagrams on one server. The largest socket buffers the kernel
allows are worth raising on a busy server: `sysctl net.core.rmem_max=4194304 net.core.wmem_max=4194304`.

## How many processes

There is a supervisor, a worker for each CPU the process may use, and `Options.helpers` helpers. A
handler that traps ends its worker, and with it the connections that worker had; the supervisor starts
another. State is one copy for each worker.
