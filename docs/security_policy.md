# Politique d’exécution & sécurité

## Options Policy

- `allow_network` : autorise `HOST_NET_*`
- `allow_process` : autorise `HOST_PROC_*`
- `allow_fs` : autorise `HOST_FILE_*`
- `restrict_loopback_only` : limite réseau à `127.0.0.1/::1`
- `fs_root` : racine logique du FS (enclavement)
- `max_steps` : limite dure du nombre d’opcodes

## CLI / Environnement

- `-n` : `allow_network=true`
- `-p` : `allow_process=true`
- `-s STEPS` : override de `max_steps`
- Env : `BCVM_ALLOW_NETWORK=1`, `BCVM_ALLOW_PROCESS=1`
- Env : `BCVM_INSECURE_TLS=1` (désactive la vérification TLS pour HTTPS)

## Enforcement

`host.c` vérifie la Policy à l’entrée de chaque primitive sensible ; en cas de refus :
- message d’erreur sur `stderr`
- `-1` côté host → `BCERR_HOSTCALL` dans la VM.

## Codes d’erreur (extraits)

```c
typedef enum BcErr {
    BCERR_OK = 0,
    BCERR_STEP_LIMIT = 1,
    BCERR_STACK_OVER = 2,
    BCERR_STACK_UNDER = 3,
    BCERR_CONST_OOB = 4,
    BCERR_CODE_OOB = 5,
    BCERR_TYPE = 6,
    BCERR_DIV_ZERO = 7,
    BCERR_HOSTCALL = 8,
    BCERR_POLICY_NET = 20, BCERR_POLICY_PROC = 21, BCERR_POLICY_FS = 22,
    BCERR_FS_PATH = 23, BCERR_NET_FAIL = 30, BCERR_FS_FAIL = 31, BCERR_PROC_FAIL = 32,
    BCERR_REGEX_UNAVAIL = 40, BCERR_UNSUPPORTED = 41,
    BCERR_CFG_NOTFOUND = 50, BCERR_CFG_OVERFLOW = 51
} BcErr;
```

## Conseils

- Defaults restrictifs.
- Utiliser `fs_root` pour cloisonner.
- Limiter la taille des fichiers (ex. `FILE_READ` ≤ 1 MB).
