# weave design notes

## Goals

1. A `std::function`-style developer experience: user code passes plain
   functions and lambdas; the framework stores them type-erased, and no user
   ever names a closure, an executor or an Asio type.
2. A compile firewall: Boost.Asio is the engine, but no public header includes
   it, so user translation units compile fast and the engine can change.
3. One paradigm for processing over event time (live streams, actors) and over
   data-set space (stored data, parallel batch work).
4. Pub/sub, request/response, serialization and state machines inside that
   same paradigm, not beside it.
5. Business logic written as coroutines by people who do not think about
   lifetimes, without dangling references.

## Layers

```
weave.hpp     umbrella
  flow.hpp    Flow<T>: sources, operators, terminals            (header, templates)
  topic.hpp   Topic<T>: pub/sub, subscription = Flow            (header)
  actor.hpp   spawn, Address<Msg, Res>: send/call               (header)
  machine.hpp spawn_machine, Machine<State, Input>              (header)
  serdes.hpp  encode/decode, to_text/from_text                  (header + src/serdes.cpp)
  net.hpp, io.hpp  UDP and stdin as awaitables and Flows        (pimpl, src/)
  runtime.hpp Runtime, spawn, block_on, start, when_all, ...    (pimpl, src/runtime.cpp)
  channel.hpp Channel<T>: bounded awaitable queue               (header)
  task.hpp    Task<T>                                           (header)
  function.hpp, value.hpp, error.hpp                            (header)
```

Templates over user types must be in headers. Everything that touches Asio is
in `src/` behind `detail::Executor`, a handle to a strand. Header code talks to
the engine only through `Executor::post`, `fork`, `report` and the root-task
counters.

## Memory safety model

- **`weave::Value`**: every type that crosses a suspension point through the
  framework (messages, flow elements, replies, task results) must be an owning,
  movable, non-const object type. Pointers, references, arrays, `string_view`,
  `span` and `reference_wrapper` are rejected at compile time. Other non-owning
  types can opt out with the `is_non_owning<T>` trait.
- **`Task<T>`** owns its frame, is lazy, and can be awaited once, as an rvalue.
  Destroying an un-awaited task destroys its frame. There is no way to get a
  raw `coroutine_handle` from user code.
- **Actors own their state.** A handler gets `State &`, and may keep it across
  `co_await`, because the actor processes one message at a time on its own
  strand and destroys the state only after its last message.
- **Callbacks are values.** Flow stages are copied into every run, so running a
  Flow twice never shares mutable stage state between runs.

## Errors

- Exceptions are how failures travel, and they always travel with the work:
  a task's exception reaches whoever awaits it, a `call`'s reaches the caller,
  an `offload`'s reaches the coroutine that offloaded. Inside the framework
  they are carried as an `Outcome` (value or `std::exception_ptr`) by the
  coroutine machinery itself (`Task::settle`, `detail::attempt`), so the
  library has no catch-all handlers that could swallow one.
- Work nobody awaits (spawned tasks, actor messages sent with `send`) reports
  its exception to `RuntimeOptions::on_error`, or stderr by default. A handler
  that throws is itself reported on stderr; it never stops the runtime.
- The library's own exceptions: `weave::Stopped` (the other side has gone),
  `weave::UsageError` (a `std::logic_error`: the API was misused, such as
  `block_on` inside the runtime) and `weave::DecodeFailed` (from
  `Result::value()` on a failed decode). Decoding itself never throws.
- Closing a channel, topic or subscription never fails, so destructors can
  close safely.

## Threads and strands

`Runtime` owns an Asio thread pool. Every root task (spawned task, actor,
`start`ed task) gets its own strand; a coroutine always resumes on the strand
it started on, so code inside one task or actor never races with itself.
`Runtime::~Runtime` waits until no root is running, then joins the pool.

`Task` awaits use symmetric transfer plus an atomic hand-off flag, so a chain
of a million synchronous awaits uses constant stack even without compiler
tail calls (debug builds, sanitizers).

## Event time and data-set space

A `Flow<T>` is a description: a factory for a chain of pullers. Each puller
yields `Event<T>{time, value}` or a `Watermark{time}`.

- Stored data: `Flow::from(vector)` uses the position as the time axis;
  `from(vector, time_of)` sorts by a key and stamps each element with it; a
  final watermark at `Timestamp::max()` flushes every window.
