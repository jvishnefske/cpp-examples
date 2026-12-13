# Retired examples

The rewrite replaced the old CMake collection with one framework. The old code
is still in git history: everything below is at commit `e8a4599`, for example

```bash
git show e8a4599:cjunk/practice/kalmanFilter.cc
git archive e8a4599 cjunk | tar -x -C /tmp/old-examples
```

## Rewritten on weave

| Old file(s) | Now |
|---|---|
| `cjunk/practice/actorReturningVoid.cc` | `examples/actor_counter.cpp` |
| `cjunk/practice/chainablePromise.cc` | `examples/task_chain.cpp` |
| `cjunk/practice/financialAnalysis.cc`, `functional.cc` | `examples/prices.cpp` |
| `cjunk/practice/kalmanFilter.cc`, `extendedKalanFilterBroken.cc` | `examples/sensor_kalman.cpp` |
| `cjunk/practice/geoParticleFilter.cc` | `examples/particles.cpp` |
| `cjunk/practice/circularqueue.cc`, `queue.h`, `cjunk/ringBuffer.*` | `weave::Channel`, `examples/backpressure.cpp` |
| `cjunk/practice/asyncStdin.cc`, `asyncio.cc`, `isatty.cc` | `weave::io`, `examples/stdin_lines.cpp` |
| `cjunk/practice/UDPServer2.cc`, `UDPSocketServer.cc` | `weave::net`, `examples/udp_echo.cpp` |
| `raii.cc` | `examples/lifetimes.cpp` |
| `cjunk/trivialJson/`, `cjunk/practice/json-node2.hpp`, `serialization/`, `middleware/src/dump_serial.cpp` | `weave` serdes, `examples/serdes_roundtrip.cpp` |
| (new) | `examples/door_machine.cpp` |

## Not carried over

These depended on libraries or hardware outside the framework's scope
(OpenGL/EGL, Poco, Beast, QUIC, Cython, SDR, UART), were unfinished, or were
standalone algorithm sketches with no async or streaming side:

- `cjunk/glFrontEnd/`, `cjunk/practice/egl/`, `cjunk/swradio/`, `cjunk/pocoJunk/`, `cjunk/cython/`
- `cjunk/practice/beastWebsocketServer.cpp`, `websocketBase.cpp`, `websocket-somethingsMIssing.cpp`, `quicServer.cpp`, `networkframeStream.cpp`, `sendFile.cc`
- `cjunk/practice/ImageNeuralNetwork.cpp`, `perceptron.cc`, `antColonyOptimization.cc`, `smallString.cc`, `motorcontrol.hpp`, `uartfifo.c`
- `cjunk/benchmarks/`, `cjunk/main.cpp`, `cjunk/parser.cpp`, `cjunk/tests.cpp`, `cjunk/trivialJson/fromsimd.cpp`, `SmallMemoryModel.cpp`
- `example_streambuffer/` (custom `std::streambuf`)
- `middleware/` (FFT experiments)
