# Exemples

## Boucle avec conditions & JT/JF

```asm
PUSHI 5
STOREG 0

loop:
  LOADG 0
  HOST PRINT 1

  LOADG 0
  PUSHI 1
  SUB
  STOREG 0

  LOADG 0
  JT loop

HALT
```

## Random + sleep

```asm
start:
  PUSHI 1
  PUSHI 100
  HOST RANDOM_INT 2
  HOST PRINT 1
  PUSHI 500
  HOST SLEEP_MS 1
  JMP start
```

## Helpers de chaînes

```asm
PUSHS "GET /index.html HTTP/1.1\r\nHost: example.com\r\n\r\n"
PUSHS "Host: "
HOST STR_CONTAINS 2
HOST PRINT 1

PUSHS "GET /index.html HTTP/1.1\r\nHost: example.com\r\n\r\n"
PUSHS "Host: "
PUSHS "\r\n"
HOST STR_BETWEEN 3
HOST PRINT 1

HALT
```

## Fichiers binaires (bytes)

```asm
PUSHS "input.bin"
HOST FILE_READ 1
STOREG 1

PUSHS "copy.bin"
LOADG 1
HOST FILE_WRITE 2
HOST PRINT 1

HALT
```

## HTTP POST + headers

```asm
PUSHS "POST"
PUSHS "https://postman-echo.com/post"
PUSHS "{\"hello\":\"world\"}"
PUSHS "Content-Type: application/json\nX-MBC-Test: 1\n"
HOST HTTP_REQUEST 4

HOST PRINT 1   ; body (bytes)
HOST PRINT 1   ; status
HALT
```

## HTTPS en mode insecure (ignore TLS)

**Attention** : désactive la vérification de certificat.

```bash
BCVM_INSECURE_TLS=1 ./mbc examples/http_insecure_tls.bc
```

```asm
PUSHS "GET"
PUSHS "https://expired.badssl.com/"
HOST HTTP_REQUEST 2
HOST PRINT 1
HOST PRINT 1
HALT
```


## Config typée (int/float/string/bool/bytes)

- `examples/cfg_typed_values.bcasm` : CFG_SET/CFG_GET avec `int` + `TYPE` + `ISTYPE`
- `examples/cfg_float_string_type.bcasm` : float + string + type checks
- `examples/cfg_bytes_roundtrip.bcasm` : stocke un `bytes` en config et le réécrit dans un fichier

## Policy pilotable via CFG_SET

- `examples/policy_cfg_insecure_tls.bcasm` : active `allow_insecure_tls` via config puis fait un HTTPS GET vers `expired.badssl.com`
