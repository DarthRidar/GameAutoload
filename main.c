/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * GameAutoload – startet Payloads automatisch, sobald ein bestimmtes Spiel geoeffnet wird
 * (Payload fuer ps5-payload-sdk)
 *
 * Laeuft im Hintergrund (am besten per Autoload von Payload Manager NG gestartet).
 * Alle ca. 0,5 s wird /mnt/sandbox/ geprueft: Taucht dort <TITLEID>_000 auf, laeuft
 * das Spiel. Fuer jede passende Regel wird die ELF-Datei an den ELF-Loader
 * (127.0.0.1:9021) geschickt – optional mit Verzoegerung.
 *
 * Oberflaeche:  http://<PS5-IP>:9479/ bzw. Medien-Kachel GAAL00001 (tile/, PKG aus der CI);
 *               die Spielauswahl liest /user/appmeta und /user/app aus
 *
 * Dateien in /data/GameAutoload/:
 *   rules.txt      Regeln, eine Zeile je Payload:  an|TITLEID|Name|Pfad|Verzoegerung ms|Port
 *                    Mehrere Zeilen mit derselben TITLEID = mehrere Payloads fuer ein Spiel;
 *                    sie starten in der Reihenfolge der Zeilen (mind. 300 ms Abstand).
 *                    an      1 = aktiv, 0 = aus
 *                    Pfad    .elf-Datei oder Ordner (dann wird die neueste *.elf darin genommen,
 *                            z. B. /data/pldmgr/payloads/SchneekettenMOD/ – passt auch nach Updates)
 *                    Port    optional: laeuft auf diesem Port schon etwas, wird nicht gestartet
 *                            (verhindert Doppelstart von Diensten wie SchneekettenMOD, 9478)
 *   loader.txt     anderer Port des ELF-Loaders (Standard 9021)
 *   settings.txt   browser=vollbild|normal|aus (Browser-Ansicht, siehe unten)
 *   wbf/           eingebettete web-browser-fullscreen.elf / web-browser-restore.elf
 *   events.log     Ereignisprotokoll
 *   alive.txt      Lebenszeichen alle 10 s bzw. "sauber ..." nach regulaerem Ende
 *
 * Laeuft dauerhaft weiter, bis "Beenden" in der Oberflaeche gedrueckt wird (oder SIGTERM).
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#ifdef PS5_BUILD
#include <sys/sysctl.h>
#include <sys/user.h>
#endif
#include <time.h>

#ifdef PS5_BUILD
typedef struct { char unused[45]; char message[3075]; } notify_request_t;
int sceKernelSendNotificationRequest(int, notify_request_t *, size_t, int);
#endif

#include "ui.h"

#ifndef VERSION
#define VERSION "dev"   /* kommt aus der Datei VERSION (siehe Makefile) */
#endif
#define APPNAME     "GameAutoload"
#define HTTP_PORT   9479
#define LOADER_PORT 9021
#define MAX_RULES   64
#define MAX_RUN     64
#define MAX_PEND    64

typedef struct {
  int on;
  char title[16];
  char name[64];
  char path[256];
  int delay;       /* ms */
  int port;        /* 0 = keine Pruefung */
  int stop;        /* 1 = beim Spielende beenden (Standard) */
} rule_t;

typedef struct { int rule; long long due; char title[16]; } pend_t;

static char g_base[256]    = "/data/GameAutoload";
static char g_sandbox[256] = "/mnt/sandbox";
static char g_rules_path[320], g_alive[320];
static int g_loader_port = LOADER_PORT;

static rule_t g_rules[MAX_RULES];
static int g_nrules;
static char g_running[MAX_RUN][16];    /* aktuell laufende Title-IDs */
static int g_nrunning;
static pend_t g_pend[MAX_PEND];
static int g_npend;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile sig_atomic_t g_quit, g_sig;
static int g_evfd = -1;

