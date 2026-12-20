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

## Cache data structures

**The cache key has three fields: host, port, and path (including the query string).**

The proxy ignores case in the host and removes the first slash from the path. It compares the rest of the path and the query string exactly. Requests with different query strings use different cache entries.

```mermaid
flowchart TB
    K["Cache key<br/>Host, port, path with query"]
    D["Hash table"]
    P["Slot pool<br/>Cache entry"]
    B["Temporary file<br/>HTTP headers and body"]
    K -->|Lookup| D
    D -->|Slot index| P
    P -->|File descriptor| B
```

### Dictionary

The dictionary (`hash_table_t`) maps each key (`cache_key_t`) to a slot index. It uses **open addressing with linear probing**. Each bucket holds a 64-bit hash, a pointer to the full key and a slot index. The proxy checks the full key before using a match because different keys can have the same hash.

The table starts with 16 buckets and doubles in size when an insertion would take it above 75% capacity. With well-distributed hashes and a fixed key length, lookup, insertion and removal take constant time on average.

### Slot pool

The pool (`slot_pool_t`) allocates space for 512 entries at startup. Each slot has a 32-bit index. Growing the dictionary only moves buckets. The entries stay in place, so readers can keep their pointers and wait on the same condition variable throughout a download.

- **Free slots** form a stack. Taking the first slot and returning a slot both take constant time.
- **Occupied slots** form a doubly linked list. The cleanup thread visits only occupied slots. The previous and next links let the proxy remove any known slot in constant time.

Each `cache_entry_t` owns its key strings and tracks the file descriptor, download state, expiry time, reader and loader references, and the number of bytes ready to read. A shared mutex protects the index and published state. Threads release it before file or network I/O.

## Cache lifetime

The proxy stores each cached response in a separate temporary file. The file contains the HTTP headers and body. The operating system deletes it when the last file descriptor is closed.

A completed response is fresh for 60 seconds after the download finishes. The index checks freshness on each lookup. A background thread scans the pool every 30 seconds to remove expired entries with no active readers. If a lookup finds an expired entry that still has readers, the proxy removes its key from the dictionary. A new download can use another slot while the old readers finish.

## Event log

The proxy logs requests, cache activity, downloads and errors to `stderr`.
