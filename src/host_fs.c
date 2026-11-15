/* hostcall layer: filesystem translators (with FS policy jail) */

#include "host_internal.h"

int check_policy_fs(struct VM *vm) {
  if (!vm->policy || !vm->policy->allow_fs) {
    fprintf(stderr, "[policy] file I/O disabled\n");
    return -1;
  }
  return 0;
}

static int _root_prefix_ok(struct VM *vm, const char *real, const char *root) {
#ifdef _WIN32
  /* Case-insensitive compare on Windows */
  char rbuf[4096], rootbuf[4096];
  snprintf(rbuf, sizeof(rbuf), "%s", real);
  snprintf(rootbuf, sizeof(rootbuf), "%s", root);
  for (char *p = rootbuf; *p; ++p)
    if (*p == '\\') *p = '/';
  for (char *p = rbuf; *p; ++p)
    if (*p == '\\') *p = '/';
  for (char *p = rootbuf; *p; ++p) *p = (char)tolower((unsigned char)*p);
  for (char *p = rbuf; *p; ++p) *p = (char)tolower((unsigned char)*p);
  real = rbuf; root = rootbuf;
#endif
  size_t rl = strlen(root);
  if (rl > 0 && root[rl-1] == '/') rl--;
  /* The prefix must end at a path boundary: "/srv/jail" must not admit
     "/srv/jailX" (a sibling that merely shares the prefix). */
  if (strncmp(real, root, rl) == 0 &&
      (real[rl] == '\0' || real[rl] == '/'))
    return 0;
  return -1;
}

static int path_allowed(struct VM *vm, const char *path) {
  if (!vm->policy || !vm->policy->fs_root || !*vm->policy->fs_root)
    return 0; /* no root -> allow */
  char real[4096], root[4096];
  if (platform_realpath(vm->policy->fs_root, root, sizeof(root)) != 0)
    return -1;
  /* Direct case: the path exists. */
  if (platform_realpath(path, real, sizeof(real)) == 0) {
    if (_root_prefix_ok(vm, real, root) == 0) return 0;
    fprintf(stderr, "[policy] path outside FS_ROOT\n");
    return -1;
  }
  /* The path does not exist yet (e.g. creating a new file): validate the
     parent directory instead, so writes inside the jail are allowed. */
  char pathbuf[4096];
  snprintf(pathbuf, sizeof(pathbuf), "%s", path);
  char *sep = strrchr(pathbuf, '/');
  if (!sep) return -1; /* relative bare name with no parent info */
  *sep = '\0';
  if (!pathbuf[0]) { pathbuf[0] = '/'; pathbuf[1] = '\0'; }
  if (platform_realpath(pathbuf, real, sizeof(real)) != 0)
    return -1;
  if (_root_prefix_ok(vm, real, root) == 0) return 0;
  fprintf(stderr, "[policy] path outside FS_ROOT\n");
  return -1;
}

int host_file_read(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_fs(vm) != 0)
    return -1;
  if (argc < 1 || argc > 2 || args[0].type != VAL_STRING)
    return -1;
  /* optional 2nd arg "soft": missing/unreadable file yields empty bytes
     instead of a host-call failure (races on /proc, permission checks) */
  int soft = (argc == 2 && args[1].type == VAL_INT && args[1].as.i != 0);
  const char *path = _bc_str_cstr(args[0].as.s);
  if (path_allowed(vm, path) != 0)
    return -1;
  FILE *f = fopen(path, "rb");
  if (!f)
    return soft ? push_val(vm, _bc_make_bytes((const unsigned char*)"", 0))
                : -1;
  size_t cap = 4096, len = 0;
  unsigned char *buf = (unsigned char *)malloc(cap);
  if (!buf) {
    fclose(f);
    return soft ? push_val(vm, _bc_make_bytes((const unsigned char*)"", 0))
                : -1;
  }
  for (;;) {
    size_t n = fread(buf + len, 1, cap - len, f);
    len += n;
    if (n == 0)
      break;
    if (len == cap) {
      size_t ncap = cap * 2;
      unsigned char *nb = (unsigned char *)realloc(buf, ncap);
      if (!nb) {
        free(buf);
        fclose(f);
        return soft
                   ? push_val(vm, _bc_make_bytes((const unsigned char*)"", 0))
                   : -1;
      }
      buf = nb;
      cap = ncap;
    }
  }
  fclose(f);
  struct Value v = _bc_make_bytes(buf, len);
  free(buf);
  return push_val(vm, v);
}
int host_file_write(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_fs(vm) != 0)
    return -1;
  if (argc != 2 || args[0].type != VAL_STRING)
    return -1;
  const char *path = _bc_str_cstr(args[0].as.s);
  if (path_allowed(vm, path) != 0)
    return -1;
  const unsigned char *data = NULL;
  size_t len = 0;
  if (args[1].type == VAL_STRING) {
    data = (const unsigned char *)_bc_str_cstr(args[1].as.s);
    len = _bc_str_len(args[1].as.s);
  } else if (args[1].type == VAL_BYTES) {
    data = _bc_bytes_data(args[1].as.by);
    len = _bc_bytes_len(args[1].as.by);
  } else {
    return -1;
  }
  FILE *f = fopen(path, "wb");
  if (!f)
    return -1;
  size_t wr = fwrite(data, 1, len, f);
  fclose(f);
  return push_val(vm, _bc_make_int((int64_t)wr));
}