/* ------------------------------------------------------------ Helfer */
static long long now_ms(void) {
  struct timeval tv;
  gettimeofday(&tv, NULL);
  return (long long)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static void ev(const char *fmt, ...) {
  char line[400], ts[32], out[460];
  time_t t = time(NULL);
  struct tm tmv;
  localtime_r(&t, &tmv);
  strftime(ts, sizeof ts, "%d.%m. %H:%M:%S", &tmv);
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
  int n = snprintf(out, sizeof out, "%s  %s\n", ts, line);
  if (g_evfd >= 0 && n > 0) { if (write(g_evfd, out, (size_t)n) < 0) {} }
  printf("[" APPNAME "] %s\n", line);
  fflush(stdout);
}

static void notify(const char *fmt, ...) {
  char msg[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof msg, fmt, ap);
  va_end(ap);
#ifdef PS5_BUILD
  notify_request_t req;
  memset(&req, 0, sizeof req);
  snprintf(req.message, sizeof req.message, APPNAME "\n%s", msg);
  sceKernelSendNotificationRequest(0, &req, sizeof req, 0);
#endif
  ev("%s", msg);
}

static int is_dir(const char *p)  { struct stat s; return stat(p, &s) == 0 && S_ISDIR(s.st_mode); }
static long long fsize(const char *p) { struct stat s; return stat(p, &s) == 0 ? (long long)s.st_size : -1; }

static int mkdirs(const char *path) {
  char tmp[512];
  snprintf(tmp, sizeof tmp, "%s", path);
  for (char *p = tmp + 1; *p; p++)
    if (*p == '/') { *p = 0; if (mkdir(tmp, 0777) && errno != EEXIST) return -1; *p = '/'; }
  if (mkdir(tmp, 0777) && errno != EEXIST) return -1;
  return 0;
}

static int write_text(const char *path, const char *text) {
  char tmp[600];
  snprintf(tmp, sizeof tmp, "%s.tmp", path);
  FILE *f = fopen(tmp, "w");
  if (!f) return -1;
  fputs(text, f);
  if (fclose(f)) return -1;
  return rename(tmp, path);
}

static void read_line(const char *path, char *out, size_t n, const char *dflt) {
  snprintf(out, n, "%s", dflt);
  FILE *f = fopen(path, "r");
  if (!f) return;
  if (fgets(out, (int)n, f)) out[strcspn(out, "\r\n")] = 0;
  fclose(f);
  if (!out[0]) snprintf(out, n, "%s", dflt);
}

/* Title-ID: 4 Grossbuchstaben + 5 Ziffern (PPSA04930, CUSA12345) */
static int valid_title(const char *t) {
  if (strlen(t) != 9) return 0;
  for (int i = 0; i < 4; i++) if (!isupper((unsigned char)t[i])) return 0;
  for (int i = 4; i < 9; i++) if (!isdigit((unsigned char)t[i])) return 0;
  return 1;
}

static void clean_field(char *s) {   /* Trennzeichen und Steuerzeichen entfernen, Raender trimmen */
  char *w = s;
  for (char *r = s; *r; r++) if (*r != '|' && (unsigned char)*r >= 32) *w++ = *r;
  *w = 0;
  while (w > s && w[-1] == ' ') *--w = 0;
  char *b = s;
  while (*b == ' ') b++;
  if (b != s) memmove(s, b, strlen(b) + 1);
}

/* ------------------------------------------------------------ Regeln */
static int parse_rule(char *line, rule_t *r) {
  char *f[7] = {0};
  int n = 0;
  line[strcspn(line, "\r\n")] = 0;
  if (!line[0] || line[0] == '#') return -1;
  f[n++] = line;
  for (char *p = line; *p && n < 7; p++) if (*p == '|') { *p = 0; f[n++] = p + 1; }
  if (n < 4) return -1;
  memset(r, 0, sizeof *r);
  r->on = atoi(f[0]) ? 1 : 0;
  snprintf(r->title, sizeof r->title, "%s", f[1]); clean_field(r->title);
  for (char *p = r->title; *p; p++) *p = (char)toupper((unsigned char)*p);
  snprintf(r->name, sizeof r->name, "%s", f[2]);   clean_field(r->name);
  snprintf(r->path, sizeof r->path, "%s", f[3]);   clean_field(r->path);
  r->delay = n > 4 ? atoi(f[4]) : 0;
  r->port  = n > 5 ? atoi(f[5]) : 0;
  r->stop  = n > 6 ? (atoi(f[6]) ? 1 : 0) : 1;   /* aeltere Regeln ohne Feld: beenden */
  if (r->delay < 0) r->delay = 0;
  if (r->delay > 600000) r->delay = 600000;
  if (r->port < 0 || r->port > 65535) r->port = 0;
  if (!valid_title(r->title) || r->path[0] != '/') return -1;
  return 0;
}

static int parse_rules(const char *text, rule_t *out, int max) {
  int n = 0;
  const char *p = text;
  while (*p && n < max) {
    const char *e = strchr(p, '\n');
    size_t len = e ? (size_t)(e - p) : strlen(p);
    char line[600];
    if (len >= sizeof line) len = sizeof line - 1;
    memcpy(line, p, len); line[len] = 0;
    if (!parse_rule(line, &out[n])) n++;
    if (!e) break;
    p = e + 1;
  }
  return n;
}

static void load_rules(void) {
  FILE *f = fopen(g_rules_path, "r");
  g_nrules = 0;
  if (!f) return;
  static char buf[32768];
  size_t n = fread(buf, 1, sizeof buf - 1, f);
  fclose(f);
  buf[n] = 0;
  g_nrules = parse_rules(buf, g_rules, MAX_RULES);
}

static int save_rules(void) {
  static char buf[32768];
  size_t o = (size_t)snprintf(buf, sizeof buf,
    "# GameAutoload-Regeln: an|TITLEID|Name|Pfad (.elf oder Ordner)|Verzoegerung ms|Port (0 = keine Pruefung)|beim Spielende beenden (1/0)\n");
  for (int i = 0; i < g_nrules && o < sizeof buf; i++) {
    rule_t *r = &g_rules[i];
    o += (size_t)snprintf(buf + o, sizeof buf - o, "%d|%s|%s|%s|%d|%d|%d\n", r->on, r->title, r->name, r->path, r->delay, r->port, r->stop);
  }
  return write_text(g_rules_path, buf);
}

/* Pfad aufloesen: Datei direkt, Ordner -> neueste *.elf darin */
static int resolve_elf(const char *path, char *out, size_t n) {
  if (!is_dir(path)) { snprintf(out, n, "%s", path); return fsize(path) > 0 ? 0 : -1; }
  DIR *d = opendir(path);
  if (!d) return -1;
  struct dirent *e;
  time_t best = 0;
  int found = 0;
  while ((e = readdir(d))) {
    size_t l = strlen(e->d_name);
    if (l < 5 || strcasecmp(e->d_name + l - 4, ".elf")) continue;
    char p[600];
    snprintf(p, sizeof p, "%s%s%s", path, path[strlen(path) - 1] == '/' ? "" : "/", e->d_name);
    struct stat s;
    if (stat(p, &s) || !S_ISREG(s.st_mode) || s.st_size <= 0) continue;
    if (!found || s.st_mtime > best) { best = s.st_mtime; snprintf(out, n, "%s", p); found = 1; }
  }
  closedir(d);
  return found ? 0 : -1;
}

/* ------------------------------------------------------------ Netzwerk */
static int tcp_connect_local(int port) {
  int s = socket(AF_INET, SOCK_STREAM, 0);
  if (s < 0) return -1;
  struct timeval tv = { 3, 0 };
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  struct sockaddr_in a;
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  a.sin_port = htons((uint16_t)port);
  if (connect(s, (struct sockaddr *)&a, sizeof a)) { close(s); return -1; }
  return s;
}

static int port_in_use(int port) {
  int s = tcp_connect_local(port);
  if (s < 0) return 0;
  close(s);
  return 1;
}

/* Pfad-Modus: "file:/pfad/x.elf?pipe=0\n" -> elfldr liest die Datei selbst und benennt den Prozess
   nach dem Dateinamen (bei rohen Bytes hiesse jeder Prozess "payload.elf").
   0 = ok, -1 = Fehler, -2 = Loader kennt den Pfad-Modus nicht (dann rohe Bytes senden) */
static int send_uri(const char *elf, char *err, size_t en) {
  char line[1400];
  size_t o = (size_t)snprintf(line, sizeof line, "file:");
  for (const char *c = elf; *c && o + 8 < sizeof line; c++) {
    unsigned char ch = (unsigned char)*c;
    if (ch <= ' ' || ch == '%' || ch == '?' || ch == '#' || ch >= 127) o += (size_t)snprintf(line + o, sizeof line - o, "%%%02X", ch);
    else line[o++] = (char)ch;
  }
  o += (size_t)snprintf(line + o, sizeof line - o, "?pipe=0\n");
  int s = tcp_connect_local(g_loader_port);
  if (s < 0) { snprintf(err, en, "ELF-Loader auf Port %d nicht erreichbar", g_loader_port); return -1; }
  if (send(s, line, o, 0) != (ssize_t)o) { close(s); snprintf(err, en, "Senden abgebrochen"); return -1; }
  shutdown(s, SHUT_WR);
  /* Fehlermeldungen schreibt elfldr zurueck; bei Erfolg (pipe=0) kommt nichts */
  struct timeval tv = { 0, 600000 };
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  char resp[160];
  ssize_t r = recv(s, resp, sizeof resp - 1, 0);
  close(s);
  if (r > 0) {
    resp[r] = 0;
    if (strstr(resp, "Unknown payload format")) return -2;
    if (strstr(resp, "Error")) { snprintf(err, en, "ELF-Loader: %.80s", resp); return strstr(resp, "URI") ? -2 : -1; }
  }
  return 0;
}

/* ELF an den Loader schicken. 0 = ok. named = 1, wenn der Prozess den Dateinamen traegt */
static int send_elf_raw(const char *elf, char *err, size_t en);
static int send_elf(const char *elf, char *err, size_t en, int *named) {
  int rc = send_uri(elf, err, en);
  if (named) *named = rc == 0;
  if (rc != -2) return rc;
  return send_elf_raw(elf, err, en);
}

static int send_elf_raw(const char *elf, char *err, size_t en) {
  int fd = open(elf, O_RDONLY);
  if (fd < 0) { snprintf(err, en, "Datei nicht lesbar"); return -1; }
  int s = tcp_connect_local(g_loader_port);
  if (s < 0) { close(fd); snprintf(err, en, "ELF-Loader auf Port %d nicht erreichbar", g_loader_port); return -1; }
  static char buf[65536];
  ssize_t r;
  int rc = 0;
  while ((r = read(fd, buf, sizeof buf)) > 0) {
    char *p = buf;
    while (r > 0) {
      ssize_t w = send(s, p, (size_t)r, 0);
      if (w <= 0) { rc = -1; break; }
      p += w; r -= w;
    }
    if (rc) break;
  }
  if (r < 0) rc = -1;
  shutdown(s, SHUT_WR);
  close(s);
  close(fd);
  if (rc) snprintf(err, en, "Senden abgebrochen");
  return rc;
}

/* ------------------------------------------------------------ Gestartete Prozesse
 * Nach dem Senden einer ELF wird der neu entstandene Prozess erfasst: Prozessliste vorher merken,
 * danach einige Sekunden lang neue PIDs mit passendem Namen zuordnen (Name = ELF-Dateiname, vom
 * System auf 19 Zeichen gekuerzt; bei altem Loader ohne Pfad-Modus "payload.elf"). Jeder Start bekommt
 * genau einen Prozess, dazu dessen Kindprozesse. Beim Spielende: SIGTERM, nach 5 s noch lebend -> SIGKILL.
 * Erkennung ueber PID + Startzeit. Payloads, die schon vorher liefen, bleiben unberuehrt. */
#define MAX_PROC  2048
#define MAX_TRACK 64
#define MAX_CAPT  16
typedef struct { int pid, ppid, zombie; long long start; char name[24]; } proc_t;
typedef struct { int pid; long long start; char name[24]; char title[16]; char label[64]; int stop; long long kill_at; int termed; } track_t;
typedef struct { char base[128]; char title[16]; char label[64]; int stop, got; long long until; int nbefore; int before[MAX_PROC]; } capt_t;
static proc_t g_procs[MAX_PROC];
static track_t g_track[MAX_TRACK];
static int g_ntrack;
static capt_t g_capt[MAX_CAPT];
static int g_ncapt;

static int proc_list(proc_t *out, int max) {
  int n = 0;
#ifdef PS5_BUILD
  int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0 };
  size_t len = 0;
  if (sysctl(mib, 4, NULL, &len, NULL, 0) || !len) return 0;
  len += len / 4;                                /* Luft fuer neue Prozesse */
  static unsigned char *buf;
  static size_t cap;
  if (len > cap) { unsigned char *nb = realloc(buf, len); if (!nb) return 0; buf = nb; cap = len; }
  size_t used = cap;
  if (sysctl(mib, 4, buf, &used, NULL, 0)) return 0;
  for (size_t o = 0; o + sizeof(int) <= used && n < max; ) {
    struct kinfo_proc *k = (struct kinfo_proc *)(buf + o);
    if (k->ki_structsize <= 0 || o + (size_t)k->ki_structsize > used) break;
    out[n].pid = k->ki_pid;
    out[n].ppid = k->ki_ppid;
    out[n].zombie = k->ki_stat == SZOMB;          /* beendet, aber noch nicht abgeholt */
    out[n].start = (long long)k->ki_start.tv_sec * 1000000 + k->ki_start.tv_usec;
    memcpy(out[n].name, k->ki_comm, sizeof out[n].name - 1 < sizeof k->ki_comm ? sizeof out[n].name - 1 : sizeof k->ki_comm);
    out[n].name[sizeof out[n].name - 1] = 0;
    n++;
    o += (size_t)k->ki_structsize;
  }
#else
  /* Host-Test: /proc/<pid>/stat = "pid (comm) S ppid ..." */
  DIR *d = opendir("/proc");
  if (!d) return 0;
  struct dirent *e;
  while ((e = readdir(d)) && n < max) {
    if (!isdigit((unsigned char)e->d_name[0])) continue;
    char p[64], line[512];
    snprintf(p, sizeof p, "/proc/%.20s/stat", e->d_name);
    FILE *f = fopen(p, "r");
    if (!f) continue;
    size_t l = fread(line, 1, sizeof line - 1, f);
    fclose(f);
    line[l] = 0;
    char *a = strchr(line, '('), *b = strrchr(line, ')');
    if (!a || !b || b < a) continue;
    out[n].pid = atoi(line);
    size_t nl = (size_t)(b - a - 1);
    if (nl > sizeof out[n].name - 1) nl = sizeof out[n].name - 1;
    memcpy(out[n].name, a + 1, nl);
    out[n].name[nl] = 0;
    out[n].ppid = b[2] && b[3] ? atoi(b + 4) : 0;
    out[n].zombie = b[2] == 'Z' || b[2] == 'X';
    out[n].start = 0;                             /* Feld 22 (starttime) */
    { const char *q = b + 2; for (int fld = 3; *q && fld < 22; q++) if (*q == ' ') fld++; out[n].start = atoll(q); }
    n++;
  }
  closedir(d);
#endif
  return n;
}

