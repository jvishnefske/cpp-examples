# weave

One small C++20 framework for actors, streams, pub/sub, request/response,
state machines and serialization, all on coroutines that own their data.

[![CI](https://github.com/jvishnefske/cpp-examples/actions/workflows/ci.yml/badge.svg)](https://github.com/jvishnefske/cpp-examples/actions/workflows/ci.yml)

This repository used to be a loose collection of C++ examples. Every example is
now written against `weave`; the old code is listed in
[docs/legacy.md](docs/legacy.md).

## Quick start

Everything runs through the nix flake, so the compilers and Boost are pinned.

```bash
nix develop        # or prefix any command with: nix develop --command
just test          # build with gcc, run unit tests and every example
just clang asan tsan release lint format-check
just fuzz 60       # libFuzzer on both serdes decoders for 60 s each
```

Without nix you need Meson 1.3+, a C++20 compiler (CI tests gcc 14 and clang 19),
Boost 1.83+ headers and Catch2 3.

## One paradigm

You write business logic as `weave::Task<T>` coroutines and move values
through four building blocks. All of them share one rule: what crosses a
`co_await` owns its data (`weave::Value`), so nothing dangles while a
coroutine is suspended.

| Building block | What it is | Use it for |
|---|---|---|
| `Flow<T>` | a lazy, reusable stream description | data sets and live event streams, with the same operators |
| `Topic<T>` | publish/subscribe; a subscription is a `Flow` | fan-out, back-pressure |
| `Address<Msg, Res>` | an actor: state plus a handler, one message at a time | request/response, fire-and-forget |
| `Machine<State, Input>` | an actor whose handler is a transition function | state machines whose transitions are a `Flow` |

Serialization (`weave::encode`, `decode`, `to_text`, `from_text`) works on any
struct you describe once.

### A stream over stored data and live data

```cpp
weave::Flow<Momentum> signals(const weave::Flow<Trade> &trades) {
    return trades.filter([](const Trade &t) { return t.symbol == "ACME"; })
        .window(1min)             // event-time windows, closed by the watermark
        .map(summarise)
        .scan(Momentum{}, next_momentum);
}

// a year of history, by trade time
co_await signals(weave::Flow<Trade>::from(history, trade_time)).collect();
// the same pipeline on a live topic
co_await signals(live_topic.subscribe()).collect();
```

`map(f, weave::Parallel{})` spreads work across the thread pool and keeps the
input order, for work over a large data set.

### Actors and request/response

```cpp
long handle(Account &account, Command command);   // plain function, no locks

auto account = weave::spawn<Command>(runtime, Account{}, handle);
co_await account.send(Deposit{100});               // fire and forget
long balance = co_await account.call(Balance{});   // request/response
```

The handler may keep `Account &` across `co_await`: the actor owns its state
for as long as it runs, and only one message is handled at a time.

### State machines

```cpp
auto door = weave::spawn_machine<Input>(runtime, Door{Open{}}, transition);
auto alarms = weave::start(door.transitions().filter(is_alarm).collect());
co_await door.call(Unlock{"1234"});                // answers with the new state
```

### Serialization

```cpp
struct Sample { std::string channel; double value{}; std::int64_t at_ms{}; };
constexpr auto weave_fields(weave::Type<Sample>) {
    return weave::fields(weave::field("channel", &Sample::channel),
                         weave::field("value", &Sample::value),
                         weave::field("at_ms", &Sample::at_ms));
}

std::vector<std::byte> bytes = weave::encode(sample);
weave::Result<Sample> back = weave::decode<Sample>(bytes);   // never throws on bad input
std::string text = weave::to_text(sample);   // {channel="temp",value=71.5,at_ms=1010}
```

Decoders reject malformed input with a message and a byte offset, cap sizes
and nesting depth, and are fuzzed in CI (`fuzz/`).

## Compile firewall

Public headers in `include/weave/` never include Boost. Asio, its strands and
its sockets live in `src/`, behind type-erased handles and `weave::Function`
(a move-only `std::function`). `tests/test_firewall.cpp` fails the build if a
Boost header leaks into the public API.

## Examples

Each one checks its own result, so `just test` runs them all.

| Example | Shows |
|---|---|
| `actor_counter` | actor state, send and call, errors returned to the caller |
| `task_chain` | chaining tasks, running them concurrently, error propagation |
| `prices` | one pipeline on history and on a live topic, event-time windows |
| `sensor_kalman` | a Kalman filter as a `scan`, count windows |
| `particles` | a particle filter step in parallel, identical to the sequential run |
| `backpressure` | `publish` waits for slow subscribers, `try_publish` drops |
| `door_machine` | a state machine with observers of its transitions |
| `serdes_roundtrip` | binary and text formats, hostile input rejected |
| `udp_echo` | request/response over UDP with serdes messages |
| `stdin_lines` | standard input as a live stream |
| `lifetimes` | what the `Value` rule prevents, and RAII inside actors |

## Layout

```
include/weave/   public API (no Boost)
src/             Asio-backed implementation
tests/           Catch2 unit tests
examples/        the examples above
fuzz/            libFuzzer targets, seed corpus, replay driver
docs/            design notes and the list of retired examples
```

## Rules and limits

- The `Runtime` must outlive every task, actor, topic and socket that uses it.
  Close sockets that are still receiving before it ends.
- A topic subscriber that never reads blocks `publish` once its buffer is
  full. Use `try_publish` when dropping is acceptable.
- An actor that calls itself waits for itself forever. Use `send` for that.
- Dropping a `weave::start` result lets the task run on, detached.

More in [docs/design.md](docs/design.md).
