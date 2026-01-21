# Examples for BCVM

## Build assembler
```bash
python3 tools/bcasm.py examples/strings.bcasm -o build/strings.bc
```

## Run examples
```bash
# Strings
./build/bcvm build/strings.bc

# Arithmetic
python3 tools/bcasm.py examples/arith.bcasm -o build/arith.bc
./build/bcvm build/arith.bc

# Time (no special policy needed)
python3 tools/bcasm.py examples/time.bcasm -o build/time.bc
./build/bcvm build/time.bc

# Echo loopback (requires network policy ON; loopback allowed by default)
python3 tools/bcasm.py examples/echo_server_loopback.bcasm -o build/echo_server.bc
python3 tools/bcasm.py examples/echo_client_loopback.bcasm -o build/echo_client.bc

# MEM handles (scopes, stable pointers, in-place writes)
python3 tools/bcasm.py examples/mem_handles_demo.bcasm -o build/mem_handles_demo.bc
./build/mbc build/mem_handles_demo.bc

# In one terminal:
BCVM_ALLOW_NETWORK=1 ./build/bcvm build/echo_server.bc

# In another terminal:
BCVM_ALLOW_NETWORK=1 ./build/bcvm build/echo_client.bc
```