/* Prozessname passt zur ELF? Name ist ein (gekuerzter) Anfang des Dateinamens */
static int name_matches(const char *pname, const char *base) {
  size_t l = strlen(pname), bl = strlen(base);
  if (l < 3) return 0;
  if (!strncmp(pname, base, l) && (l >= 15 || l == bl)) return 1;    /* gekuerzt oder gleich */
  /* ohne ".elf" gestartet */
  return bl > 4 && l == bl - 4 && !strncmp(pname, base, l);
}

/* lebt dieser Prozess noch? PID + Startzeit (PID koennte neu vergeben sein; der Name darf sich
   aendern, manche Payloads benennen sich nach dem Start selbst um) */
static int alive_in(int n, int pid, long long start) {
  for (int i = 0; i < n; i++) if (g_procs[i].pid == pid) return !g_procs[i].zombie && g_procs[i].start == start;
  return 0;
}

static void track_add(int pid, long long start, const char *name, capt_t *c) {
  if (pid == getpid()) return;
  for (int i = 0; i < g_ntrack; i++) if (g_track[i].pid == pid) return;
  if (g_ntrack >= MAX_TRACK) return;
  track_t *t = &g_track[g_ntrack++];
  memset(t, 0, sizeof *t);
  t->pid = pid;
  t->start = start;
  snprintf(t->name, sizeof t->name, "%s", name);
  snprintf(t->title, sizeof t->title, "%s", c->title);
  snprintf(t->label, sizeof t->label, "%s", c->label);
  t->stop = c->stop;
  ev("%s laeuft als PID %d (%s)", c->label, pid, name);
}

/* vor dem Senden: Momentaufnahme fuer die Zuordnung */
static int capture_begin(const char *base, const rule_t *r) {
  if (g_ncapt >= MAX_CAPT) return 0;
  capt_t *c = &g_capt[g_ncapt++];
  snprintf(c->base, sizeof c->base, "%.127s", base);
  snprintf(c->title, sizeof c->title, "%s", r->title);
  snprintf(c->label, sizeof c->label, "%.63s", base);
  c->stop = r->stop;
  c->got = 0;
  c->until = now_ms() + 6000;
  int n = proc_list(g_procs, MAX_PROC);
  c->nbefore = 0;
  for (int i = 0; i < n && c->nbefore < MAX_PROC; i++) c->before[c->nbefore++] = g_procs[i].pid;
  return 1;
}

/* in der Hauptschleife: neue Prozesse zuordnen, faellige Beendigungen ausfuehren */
static void procs_tick(void) {
  long long t = now_ms();
  if (!g_ncapt && !g_ntrack) return;
  int n = proc_list(g_procs, MAX_PROC);
  if (g_ncapt) {
    /* neue Prozesse nach PID aufsteigend: Kind eines erfassten Prozesses -> zu dessen Start;
       sonst bekommt der aelteste passende Start ohne Prozess genau diesen einen */
    int cand[64], nc = 0;
    for (int i = 0; i < n && nc < 64; i++) {
      if (g_procs[i].zombie || g_procs[i].pid == getpid()) continue;
      int tracked = 0;
      for (int k = 0; k < g_ntrack && !tracked; k++) tracked = g_track[k].pid == g_procs[i].pid;
      if (tracked) continue;
      for (int c = 0; c < g_ncapt; c++) {
        int known = 0;
        for (int b = 0; b < g_capt[c].nbefore && !known; b++) known = g_capt[c].before[b] == g_procs[i].pid;
        if (!known && name_matches(g_procs[i].name, g_capt[c].base)) { cand[nc++] = i; break; }
      }
    }
    for (int a = 0; a < nc; a++)                   /* nach PID sortieren */
      for (int b = a + 1; b < nc; b++)
        if (g_procs[cand[b]].pid < g_procs[cand[a]].pid) { int x = cand[a]; cand[a] = cand[b]; cand[b] = x; }
    for (int a = 0; a < nc; a++) {
      proc_t *pr = &g_procs[cand[a]];
      int parent = -1;
      for (int k = 0; k < g_ntrack && parent < 0; k++) if (g_track[k].pid == pr->ppid) parent = k;
      if (parent >= 0) {                           /* Kindprozess: Einstellungen des Elternteils */
        static capt_t tmp;                         /* gross (before[]), daher nicht auf dem Stack */
        snprintf(tmp.title, sizeof tmp.title, "%s", g_track[parent].title);
        snprintf(tmp.label, sizeof tmp.label, "%s", g_track[parent].label);
        tmp.stop = g_track[parent].stop;
        track_add(pr->pid, pr->start, pr->name, &tmp);
        continue;
      }
      for (int c = 0; c < g_ncapt; c++) {
        capt_t *cp = &g_capt[c];
        int known = 0;
        for (int b = 0; b < cp->nbefore && !known; b++) known = cp->before[b] == pr->pid;
        if (cp->got || known || !name_matches(pr->name, cp->base)) continue;
        track_add(pr->pid, pr->start, pr->name, cp);
        cp->got = 1;
        break;
      }
    }
    for (int c = 0; c < g_ncapt; ) {
      if (g_capt[c].until <= t) { memmove(&g_capt[c], &g_capt[c + 1], sizeof(capt_t) * (size_t)(g_ncapt - c - 1)); g_ncapt--; }
      else c++;
    }
  }
  for (int i = 0; i < g_ntrack; ) {
    track_t *k = &g_track[i];
    if (!alive_in(n, k->pid, k->start)) {
      if (k->termed) ev("%s beendet (PID %d)", k->label, k->pid);
      memmove(&g_track[i], &g_track[i + 1], sizeof(track_t) * (size_t)(g_ntrack - i - 1));
      g_ntrack--;
      continue;
    }
    if (k->termed && t >= k->kill_at) {
      kill(k->pid, SIGKILL);
      ev("%s reagiert nicht, hart beendet (PID %d)", k->label, k->pid);
      k->kill_at = t + 60000;
    }
    i++;
  }
}

/* Spiel beendet: dessen Payloads stoppen */
static int stop_for_title(const char *title) {
  int n = 0, np = g_ntrack ? proc_list(g_procs, MAX_PROC) : 0;
  for (int i = 0; i < g_ntrack; i++) {
    track_t *k = &g_track[i];
    if (strcmp(k->title, title) || !k->stop || k->termed) continue;
    if (!alive_in(np, k->pid, k->start)) continue;
    kill(k->pid, SIGTERM);
    k->termed = 1;
    k->kill_at = now_ms() + 5000;
    ev("%s wird beendet (PID %d)", k->label, k->pid);
    n++;
  }
  /* noch laufende Zuordnungen fuer dieses Spiel verwerfen */
  for (int c = 0; c < g_ncapt; ) {
    if (!strcmp(g_capt[c].title, title)) { memmove(&g_capt[c], &g_capt[c + 1], sizeof(capt_t) * (size_t)(g_ncapt - c - 1)); g_ncapt--; }
    else c++;
  }
  return n;
}

/* Regel ausfuehren (g_lock gehalten). manual = ueber "Jetzt starten" */
static void run_rule(int i, int manual) {
  if (i < 0 || i >= g_nrules) return;
  rule_t *r = &g_rules[i];
  const char *label = r->name[0] ? r->name : r->path;
  if (r->port && port_in_use(r->port)) {
    ev("%s: uebersprungen, Port %d ist schon belegt (laeuft bereits)", label, r->port);
    if (manual) notify("%s laeuft bereits (Port %d)", label, r->port);
    return;
  }
  char elf[600], err[128];
  if (resolve_elf(r->path, elf, sizeof elf)) { notify("Keine ELF gefunden: %s", r->path); return; }
  const char *base = strrchr(elf, '/');
  base = base ? base + 1 : elf;
  int capt = capture_begin(base, r), named = 0;
  if (send_elf(elf, err, sizeof err, &named)) { if (capt) g_ncapt--; notify("%s: %s", base, err); return; }
  if (capt && !named) snprintf(g_capt[g_ncapt - 1].base, sizeof g_capt[0].base, "payload.elf");   /* alter Loader */
  notify("%s gestartet (%s)", base, r->title);
}

