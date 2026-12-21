# Multithreaded HTTP/1.0 Proxy

This mini-project implements the "good" grade requirements from Section 3 of the Operating Systems assignment. The main thread listens on all IPv4 interfaces (`0.0.0.0`) and uses `pthread_create` to start a detached thread for each connection. The worker parses the request, connects to the upstream server, forwards the request and response, and closes both sockets.

- `proxy.c` accepts connections and starts worker threads.
- `http.c` uses PicoHTTPParser to parse requests and responses, builds outgoing headers, and streams message bodies.
- `net.c` opens sockets and handles reads and writes with timeouts.

## Build and run

The [PicoHTTPParser source files](https://github.com/h2o/picohttpparser/tree/dd573d8fa9264c646a400e96ce9f07dea6f156e4) are included in `vendor/picohttpparser`. The build requires no dependency downloads.

```sh
make
./proxy       # Port 80 by default
./proxy 8080  # Run on an unprivileged port
```

If Linux restricts access to port 80, run the proxy with `CAP_NET_BIND_SERVICE` or use `sudo ./proxy`. Press `Ctrl+C` to stop it.

## Test locally

Start a test HTTP server from the project directory in a separate terminal.

```sh
python3 -m http.server 8000 --bind 127.0.0.1
```

With `./proxy 8080` running, compare the direct response with the response through the proxy.

```sh
curl -fsS --noproxy '*' http://127.0.0.1:8000/README.md -o /tmp/proxy-direct.txt
curl -fsS --http1.0 --noproxy '' --proxy http://127.0.0.1:8080 \
  http://127.0.0.1:8000/README.md -o /tmp/proxy-forwarded.txt
cmp /tmp/proxy-direct.txt /tmp/proxy-forwarded.txt
```

## Request handling

The proxy handles one request per client connection. It accepts HTTP/1.0 and HTTP/1.1 and forwards requests using HTTP/1.0 with `Connection: close`. It takes the upstream address from the absolute `http://` URL or from the `Host` header for requests with a relative path. It forwards request bodies according to `Content-Length`.

The proxy sends HTTP/1.0 responses. Once it parses the response headers, it forwards the body as it reads it. It reads the number of bytes specified by `Content-Length` when present. Otherwise, it reads until the upstream server closes the connection. Responses to `HEAD` requests and responses with status `204` or `304` have no body.

The proxy returns `400` for malformed requests and `502` if it cannot connect to the upstream server or parse its response headers. If it encounters an unexpected internal error code while preparing an error response, it logs the code and returns `500`. Socket reads and writes each have a 15-second timeout. If `pthread_create` returns `EAGAIN`, the main thread closes the accepted connection and resumes accepting connections after 100 ms. Existing workers continue serving their connections.

The proxy returns `501` for `CONNECT`, `417` for requests with `Expect`, and `400` for requests with `Transfer-Encoding`.
