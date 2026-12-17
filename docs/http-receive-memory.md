# HTTP receive memory budgets

## Ownership and accounting contract

The native HTTP engine can bound the storage it allocates to accumulate
response bytes across active attempts. An application can set either or
both limits. Each defaults to zero, which disables that limit.

- `HttpRequest::max_receive_memory_bytes` applies to one active attempt.
  `HttpRequest::set_max_receive_memory_bytes(bytes)` and
  `HttpClient::set_max_receive_memory_bytes(bytes)` set it for a request or
  for subsequent requests from a client.
- `kurlyk::set_max_total_receive_memory_bytes(bytes)` sets the shared limit
  for the HTTP engine. It returns `false` and changes nothing if an attempt
  is receiving or another setter is publishing a policy. Configure it
  before submitting requests. A pending request
  or a retry in backoff starts under the policy in force at the beginning
  of that attempt.
- `kurlyk::max_total_receive_memory_bytes()` returns the configured limit.
  `kurlyk::receive_memory_bytes()` and `kurlyk::peak_receive_memory_bytes()`
  report current and peak **charges** for budgeted attempts. A successful
  configuration resets the peak. Concurrent reads are individual samples.

With both limits disabled, the engine keeps the direct response path and
makes no charges. With a finite limit, it checks both budgets **before**
allocating storage for a received fragment. Growth links another block,
leaving existing blocks charged until they are freed. Each block has an
exact-size byte array and a fixed-size record. There is no reallocating
accumulator, hidden spare capacity, scratch copy of a header line, or
separate response queue. Charges include these records and the full
allocated byte arrays. This is a hard bound on the allocation sizes
requested for dynamic receive staging.

The charge for a nonempty fragment of `n` bytes is `sizeof(Block) + 2*n`.
The first fragment adds `sizeof(HttpResponse) + 64 + 32*sizeof(void*)`.
Each retained header adds another
`sizeof(Headers::value_type) + 128 + 8*sizeof(void*)`. For a header, `n`
is the sum of the parsed key and value lengths. These implementation costs
vary with the target ABI. A block holds a byte-array owner, two lengths and
a next pointer. Checked arithmetic rejects an unrepresentable charge before
allocating. A refused fragment contributes nothing to the current or peak
charge.

Body blocks hold the bytes delivered by libcurl. Header blocks hold parsed
key/value pairs, including duplicates, retained across redirects and any
trailers delivered by the backend. A line with no retained fields consumes
no header storage. When `debug_header` is enabled, any bytes libcurl also
delivers through the body callback incur the body charge as well.

## Delivery and limits of the guarantee

The legacy output types are `std::string` and a string-based unordered
multimap. The engine converts staged data into those types only when it
delivers a response. While old and new storage coexist, the charge also
includes a conservative allowance for **one** output, reserved incrementally
alongside the blocks. It accounts for body and header bytes again, plus
space for string rounding, header records, buckets and response metadata.
The engine checks actual string capacities and bucket count against this
allowance before delivery. A stream chunk uses the allowance for the full
body accumulated so far and the same headers. Chunk callbacks run
synchronously on the processing thread. The engine never queues copies of
chunks. A callback can retain an earlier chunk while another is delivered.

The staging bound does not cover the standard library's internal allocation
strategy while constructing the public output. C++11/17 provides no portable
way to intercept those allocations without changing the existing public
types. Index nodes, allocator rounding, temporary conversion allocations and
allocator bookkeeping can vary. The allowance and capacity check constrain
delivery, but cannot impose a hard bound on those implementation details.
Fixed control objects, error diagnostics, requests and outgoing headers,
libcurl, TLS, decompression internals, socket buffers and application memory
also lie outside the staging bound. The counters do not measure process RSS.

Transfer to the response callback or future ends engine ownership. Retained
user responses and future shared states do not consume later attempts'
budgets. The engine frees staging and releases its charge before publishing
each attempt's final or retry response, including cancellation and shutdown.
A streaming delivery leaves the active attempt's charge intact.

## Outcomes and sizing

Exhausting either budget aborts reception with
`utils::ClientError::ReceiveMemoryLimitExceeded`. The handler emits no chunk
for the rejected input, delivers one terminal error with empty payload, and
skips automatic retry. An earlier stream chunk may already belong to the
application. Check the final error even when the HTTP status is 200.
A system allocation failure during receive or conversion is a separate
terminal `std::errc::not_enough_memory` error.

The [body byte limit](../guides/rate-limiting-and-streaming.md#response-body-budget)
remains independent. The handler checks it before charging a body chunk.
It counts bytes after enabled decoding and reports `ResponseTooLarge` with
the accepted prefix on rejection. A body can fit the byte limit and still
exhaust a memory budget. Leave room for both staging and delivery, header
count, and fragmentation. A stream with many small writes can require more
records than a single write of the same number of bytes.

```cpp
// Configure the shared policy before starting requests.
if (!kurlyk::set_max_total_receive_memory_bytes(64u * 1024u * 1024u)) {
    throw std::runtime_error("HTTP attempts are still active");
}
kurlyk::HttpClient client("https://example.org");
client.set_max_response_body_bytes(8u * 1024u * 1024u);
client.set_max_receive_memory_bytes(32u * 1024u * 1024u);
```