/* ------------------------------------------------------------ Spielerkennung */
static int scan_running(char out[][16], int max) {
  DIR *d = opendir(g_sandbox);
  if (!d) return 0;
  int n = 0;
  struct dirent *e;
  while ((e = readdir(d)) && n < max) {
    /* Ordnername <TITLEID>_000 */
    if (strlen(e->d_name) != 13 || strcmp(e->d_name + 9, "_000")) continue;
    char t[16];
    memcpy(t, e->d_name, 9); t[9] = 0;
    if (!valid_title(t)) continue;
    if (!strncmp(t, "NPXS", 4)) continue;   /* Systemanwendungen */
    int dup = 0;
    for (int i = 0; i < n; i++) if (!strcmp(out[i], t)) dup = 1;
    if (!dup) snprintf(out[n++], 16, "%s", t);
  }
  closedir(d);
  return n;
}

static int in_list(char list[][16], int n, const char *t) {
  for (int i = 0; i < n; i++) if (!strcmp(list[i], t)) return 1;
  return 0;
}

/* Starts eines Spiels vormerken. Gleiche Verzoegerung = Reihenfolge der Regeln;
   zwischen zwei Payloads mindestens 300 ms Abstand, damit der Loader nicht ueberrannt wird. */
static void pend_remove(int p) {
  memmove(&g_pend[p], &g_pend[p + 1], sizeof(pend_t) * (size_t)(g_npend - p - 1));
  g_npend--;
}

static int schedule_title(const char *title) {
  long long t = now_ms(), last = 0;
  int n = 0;
  for (int r = 0; r < g_nrules; r++) {
    if (!g_rules[r].on || strcmp(g_rules[r].title, title) || g_npend >= MAX_PEND) continue;
    long long due = t + g_rules[r].delay;
    if (n && due < last + 300) due = last + 300;
    last = due;
    g_pend[g_npend].rule = r;
    g_pend[g_npend].due = due;
    snprintf(g_pend[g_npend].title, sizeof g_pend[g_npend].title, "%s", title);
    g_npend++;
    n++;
  }
  return n;
}

static void poll_games(void) {
  char now[MAX_RUN][16];
  int n = scan_running(now, MAX_RUN);
  long long t = now_ms();
  for (int i = 0; i < n; i++) {
    if (in_list(g_running, g_nrunning, now[i])) continue;
    int k = schedule_title(now[i]);
    ev("Spiel gestartet: %s (%d Payload%s)", now[i], k, k == 1 ? "" : "s");
  }
  for (int i = 0; i < g_nrunning; i++) {
    if (in_list(now, n, g_running[i])) continue;
    int ks = stop_for_title(g_running[i]);
    ev("Spiel beendet: %s%s", g_running[i], ks ? " - Payloads werden beendet" : "");
    for (int p = 0; p < g_npend; ) {          /* noch nicht faellige Starts verwerfen */
      if (!strcmp(g_pend[p].title, g_running[i])) pend_remove(p); else p++;
    }
  }
  memcpy(g_running, now, sizeof now);
  g_nrunning = n;

  for (int p = 0; p < g_npend; ) {
    if (g_pend[p].due <= t) { int r = g_pend[p].rule; pend_remove(p); run_rule(r, 0); }
    else p++;
  }
}

/* ------------------------------------------------------------ JSON-Puffer */
typedef struct { char *d; size_t n, cap; } sb_t;

static void sb_add(sb_t *b, const char *s, size_t l) {
  if (b->n + l + 1 > b->cap) {
    size_t c = b->cap ? b->cap * 2 : 4096;
    while (c < b->n + l + 1) c *= 2;
    char *nd = realloc(b->d, c);
    if (!nd) return;
    b->d = nd; b->cap = c;
  }
  memcpy(b->d + b->n, s, l);
  b->n += l;
  b->d[b->n] = 0;
}
static void sb_addf(sb_t *b, const char *fmt, ...) {
  char tmp[2048];
  va_list ap;
  va_start(ap, fmt);
  int l = vsnprintf(tmp, sizeof tmp, fmt, ap);
  va_end(ap);
  if (l > 0) sb_add(b, tmp, (size_t)l < sizeof tmp ? (size_t)l : sizeof tmp - 1);
}
static void sb_str(sb_t *b, const char *s) {
  sb_add(b, "\"", 1);
  for (; *s; s++) {
    unsigned char c = (unsigned char)*s;
    if (c == '"' || c == '\\') { char e[2] = { '\\', (char)c }; sb_add(b, e, 2); }
    else if (c < 32) sb_addf(b, "\\u%04x", c);
    else sb_add(b, (const char *)&c, 1);
  }
  sb_add(b, "\"", 1);
}

/* ------------------------------------------------------------ Installierte Spiele
 * PS5-Spiele: /user/appmeta/<TITLEID>/param.json (titleName je Sprache), Symbol icon0.png.
 * PS4-Titel: param.sfo (Schluessel TITLE). Gesucht wird in appmeta und in den App-Ordnern
 * (intern + erweiterte Speicher). g_root ist nur fuer Host-Tests (GAMEAUTOLOAD_ROOT). */
static char g_root[256] = "";

#define MAX_GAMES 400
typedef struct { char title[16]; char name[128]; } game_t;
static game_t g_games[MAX_GAMES];
static int g_ngames;
static long long g_games_at = -1000000;

static const char *META_DIRS[] = { "/user/appmeta", "/user/appmeta/external", "/system_data/priv/appmeta",
                                   "/system_data/priv/appmeta/external" };
static const char *APP_DIRS[]  = { "/user/app", "/mnt/ext0/user/app", "/mnt/ext1/user/app" };
#define NELEM(a) (sizeof(a) / sizeof((a)[0]))

static FILE *ropen(const char *path) {
  char p[700];
  snprintf(p, sizeof p, "%s%s", g_root, path);
  return fopen(p, "rb");
}

/* JSON-String ab dem oeffnenden " dekodieren (\" \\ \/ \n \uXXXX -> UTF-8) */
static void json_str(const char *q, char *out, size_t n) {
  size_t o = 0;
  if (*q != '"') { out[0] = 0; return; }
  for (q++; *q && *q != '"' && o + 4 < n; q++) {
    if (*q != '\\') { out[o++] = *q; continue; }
    q++;
    if (*q == 'u' && isxdigit((unsigned char)q[1]) && isxdigit((unsigned char)q[2]) &&
        isxdigit((unsigned char)q[3]) && isxdigit((unsigned char)q[4])) {
      char hx[5] = { q[1], q[2], q[3], q[4], 0 };
      unsigned c = (unsigned)strtoul(hx, NULL, 16);
      q += 4;
      if (c < 0x80) out[o++] = (char)c;
      else if (c < 0x800) { out[o++] = (char)(0xC0 | (c >> 6)); out[o++] = (char)(0x80 | (c & 63)); }
      else { out[o++] = (char)(0xE0 | (c >> 12)); out[o++] = (char)(0x80 | ((c >> 6) & 63)); out[o++] = (char)(0x80 | (c & 63)); }
    } else if (*q == 'n' || *q == 't' || *q == 'r') out[o++] = ' ';
    else if (*q) out[o++] = *q;
    else break;
  }
  out[o] = 0;
}

/* Wert von "key": "..." ab from (flache Suche). 0 = gefunden */
static int json_key(const char *from, const char *key, char *out, size_t n) {
  char pat[48];
  snprintf(pat, sizeof pat, "\"%s\"", key);
  for (const char *k = strstr(from, pat); k; k = strstr(k + 1, pat)) {
    const char *p = k + strlen(pat);
    while (isspace((unsigned char)*p)) p++;
    if (*p++ != ':') continue;
    while (isspace((unsigned char)*p)) p++;
    if (*p != '"') continue;
    json_str(p, out, n);
    return out[0] ? 0 : -1;
  }
  return -1;
}

/* Position hinter "lang": (Objekt einer Sprache) oder NULL */
static const char *json_lang(const char *buf, const char *lang) {
  char pat[24];
  snprintf(pat, sizeof pat, "\"%s\"", lang);
  for (const char *k = strstr(buf, pat); k; k = strstr(k + 1, pat)) {
    const char *p = k + strlen(pat);
    while (isspace((unsigned char)*p)) p++;
    if (*p == ':') { p++; while (isspace((unsigned char)*p)) p++; if (*p == '{') return p; }
  }
  return NULL;
}

static int name_from_json(const char *path, char *out, size_t n) {
  static char buf[65536];
  FILE *f = ropen(path);
  if (!f) return -1;
  size_t l = fread(buf, 1, sizeof buf - 1, f);
  fclose(f);
  buf[l] = 0;
  const char *from;
  char lang[16];
  if ((from = json_lang(buf, "de-DE")) && !json_key(from, "titleName", out, n)) return 0;
  if (!json_key(buf, "defaultLanguage", lang, sizeof lang) && (from = json_lang(buf, lang)) &&
      !json_key(from, "titleName", out, n)) return 0;
  return json_key(buf, "titleName", out, n);
}

