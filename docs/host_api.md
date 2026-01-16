# API Host

**Convention** : `HOST <ID> <argc>` ; la VM pop `argc` valeurs (ordre d’empilement) et push un éventuel résultat.

## I/O console

- **`HOST_PRINT (0)`** : affiche N valeurs formatées, ajoute `\n`.
  - Args : N (variadique).
  - Ret : —

- **`HOST_STRLEN (1)`** : longueur d’une chaîne.
  - Args : 1× `VAL_STRING`
  - Ret : `VAL_INT` (longueur)

## Temps

- **`HOST_SLEEP_MS (2)`** : dort X ms.
  - Args : 1× `INT`

- **`HOST_TIME_MS (3)`** : millisecondes depuis une origine.
  - Args : 0
  - Ret : `VAL_INT`

## Processus

- **`HOST_PROC_EXEC (10)`** : exécute un binaire, attend, renvoie code retour.
  - Policy : `allow_process`
  - Args : `prog:string [args:string...]`
  - Ret : `INT` (exit code)

- **`HOST_PROC_RUN_CAPTURE (11)`** : exécute et capture stdout/stderr.
  - Policy : `allow_process`
  - Args : `prog:string [args...]`
  - Ret : `STRING`

- **Streamé** : `RUN_STREAM_OPEN (12)`, `READ (13)`, `CLOSE (14)`

## Réseau

- **`HOST_NET_CONNECT (20)`** : TCP connect.
  - Policy : `allow_network` (+ `restrict_loopback_only`)
  - Args : `host:string, port:string`
  - Ret : `INT` (socket idx)

- **`HOST_NET_SEND (21)`**, **`RECV (22)`**, **`CLOSE (23)`**, **`LISTEN (24)`**, **`ACCEPT (25)`**.


## HTTP / WebSocket

- **`HOST_HTTP_REQUEST (60)`** : requête HTTP/HTTPS via libcurl.
  - Args : `method:string`, `url:string`, `[body:string|bytes]`, `[headers:string]`
  - Headers : une ligne par en-tête, séparée par `\n` (ex: `"Accept: */*\nX-Test: 1\n"`).
  - Ret : push `status:int` puis `body:bytes` (donc `body` est au sommet).

- **`HOST_WS_CONNECT (70)`**, **`WS_SEND (71)`**, **`WS_RECV (72)`**, **`WS_CLOSE (73)`** : WebSocket `ws://` (clair).
  - `WS_SEND` : string => frame texte, bytes => frame binaire.
  - `WS_RECV` : retourne string (frame texte) ou bytes (frame binaire).

## Chaînes & Regex

- **`HOST_STR_FIND (30)`** : `strstr` (index ou `-1`).
- **`HOST_STR_REPLACE (31)`** : remplace toutes les occurrences.
- **`HOST_RE_MATCH (32)`** : match regex (POSIX) sans capture. _Windows minimal : indisponible → `BCERR_REGEX_UNAVAIL`._
- **`HOST_RE_REPLACE (33)`** : regex replace (POSIX).

## Fichiers / Disques

- **`HOST_FILE_READ (40)`** : lit un fichier (≤ 1 MB).
  - Policy : `allow_fs` + `fs_root` (si défini)
- **`HOST_FILE_WRITE (41)`**, **`CREATE (42)`**, **`EXISTS (43)`**, **`STAT (44)`**, **`DISK_INFO (45)`** (JSON).
