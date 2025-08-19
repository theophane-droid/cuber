# BCVM Assembler (.bcasm)

## Commentaires
- **Début de ligne** : `#` ou `;`
- **Inline** : `;` (le `#` est réservé aux immédiats `#5`, `#3.14`)

## Littéraux
- `PUSHI #42` — entier
- `PUSHF #3.14` ou `PUSHF 3.14` — flottant
- `PUSHS "text"` — chaîne (échappements `\n`, `\t`, `\"`, `\\`)

## Labels & sauts
```asm
start:
  PUSHI #1
  JT end
  JF start
end:
  HALT
```

## Exemples
```asm
; strings.bcasm
PUSHS "Hello"
PUSHS " world"
CONCAT
HOST PRINT 1
HALT
```

```bash
python3 tools/bcasm.py examples/strings.bcasm -o build/strings.bc -v
./build/bcvm build/strings.bc
```

## Erreurs fréquentes
- **missing operand** : l’opcode attend un argument (`PUSHI idx`, `LOADG idx`...)
- **unknown opcode/host** : faute de frappe ou ID de host invalide
- **undefined label** : label utilisé avant d’être défini