/* param.sfo: Kopf "\0PSF", Schluessel- und Datentabelle, Eintraege a 16 Byte ab 0x14 */
static int name_from_sfo(const char *path, char *out, size_t n) {
  static unsigned char b[65536];
  FILE *f = ropen(path);
  if (!f) return -1;
  size_t l = fread(b, 1, sizeof b, f);
  fclose(f);
  if (l < 20 || memcmp(b, "\0PSF", 4)) return -1;
  uint32_t kt = b[8] | b[9] << 8 | b[10] << 16 | (uint32_t)b[11] << 24;
  uint32_t dt = b[12] | b[13] << 8 | b[14] << 16 | (uint32_t)b[15] << 24;
  uint32_t ne = b[16] | b[17] << 8 | b[18] << 16 | (uint32_t)b[19] << 24;
  const char *want[] = { "TITLE_04", "TITLE" };   /* 04 = Deutsch */
  for (int w = 0; w < 2; w++)
    for (uint32_t i = 0; i < ne && 0x14 + i * 16 + 16 <= l; i++) {
      unsigned char *e = b + 0x14 + i * 16;
      uint32_t ko = e[0] | e[1] << 8, len = e[4] | e[5] << 8 | e[6] << 16 | (uint32_t)e[7] << 24;
      uint32_t doff = e[12] | e[13] << 8 | e[14] << 16 | (uint32_t)e[15] << 24;
      if (kt + ko >= l || dt + doff + len > l || len == 0) continue;
      if (strncmp((char *)b + kt + ko, want[w], l - kt - ko) || b[kt + ko + strlen(want[w])]) continue;
      size_t c = len < n ? len : n - 1;
      memcpy(out, b + dt + doff, c);
      out[c] = 0;
      if (out[0]) return 0;
    }
  return -1;
}

static void game_name(const char *tid, char *out, size_t n) {
  char p[400];
  out[0] = 0;
  for (size_t i = 0; i < NELEM(META_DIRS); i++) {
    snprintf(p, sizeof p, "%s/%s/param.json", META_DIRS[i], tid);
    if (!name_from_json(p, out, n)) return;
    snprintf(p, sizeof p, "%s/%s/param.sfo", META_DIRS[i], tid);
    if (!name_from_sfo(p, out, n)) return;
  }
  for (size_t i = 0; i < NELEM(APP_DIRS); i++) {
    snprintf(p, sizeof p, "%s/%s/sce_sys/param.json", APP_DIRS[i], tid);
    if (!name_from_json(p, out, n)) return;
    snprintf(p, sizeof p, "%s/%s/sce_sys/param.sfo", APP_DIRS[i], tid);
    if (!name_from_sfo(p, out, n)) return;
  }
  out[0] = 0;
}

/* Symbol eines Spiels oeffnen (oder NULL) */
static FILE *game_icon(const char *tid) {
  char p[400];
  if (!valid_title(tid)) return NULL;
  for (size_t i = 0; i < NELEM(META_DIRS); i++) {
    snprintf(p, sizeof p, "%s/%s/icon0.png", META_DIRS[i], tid);
    FILE *f = ropen(p);
    if (f) return f;
  }
  for (size_t i = 0; i < NELEM(APP_DIRS); i++) {
    snprintf(p, sizeof p, "%s/%s/sce_sys/icon0.png", APP_DIRS[i], tid);
    FILE *f = ropen(p);
    if (f) return f;
  }
  return NULL;
}

static int game_cmp(const void *a, const void *b) {
  return strcasecmp(((const game_t *)a)->name, ((const game_t *)b)->name);
}

static void scan_dir_titles(const char *dir) {
  char p[400];
  snprintf(p, sizeof p, "%s%s", g_root, dir);
  DIR *d = opendir(p);
  if (!d) return;
  struct dirent *e;
  while ((e = readdir(d)) && g_ngames < MAX_GAMES) {
    if (!valid_title(e->d_name) || !strncmp(e->d_name, "NPXS", 4)) continue;
    int dup = 0;
    for (int i = 0; i < g_ngames && !dup; i++) dup = !strcmp(g_games[i].title, e->d_name);
    if (dup) continue;
    memcpy(g_games[g_ngames].title, e->d_name, 10);   /* valid_title: genau 9 Zeichen + 0 */
    g_ngames++;
  }
  closedir(d);
}

/* Liste der installierten Spiele (hoechstens alle 30 s neu einlesen) */
static void scan_games(int force) {
  if (!force && now_ms() - g_games_at < 30000) return;
  g_ngames = 0;
  for (size_t i = 0; i < NELEM(APP_DIRS); i++) scan_dir_titles(APP_DIRS[i]);
  for (size_t i = 0; i < NELEM(META_DIRS); i++) scan_dir_titles(META_DIRS[i]);
  for (int i = 0; i < g_ngames; i++) {
    game_name(g_games[i].title, g_games[i].name, sizeof g_games[i].name);
    if (!g_games[i].name[0]) snprintf(g_games[i].name, sizeof g_games[i].name, "%s", g_games[i].title);
  }
  qsort(g_games, (size_t)g_ngames, sizeof g_games[0], game_cmp);
  g_games_at = now_ms();
}

static void title_name(const char *tid, char *out, size_t n) {
  for (int i = 0; i < g_ngames; i++)
    if (!strcmp(g_games[i].title, tid) && strcmp(g_games[i].name, tid)) { snprintf(out, n, "%s", g_games[i].name); return; }
  game_name(tid, out, n);
}

static void api_games(sb_t *b) {
  sb_add(b, "[", 1);
  for (int i = 0; i < g_ngames; i++) {
    sb_add(b, i ? ",{\"title\":" : "{\"title\":", i ? 10 : 9);
    sb_str(b, g_games[i].title);
    sb_add(b, ",\"name\":", 8);
    sb_str(b, g_games[i].name);
    sb_add(b, "}", 1);
  }
  sb_add(b, "]", 1);
}

/* ------------------------------------------------------------ Payloads des Payload Managers
 * Payload Manager NG legt Payloads ab in
 *   /data/pldmgr/payloads/repo/<id>/    aus Quellen/Repos installiert (meta.json mit "name")
 *   /data/pldmgr/payloads/local/<key>/  hochgeladen bzw. vom USB uebernommen
 *   /data/pldmgr/payloads/<Name>/       altes Schema
 *   /mnt/usbN/pldmgr/ (+ 1 Ebene)       direkt vom USB-Stick; ausserdem *.elf im USB-Hauptordner
 * In der Regel wird der Ordner gespeichert: nach einem Update (neuer Dateiname) passt sie weiter. */
#define MAX_PL 200
typedef struct { char name[128]; char path[400]; char where[16]; char elf[128]; } pl_t;
static pl_t g_pl[MAX_PL];
static int g_npl;
static long long g_pl_at = -1000000;

static int is_elf_name(const char *n) {
  size_t l = strlen(n);
  return l > 4 && !strcasecmp(n + l - 4, ".elf") && n[0] != '.';
}
static int is_self_or_mgr(const char *n) {   /* Payload Manager selbst und GameAutoload nicht anbieten */
  return !strncasecmp(n, "pldmgr", 6) || !strncasecmp(n, "GameAutoload", 12);
}

/* Ordner mit mindestens einer .elf? Liefert den Namen der neuesten .elf */
static int dir_has_elf(const char *dir, char *elf, size_t n) {
  char out[600];
  if (resolve_elf(dir, out, sizeof out)) return 0;
  const char *b = strrchr(out, '/');
  b = b ? b + 1 : out;
  size_t l = strlen(b);
  if (l >= n) l = n - 1;
  memcpy(elf, b, l);
  elf[l] = 0;
  return 1;
}

/* Anzeigename aus Dateiname: "SchneekettenMOD_v0.9.2.elf" -> "SchneekettenMOD" */
static void name_from_file(const char *f, char *out, size_t n) {
  snprintf(out, n, "%s", f);
  char *x = strrchr(out, '.');
  if (x) *x = 0;
  for (char *v = out; *v; v++)
    if ((*v == '_' || *v == '-') && (v[1] == 'v' || v[1] == 'V') && isdigit((unsigned char)v[2])) { *v = 0; break; }
}

static void pl_add(const char *name, const char *path, const char *where, const char *elf) {
  if (g_npl >= MAX_PL) return;
  for (int i = 0; i < g_npl; i++) if (!strcmp(g_pl[i].path, path)) return;
  snprintf(g_pl[g_npl].elf, sizeof g_pl[0].elf, "%s", elf);
  snprintf(g_pl[g_npl].name, sizeof g_pl[0].name, "%s", name);
  snprintf(g_pl[g_npl].path, sizeof g_pl[0].path, "%s", path);
  snprintf(g_pl[g_npl].where, sizeof g_pl[0].where, "%s", where);
  g_npl++;
}