- Live data: `Topic::subscribe()` and `Flow::generate(next)` stamp values with
  wall-clock time.
- `window(span, lateness)` groups by event time into tumbling windows and emits
  a window once the watermark passes its end plus `lateness`. Late events are
  counted in `Window::late`, never silently mixed into a closed window.
  `window(weave::elements(n))` gives count windows over positional time.
- `map(f, Parallel{n})` runs `f` on the pool with up to `n` elements in flight
  and emits in input order, so a parallel run gives exactly the sequential
  result (`examples/particles.cpp` checks this bit for bit).

Because operators do not know which kind of source they read, one pipeline
runs on history and on live data unchanged (`examples/prices.cpp`).

## Pub/sub and back-pressure

Each subscriber has its own bounded `Channel`. `publish` waits until every
subscriber has room (back-pressure); `try_publish` delivers where there is room
and reports how many received it. Closed subscriptions are pruned. When the
last `Topic` handle goes, subscribers drain and their flows end.

## Request/response and actors

`Address<Msg, Res>` is a copyable handle to an actor's mailbox (`Channel` of
envelopes). `send` queues and returns once queued; `call` queues with a reply
slot and returns the handler's result, or rethrows the handler's exception in
the caller. An exception from a handler invoked with `send` goes to
`RuntimeOptions::on_error`. The actor stops when the last address is gone or
`stop()` is called.

A state machine is an actor whose handler applies `transition(state, input)`;
it answers each `call` with the new state and publishes it on a `Topic`, so
`transitions()` is an ordinary `Flow`.

## Serialization formats

Structs are described once with an ADL function
`weave_fields(weave::Type<T>)` returning `weave::fields(weave::field(name, &T::m)...)`.

**Binary** (canonical: each value has exactly one encoding, and the decoder
accepts only that encoding):

| Type | Encoding |
|---|---|
| unsigned, bool, scoped enum (unsigned) | LEB128 varint, minimal length, at most 10 bytes |
| signed | zigzag, then varint |
| float, double | IEEE 754 little-endian; every NaN is written as the quiet NaN of its sign |
| string | varint length, bytes |
| vector | varint count, elements |
| optional | varint 0 or 1, then the value |
| variant | varint index, then the alternative |
| struct | fields in declaration order |

Trailing bytes are an error. Counts are checked against the bytes left before
anything is allocated.

**Text** (stable: printing a parsed value and parsing it again round-trips):
`{name=value,...}` with fields in declaration order; whitespace between
tokens; strings in double quotes with `\" \\ \n \t \r \u00XX`; lists as
`[a,b]`; `null` for an empty optional; `index:value` for a variant; numbers in
the shortest form that round-trips, including `inf`, `-inf` and `nan`.

Both decoders take `DecodeLimits{max_elements, max_depth}` and return
`Result<T>`: a value or a `DecodeError{message, offset}`. They do not throw on
malformed input.

## Fuzzing

`fuzz/fuzz_serdes_binary.cpp` and `fuzz/fuzz_serdes_text.cpp` decode into a
schema that uses every supported field kind, with default and tight limits,
and check:

- no crash, leak, overflow or undefined behaviour (ASan + UBSan);
- error offsets lie inside the input;
- binary: an accepted input re-encodes to exactly the same bytes, and survives
  the text format;
- text: printing is stable, and the value survives the binary format.

The seed corpus and every input that once failed live in `fuzz/corpus/` and run
as ordinary tests in every build. CI fuzzes each decoder for 5 minutes per run.
Fuzzing found two bugs before the first release (NaN payloads were not
canonical; float infinities did not parse back), both fixed with regression
inputs in the corpus.

## Known limits

- The `Runtime` must outlive everything that uses it; close sockets that are
  still receiving before it ends.
- A subscriber that never reads blocks `publish` once its channel is full.
- An actor that `call`s itself deadlocks.
- Copies of one `Topic` subscription Flow share that subscription.
- Dropping the result of `weave::start` detaches the task.

## Tooling

- Meson, with `-Werror` and extra conversion and shadowing warnings, on gcc 14
  and clang 19 from the pinned nix flake.
- `just` recipes for every check CI runs: unit tests and examples on gcc and
  clang, ASan+UBSan, TSan, release, clang-tidy, clang-format, fuzzing, and
  `nix flake check`.
- SonarCloud automatic analysis runs on every push and pull request (scope in `.sonarcloud.properties`).
