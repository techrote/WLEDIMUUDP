# Kinetic Lab

An offline host evaluator for the **actual WLEDIMUUDP firmware processing code**.
The Python server uses only its standard library. A compiled native
`kinetic_probe` and Python 3.10 or later are required.

From a source checkout:

```sh
python -m pip install -r requirements-dev.txt
python -m platformio run -e kinetic_probe
python tools/kinetic_lab/server.py --open
```

In a compiled evaluator bundle, run `launch.bat` on Windows or `sh launch.sh` on
Linux/macOS from this directory. The native executable must match the operating
system. No firmware is installed or flashed.

The server listens only on `127.0.0.1`, normally port `8765`. To choose another
port, add `--port 8874`; `--port 0` chooses a free one. An explicit native binary
can be selected on the operator command line with `--engine PATH`.

Choose a motion score, inspect the spectrum and exact 44-byte packet, then
compare all five profiles against the same sensor samples. The gesture pad
records **synthetic IMU stimuli**. Import recorded sensor JSON/CSV to evaluate
actual input. Raw CSV has unknown provenance until accompanied by a trace
wrapper; importing data does not authenticate a physical capture.

The lighting panel is an illustrative rendering, **not a WLED effect emulator
or a physical lighting observation**. Every spectrum is synthetic control data,
including when its IMU source was recorded from hardware. The evaluator sends
no UDP packets and never reads Wi-Fi credentials.

See [the full laboratory contract](../../docs/rag/KINETIC_LAB.md) for the trace
schema, calibration/scheduling semantics, exports, resource policy, tests and
physical evaluation boundary.