/* Alle Unterordner von base mit .elf aufnehmen; meta = meta.json fuer den Namen lesen */
static void pl_scan_slots(const char *base, const char *where, int meta) {
  char d0[500];
  snprintf(d0, sizeof d0, "%s%s", g_root, base);
  DIR *d = opendir(d0);
  if (!d) return;
  struct dirent *e;
  while ((e = readdir(d))) {
    if (e->d_name[0] == '.' || (!meta && (!strcmp(e->d_name, "repo") || !strcmp(e->d_name, "local")))) continue;
    char dir[600], elf[300], name[128] = "";   /* dir: 400 + 150 + 2 */
    snprintf(dir, sizeof dir, "%.400s/%.150s/", d0, e->d_name);
    if (!is_dir(dir) || !dir_has_elf(dir, elf, sizeof elf) || is_self_or_mgr(elf) || is_self_or_mgr(e->d_name)) continue;
    if (meta) {
      static char buf[32768];
      char mp[700];
      snprintf(mp, sizeof mp, "%smeta.json", dir);
      FILE *f = fopen(mp, "r");
      if (f) {
        size_t l = fread(buf, 1, sizeof buf - 1, f);
        fclose(f);
        buf[l] = 0;
        if (json_key(buf, "name", name, sizeof name)) name[0] = 0;
      }
    }
    if (!name[0]) name_from_file(elf, name, sizeof name);
    pl_add(name, dir, where, elf);
  }
  closedir(d);
}

/* USB: *.elf direkt im Ordner (eigene Datei) und Unterordner mit .elf */
static void pl_scan_usb(const char *dirpath, const char *where, int subdirs) {
  DIR *d = opendir(dirpath);
  if (!d) return;
  struct dirent *e;
  while ((e = readdir(d))) {
    if (e->d_name[0] == '.' || is_self_or_mgr(e->d_name)) continue;
    char p[1000], elf[300], name[128];
    snprintf(p, sizeof p, "%s/%s", dirpath, e->d_name);
    if (is_elf_name(e->d_name) && fsize(p) > 0) {
      name_from_file(e->d_name, name, sizeof name);
      pl_add(name, p, where, e->d_name);
    } else if (subdirs && is_dir(p)) {
      strcat(p, "/");
      if (dir_has_elf(p, elf, sizeof elf) && !is_self_or_mgr(elf)) { name_from_file(elf, name, sizeof name); pl_add(name, p, where, elf); }
    }
  }
  closedir(d);
}

static int pl_cmp(const void *a, const void *b) {
  return strcasecmp(((const pl_t *)a)->name, ((const pl_t *)b)->name);
}

static void scan_payloads(int force) {
  if (!force && now_ms() - g_pl_at < 15000) return;
  g_npl = 0;
  pl_scan_slots("/data/pldmgr/payloads/repo", "Repo", 1);
  pl_scan_slots("/data/pldmgr/payloads/local", "Lokal", 1);
  pl_scan_slots("/data/pldmgr/payloads", "Ordner", 0);
  for (int u = 0; u < 8; u++) {
    char p[300], w[16];
    snprintf(w, sizeof w, "USB %d", u);
    snprintf(p, sizeof p, "%s/mnt/usb%d/pldmgr", g_root, u);
    pl_scan_usb(p, w, 1);
    snprintf(p, sizeof p, "%s/mnt/usb%d", g_root, u);
    pl_scan_usb(p, w, 0);
  }
  qsort(g_pl, (size_t)g_npl, sizeof g_pl[0], pl_cmp);
  g_pl_at = now_ms();
}

/* ------------------------------------------------------------ Browser-Ansicht
 * Nutzt die Payloads von owendswang/ps5-web-browser-fullscreen (GPL-3.0). Sie sind in GameAutoload eingebettet
 * (make wbf, Commit in vendor/WBF_COMMIT) und werden beim Start nach /data/GameAutoload/wbf/ geschrieben;
 * fehlen sie (Build ohne make wbf), werden sie im Payload Manager NG gesucht:
 *   web-browser-fullscreen*.elf  -> Browser 1920x1080 ohne Rahmen (gilt fuer alle Seiten, bis zum Neustart)
 *   web-browser-restore*.elf     -> normale Ansicht
 * Modus in settings.txt (browser=vollbild|normal|aus). "vollbild" wird bei jedem Start von GameAutoload
 * angewendet (nach einem Neustart der PS5 ist der Patch weg). Wirkt erst nach Schliessen/Oeffnen des Browsers. */
static char g_browser[16] = "vollbild";

#ifndef WBF_COMMIT
#define WBF_COMMIT ""
#endif
#ifdef WBF_EMBED
__asm__(".section .rodata\n.balign 16\n"
        ".global wbf_fs_start\nwbf_fs_start:\n.incbin \"" WBF_PATH "/web-browser-fullscreen.elf\"\n.global wbf_fs_end\nwbf_fs_end:\n"
        ".balign 16\n"
        ".global wbf_rs_start\nwbf_rs_start:\n.incbin \"" WBF_PATH "/web-browser-restore.elf\"\n.global wbf_rs_end\nwbf_rs_end:\n"
        ".previous\n");
extern const unsigned char wbf_fs_start[], wbf_fs_end[], wbf_rs_start[], wbf_rs_end[];
#endif
static char g_wbf_fs[400] = "", g_wbf_rs[400] = "";   /* abgelegte eingebettete Payloads (leer = nicht vorhanden) */

#ifdef WBF_EMBED
/* Datei nur schreiben, wenn sie fehlt oder anders ist */
static int write_blob(const char *path, const unsigned char *d, size_t n) {
  FILE *f = fopen(path, "rb");
  if (f) {
    static unsigned char cmpbuf[65536];
    size_t off = 0, r;
    int same = 1;
    while (same && (r = fread(cmpbuf, 1, sizeof cmpbuf, f)) > 0) {
      if (off + r > n || memcmp(cmpbuf, d + off, r)) same = 0;
      off += r;
    }
    fclose(f);
    if (same && off == n) return 0;
  }
  char tmp[420];
  snprintf(tmp, sizeof tmp, "%s.tmp", path);
  f = fopen(tmp, "wb");
  if (!f) return -1;
  int ok = fwrite(d, 1, n, f) == n;
  if (fclose(f) || !ok) { unlink(tmp); return -1; }
  chmod(tmp, 0755);
  return rename(tmp, path);
}
#endif

static void install_wbf(void) {
#ifdef WBF_EMBED
  char dir[320], fs[400], rs[400];
  snprintf(dir, sizeof dir, "%s/wbf", g_base);
  mkdirs(dir);
  snprintf(fs, sizeof fs, "%.300s/web-browser-fullscreen.elf", dir);
  snprintf(rs, sizeof rs, "%.300s/web-browser-restore.elf", dir);
  if (!write_blob(fs, wbf_fs_start, (size_t)(wbf_fs_end - wbf_fs_start)) &&
      !write_blob(rs, wbf_rs_start, (size_t)(wbf_rs_end - wbf_rs_start))) {
    snprintf(g_wbf_fs, sizeof g_wbf_fs, "%s", fs);
    snprintf(g_wbf_rs, sizeof g_wbf_rs, "%s", rs);
  } else ev("Eingebaute Vollbild-Payloads konnten nicht abgelegt werden (%s)", dir);
#endif
}

/* Pfad der Vollbild- bzw. Restore-Payload: eingebaut, sonst aus dem Payload Manager. 1 = eingebaut */
static int find_payload_file(const char *w1, const char *w2, char *out, size_t n);
static int browser_elf(int full, char *out, size_t n) {
  const char *e = full ? g_wbf_fs : g_wbf_rs;
  if (e[0] && fsize(e) > 0) { snprintf(out, n, "%s", e); return 1; }
  if (find_payload_file("browser", full ? "fullscreen" : "restore", out, n)) out[0] = 0;
  return 0;
}
static long long g_browser_due = -1;       /* geplantes Anwenden beim Start */
static char g_browser_last[160] = "";      /* letzte Rueckmeldung als Kuerzel (Text macht die Oberflaeche) */

/* Suche eine .elf, deren Dateiname alle Woerter enthaelt, in allen Payload-Ablagen */
static int find_payload_file(const char *w1, const char *w2, char *out, size_t n) {
  scan_payloads(0);
  for (int i = 0; i < g_npl; i++) {
    const char *p = g_pl[i].path;
    size_t l = strlen(p);
    if (l && p[l - 1] != '/') {             /* einzelne Datei (USB) */
      const char *b = strrchr(p, '/');
      b = b ? b + 1 : p;
      if (strcasestr(b, w1) && strcasestr(b, w2)) { snprintf(out, n, "%.590s", p); return 0; }
      continue;
    }
    DIR *d = opendir(p);
    if (!d) continue;
    struct dirent *e;
    int found = 0;
    while (!found && (e = readdir(d)))
      if (is_elf_name(e->d_name) && strcasestr(e->d_name, w1) && strcasestr(e->d_name, w2)) {
        snprintf(out, n, "%.400s%.150s", p, e->d_name);
        found = 1;
      }
    closedir(d);
    if (found) return 0;
  }
  return -1;
}

static void save_settings(void) {
  char p[400], t[64];
  snprintf(p, sizeof p, "%s/settings.txt", g_base);
  snprintf(t, sizeof t, "browser=%s\n", g_browser);
  write_text(p, t);
}

