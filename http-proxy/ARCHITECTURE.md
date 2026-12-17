# HTTP Proxy Architecture

The proxy accepts client connections on TCP port 80 by default. It runs one thread per connection, forwards requests to the origin server, and can share one download across several clients. The origin is the server that hosts the requested resource.

## Request path

```mermaid
%%{init: {"themeVariables": {"fontSize": "20px"}, "flowchart": {"useMaxWidth": false, "nodeSpacing": 40, "rankSpacing": 48}}}%%
flowchart TB
    C(["Client"]) --> T["Client TCP"]
    T --> H["HTTP Processing"]
    H --> R["Request Routing"]
    R -->|Try the cache| I["Cache Index"]
    R -->|Bypass| U["Origin Exchange"]
    I -->|Hit or loading| F["Cache Files"]
    I -->|Miss| U
    U --> S(["Origin server"])
```

**Client TCP** accepts the connection. **HTTP Processing** reads the request headers, finds the target host, port and path, and prepares the request for forwarding as HTTP/1.0.

**Request Routing** checks whether the request can use the cache. It tries the cache for a GET with no body and no headers that require bypass, such as `Cookie`, `Authorization` or `Range`. Other requests go directly to **Origin Exchange** in the client thread.

The **Cache Index** looks for a matching host, port and path, including the query string. A fresh entry or a download in progress can be shared. On a miss, the first client reserves a slot and starts one loader thread for that key. If the pool is full, the request goes directly to the origin.

## Response path

```mermaid
%%{init: {"themeVariables": {"fontSize": "20px"}, "flowchart": {"useMaxWidth": false, "nodeSpacing": 40, "rankSpacing": 48}}}%%
flowchart TB
    S(["Origin server"]) --> U["Origin Exchange"]
    U --> H["HTTP Processing"]
    H -->|Store and stream| F["Cache Files"]
    H -->|Direct relay| T["Client TCP"]
    I["Cache Index"] -.->|Bytes ready| F
    F -->|Read and send| T
    T --> C(["Client"])
```

- **Direct relay.** The proxy prepares the HTTP/1.0 response headers and streams the body to the client. If the loader finds that the response cannot be cached, it sends that response to the client that started the download. Other clients waiting on the same entry make their own direct requests.
- **Shared download.** The proxy caches eligible `200 OK` responses with a `Content-Length` of at most 64 MiB. Headers such as `Vary`, `Set-Cookie` or `Cache-Control` can rule out caching. The loader writes the prepared headers to an anonymous file and makes them available to readers. It then writes the body in chunks and publishes each chunk after the write completes. The dashed arrow shows the published byte count that limits what readers can read.
- **Cache hit.** The client reads the file from the beginning with its own offset. If the download is still running, the client waits when it reaches the last published byte. A completed cache hit needs no connection to the origin.

## Cache lifetime

The index has 512 slots. A completed response is fresh for 60 seconds after the download finishes. The index checks freshness on each lookup. A background thread scans the pool every 30 seconds to remove expired entries with no active readers. Readers that already hold an entry can finish reading it before its slot is reused.