/* --- File helpers --- */
int host_file_create(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_fs(vm) != 0)
    return -1;
  if (argc != 1 || args[0].type != VAL_STRING)
    return -1;
  const char *path = _bc_str_cstr(args[0].as.s);
  if (path_allowed(vm, path) != 0)
    return -1;
  FILE *f = fopen(path, "wb");
  if (!f)
    return -1;
  fclose(f);
  return push_val(vm, _bc_make_int(1));
}
int host_file_exists(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_fs(vm) != 0)
    return -1;
  if (argc != 1 || args[0].type != VAL_STRING)
    return -1;
  const char *path = _bc_str_cstr(args[0].as.s);
  if (path_allowed(vm, path) != 0)
    return -1;
#ifdef _WIN32
  DWORD attr = GetFileAttributesA(path);
  int ok = (attr != INVALID_FILE_ATTRIBUTES);
#else
  int ok = (access(path, F_OK) == 0);
#endif
  return push_val(vm, _bc_make_int(ok ? 1 : 0));
}
int host_file_stat(struct VM *vm, int argc, struct Value *args) {
  if (check_policy_fs(vm) != 0)
    return -1;
  if (argc != 1 || args[0].type != VAL_STRING)
    return -1;
  const char *path = _bc_str_cstr(args[0].as.s);
  if (path_allowed(vm, path) != 0)
    return -1;
#ifdef _WIN32
  WIN32_FILE_ATTRIBUTE_DATA fad;
  if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fad))
    return -1;
  LARGE_INTEGER sz;
  sz.HighPart = fad.nFileSizeHigh;
  sz.LowPart = fad.nFileSizeLow;
  int is_dir = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
  char buf[256];
  int n = snprintf(buf, sizeof(buf), "{\"size\":%lld,\"is_dir\":%d}",
                   (long long)sz.QuadPart, is_dir);
  if (n < 0)
    return -1;
  struct Value v = _bc_make_string(buf, (size_t)n);
  return push_val(vm, v);
#else
  struct stat st;
  if (stat(path, &st) != 0)
    return -1;
  int is_dir = S_ISDIR(st.st_mode) ? 1 : 0;
  char buf[256];
  int n = snprintf(
      buf, sizeof(buf),
      "{\"size\":%lld,\"is_dir\":%d,\"mode\":%o,\"uid\":%u,\"gid\":%u}",
      (long long)st.st_size, is_dir, st.st_mode, (unsigned)st.st_uid,
      (unsigned)st.st_gid);
  if (n < 0)
    return -1;
  struct Value v = _bc_make_string(buf, (size_t)n);
  return push_val(vm, v);