static void load_settings(void) {
  char p[400], line[128];
  snprintf(p, sizeof p, "%s/settings.txt", g_base);
  FILE *f = fopen(p, "r");
  if (!f) return;
  while (fgets(line, sizeof line, f)) {
    line[strcspn(line, "\r\n")] = 0;
    if (!strncmp(line, "browser=", 8) && (!strcmp(line + 8, "vollbild") || !strcmp(line + 8, "normal") || !strcmp(line + 8, "aus")))
      snprintf(g_browser, sizeof g_browser, "%.15s", line + 8);
  }
  fclose(f);
}

/* laeuft gerade eine Vollbild-/Restore-Payload? (zwei gleichzeitig wuerden sich in der ShellUI stoeren) */
static int browser_payload_running(void) {
  int n = proc_list(g_procs, MAX_PROC);
  for (int i = 0; i < n; i++)
    if (!g_procs[i].zombie && !strncmp(g_procs[i].name, "web-browser-", 12)) return 1;
  return 0;
}

/* Modus jetzt anwenden (g_lock gehalten). 0 = gesendet */
static int apply_browser(const char *mode) {
  char elf[600], err[128];
  if (strcmp(mode, "aus") && browser_payload_running()) {
    snprintf(g_browser_last, sizeof g_browser_last, "laeuft");
    ev("Browser-Ansicht: Vollbild-Payload laeuft noch, kein zweiter Start");
    return -1;
  }
  if (!strcmp(mode, "aus")) { snprintf(g_browser_last, sizeof g_browser_last, "aus"); return 0; }
  int full = !strcmp(mode, "vollbild");
  browser_elf(full, elf, sizeof elf);
  if (!elf[0]) {
    snprintf(g_browser_last, sizeof g_browser_last, "fehlt-%s", full ? "fullscreen" : "restore");
    ev("Browser-Ansicht: web-browser-%s.elf nicht gefunden", full ? "fullscreen" : "restore");
    return -1;
  }
  if (send_elf(elf, err, sizeof err, NULL)) {
    snprintf(g_browser_last, sizeof g_browser_last, "fehler:%.120s", err);
    notify("Browser-Ansicht: %s", err);
    return -1;
  }
  snprintf(g_browser_last, sizeof g_browser_last, "%s-ok", full ? "vollbild" : "normal");
  ev("Browser-Ansicht: %s gesendet (%s)", full ? "Vollbild" : "Normal", strrchr(elf, '/') + 1);
  return 0;
}

static void api_state(sb_t *b) {
  char fs[600] = "", rs[600] = "";
  int emb = browser_elf(1, fs, sizeof fs);
  browser_elf(0, rs, sizeof rs);
  sb_addf(b, "{\"version\":\"" VERSION "\",\"loader_port\":%d,\"browser\":", g_loader_port);
  sb_str(b, g_browser);
  sb_add(b, ",\"browser_fs\":", 14); sb_str(b, fs);
  sb_add(b, ",\"browser_rs\":", 14); sb_str(b, rs);
  sb_add(b, ",\"browser_msg\":", 15); sb_str(b, g_browser_last);
  sb_addf(b, ",\"browser_embedded\":%d,\"wbf_commit\":\"%.12s\"", emb, WBF_COMMIT);
  sb_add(b, ",\"rules\":[", 10);
  for (int i = 0; i < g_nrules; i++) {
    rule_t *r = &g_rules[i];
    char elf[600];
    int ok = !resolve_elf(r->path, elf, sizeof elf);
    sb_addf(b, "%s{\"on\":%d,\"title\":", i ? "," : "", r->on);
    sb_str(b, r->title); sb_add(b, ",\"name\":", 8); sb_str(b, r->name);
    sb_add(b, ",\"path\":", 8); sb_str(b, r->path);
    sb_addf(b, ",\"delay\":%d,\"port\":%d,\"stop\":%d,\"elf\":", r->delay, r->port, r->stop);
    sb_str(b, ok ? elf : "");
    sb_add(b, "}", 1);
  }
  sb_add(b, "],\"procs\":[", 11);
  for (int i = 0; i < g_ntrack; i++) {
    sb_addf(b, "%s{\"pid\":%d,\"stop\":%d,\"ending\":%d,\"title\":", i ? "," : "", g_track[i].pid, g_track[i].stop, g_track[i].termed);
    sb_str(b, g_track[i].title);
    sb_add(b, ",\"label\":", 9);
    sb_str(b, g_track[i].label);
    sb_add(b, "}", 1);
  }
  sb_add(b, "],\"running\":[", 13);
  for (int i = 0; i < g_nrunning; i++) {
    char nm[128];
    title_name(g_running[i], nm, sizeof nm);
    sb_addf(b, "%s{\"title\":", i ? "," : ""); sb_str(b, g_running[i]);
    sb_add(b, ",\"name\":", 8); sb_str(b, nm); sb_add(b, "}", 1);
  }
  /* Payloads aus allen Ablagen des Payload Managers zur Auswahl */
  scan_payloads(0);
  sb_add(b, "],\"payloads\":[", 14);
  for (int i = 0; i < g_npl; i++) {
    sb_add(b, i ? ",{\"name\":" : "{\"name\":", i ? 9 : 8);
    sb_str(b, g_pl[i].name);
    sb_add(b, ",\"path\":", 8);
    sb_str(b, g_pl[i].path);
    sb_add(b, ",\"where\":", 9);
    sb_str(b, g_pl[i].where);
    sb_add(b, ",\"elf\":", 7);
    sb_str(b, g_pl[i].elf);
    sb_add(b, "}", 1);
  }
  sb_add(b, "],\"log\":", 8);
  /* letzte Zeilen aus events.log */
  static char p[320], buf[6000];
  snprintf(p, sizeof p, "%s/events.log", g_base);
  FILE *f = fopen(p, "r");
  size_t l = 0;
  if (f) {
    long sz = (fseek(f, 0, SEEK_END) == 0) ? ftell(f) : 0;
    long off = sz > (long)sizeof buf - 1 ? sz - (long)sizeof buf + 1 : 0;
    fseek(f, off, SEEK_SET);
    l = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
  }
  buf[l] = 0;
  char *start = buf;
  if (l == sizeof buf - 1) { char *nl = strchr(buf, '\n'); if (nl) start = nl + 1; }
  sb_str(b, start);
  sb_add(b, "}", 1);
}

/* ------------------------------------------------------------ HTTP */
static void send_all(int fd, const char *d, size_t n) {
  while (n > 0) { ssize_t w = send(fd, d, n, 0); if (w <= 0) return; d += w; n -= (size_t)w; }
}
static void reply(int fd, const char *status, const char *type, const char *body, size_t n) {
  char h[256];
  int l = snprintf(h, sizeof h, "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                   "Cache-Control: no-store\r\nConnection: close\r\n\r\n", status, type, n);
  send_all(fd, h, (size_t)l);
  send_all(fd, body, n);
}
static void reply_json(int fd, const char *j) { reply(fd, "200 OK", "application/json; charset=utf-8", j, strlen(j)); }

static void handle(int fd) {
  static char req[40000];
  size_t got = 0;
  long long t0 = now_ms();
  char *hend = NULL;
  while (got < sizeof req - 1 && now_ms() - t0 < 5000) {
    ssize_t r = recv(fd, req + got, sizeof req - 1 - got, 0);
    if (r <= 0) break;
    got += (size_t)r;
    req[got] = 0;
    if (!hend) hend = strstr(req, "\r\n\r\n");
    if (hend) {
      char *cl = strcasestr(req, "Content-Length:");
      size_t want = cl && cl < hend ? (size_t)atol(cl + 15) : 0;
      if (got >= (size_t)(hend + 4 - req) + want) break;
    }
  }
  req[got] = 0;
  if (!hend) return;
  char method[8] = "", path[256] = "";
  sscanf(req, "%7s %255s", method, path);
  char *body = hend + 4;
  char *q = strchr(path, '?');
  if (q) *q++ = 0;

  if (!strcmp(path, "/") || !strcmp(path, "/index.html")) {
    reply(fd, "200 OK", "text/html; charset=utf-8", (const char *)ui_html, ui_html_len);
    return;
  }
  if (!strcmp(path, "/api/games")) {           /* ?neu=1 erzwingt neues Einlesen */
    sb_t b = {0};
    pthread_mutex_lock(&g_lock);
    scan_games(q && strstr(q, "neu=1"));
    api_games(&b);
    pthread_mutex_unlock(&g_lock);
    reply_json(fd, b.d ? b.d : "[]");
    free(b.d);
    return;
  }
  if (!strcmp(path, "/api/icon")) {            /* ?t=<TITLEID> */
    char tid[16] = "";
    if (q && !strncmp(q, "t=", 2)) snprintf(tid, sizeof tid, "%.9s", q + 2);
    FILE *f = game_icon(tid);
    if (!f) { reply(fd, "404 Not Found", "text/plain", "404", 3); return; }
    static char img[1 << 20];
    size_t n = fread(img, 1, sizeof img, f);
    fclose(f);
    char h[200];
    int l = snprintf(h, sizeof h, "HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nContent-Length: %zu\r\n"
                     "Cache-Control: max-age=86400\r\nConnection: close\r\n\r\n", n);
    send_all(fd, h, (size_t)l);
    send_all(fd, img, n);
    return;
  }
  if (!strcmp(path, "/api/state")) {
    sb_t b = {0};
    pthread_mutex_lock(&g_lock); api_state(&b); pthread_mutex_unlock(&g_lock);
    reply_json(fd, b.d ? b.d : "{}");
    free(b.d);
    return;
  }
  if (strcmp(method, "POST")) { reply(fd, "404 Not Found", "text/plain", "404", 3); return; }

  if (!strcmp(path, "/api/rules")) {           /* Body: Regeln im Dateiformat */
    static rule_t tmp[MAX_RULES];
    int n = parse_rules(body, tmp, MAX_RULES);
    pthread_mutex_lock(&g_lock);
    memcpy(g_rules, tmp, sizeof(rule_t) * (size_t)n);
    g_nrules = n;
    g_npend = 0;
    int rc = save_rules();
    pthread_mutex_unlock(&g_lock);
    ev("Regeln gespeichert (%d)%s", n, rc ? " – FEHLER beim Schreiben" : "");
    reply_json(fd, rc ? "{\"ok\":false,\"msg\":\"rules.txt nicht schreibbar\"}" : "{\"ok\":true}");
    return;
  }
  if (!strcmp(path, "/api/browser")) {         /* ?mode=vollbild|normal|aus : speichern und sofort anwenden */
    const char *m = q && !strncmp(q, "mode=", 5) ? q + 5 : "";
    if (strcmp(m, "vollbild") && strcmp(m, "normal") && strcmp(m, "aus")) { reply_json(fd, "{\"ok\":false}"); return; }
    pthread_mutex_lock(&g_lock);
    snprintf(g_browser, sizeof g_browser, "%s", m);
    save_settings();
    int rc = apply_browser(g_browser);
    g_browser_due = -1;
    pthread_mutex_unlock(&g_lock);
    reply_json(fd, rc ? "{\"ok\":false}" : "{\"ok\":true}");
    return;
  }
  if (!strcmp(path, "/api/runtitle")) {        /* ?t=<TITLEID>: alle Payloads des Spiels jetzt (in Reihenfolge) */
    char tid[16] = "";
    if (q && !strncmp(q, "t=", 2)) snprintf(tid, sizeof tid, "%.9s", q + 2);
    pthread_mutex_lock(&g_lock);
    int k = valid_title(tid) ? schedule_title(tid) : 0;
    pthread_mutex_unlock(&g_lock);
    ev("Test: %s, %d Payload%s vorgemerkt", tid, k, k == 1 ? "" : "s");
    reply_json(fd, k ? "{\"ok\":true}" : "{\"ok\":false,\"msg\":\"keine aktive Payload fuer dieses Spiel\"}");
    return;
  }
  if (!strcmp(path, "/api/run")) {             /* ?i=<Regelnummer> */
    int i = q && !strncmp(q, "i=", 2) ? atoi(q + 2) : -1;
    pthread_mutex_lock(&g_lock); run_rule(i, 1); pthread_mutex_unlock(&g_lock);
    reply_json(fd, "{\"ok\":true}");
    return;
  }
  if (!strcmp(path, "/api/quit")) {
    reply_json(fd, "{\"ok\":true}");
    g_quit = 1;
    return;
  }
  reply(fd, "404 Not Found", "text/plain", "404", 3);
}

static void *http_thread(void *arg) {
  int srv = (int)(long)arg;
  while (!g_quit) {
    int fd = accept(srv, NULL, NULL);
    if (fd < 0) { usleep(100000); continue; }
    struct timeval tv = { 5, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    handle(fd);
    shutdown(fd, SHUT_WR);
    close(fd);
  }
  return NULL;
}

/* Der HTTP-Port dient zugleich als Sperre gegen doppelten Start. */
static int http_listen(int port) {
  int s = socket(AF_INET, SOCK_STREAM, 0), one = 1;
  if (s < 0) return -1;
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  struct sockaddr_in a;
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_ANY);
  a.sin_port = htons((uint16_t)port);
  if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 8)) { close(s); return -1; }
  return s;
}

static void on_term(int sig) { g_sig = sig; g_quit = 1; }
static void on_ignored(int sig) { g_sig = sig; }

int main(void) {
  const char *e;
  int port = HTTP_PORT;
  if ((e = getenv("GAMEAUTOLOAD_BASE")))    snprintf(g_base, sizeof g_base, "%s", e);
  if ((e = getenv("GAMEAUTOLOAD_SANDBOX"))) snprintf(g_sandbox, sizeof g_sandbox, "%s", e);
  if ((e = getenv("GAMEAUTOLOAD_ROOT")))    snprintf(g_root, sizeof g_root, "%s", e);
  if ((e = getenv("GAMEAUTOLOAD_PORT")))    port = atoi(e);
  signal(SIGPIPE, SIG_IGN);

  int srv = http_listen(port);
  if (srv < 0) { notify("Port %d ist belegt - GameAutoload laeuft bereits oder ein anderer Dienst nutzt den Port.", port); return 0; }
  mkdirs(g_base);

  char p[400], v[32];
  snprintf(p, sizeof p, "%s/events.log", g_base);
  if (fsize(p) > 24000) { char old[420]; snprintf(old, sizeof old, "%s.alt", p); unlink(old); rename(p, old); }
  g_evfd = open(p, O_WRONLY | O_CREAT | O_APPEND, 0644);
  snprintf(g_alive, sizeof g_alive, "%s/alive.txt", g_base);
  {
    char prev[64];
    read_line(g_alive, prev, sizeof prev, "");
    if (!prev[0]) ev("v" VERSION " erster Start");
    else if (!strncmp(prev, "sauber", 6)) ev("v" VERSION " Start. Voriger Lauf: sauber beendet (%s)", prev + 6);
    else ev("v" VERSION " Start. Voriger Lauf: ABGEBROCHEN, zuletzt aktiv %s", prev);
  }
  snprintf(p, sizeof p, "%s/loader.txt", g_base);
  read_line(p, v, sizeof v, "9021");
  g_loader_port = atoi(v) > 0 && atoi(v) < 65536 ? atoi(v) : LOADER_PORT;
  snprintf(g_rules_path, sizeof g_rules_path, "%s/rules.txt", g_base);
  load_rules();
  load_settings();
  install_wbf();
  if (!strcmp(g_browser, "vollbild")) g_browser_due = now_ms() + 8000;   /* PS5 nach dem Autoload zur Ruhe kommen lassen */
  setsid();   /* eigene Sitzung: Signale an die Prozessgruppe des Starters erreichen uns nicht */

  /* Beim Start laufende Spiele nur merken, nicht ausloesen */
  g_nrunning = scan_running(g_running, MAX_RUN);

  /* Threads haben auf der PS5 nur einen kleinen Standard-Stack: grosse Puffer sind static,
     zusaetzlich 1 MiB Stack fuer den HTTP-Thread. Alle statischen Puffer werden nur unter
     g_lock bzw. nur von genau einem Thread benutzt. */
  pthread_t th;
  pthread_attr_t at;
  pthread_attr_init(&at);
  pthread_attr_setstacksize(&at, 1 << 20);
  if (pthread_create(&th, &at, http_thread, (void *)(long)srv)) { notify("HTTP-Thread konnte nicht gestartet werden"); return 1; }
  pthread_attr_destroy(&at);
  notify("v" VERSION " gestartet (%d Regeln). Oberflaeche: http://<PS5-IP>:%d", g_nrules, port);

  signal(SIGHUP, on_ignored);
  signal(SIGTERM, on_term);
  signal(SIGINT, on_term);

  time_t last_alive = 0;
  while (!g_quit) {
    if (g_sig) { int sg = g_sig; g_sig = 0; ev("Signal %d empfangen%s", sg, sg == SIGHUP ? " (ignoriert)" : ""); }
    if (time(NULL) - last_alive >= 10) {
      char tb[32]; struct tm tmv; time_t tn = time(NULL);
      localtime_r(&tn, &tmv);
      strftime(tb, sizeof tb, "%d.%m. %H:%M:%S", &tmv);
      write_text(g_alive, tb);
      last_alive = tn;
    }
    pthread_mutex_lock(&g_lock);
    poll_games();
    procs_tick();
    if (g_browser_due >= 0 && now_ms() >= g_browser_due) { g_browser_due = -1; apply_browser(g_browser); }
    pthread_mutex_unlock(&g_lock);
    if (getenv("GAMEAUTOLOAD_ONCE")) break;
    for (int i = 0; i < 5 && !g_quit; i++) usleep(100000);
  }

  notify("GameAutoload beendet.");
  { char tb[40], line[48]; struct tm tmv; time_t tn = time(NULL);
    localtime_r(&tn, &tmv); strftime(tb, sizeof tb, "%d.%m. %H:%M:%S", &tmv);
    snprintf(line, sizeof line, "sauber %s", tb);
    write_text(g_alive, line); }
  usleep(500000);   /* Antwort des Beenden-Knopfs noch ausliefern */
  return 0;
}