#endif
}
int host_disk_info(struct VM *vm, int argc, struct Value *args) {
  const char *path = NULL;
  if (argc >= 1 && args[0].type == VAL_STRING)
    path = _bc_str_cstr(args[0].as.s);
  if (!path)
    path =
#ifdef _WIN32
        "C:\\";
#else
        "/";
#endif
#ifdef _WIN32
  ULARGE_INTEGER freeBytesAvailable, totalNumberOfBytes, totalNumberOfFreeBytes;
  if (!GetDiskFreeSpaceExA(path, &freeBytesAvailable, &totalNumberOfBytes,
                           &totalNumberOfFreeBytes))
    return -1;
  char buf[256];
  int n = snprintf(buf, sizeof(buf),
                   "{\"total\":%llu,\"free\":%llu,\"avail\":%llu}",
                   (unsigned long long)totalNumberOfBytes.QuadPart,
                   (unsigned long long)totalNumberOfFreeBytes.QuadPart,
                   (unsigned long long)freeBytesAvailable.QuadPart);
  if (n < 0)
    return -1;
  struct Value v = _bc_make_string(buf, (size_t)n);
  return push_val(vm, v);
#else
  struct statvfs sv;
  if (statvfs(path, &sv) != 0)
    return -1;
  unsigned long long total = (unsigned long long)sv.f_frsize * sv.f_blocks;
  unsigned long long freeb = (unsigned long long)sv.f_frsize * sv.f_bfree;
  unsigned long long avail = (unsigned long long)sv.f_frsize * sv.f_bavail;
  char buf[256];
  int n = snprintf(buf, sizeof(buf),
                   "{\"total\":%llu,\"free\":%llu,\"avail\":%llu}", total,
                   freeb, avail);
  if (n < 0)
    return -1;
  struct Value v = _bc_make_string(buf, (size_t)n);
  return push_val(vm, v);
#endif
}

/* -------- Cross-platform FS helpers -------- */

// SYS_PLATFORM() -> "linux" / "windows"
int host_sys_platform(struct VM *vm, int argc, struct Value *args) {
  (void)args;
  if (argc != 0) return -1;
#ifdef _WIN32
  return push_val(vm, _bc_make_string("windows", 7));
#else
  return push_val(vm, _bc_make_string("linux", 5));
#endif
}

// CWD() -> string
int host_cwd(struct VM *vm, int argc, struct Value *args) {
  (void)args;
  if (argc != 0) return -1;
  if (check_policy_fs(vm) != 0) return -1;
  char buf[4096];
#ifdef _WIN32
  if (!_getcwd(buf, (int)sizeof(buf))) return -1;
#else
  if (!getcwd(buf, sizeof(buf))) return -1;
#endif
  struct Value v = _bc_make_string(buf, strlen(buf));
  return push_val(vm, v);
}

// CHDIR(path:string) -> int 1 on success, 0 on failure
int host_chdir(struct VM *vm, int argc, struct Value *args) {
  if (argc != 1 || args[0].type != VAL_STRING) return -1;
  if (check_policy_fs(vm) != 0) return -1;
  const char *path = _bc_str_cstr(args[0].as.s);
  if (path_allowed(vm, path) != 0) return -1;
#ifdef _WIN32
  int rc = _chdir(path);
#else
  int rc = chdir(path);
#endif
  return push_val(vm, _bc_make_int(rc == 0 ? 1 : 0));
}

// DIR_LIST(path:string) -> string (one entry per line)
int host_dir_list(struct VM *vm, int argc, struct Value *args) {
  if (argc != 1 || args[0].type != VAL_STRING) return -1;
  if (check_policy_fs(vm) != 0) return -1;
  const char *path = _bc_str_cstr(args[0].as.s);
  if (path_allowed(vm, path) != 0) return -1;

  char *out = NULL;
  size_t out_len = 0, out_cap = 0;

#ifdef _WIN32
  char pattern[4096];
  snprintf(pattern, sizeof(pattern), "%s\\*", path);
  WIN32_FIND_DATAA ffd;
  HANDLE h = FindFirstFileA(pattern, &ffd);
  if (h == INVALID_HANDLE_VALUE) {
    return push_val(vm, _bc_make_string("", 0));
  }
  do {
    const char *name = ffd.cFileName;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
    buf_append_cstr(&out, &out_len, &out_cap, name);
    buf_append_cstr(&out, &out_len, &out_cap, "\n");
  } while (FindNextFileA(h, &ffd));
  FindClose(h);
#else
  DIR *d = opendir(path);
  if (!d) {
    return push_val(vm, _bc_make_string("", 0));
  }
  struct dirent *de;
  while ((de = readdir(d)) != NULL) {
    const char *name = de->d_name;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
    buf_append_cstr(&out, &out_len, &out_cap, name);
    buf_append_cstr(&out, &out_len, &out_cap, "\n");
  }
  closedir(d);
#endif

  struct Value v = _bc_make_string(out ? out : "", out ? out_len : 0);
  free(out);
  return push_val(vm, v);
}

/* -------- Runtime argv support -------- */
