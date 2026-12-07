/*
 * FloofClaw zero-dependency C11 documentation indexer, verifier, and search tool.
 *
 * Implements the Floof Logic Documentation Standard:
 *   - Single canonical Markdown per subject with invisible CommonMark tags:
 *       <!-- ai-doc: category=<cat> | tasks="<when>" | tags="<owned terms>" -->
 *       <!-- ai: id=<slug> | tasks="<when>" | tags="<owned terms>" -->
 *   - Generates drift-proof indexes:
 *       docs/DOCS_INDEX.md
 *       docs/DOCS_SECTIONS_INDEX.md
 *       docs/index.md
 *   - Enforces cold-start caps, metadata completeness, generated index parity,
 *     and internal Markdown link + heading anchor validity in --check.
 *   - Provides deterministic offline whole-token ranked search (--search),
 *     section TOC (--toc), and exact slice extraction (--section / --read).
 *
 * Zero third-party dependencies. Standard C11 + POSIX only.
 */

#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Explicit bounds: fail loud rather than silently truncating. */
#define MAX_DOCS 192
#define MAX_DOC_BYTES (256 * 1024)
#define MAX_LINES_PER_DOC 4096
#define MAX_SECTIONS_PER_DOC 128
#define MAX_TOTAL_ENTRIES 2048
#define MAX_TAGS 24
#define MAX_TAG_LEN 64
#define MAX_ID_LEN 128
#define MAX_STR_LEN 512
#define MAX_PATH_LEN 512
#define MAX_OUT_BYTES (2 * 1024 * 1024)
#define MAX_HEADING_SLUGS 512
#define MAX_QUERY_TERMS 32
#define MAX_TOKENS_PER_ENTRY 4096

#define LARGE_SECTION_THRESHOLD_BYTES 15000
#define AUTO_SUBSLICE_TOKENS 3000

typedef struct {
  char *data;
  size_t len;
  size_t cap;
} StrBuf;

static void die_cap(const char *what, size_t cap) {
  fprintf(stderr, "docs-index: FAIL: capacity exceeded for %s (cap=%zu)\n", what, cap);
  exit(1);
}

static void *xmalloc(size_t n) {
  void *p = malloc(n ? n : 1);
  if (!p) {
    fprintf(stderr, "docs-index: FAIL: out of memory (%zu bytes)\n", n);
    exit(1);
  }
  return p;
}

static void *xcalloc(size_t n, size_t sz) {
  void *p = calloc(n ? n : 1, sz ? sz : 1);
  if (!p) {
    fprintf(stderr, "docs-index: FAIL: out of memory (%zu x %zu)\n", n, sz);
    exit(1);
  }
  return p;
}

static char *xstrdup(const char *s) {
  size_t n = strlen(s) + 1;
  char *p = xmalloc(n);
  memcpy(p, s, n);
  return p;
}

static void sb_init(StrBuf *sb) {
  sb->cap = 4096;
  sb->len = 0;
  sb->data = xmalloc(sb->cap);
  sb->data[0] = '\0';
}

static void sb_free(StrBuf *sb) {
  free(sb->data);
  sb->data = NULL;
  sb->len = 0;
  sb->cap = 0;
}

static void sb_reserve(StrBuf *sb, size_t extra) {
  if (sb->len + extra + 1 > MAX_OUT_BYTES) {
    die_cap("output buffer bytes", MAX_OUT_BYTES);
  }
  if (sb->len + extra + 1 <= sb->cap) return;
  size_t ncap = sb->cap;
  while (ncap < sb->len + extra + 1) {
    ncap *= 2;
    if (ncap > MAX_OUT_BYTES) ncap = MAX_OUT_BYTES;
  }
  char *nd = realloc(sb->data, ncap);
  if (!nd) {
    fprintf(stderr, "docs-index: FAIL: out of memory growing buffer\n");
    exit(1);
  }
  sb->data = nd;
  sb->cap = ncap;
}

static void sb_append_n(StrBuf *sb, const char *s, size_t n) {
  sb_reserve(sb, n);
  memcpy(sb->data + sb->len, s, n);
  sb->len += n;
  sb->data[sb->len] = '\0';
}

static void sb_append(StrBuf *sb, const char *s) {
  sb_append_n(sb, s, strlen(s));
}

static void sb_printf(StrBuf *sb, const char *fmt, ...) {
  char tmp[4096];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
  va_end(ap);
  if (n < 0) return;
  if ((size_t)n < sizeof(tmp)) {
    sb_append_n(sb, tmp, (size_t)n);
    return;
  }
  char *big = xmalloc((size_t)n + 1);
  va_start(ap, fmt);
  vsnprintf(big, (size_t)n + 1, fmt, ap);
  va_end(ap);
  sb_append_n(sb, big, (size_t)n);
  free(big);
}

static void sb_append_table_cell(StrBuf *sb, const char *s) {
  for (const char *p = s; *p; ++p) {
    if (*p == '|') {
      sb_append_n(sb, "\\|", 2);
    } else if (*p == '\n' || *p == '\r') {
      sb_append_n(sb, " ", 1);
    } else {
      sb_append_n(sb, p, 1);
    }
  }
}

static void sb_append_json_escaped(StrBuf *sb, const char *s) {
  sb_append_n(sb, "\"", 1);
  for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
    unsigned char c = *p;
    if (c == '"') sb_append_n(sb, "\\\"", 2);
    else if (c == '\\') sb_append_n(sb, "\\\\", 2);
    else if (c == '\n') sb_append_n(sb, "\\n", 2);
    else if (c == '\r') sb_append_n(sb, "\\r", 2);
    else if (c == '\t') sb_append_n(sb, "\\t", 2);
    else if (c < 0x20) sb_printf(sb, "\\u%04x", c);
    else sb_append_n(sb, (const char *)p, 1);
  }
  sb_append_n(sb, "\"", 1);
}

static size_t approx_tokens(size_t bytes) {
  size_t t = (bytes + 3) / 4;
  return t ? t : 1;
}

static void trim_inplace(char *s) {
  size_t len = strlen(s);
  while (len > 0 && isspace((unsigned char)s[len - 1])) s[--len] = '\0';
  size_t start = 0;
  while (s[start] && isspace((unsigned char)s[start])) start++;
  if (start > 0) memmove(s, s + start, len - start + 1);
}

static void lowercase_copy(const char *src, char *dst, size_t dst_cap) {
  size_t i = 0;
  for (; src[i] && i + 1 < dst_cap; ++i) {
    dst[i] = (char)tolower((unsigned char)src[i]);
  }
  dst[i] = '\0';
}

/* Slug for section IDs and file anchors (alnum runs joined by single '-'). */
static void slugify(const char *src, char *dst, size_t dst_cap) {
  size_t out = 0;
  bool prev_dash = true;
  for (const unsigned char *p = (const unsigned char *)src; *p && out + 1 < dst_cap; ++p) {
    if (*p == '`') continue;
    if (isalnum(*p)) {
      dst[out++] = (char)tolower(*p);
      prev_dash = false;
    } else if (!prev_dash) {
      dst[out++] = '-';
      prev_dash = true;
    }
  }
  while (out > 0 && dst[out - 1] == '-') out--;
  if (out == 0 && dst_cap > 7) {
    strcpy(dst, "section");
  } else {
    dst[out] = '\0';
  }
}

/* GitHub-flavored heading anchor slug: lowercase, strip inline link URLs and
 * formatting, drop non-[a-z0-9 _-], replace each space 1-to-1 with '-'. */
static void gh_heading_slug(const char *heading, char *dst, size_t dst_cap) {
  char clean[MAX_STR_LEN];
  size_t ci = 0;
  for (size_t i = 0; heading[i] && ci + 1 < sizeof(clean); ) {
    if (heading[i] == '[') {
      /* Extract [text](url) -> text */
      const char *rb = strchr(heading + i + 1, ']');
      if (rb && rb[1] == '(') {
        const char *rp = strchr(rb + 2, ')');
        if (rp) {
          for (const char *q = heading + i + 1; q < rb && ci + 1 < sizeof(clean); ++q) {
            clean[ci++] = *q;
          }
          i = (size_t)(rp - heading) + 1;
          continue;
        }
      }
    }
    clean[ci++] = heading[i++];
  }
  clean[ci] = '\0';
  trim_inplace(clean);

  size_t out = 0;
  for (const unsigned char *p = (const unsigned char *)clean; *p && out + 1 < dst_cap; ++p) {
    unsigned char c = *p;
    if (isalnum(c)) {
      dst[out++] = (char)tolower(c);
    } else if (c == ' ') {
      dst[out++] = '-';
    } else if (c == '-' || c == '_') {
      dst[out++] = (char)c;
    }
    /* All other punctuation / backticks / pipes / UTF-8 em-dashes are stripped,
     * matching GitHub's github-slugger behavior. */
  }
  dst[out] = '\0';
}

/* Fence detection: returns fence char ('`' or '~') and run length, or 0 if not a fence. */
static char detect_fence(const char *line, size_t *out_len) {
  size_t i = 0;
  while (i < 3 && line[i] == ' ') i++;
  char c = line[i];
  if (c != '`' && c != '~') return 0;
  size_t run = 0;
  while (line[i + run] == c) run++;
  if (run < 3) return 0;
  if (out_len) *out_len = run;
  return c;
}

static bool is_fence_close(const char *line, char fence_ch, size_t open_len) {
  size_t i = 0;
  while (i < 3 && line[i] == ' ') i++;
  size_t run = 0;
  while (line[i + run] == fence_ch) run++;
  if (run < open_len) return false;
  i += run;
  while (line[i] == ' ' || line[i] == '\t' || line[i] == '\r') i++;
  return line[i] == '\0';
}

/* Data structures */
typedef struct {
  char id[MAX_ID_LEN];
  char title[MAX_STR_LEN];
  char tasks[MAX_STR_LEN];
  char tags[MAX_TAGS][MAX_TAG_LEN];
  size_t tag_count;
  size_t start_line; /* 1-based */
  size_t end_line;   /* 1-based inclusive */
  size_t tokens;
  char *body;
  bool has_explicit_meta;
} Section;

typedef struct {
  char path[MAX_PATH_LEN];
  char h1[MAX_STR_LEN];
  char category[64];
  char tasks[MAX_STR_LEN];
  char tags[MAX_TAGS][MAX_TAG_LEN];
  size_t tag_count;
  size_t bytes;
  size_t lines_count;
  size_t words_count;
  size_t tokens;
  bool is_private;
  bool has_meta;
  char *raw;
  char **lines;
  Section sections[MAX_SECTIONS_PER_DOC];
  size_t section_count;
  char slugs[MAX_HEADING_SLUGS][MAX_ID_LEN];
  size_t slug_count;
} Doc;

typedef struct {
  const char *key;
  const char *heading;
} CategorySpec;

static const CategorySpec PUBLIC_CATEGORIES[] = {
  {"overview", "Overview & positioning"},
  {"contracts", "Philosophy, architecture & binding contracts"},
  {"getting-started", "Getting started & setup"},
  {"concepts", "Runtime concepts & subsystems"},
  {"reference", "CLI & local API reference"},
  {"performance", "Footprint, memory, durability & testing evidence"},
  {"operations", "Channel safety, probing & project policies"},
};
static const size_t PUBLIC_CATEGORY_COUNT =
    sizeof(PUBLIC_CATEGORIES) / sizeof(PUBLIC_CATEGORIES[0]);

static const char *GENERATED_PATHS[] = {
  "docs/DOCS_INDEX.md",
  "docs/DOCS_SECTIONS_INDEX.md",
  "docs/index.md",
};

static const char *PUBLIC_ROOT_DOCS[] = {
  "README.md",
  "CONTRIBUTING.md",
  "SECURITY.md",
};

static const char *PRIVATE_ROOT_DOCS[] = {
  "AGENTS.md",
  "TODO.md",
  "DEVELOPMENT_PROCESS.md",
  "RELEASING.md",
  "RELEASES.md",
};

static const char *STRICT_SECTION_DOCS[] = {
  "docs/owner-decisions.md",
  "docs/PHILOSOPHY.md",
  "docs/architecture.md",
  "docs/concepts/actions.md",
  "docs/concepts/events-and-replay.md",
  "docs/concepts/floofclaw_floop.md",
  "docs/concepts/gateway-reactor.md",
  "docs/concepts/task-feature.md",
  "docs/getting-started/project-layout.md",
  "docs/getting-started/providers.md",
  "docs/reference/cli.md",
  "RELEASING.md",
};

typedef struct {
  const char *path;
  size_t max_lines;
  size_t max_words;
} ColdStartCap;

static const ColdStartCap COLD_START_CAPS[] = {
  {"AGENTS.md", 120, 1200},
  {"README.md", 240, 2000},
  {"TODO.md", 150, 1600},
  {"docs/PHILOSOPHY.md", 180, 1600},
  {"docs/architecture.md", 260, 2200},
};

static bool is_in_list(const char *s, const char *const *list, size_t n) {
  for (size_t i = 0; i < n; ++i) {
    if (strcmp(s, list[i]) == 0) return true;
  }
  return false;
}

static bool is_valid_category(const char *cat, bool is_private) {
  for (size_t i = 0; i < PUBLIC_CATEGORY_COUNT; ++i) {
    if (strcmp(cat, PUBLIC_CATEGORIES[i].key) == 0) return true;
  }
  if (is_private && (strcmp(cat, "operational") == 0 || strcmp(cat, "procedures") == 0)) {
    return true;
  }
  return false;
}

/* Parse key=value | key="value" metadata inside HTML comments. */
static bool parse_comment_meta(const char *line, const char *prefix,
                               char *f1_k, char *f1_v, size_t f1_cap,
                               char *f2_k, char *f2_v, size_t f2_cap,
                               char *f3_k, char *f3_v, size_t f3_cap) {
  char buf[MAX_STR_LEN * 2];
  size_t ln = strlen(line);
  if (ln >= sizeof(buf)) return false;
  memcpy(buf, line, ln + 1);
  trim_inplace(buf);

  size_t plen = strlen(prefix);
  if (strncmp(buf, prefix, plen) != 0) return false;
  size_t blen = strlen(buf);
  if (blen < plen + 3 || strcmp(buf + blen - 3, "-->") != 0) return false;
  buf[blen - 3] = '\0';
  char *body = buf + plen;
  trim_inplace(body);

  f1_v[0] = '\0';
  f2_v[0] = '\0';
  f3_v[0] = '\0';

  char *p = body;
  while (*p) {
    char *bar = strchr(p, '|');
    if (bar) *bar = '\0';
    char *eq = strchr(p, '=');
    if (eq) {
      *eq = '\0';
      char *k = p;
      char *v = eq + 1;
      trim_inplace(k);
      trim_inplace(v);
      size_t vlen = strlen(v);
      if (vlen >= 2 && v[0] == '"' && v[vlen - 1] == '"') {
        v[vlen - 1] = '\0';
        v++;
      }
      char kl[64];
      lowercase_copy(k, kl, sizeof(kl));
      if (strcmp(kl, f1_k) == 0) {
        if (strlen(v) >= f1_cap) return false;
        strcpy(f1_v, v);
      } else if (strcmp(kl, f2_k) == 0) {
        if (strlen(v) >= f2_cap) return false;
        strcpy(f2_v, v);
      } else if (strcmp(kl, f3_k) == 0) {
        if (strlen(v) >= f3_cap) return false;
        strcpy(f3_v, v);
      }
    }
    if (!bar) break;
    p = bar + 1;
  }
  return true;
}

static size_t parse_tags_csv(const char *csv, char out[MAX_TAGS][MAX_TAG_LEN]) {
  size_t count = 0;
  char buf[MAX_STR_LEN];
  if (strlen(csv) >= sizeof(buf)) die_cap("tags string length", sizeof(buf));
  strcpy(buf, csv);
  char *p = buf;
  while (*p) {
    char *comma = strchr(p, ',');
    if (comma) *comma = '\0';
    trim_inplace(p);
    if (*p) {
      if (count >= MAX_TAGS) die_cap("tags per doc/section", MAX_TAGS);
      lowercase_copy(p, out[count], MAX_TAG_LEN);
      count++;
    }
    if (!comma) break;
    p = comma + 1;
  }
  return count;
}

static char *read_file_bounded(const char *full_path, size_t *out_bytes) {
  struct stat st;
  if (stat(full_path, &st) != 0 || !S_ISREG(st.st_mode)) return NULL;
  if ((size_t)st.st_size > MAX_DOC_BYTES) {
    fprintf(stderr, "docs-index: FAIL: %s (%lld bytes) exceeds MAX_DOC_BYTES (%d)\n",
            full_path, (long long)st.st_size, MAX_DOC_BYTES);
    exit(1);
  }
  FILE *fp = fopen(full_path, "rb");
  if (!fp) return NULL;
  size_t sz = (size_t)st.st_size;
  char *buf = xmalloc(sz + 1);
  size_t got = sz > 0 ? fread(buf, 1, sz, fp) : 0;
  fclose(fp);
  if (got != sz) {
    free(buf);
    return NULL;
  }
  buf[sz] = '\0';
  if (out_bytes) *out_bytes = sz;
  return buf;
}

static size_t count_words(const char *text) {
  size_t words = 0;
  bool in_word = false;
  for (const unsigned char *p = (const unsigned char *)text; *p; ++p) {
    if (isspace(*p)) {
      in_word = false;
    } else if (!in_word) {
      in_word = true;
      words++;
    }
  }
  return words;
}

/* Recursively collect Markdown files under docs/ relative to repo root. */
typedef struct {
  char paths[MAX_DOCS][MAX_PATH_LEN];
  bool is_private[MAX_DOCS];
  size_t count;
} PathList;

static void collect_md_dir(const char *repo, const char *rel_dir, PathList *pl) {
  char full_dir[PATH_MAX];
  int n = snprintf(full_dir, sizeof(full_dir), "%s/%s", repo, rel_dir);
  if (n < 0 || (size_t)n >= sizeof(full_dir)) die_cap("directory path", sizeof(full_dir));
  DIR *d = opendir(full_dir);
  if (!d) return;

  char names[256][256];
  size_t ncount = 0;
  struct dirent *ent;
  while ((ent = readdir(d)) != NULL) {
    if (ent->d_name[0] == '.') continue;
    if (ncount >= 256) {
      closedir(d);
      die_cap("entries per directory", 256);
    }
    snprintf(names[ncount], sizeof(names[ncount]), "%s", ent->d_name);
    ncount++;
  }
  closedir(d);

  /* Sort entries deterministically (ASCII). */
  for (size_t i = 0; i < ncount; ++i) {
    for (size_t j = i + 1; j < ncount; ++j) {
      if (strcmp(names[i], names[j]) > 0) {
        char tmp[256];
        memcpy(tmp, names[i], sizeof(tmp));
        memcpy(names[i], names[j], sizeof(tmp));
        memcpy(names[j], tmp, sizeof(tmp));
      }
    }
  }

  for (size_t i = 0; i < ncount; ++i) {
    char rel[MAX_PATH_LEN];
    int rn = snprintf(rel, sizeof(rel), "%s/%s", rel_dir, names[i]);
    if (rn < 0 || (size_t)rn >= sizeof(rel)) die_cap("relative path", sizeof(rel));
    char full[PATH_MAX];
    snprintf(full, sizeof(full), "%s/%s", repo, rel);
    struct stat st;
    if (stat(full, &st) != 0) continue;
    if (S_ISDIR(st.st_mode)) {
      collect_md_dir(repo, rel, pl);
    } else if (S_ISREG(st.st_mode)) {
      size_t rlen = strlen(rel);
      if (rlen > 3 && strcmp(rel + rlen - 3, ".md") == 0) {
        if (is_in_list(rel, GENERATED_PATHS, sizeof(GENERATED_PATHS) / sizeof(GENERATED_PATHS[0]))) {
          continue;
        }
        if (pl->count >= MAX_DOCS) die_cap("MAX_DOCS", MAX_DOCS);
        strcpy(pl->paths[pl->count], rel);
        pl->is_private[pl->count] = false;
        pl->count++;
      }
    }
  }
}

static void discover_docs(const char *repo, PathList *pl) {
  pl->count = 0;
  for (size_t i = 0; i < sizeof(PUBLIC_ROOT_DOCS) / sizeof(PUBLIC_ROOT_DOCS[0]); ++i) {
    char full[PATH_MAX];
    snprintf(full, sizeof(full), "%s/%s", repo, PUBLIC_ROOT_DOCS[i]);
    struct stat st;
    if (stat(full, &st) == 0 && S_ISREG(st.st_mode)) {
      if (pl->count >= MAX_DOCS) die_cap("MAX_DOCS", MAX_DOCS);
      strcpy(pl->paths[pl->count], PUBLIC_ROOT_DOCS[i]);
      pl->is_private[pl->count] = false;
      pl->count++;
    }
  }
  for (size_t i = 0; i < sizeof(PRIVATE_ROOT_DOCS) / sizeof(PRIVATE_ROOT_DOCS[0]); ++i) {
    char full[PATH_MAX];
    snprintf(full, sizeof(full), "%s/%s", repo, PRIVATE_ROOT_DOCS[i]);
    struct stat st;
    if (stat(full, &st) == 0 && S_ISREG(st.st_mode)) {
      if (pl->count >= MAX_DOCS) die_cap("MAX_DOCS", MAX_DOCS);
      strcpy(pl->paths[pl->count], PRIVATE_ROOT_DOCS[i]);
      pl->is_private[pl->count] = true;
      pl->count++;
    }
  }
  collect_md_dir(repo, "docs", pl);
}

static char *join_lines_range(char **lines, size_t start, size_t end, int skip_idx) {
  StrBuf sb;
  sb_init(&sb);
  for (size_t i = start; i <= end; ++i) {
    if ((int)i == skip_idx) continue;
    if (sb.len > 0) sb_append_n(&sb, "\n", 1);
    sb_append(&sb, lines[i]);
  }
  return sb.data;
}

static bool has_pandoc_brace_id(const char *heading) {
  const char *p = strstr(heading, "{#");
  if (!p) return false;
  return strchr(p + 2, '}') != NULL;
}

static void record_heading_slug(Doc *d, const char *heading_text) {
  char base[MAX_ID_LEN];
  gh_heading_slug(heading_text, base, sizeof(base));
  if (!base[0]) return;
  char cand[MAX_ID_LEN];
  strcpy(cand, base);
  int suffix = 1;
  while (true) {
    bool dup = false;
    for (size_t i = 0; i < d->slug_count; ++i) {
      if (strcmp(d->slugs[i], cand) == 0) {
        dup = true;
        break;
      }
    }
    if (!dup) break;
    snprintf(cand, sizeof(cand), "%s-%d", base, suffix++);
  }
  if (d->slug_count >= MAX_HEADING_SLUGS) die_cap("headings per doc", MAX_HEADING_SLUGS);
  strcpy(d->slugs[d->slug_count++], cand);
}

static bool section_id_exists(const Doc *d, const char *id) {
  for (size_t i = 0; i < d->section_count; ++i) {
    if (strcmp(d->sections[i].id, id) == 0) return true;
  }
  return false;
}

static void add_doc_error(int *errors, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  fprintf(stderr, "docs-index: FAIL: ");
  vfprintf(stderr, fmt, ap);
  fprintf(stderr, "\n");
  va_end(ap);
  (*errors)++;
}

static void load_corpus(const char *repo, Doc **out_docs, size_t *out_count,
                        bool strict, int *out_errors) {
  PathList pl;
  discover_docs(repo, &pl);
  Doc *docs = xcalloc(pl.count ? pl.count : 1, sizeof(Doc));
  int errors = 0;

  for (size_t di = 0; di < pl.count; ++di) {
    Doc *d = &docs[di];
    strcpy(d->path, pl.paths[di]);
    d->is_private = pl.is_private[di];

    char full[PATH_MAX];
    snprintf(full, sizeof(full), "%s/%s", repo, d->path);
    d->raw = read_file_bounded(full, &d->bytes);
    if (!d->raw) {
      add_doc_error(&errors, "%s: failed to read file", d->path);
      continue;
    }
    d->tokens = approx_tokens(d->bytes);
    d->words_count = count_words(d->raw);

    /* Split lines (copy buffer so raw remains intact if needed). */
    char *copy = xstrdup(d->raw);
    d->lines = xcalloc(MAX_LINES_PER_DOC, sizeof(char *));
    size_t lc = 0;
    char *p = copy;
    while (*p) {
      if (lc >= MAX_LINES_PER_DOC) die_cap("MAX_LINES_PER_DOC", MAX_LINES_PER_DOC);
      char *nl = strchr(p, '\n');
      if (nl) {
        *nl = '\0';
        if (nl > p && nl[-1] == '\r') nl[-1] = '\0';
        d->lines[lc++] = xstrdup(p);
        p = nl + 1;
      } else {
        size_t rem = strlen(p);
        if (rem > 0 && p[rem - 1] == '\r') p[rem - 1] = '\0';
        d->lines[lc++] = xstrdup(p);
        break;
      }
    }
    free(copy);
    d->lines_count = lc;

    /* Find H1 and all heading slugs (outside fenced blocks). */
    int h1_idx = -1;
    size_t h2_idxs[MAX_SECTIONS_PER_DOC];
    size_t h2_count = 0;
    char fence_ch = 0;
    size_t fence_len = 0;

    for (size_t i = 0; i < lc; ++i) {
      const char *ln = d->lines[i];
      if (!fence_ch) {
        size_t fl = 0;
        char fc = detect_fence(ln, &fl);
        if (fc) {
          fence_ch = fc;
          fence_len = fl;
          continue;
        }
      } else {
        if (is_fence_close(ln, fence_ch, fence_len)) {
          fence_ch = 0;
          fence_len = 0;
        }
        continue;
      }

      /* Count ATX heading level 1..6 */
      size_t hashes = 0;
      while (ln[hashes] == '#' && hashes < 7) hashes++;
      if (hashes >= 1 && hashes <= 6 && ln[hashes] == ' ') {
        const char *htext = ln + hashes + 1;
        while (*htext == ' ') htext++;
        if (strict && has_pandoc_brace_id(htext)) {
          add_doc_error(&errors, "%s:L%zu Pandoc {#id} brace syntax is forbidden; use HTML <!-- ai: ... -->",
                        d->path, i + 1);
        }
        record_heading_slug(d, htext);
        if (hashes == 1 && h1_idx < 0) {
          h1_idx = (int)i;
          snprintf(d->h1, sizeof(d->h1), "%s", htext);
          trim_inplace(d->h1);
        } else if (hashes == 2) {
          if (h2_count >= MAX_SECTIONS_PER_DOC) die_cap("H2 sections per doc", MAX_SECTIONS_PER_DOC);
          h2_idxs[h2_count++] = i;
        }
      }
    }

    if (h1_idx < 0) {
      /* Fallback title for hero-first README.md */
      if (strcmp(d->path, "README.md") == 0) {
        strcpy(d->h1, "FloofClaw README");
      } else {
        const char *bn = strrchr(d->path, '/');
        snprintf(d->h1, sizeof(d->h1), "%s", bn ? bn + 1 : d->path);
      }
    }

    /* Parse <!-- ai-doc: ... --> immediately after H1, or on line 0 if no H1 before HTML hero. */
    char cat[64] = "", tasks[MAX_STR_LEN] = "", tags_raw[MAX_STR_LEN] = "";
    bool found_meta = false;
    if (h1_idx >= 0 && (size_t)(h1_idx + 1) < lc) {
      found_meta = parse_comment_meta(d->lines[h1_idx + 1], "<!-- ai-doc:",
                                      "category", cat, sizeof(cat),
                                      "tasks", tasks, sizeof(tasks),
                                      "tags", tags_raw, sizeof(tags_raw));
    }
    if (!found_meta && lc > 0) {
      found_meta = parse_comment_meta(d->lines[0], "<!-- ai-doc:",
                                      "category", cat, sizeof(cat),
                                      "tasks", tasks, sizeof(tasks),
                                      "tags", tags_raw, sizeof(tags_raw));
    }

    if (found_meta) {
      d->has_meta = true;
      lowercase_copy(cat, d->category, sizeof(d->category));
      snprintf(d->tasks, sizeof(d->tasks), "%s", tasks);
      d->tag_count = parse_tags_csv(tags_raw, d->tags);
      if (strict) {
        if (!d->category[0] || !d->tasks[0] || d->tag_count == 0) {
          add_doc_error(&errors, "%s: incomplete <!-- ai-doc: ... --> (need category, tasks, tags)", d->path);
        } else if (!is_valid_category(d->category, d->is_private)) {
          add_doc_error(&errors, "%s: unknown category '%s'", d->path, d->category);
        }
      }
    } else {
      if (strict) {
        add_doc_error(&errors, "%s: missing <!-- ai-doc: category=... | tasks=\"...\" | tags=\"...\" --> after H1 (or line 1)", d->path);
      }
      strcpy(d->category, d->is_private ? "operational" : "overview");
      snprintf(d->tasks, sizeof(d->tasks), "%s", d->h1);
      slugify(d->h1, d->tags[0], MAX_TAG_LEN);
      d->tag_count = 1;
    }

    /* Parse ## sections + auto-subslice (>3000 tokens with >=2 ### headings). */
    bool need_strict_sections =
        (d->bytes >= LARGE_SECTION_THRESHOLD_BYTES) ||
        is_in_list(d->path, STRICT_SECTION_DOCS,
                   sizeof(STRICT_SECTION_DOCS) / sizeof(STRICT_SECTION_DOCS[0]));

    for (size_t hi = 0; hi < h2_count; ++hi) {
      size_t start = h2_idxs[hi];
      size_t end = (hi + 1 < h2_count) ? (h2_idxs[hi + 1] - 1) : (lc - 1);
      while (end > start && d->lines[end][0] == '\0') end--;

      const char *title = d->lines[start] + 3;
      while (*title == ' ') title++;

      char sid[MAX_ID_LEN] = "", stasks[MAX_STR_LEN] = "", stags_raw[MAX_STR_LEN] = "";
      int meta_idx = -1;
      bool has_smeta = false;
      if (start + 1 <= end) {
        has_smeta = parse_comment_meta(d->lines[start + 1], "<!-- ai:",
                                       "id", sid, sizeof(sid),
                                       "tasks", stasks, sizeof(stasks),
                                       "tags", stags_raw, sizeof(stags_raw));
        if (has_smeta) meta_idx = (int)(start + 1);
      }

      if (strict && need_strict_sections && !has_smeta) {
        add_doc_error(&errors, "%s:L%zu heading '%s' missing <!-- ai: id=... | tasks=\"...\" | tags=\"...\" -->",
                      d->path, start + 1, title);
      }

      char parsed_tags[MAX_TAGS][MAX_TAG_LEN];
      size_t parsed_tag_count = 0;
      if (has_smeta) {
        char low_id[MAX_ID_LEN];
        lowercase_copy(sid, low_id, sizeof(low_id));
        strcpy(sid, low_id);
        parsed_tag_count = parse_tags_csv(stags_raw, parsed_tags);
        if (strict && (!sid[0] || !stasks[0] || parsed_tag_count == 0)) {
          add_doc_error(&errors, "%s:L%zu incomplete <!-- ai: ... --> (need id, tasks, tags)",
                        d->path, start + 1);
        }
      }
      if (!sid[0]) {
        char base[MAX_ID_LEN];
        slugify(title, base, sizeof(base));
        strcpy(sid, base);
        int dup_n = 2;
        while (section_id_exists(d, sid)) {
          snprintf(sid, sizeof(sid), "%s-%d", base, dup_n++);
        }
      } else if (strict && section_id_exists(d, sid)) {
        add_doc_error(&errors, "%s:L%zu duplicate section id '%s'", d->path, start + 1, sid);
      }
      if (!stasks[0]) snprintf(stasks, sizeof(stasks), "%s", title);

      char *body = join_lines_range(d->lines, start, end, meta_idx);
      size_t stok = approx_tokens(strlen(body));

      /* Check auto-subslice for oversized sections (>3000 tokens with >=2 ### headings). */
      size_t h3_idxs[64];
      size_t h3_count = 0;
      if (stok > AUTO_SUBSLICE_TOKENS) {
        char sf = 0;
        size_t sfl = 0;
        for (size_t j = start + 1; j <= end; ++j) {
          if (!sf) {
            size_t fl = 0;
            char fc = detect_fence(d->lines[j], &fl);
            if (fc) { sf = fc; sfl = fl; continue; }
          } else {
            if (is_fence_close(d->lines[j], sf, sfl)) { sf = 0; sfl = 0; }
            continue;
          }
          if (strncmp(d->lines[j], "### ", 4) == 0 && h3_count < 64) {
            h3_idxs[h3_count++] = j;
          }
        }
      }

      if (h3_count >= 2) {
        free(body);
        size_t intro_end = h3_idxs[0] - 1;
        while (intro_end > start && d->lines[intro_end][0] == '\0') intro_end--;
        size_t min_content_line = start + (meta_idx >= 0 ? 1 : 0);
        if (intro_end > min_content_line) {
          if (d->section_count >= MAX_SECTIONS_PER_DOC) die_cap("MAX_SECTIONS_PER_DOC", MAX_SECTIONS_PER_DOC);
          Section *sec = &d->sections[d->section_count++];
          snprintf(sec->id, sizeof(sec->id), "%s", sid);
          snprintf(sec->title, sizeof(sec->title), "%s", title);
          snprintf(sec->tasks, sizeof(sec->tasks), "%s", stasks);
          sec->tag_count = parsed_tag_count;
          memcpy(sec->tags, parsed_tags, sizeof(sec->tags));
          sec->start_line = start + 1;
          sec->end_line = intro_end + 1;
          sec->body = join_lines_range(d->lines, start, intro_end, meta_idx);
          sec->tokens = approx_tokens(strlen(sec->body));
          sec->has_explicit_meta = has_smeta;
        }
        for (size_t k = 0; k < h3_count; ++k) {
          size_t hs = h3_idxs[k];
          size_t he = (k + 1 < h3_count) ? (h3_idxs[k + 1] - 1) : end;
          while (he > hs && d->lines[he][0] == '\0') he--;
          const char *h3t = d->lines[hs] + 4;
          while (*h3t == ' ') h3t++;
          char h3slug[MAX_ID_LEN];
          slugify(h3t, h3slug, sizeof(h3slug));
          if (d->section_count >= MAX_SECTIONS_PER_DOC) die_cap("MAX_SECTIONS_PER_DOC", MAX_SECTIONS_PER_DOC);
          Section *sec = &d->sections[d->section_count++];
          snprintf(sec->id, sizeof(sec->id), "%s/%s", sid, h3slug);
          if (section_id_exists(d, sec->id)) {
            /* Note: sec is already counted; check earlier entries. */
            bool dup = false;
            for (size_t m = 0; m + 1 < d->section_count; ++m) {
              if (strcmp(d->sections[m].id, sec->id) == 0) { dup = true; break; }
            }
            if (dup) snprintf(sec->id, sizeof(sec->id), "%s/%s-%zu", sid, h3slug, k + 1);
          }
          snprintf(sec->title, sizeof(sec->title), "%s / %s", title, h3t);
          snprintf(sec->tasks, sizeof(sec->tasks), "%s", h3t);
          sec->tag_count = parsed_tag_count;
          memcpy(sec->tags, parsed_tags, sizeof(sec->tags));
          sec->start_line = hs + 1;
          sec->end_line = he + 1;
          sec->body = join_lines_range(d->lines, hs, he, -1);
          sec->tokens = approx_tokens(strlen(sec->body));
          sec->has_explicit_meta = false;
        }
      } else {
        if (d->section_count >= MAX_SECTIONS_PER_DOC) die_cap("MAX_SECTIONS_PER_DOC", MAX_SECTIONS_PER_DOC);
        Section *sec = &d->sections[d->section_count++];
        snprintf(sec->id, sizeof(sec->id), "%s", sid);
        snprintf(sec->title, sizeof(sec->title), "%s", title);
        snprintf(sec->tasks, sizeof(sec->tasks), "%s", stasks);
        sec->tag_count = parsed_tag_count;
        memcpy(sec->tags, parsed_tags, sizeof(sec->tags));
        sec->start_line = start + 1;
        sec->end_line = end + 1;
        sec->body = body;
        sec->tokens = stok;
        sec->has_explicit_meta = has_smeta;
      }
    }
  }

  *out_docs = docs;
  *out_count = pl.count;
  if (out_errors) *out_errors = errors;
}

static void free_corpus(Doc *docs, size_t count) {
  for (size_t i = 0; i < count; ++i) {
    free(docs[i].raw);
    for (size_t j = 0; j < docs[i].lines_count; ++j) free(docs[i].lines[j]);
    free(docs[i].lines);
    for (size_t s = 0; s < docs[i].section_count; ++s) free(docs[i].sections[s].body);
  }
  free(docs);
}

/* Path normalization for relative links (resolves '.' and '..'). */
static bool normalize_rel_path(const char *from_doc, const char *link_path,
                               char *out, size_t out_cap) {
  char joined[MAX_PATH_LEN * 2];
  const char *slash = strrchr(from_doc, '/');
  if (slash) {
    size_t dlen = (size_t)(slash - from_doc);
    if (dlen + 1 + strlen(link_path) >= sizeof(joined)) return false;
    memcpy(joined, from_doc, dlen);
    joined[dlen] = '/';
    strcpy(joined + dlen + 1, link_path);
  } else {
    if (strlen(link_path) >= sizeof(joined)) return false;
    strcpy(joined, link_path);
  }

  const char *segs[64];
  size_t sc = 0;
  char *p = joined;
  while (*p) {
    char *s = strchr(p, '/');
    if (s) *s = '\0';
    if (strcmp(p, "") == 0 || strcmp(p, ".") == 0) {
      /* skip */
    } else if (strcmp(p, "..") == 0) {
      if (sc == 0) return false; /* escaped above repo root */
      sc--;
    } else {
      if (sc >= 64) return false;
      segs[sc++] = p;
    }
    if (!s) break;
    p = s + 1;
  }

  out[0] = '\0';
  size_t pos = 0;
  for (size_t i = 0; i < sc; ++i) {
    size_t sl = strlen(segs[i]);
    if (pos + sl + 2 > out_cap) return false;
    if (i > 0) out[pos++] = '/';
    memcpy(out + pos, segs[i], sl);
    pos += sl;
  }
  out[pos] = '\0';
  return true;
}

static bool has_slug_in_file(const char *repo, const char *rel_target,
                             const Doc *docs, size_t doc_count,
                             const char *anchor) {
  char want[MAX_ID_LEN];
  lowercase_copy(anchor, want, sizeof(want));

  for (size_t i = 0; i < doc_count; ++i) {
    if (strcmp(docs[i].path, rel_target) == 0) {
      for (size_t k = 0; k < docs[i].slug_count; ++k) {
        if (strcmp(docs[i].slugs[k], want) == 0) return true;
      }
      return false;
    }
  }

  /* Target .md is outside active corpus (e.g. CHANGELOG.md): parse headings on the fly. */
  char full[PATH_MAX];
  snprintf(full, sizeof(full), "%s/%s", repo, rel_target);
  size_t sz = 0;
  char *raw = read_file_bounded(full, &sz);
  if (!raw) return false;

  Doc tmp;
  memset(&tmp, 0, sizeof(tmp));
  char fence_ch = 0;
  size_t fence_len = 0;
  char *p = raw;
  while (*p) {
    char *nl = strchr(p, '\n');
    if (nl) {
      *nl = '\0';
      if (nl > p && nl[-1] == '\r') nl[-1] = '\0';
    }
    if (!fence_ch) {
      size_t fl = 0;
      char fc = detect_fence(p, &fl);
      if (fc) { fence_ch = fc; fence_len = fl; }
      else {
        size_t h = 0;
        while (p[h] == '#' && h < 7) h++;
        if (h >= 1 && h <= 6 && p[h] == ' ') {
          const char *ht = p + h + 1;
          while (*ht == ' ') ht++;
          record_heading_slug(&tmp, ht);
        }
      }
    } else if (is_fence_close(p, fence_ch, fence_len)) {
      fence_ch = 0;
      fence_len = 0;
    }
    if (!nl) break;
    p = nl + 1;
  }
  free(raw);

  for (size_t k = 0; k < tmp.slug_count; ++k) {
    if (strcmp(tmp.slugs[k], want) == 0) return true;
  }
  return false;
}

static int check_links_and_caps(const char *repo, const Doc *docs, size_t count) {
  int errors = 0;

  /* 1. Cold-start caps */
  for (size_t ci = 0; ci < sizeof(COLD_START_CAPS) / sizeof(COLD_START_CAPS[0]); ++ci) {
    const ColdStartCap *cap = &COLD_START_CAPS[ci];
    for (size_t di = 0; di < count; ++di) {
      if (strcmp(docs[di].path, cap->path) != 0) continue;
      if (docs[di].lines_count > cap->max_lines) {
        add_doc_error(&errors, "%s: cold-start cap exceeded (%zu lines > %zu max)",
                      docs[di].path, docs[di].lines_count, cap->max_lines);
      }
      if (docs[di].words_count > cap->max_words) {
        add_doc_error(&errors, "%s: cold-start cap exceeded (%zu words > %zu max)",
                      docs[di].path, docs[di].words_count, cap->max_words);
      }
    }
  }

  /* 2. Markdown links and heading anchors across every active doc */
  for (size_t di = 0; di < count; ++di) {
    const Doc *d = &docs[di];
    char fence_ch = 0;
    size_t fence_len = 0;
    for (size_t li = 0; li < d->lines_count; ++li) {
      const char *ln = d->lines[li];
      if (!fence_ch) {
        size_t fl = 0;
        char fc = detect_fence(ln, &fl);
        if (fc) { fence_ch = fc; fence_len = fl; continue; }
      } else {
        if (is_fence_close(ln, fence_ch, fence_len)) { fence_ch = 0; fence_len = 0; }
        continue;
      }

      bool in_code = false;
      for (size_t i = 0; ln[i]; ++i) {
        if (ln[i] == '`') {
          in_code = !in_code;
          continue;
        }
        if (in_code) continue;
        if (ln[i] == ']' && ln[i + 1] == '(') {
          size_t start = i + 2;
          int depth = 1;
          size_t j = start;
          while (ln[j] && depth > 0) {
            if (ln[j] == '(') depth++;
            else if (ln[j] == ')') depth--;
            if (depth > 0) j++;
          }
          if (depth != 0) continue;
          size_t tlen = j - start;
          if (tlen == 0 || tlen >= MAX_PATH_LEN) { i = j; continue; }
          char target[MAX_PATH_LEN];
          memcpy(target, ln + start, tlen);
          target[tlen] = '\0';
          trim_inplace(target);
          /* Drop optional link title after whitespace */
          char *sp = strpbrk(target, " \t");
          if (sp) *sp = '\0';
          if (target[0] == '<' && target[strlen(target) - 1] == '>') {
            target[strlen(target) - 1] = '\0';
            memmove(target, target + 1, strlen(target));
          }
          if (!target[0]) { i = j; continue; }
          if (strncmp(target, "http://", 7) == 0 ||
              strncmp(target, "https://", 8) == 0 ||
              strncmp(target, "mailto:", 7) == 0 ||
              strncmp(target, "app://", 6) == 0 ||
              strncmp(target, "data:", 5) == 0) {
            i = j;
            continue;
          }
          if (target[0] == '/') {
            add_doc_error(&errors, "%s:L%zu absolute link '%s' is forbidden",
                          d->path, li + 1, target);
            i = j;
            continue;
          }

          char *hash = strchr(target, '#');
          char anchor[MAX_ID_LEN] = "";
          if (hash) {
            *hash = '\0';
            snprintf(anchor, sizeof(anchor), "%s", hash + 1);
          }
          char *qmark = strchr(target, '?');
          if (qmark) *qmark = '\0';

          char resolved[MAX_PATH_LEN];
          if (!target[0]) {
            /* Same-file anchor #foo */
            strcpy(resolved, d->path);
          } else {
            if (!normalize_rel_path(d->path, target, resolved, sizeof(resolved))) {
              add_doc_error(&errors, "%s:L%zu invalid relative link '%s'",
                            d->path, li + 1, target);
              i = j;
              continue;
            }
            char full[PATH_MAX];
            snprintf(full, sizeof(full), "%s/%s", repo, resolved);
            struct stat st;
            if (stat(full, &st) != 0) {
              add_doc_error(&errors, "%s:L%zu broken link '%s' (resolved '%s')",
                            d->path, li + 1, target, resolved);
              i = j;
              continue;
            }
          }

          if (anchor[0]) {
            size_t rlen = strlen(resolved);
            if (rlen > 3 && strcmp(resolved + rlen - 3, ".md") == 0) {
              /* Allow GitHub line-range anchors like L10-L20 */
              bool is_line_anchor = (anchor[0] == 'L' && isdigit((unsigned char)anchor[1]));
              if (!is_line_anchor && !has_slug_in_file(repo, resolved, docs, count, anchor)) {
                add_doc_error(&errors, "%s:L%zu broken anchor '#%s' in '%s'",
                              d->path, li + 1, anchor, resolved);
              }
            }
          }
          i = j;
        }
      }
    }
  }
  return errors;
}

static void rel_from_docs(const char *path, char *out, size_t out_cap) {
  if (strncmp(path, "docs/", 5) == 0) {
    snprintf(out, out_cap, "%s", path + 5);
  } else {
    snprintf(out, out_cap, "../%s", path);
  }
}

static bool is_sectioned_doc(const Doc *d) {
  if (d->is_private || d->section_count == 0) return false;
  if (d->bytes >= LARGE_SECTION_THRESHOLD_BYTES) return true;
  return is_in_list(d->path, STRICT_SECTION_DOCS,
                    sizeof(STRICT_SECTION_DOCS) / sizeof(STRICT_SECTION_DOCS[0]));
}

static char *render_docs_index(const Doc *docs, size_t count) {
  size_t pub_files = 0, pub_lines = 0, pub_tokens = 0, sec_docs = 0;
  for (size_t i = 0; i < count; ++i) {
    if (docs[i].is_private) continue;
    pub_files++;
    pub_lines += docs[i].lines_count;
    pub_tokens += docs[i].tokens;
    if (is_sectioned_doc(&docs[i])) sec_docs++;
  }

  StrBuf sb;
  sb_init(&sb);
  sb_append(&sb, "# FloofClaw Documentation — AI Index\n\n");
  sb_printf(&sb,
            "Generated from %zu active public docs (%zu lines, ~%zu tokens). "
            "Load only the doc or exact `[Lstart–Lend]` slice needed for your task.\n\n",
            pub_files, pub_lines, pub_tokens);

  sb_append(&sb, "## Always-true rules\n\n");
  sb_append(&sb, "- The kernel is a walker, not a judge ([PHILOSOPHY.md](PHILOSOPHY.md)). Put rules in the narrowest owner.\n");
  sb_append(&sb, "- `event_log.jsonl` is behavioral truth; `state.json` and durable stores are reducer-owned projections applied at append time.\n");
  sb_append(&sb, "- Outside-world actions with a durable start and no provable terminal result block as `ambiguous_completion`; never blind-replay.\n");
  sb_append(&sb, "- Public CLI commands default to `-a` (compact JSON/JSONL on stdout; diagnostics on stderr); `-h` is human terminal output.\n");
  sb_append(&sb, "- Discord is the human channel; automated deployed-bot probes run only on an authorized IRC test deployment ([discord_and_irc.md](discord_and_irc.md)).\n");
  sb_append(&sb, "- Check [owner-decisions.md](owner-decisions.md) before changing stack, release, channel, CLI, or durability contracts.\n");
  sb_append(&sb, "- For exact `##` line ranges of multi-section contracts, use [DOCS_SECTIONS_INDEX.md](DOCS_SECTIONS_INDEX.md).\n\n");

  sb_append(&sb, "## Fast local retrieval (deterministic, zero dependencies)\n\n");
  sb_append(&sb, "```sh\n");
  sb_append(&sb, "bash scripts/docs-index.sh --search \"ambiguous_completion recovery\"\n");
  sb_append(&sb, "bash scripts/docs-index.sh --search \"managed_operation\" --show\n");
  sb_append(&sb, "bash scripts/docs-index.sh --toc docs/concepts/actions.md\n");
  sb_append(&sb, "bash scripts/docs-index.sh --section docs/owner-decisions.md#decisions-channels\n");
  sb_append(&sb, "```\n\n");
  sb_printf(&sb,
            "Multi-section contracts and large docs (%zu files) have exact section line links in "
            "[`DOCS_SECTIONS_INDEX.md`](DOCS_SECTIONS_INDEX.md) (marked `§` below).\n\n",
            sec_docs);

  for (size_t ci = 0; ci < PUBLIC_CATEGORY_COUNT; ++ci) {
    const CategorySpec *cs = &PUBLIC_CATEGORIES[ci];
    bool any = false;
    for (size_t i = 0; i < count; ++i) {
      if (!docs[i].is_private && strcmp(docs[i].category, cs->key) == 0) { any = true; break; }
    }
    if (!any) continue;

    sb_printf(&sb, "## %s\n\n", cs->heading);
    sb_append(&sb, "| Document | Lines | ~Tok | Use when… | Tags |\n");
    sb_append(&sb, "| --- | ---: | ---: | --- | --- |\n");
    for (size_t i = 0; i < count; ++i) {
      const Doc *d = &docs[i];
      if (d->is_private || strcmp(d->category, cs->key) != 0) continue;
      char rel[MAX_PATH_LEN];
      rel_from_docs(d->path, rel, sizeof(rel));
      const char *short_name = (strncmp(d->path, "docs/", 5) == 0) ? d->path + 5 : d->path;
      sb_printf(&sb, "| [`%s`](%s)", short_name, rel);
      if (is_sectioned_doc(d)) {
        char anchor[MAX_ID_LEN];
        gh_heading_slug(d->path, anchor, sizeof(anchor));
        sb_printf(&sb, " [§](DOCS_SECTIONS_INDEX.md#%s)", anchor);
      }
      sb_printf(&sb, " | %zu | %zu | ", d->lines_count, d->tokens);
      sb_append_table_cell(&sb, d->tasks);
      sb_append(&sb, " | `");
      for (size_t t = 0; t < d->tag_count; ++t) {
        if (t > 0) sb_append(&sb, ", ");
        sb_append(&sb, d->tags[t]);
      }
      sb_append(&sb, "` |\n");
    }
    sb_append(&sb, "\n");
  }

  return sb.data;
}

static char *render_sections_index(const Doc *docs, size_t count) {
  size_t sec_docs = 0, total_secs = 0;
  for (size_t i = 0; i < count; ++i) {
    if (is_sectioned_doc(&docs[i])) {
      sec_docs++;
      total_secs += docs[i].section_count;
    }
  }

  StrBuf sb;
  sb_init(&sb);
  sb_append(&sb, "# FloofClaw Large Docs — Exact Section Line Index\n\n");
  sb_printf(&sb,
            "Generated from %zu multi-section docs (%zu sections). "
            "Read only the exact `[Lstart–Lend]` range you need, or run "
            "`bash scripts/docs-index.sh --section <path>#<id>`.\n\n",
            sec_docs, total_secs);

  for (size_t i = 0; i < count; ++i) {
    const Doc *d = &docs[i];
    if (!is_sectioned_doc(d)) continue;
    char rel[MAX_PATH_LEN];
    rel_from_docs(d->path, rel, sizeof(rel));
    sb_printf(&sb, "## %s\n\n", d->path);
    sb_printf(&sb, "%s — %zu lines (~%zu tok). [Full doc](%s).\n\n",
              d->h1, d->lines_count, d->tokens, rel);
    sb_append(&sb, "| Section | Lines | ~Tok | Use when… | Tags |\n");
    sb_append(&sb, "| --- | --- | ---: | --- | --- |\n");
    for (size_t si = 0; si < d->section_count; ++si) {
      const Section *s = &d->sections[si];
      sb_printf(&sb, "| `%s` | [L%zu–L%zu](%s#L%zu-L%zu) | %zu | ",
                s->id, s->start_line, s->end_line, rel, s->start_line, s->end_line, s->tokens);
      sb_append_table_cell(&sb, s->tasks);
      if (s->tag_count > 0) {
        sb_append(&sb, " | `");
        for (size_t t = 0; t < s->tag_count; ++t) {
          if (t > 0) sb_append(&sb, ", ");
          sb_append(&sb, s->tags[t]);
        }
        sb_append(&sb, "` |\n");
      } else {
        sb_append(&sb, " | — |\n");
      }
    }
    sb_append(&sb, "\n");
  }

  return sb.data;
}

static char *render_human_index(const Doc *docs, size_t count) {
  size_t doc_only = 0;
  for (size_t i = 0; i < count; ++i) {
    if (!docs[i].is_private && strncmp(docs[i].path, "docs/", 5) == 0) doc_only++;
  }

  StrBuf sb;
  sb_init(&sb);
  sb_append(&sb, "# Documentation Index\n\n");
  sb_append(&sb, "> **[PHILOSOPHY.md](PHILOSOPHY.md) is the canonical design contract.**\n\n");
  sb_printf(&sb,
            "Generated directory of all %zu documentation pages (verified by `make checks` via `scripts/docs-index.sh`). "
            "For AI task lookup and token budgets use [DOCS_INDEX.md](DOCS_INDEX.md); "
            "for exact section line ranges use [DOCS_SECTIONS_INDEX.md](DOCS_SECTIONS_INDEX.md).\n\n",
            doc_only);

  for (size_t ci = 0; ci < PUBLIC_CATEGORY_COUNT; ++ci) {
    const CategorySpec *cs = &PUBLIC_CATEGORIES[ci];
    bool any = false;
    for (size_t i = 0; i < count; ++i) {
      if (!docs[i].is_private && strncmp(docs[i].path, "docs/", 5) == 0 &&
          strcmp(docs[i].category, cs->key) == 0) {
        any = true;
        break;
      }
    }
    if (!any) continue;

    sb_printf(&sb, "## %s\n\n", cs->heading);
    sb_append(&sb, "| Page | Lines | Scope |\n");
    sb_append(&sb, "| --- | ---: | --- |\n");
    for (size_t i = 0; i < count; ++i) {
      const Doc *d = &docs[i];
      if (d->is_private || strncmp(d->path, "docs/", 5) != 0 ||
          strcmp(d->category, cs->key) != 0) continue;
      const char *rel = d->path + 5;
      sb_append(&sb, "| [");
      sb_append_table_cell(&sb, d->h1);
      sb_printf(&sb, "](%s) | %zu | ", rel, d->lines_count);
      sb_append_table_cell(&sb, d->tasks);
      sb_append(&sb, " |\n");
    }
    sb_append(&sb, "\n");
  }

  sb_append(&sb, "## Repository references\n\n");
  sb_append(&sb, "- [README](../README.md) — quickstart, footprint, and top-level map\n");
  sb_append(&sb, "- [Changelog](../CHANGELOG.md) — release changes, upgrade notes, and known limits\n");
  sb_append(&sb, "- [Contributing](../CONTRIBUTING.md) — contribution rules and test gates\n");
  sb_append(&sb, "- [Security](../SECURITY.md) — security reporting and secret-handling posture\n");

  return sb.data;
}

static int write_exact_file(const char *full_path, const char *content) {
  FILE *fp = fopen(full_path, "wb");
  if (!fp) {
    fprintf(stderr, "docs-index: FAIL: cannot write %s: %s\n", full_path, strerror(errno));
    return -1;
  }
  size_t len = strlen(content);
  if (len > 0 && fwrite(content, 1, len, fp) != len) {
    fclose(fp);
    fprintf(stderr, "docs-index: FAIL: short write on %s\n", full_path);
    return -1;
  }
  fclose(fp);
  return 0;
}

static int cmd_write_or_check(const char *repo, bool write_mode) {
  Doc *docs = NULL;
  size_t count = 0;
  int meta_errors = 0;
  load_corpus(repo, &docs, &count, true, &meta_errors);
  if (meta_errors > 0) {
    free_corpus(docs, count);
    return 1;
  }

  const char *rel_targets[3] = {
    "docs/DOCS_INDEX.md",
    "docs/DOCS_SECTIONS_INDEX.md",
    "docs/index.md",
  };
  char *rendered[3] = {
    render_docs_index(docs, count),
    render_sections_index(docs, count),
    render_human_index(docs, count),
  };

  int status = 0;
  if (write_mode) {
    for (int i = 0; i < 3; ++i) {
      char full[PATH_MAX];
      snprintf(full, sizeof(full), "%s/%s", repo, rel_targets[i]);
      if (write_exact_file(full, rendered[i]) != 0) {
        status = 1;
      } else {
        size_t bytes = strlen(rendered[i]);
        size_t lines = 0;
        for (const char *p = rendered[i]; *p; ++p) if (*p == '\n') lines++;
        printf("docs-index: wrote %s (%zu lines, %zu B, ~%zu tok)\n",
               rel_targets[i], lines, bytes, approx_tokens(bytes));
      }
      free(rendered[i]);
    }
    if (status == 0 && check_links_and_caps(repo, docs, count) > 0) {
      status = 1;
    }
    free_corpus(docs, count);
    return status;
  }

  if (check_links_and_caps(repo, docs, count) > 0) {
    status = 1;
  }

  for (int i = 0; i < 3; ++i) {
    char full[PATH_MAX];
    snprintf(full, sizeof(full), "%s/%s", repo, rel_targets[i]);
    size_t actual_sz = 0;
    char *actual = read_file_bounded(full, &actual_sz);
    if (!actual) {
      fprintf(stderr, "docs-index: FAIL: missing %s; run bash scripts/docs-index.sh --write\n",
              rel_targets[i]);
      status = 1;
    } else if (strcmp(actual, rendered[i]) != 0) {
      fprintf(stderr, "docs-index: FAIL: %s is out of sync; run bash scripts/docs-index.sh --write\n",
              rel_targets[i]);
      status = 1;
    }
    free(actual);
    free(rendered[i]);
  }

  if (status == 0) {
    printf("docs-index: PASS (%zu active docs checked, 3 generated indexes exact)\n", count);
  }

  free_corpus(docs, count);
  return status;
}

/* ==================== Whole-token search engine ==================== */

static const char *STOPWORDS[] = {
  "a", "an", "and", "are", "as", "at", "be", "by", "do", "for", "from",
  "how", "in", "into", "is", "it", "of", "on", "or", "that", "the",
  "this", "to", "use", "when", "with",
};

static bool is_stopword(const char *t) {
  for (size_t i = 0; i < sizeof(STOPWORDS) / sizeof(STOPWORDS[0]); ++i) {
    if (strcmp(t, STOPWORDS[i]) == 0) return true;
  }
  return false;
}

static bool ends_with(const char *s, const char *suf) {
  size_t sl = strlen(s), fl = strlen(suf);
  return sl >= fl && strcmp(s + sl - fl, suf) == 0;
}

static void normalize_token(const char *src, char *dst, size_t dst_cap) {
  lowercase_copy(src, dst, dst_cap);
  size_t len = strlen(dst);
  if (len > 5 && ends_with(dst, "ing") && !ends_with(dst, "thing") && !ends_with(dst, "string")) {
    dst[len - 3] = '\0';
  } else if (len > 4 && ends_with(dst, "ies")) {
    dst[len - 3] = 'y';
    dst[len - 2] = '\0';
  } else if (len > 4 && ends_with(dst, "es") && strchr("sxzho", dst[len - 3])) {
    dst[len - 2] = '\0';
  } else if (len > 3 && dst[len - 1] == 's' && !ends_with(dst, "ss") &&
             !ends_with(dst, "us") && !ends_with(dst, "is")) {
    dst[len - 1] = '\0';
  }
}

typedef struct {
  char tok[MAX_TAG_LEN];
  uint16_t tf;
} TokFreq;

typedef struct {
  TokFreq *items;
  size_t count;
  size_t cap;
} TokBag;

static void bag_init(TokBag *b) {
  b->items = NULL;
  b->count = 0;
  b->cap = 0;
}

static void bag_free(TokBag *b) {
  free(b->items);
  b->items = NULL;
  b->count = 0;
  b->cap = 0;
}

static void bag_add(TokBag *b, const char *tok) {
  size_t len = strlen(tok);
  if (len < 2 || len >= MAX_TAG_LEN || is_stopword(tok)) return;
  for (size_t i = 0; i < b->count; ++i) {
    if (strcmp(b->items[i].tok, tok) == 0) {
      if (b->items[i].tf < 65000) b->items[i].tf++;
      return;
    }
  }
  if (b->count >= MAX_TOKENS_PER_ENTRY) return;
  if (b->count == b->cap) {
    size_t ncap = b->cap ? b->cap * 2 : 32;
    if (ncap > MAX_TOKENS_PER_ENTRY) ncap = MAX_TOKENS_PER_ENTRY;
    b->items = realloc(b->items, ncap * sizeof(TokFreq));
    if (!b->items) exit(1);
    b->cap = ncap;
  }
  strcpy(b->items[b->count].tok, tok);
  b->items[b->count].tf = 1;
  b->count++;
}

static uint16_t bag_get(const TokBag *b, const char *tok) {
  for (size_t i = 0; i < b->count; ++i) {
    if (strcmp(b->items[i].tok, tok) == 0) return b->items[i].tf;
  }
  return 0;
}

static bool bag_has_any(const TokBag *b, const char *v1, const char *v2) {
  if (bag_get(b, v1) > 0) return true;
  if (v2[0] && strcmp(v1, v2) != 0 && bag_get(b, v2) > 0) return true;
  return false;
}

static bool is_ident_char(unsigned char c) {
  return isalnum(c) || c == '_' || c == '-' || c == '.';
}

/* Whole-token boundary tokenizer: emits identifier chunks, normalized forms,
 * and delimiter/camelCase sub-parts. Never performs substring matching. */
static void tokenize_into(const char *text, TokBag *bag) {
  const unsigned char *p = (const unsigned char *)text;
  while (*p) {
    while (*p && !isalnum(*p)) p++;
    if (!*p) break;
    const unsigned char *start = p;
    while (*p && is_ident_char(*p)) p++;
    const unsigned char *end = p;
    while (end > start && (end[-1] == '.' || end[-1] == '_' || end[-1] == '-')) end--;
    size_t len = (size_t)(end - start);
    if (len < 2 || len >= MAX_TAG_LEN) continue;

    char raw[MAX_TAG_LEN];
    memcpy(raw, start, len);
    raw[len] = '\0';

    char low[MAX_TAG_LEN], norm[MAX_TAG_LEN];
    lowercase_copy(raw, low, sizeof(low));
    normalize_token(low, norm, sizeof(norm));
    bag_add(bag, low);
    if (strcmp(norm, low) != 0) bag_add(bag, norm);

    /* Split on '.', '_', '-' */
    size_t sub_start = 0;
    bool had_sep = false;
    for (size_t i = 0; i <= len; ++i) {
      if (i == len || raw[i] == '.' || raw[i] == '_' || raw[i] == '-') {
        if (i < len) had_sep = true;
        if (had_sep && i > sub_start && (i - sub_start) >= 2 && (i - sub_start) < MAX_TAG_LEN) {
          char sub[MAX_TAG_LEN], sub_low[MAX_TAG_LEN], sub_norm[MAX_TAG_LEN];
          memcpy(sub, raw + sub_start, i - sub_start);
          sub[i - sub_start] = '\0';
          lowercase_copy(sub, sub_low, sizeof(sub_low));
          normalize_token(sub_low, sub_norm, sizeof(sub_norm));
          bag_add(bag, sub_low);
          if (strcmp(sub_norm, sub_low) != 0) bag_add(bag, sub_norm);
        }
        sub_start = i + 1;
      }
    }

    /* Split camelCase transitions */
    size_t cs = 0;
    for (size_t i = 1; i <= len; ++i) {
      bool boundary = (i == len) ||
                      (isupper((unsigned char)raw[i]) && islower((unsigned char)raw[i - 1])) ||
                      (isupper((unsigned char)raw[i - 1]) && isupper((unsigned char)raw[i]) &&
                       i + 1 < len && islower((unsigned char)raw[i + 1]));
      if (boundary && (cs > 0 || i < len)) {
        size_t cl = i - cs;
        if (cl >= 2 && cl < MAX_TAG_LEN) {
          char cp[MAX_TAG_LEN], cp_low[MAX_TAG_LEN], cp_norm[MAX_TAG_LEN];
          memcpy(cp, raw + cs, cl);
          cp[cl] = '\0';
          lowercase_copy(cp, cp_low, sizeof(cp_low));
          normalize_token(cp_low, cp_norm, sizeof(cp_norm));
          bag_add(bag, cp_low);
          if (strcmp(cp_norm, cp_low) != 0) bag_add(bag, cp_norm);
        }
        cs = i;
      }
    }
  }
}

typedef struct {
  char raw[MAX_TAG_LEN];
  char v1[MAX_TAG_LEN];
  char v2[MAX_TAG_LEN];
  double idf;
} QueryTerm;

static size_t parse_query_terms(const char *query, QueryTerm out[MAX_QUERY_TERMS]) {
  size_t count = 0;
  const unsigned char *p = (const unsigned char *)query;
  while (*p && count < MAX_QUERY_TERMS) {
    while (*p && !isalnum(*p)) p++;
    if (!*p) break;
    const unsigned char *start = p;
    while (*p && is_ident_char(*p)) p++;
    const unsigned char *end = p;
    while (end > start && (end[-1] == '.' || end[-1] == '_' || end[-1] == '-')) end--;
    size_t len = (size_t)(end - start);
    if (len < 2 || len >= MAX_TAG_LEN) continue;

    char low[MAX_TAG_LEN], norm[MAX_TAG_LEN];
    char raw[MAX_TAG_LEN];
    memcpy(raw, start, len);
    raw[len] = '\0';
    lowercase_copy(raw, low, sizeof(low));
    if (is_stopword(low)) continue;
    normalize_token(low, norm, sizeof(norm));

    bool seen = false;
    for (size_t k = 0; k < count; ++k) {
      if (strcmp(out[k].v1, low) == 0) { seen = true; break; }
    }
    if (!seen) {
      strcpy(out[count].raw, low);
      strcpy(out[count].v1, low);
      strcpy(out[count].v2, norm);
      out[count].idf = 1.0;
      count++;
    }

    /* Also split compound terms on ._- as secondary query terms */
    size_t sub_start = 0;
    bool had_sep = false;
    for (size_t i = 0; i <= len && count < MAX_QUERY_TERMS; ++i) {
      if (i == len || raw[i] == '.' || raw[i] == '_' || raw[i] == '-') {
        if (i < len) had_sep = true;
        if (had_sep && i > sub_start && (i - sub_start) >= 2 && (i - sub_start) < MAX_TAG_LEN) {
          char sub[MAX_TAG_LEN], slow[MAX_TAG_LEN], snorm[MAX_TAG_LEN];
          memcpy(sub, raw + sub_start, i - sub_start);
          sub[i - sub_start] = '\0';
          lowercase_copy(sub, slow, sizeof(slow));
          if (!is_stopword(slow)) {
            normalize_token(slow, snorm, sizeof(snorm));
            bool sseen = false;
            for (size_t k = 0; k < count; ++k) {
              if (strcmp(out[k].v1, slow) == 0) { sseen = true; break; }
            }
            if (!sseen) {
              strcpy(out[count].raw, slow);
              strcpy(out[count].v1, slow);
              strcpy(out[count].v2, snorm);
              out[count].idf = 1.0;
              count++;
            }
          }
        }
        sub_start = i + 1;
      }
    }
  }
  return count;
}

typedef struct {
  const Doc *doc;
  const Section *sec; /* NULL for unsectioned doc */
  char title[MAX_STR_LEN * 2];
  size_t start_line;
  size_t end_line;
  size_t tokens;
  TokBag exact_ids;
  TokBag sec_tags;
  TokBag doc_tags;
  TokBag headings;
  TokBag tasks;
  TokBag body;
  double score;
  size_t matched_terms;
} SearchEntry;

static void file_stem(const char *path, char *out, size_t out_cap) {
  const char *bn = strrchr(path, '/');
  bn = bn ? bn + 1 : path;
  snprintf(out, out_cap, "%s", bn);
  char *dot = strrchr(out, '.');
  if (dot) *dot = '\0';
  char low[MAX_TAG_LEN];
  lowercase_copy(out, low, sizeof(low));
  snprintf(out, out_cap, "%s", low);
}

static bool entry_contains_variant(const SearchEntry *e, const char *v) {
  return bag_get(&e->exact_ids, v) > 0 || bag_get(&e->sec_tags, v) > 0 ||
         bag_get(&e->doc_tags, v) > 0 || bag_get(&e->headings, v) > 0 ||
         bag_get(&e->tasks, v) > 0 || bag_get(&e->body, v) > 0;
}

static int cmp_entries(const void *a, const void *b) {
  const SearchEntry *ea = *(const SearchEntry *const *)a;
  const SearchEntry *eb = *(const SearchEntry *const *)b;
  if (ea->score != eb->score) return (ea->score < eb->score) ? 1 : -1;
  if (ea->matched_terms != eb->matched_terms)
    return (ea->matched_terms < eb->matched_terms) ? 1 : -1;
  if (ea->tokens != eb->tokens) return (ea->tokens > eb->tokens) ? 1 : -1;
  int pc = strcmp(ea->doc->path, eb->doc->path);
  if (pc != 0) return pc;
  return (ea->start_line > eb->start_line) ? 1 : ((ea->start_line < eb->start_line) ? -1 : 0);
}

static int cmd_search(const char *repo, const char *query, int limit,
                      bool show, bool as_json) {
  QueryTerm qterms[MAX_QUERY_TERMS];
  size_t qcount = parse_query_terms(query, qterms);
  if (qcount == 0) {
    if (as_json) printf("[]\n");
    return 0;
  }

  Doc *docs = NULL;
  size_t doc_count = 0;
  load_corpus(repo, &docs, &doc_count, false, NULL);

  SearchEntry *entries = xcalloc(MAX_TOTAL_ENTRIES, sizeof(SearchEntry));
  size_t ecount = 0;

  for (size_t di = 0; di < doc_count; ++di) {
    const Doc *d = &docs[di];
    char stem[MAX_TAG_LEN];
    file_stem(d->path, stem, sizeof(stem));

    if (d->section_count > 0) {
      for (size_t si = 0; si < d->section_count; ++si) {
        if (ecount >= MAX_TOTAL_ENTRIES) die_cap("MAX_TOTAL_ENTRIES", MAX_TOTAL_ENTRIES);
        const Section *s = &d->sections[si];
        SearchEntry *e = &entries[ecount++];
        e->doc = d;
        e->sec = s;
        snprintf(e->title, sizeof(e->title), "%s > %s", d->h1, s->title);
        e->start_line = s->start_line;
        e->end_line = s->end_line;
        e->tokens = s->tokens;

        bag_init(&e->exact_ids);
        bag_init(&e->sec_tags);
        bag_init(&e->doc_tags);
        bag_init(&e->headings);
        bag_init(&e->tasks);
        bag_init(&e->body);

        bag_add(&e->exact_ids, s->id);
        bag_add(&e->exact_ids, stem);
        for (size_t t = 0; t < s->tag_count; ++t) {
          bag_add(&e->exact_ids, s->tags[t]);
          tokenize_into(s->tags[t], &e->sec_tags);
        }
        tokenize_into(s->id, &e->sec_tags);
        for (size_t t = 0; t < d->tag_count; ++t) {
          tokenize_into(d->tags[t], &e->doc_tags);
        }
        tokenize_into(stem, &e->doc_tags);
        tokenize_into(d->h1, &e->headings);
        tokenize_into(s->title, &e->headings);
        tokenize_into(d->tasks, &e->tasks);
        tokenize_into(s->tasks, &e->tasks);
        tokenize_into(s->body, &e->body);
      }
    } else {
      if (ecount >= MAX_TOTAL_ENTRIES) die_cap("MAX_TOTAL_ENTRIES", MAX_TOTAL_ENTRIES);
      SearchEntry *e = &entries[ecount++];
      e->doc = d;
      e->sec = NULL;
      snprintf(e->title, sizeof(e->title), "%s", d->h1);
      e->start_line = 1;
      e->end_line = d->lines_count;
      e->tokens = d->tokens;

      bag_init(&e->exact_ids);
      bag_init(&e->sec_tags);
      bag_init(&e->doc_tags);
      bag_init(&e->headings);
      bag_init(&e->tasks);
      bag_init(&e->body);

      bag_add(&e->exact_ids, stem);
      for (size_t t = 0; t < d->tag_count; ++t) {
        bag_add(&e->exact_ids, d->tags[t]);
        tokenize_into(d->tags[t], &e->sec_tags);
        tokenize_into(d->tags[t], &e->doc_tags);
      }
      tokenize_into(stem, &e->doc_tags);
      tokenize_into(d->h1, &e->headings);
      tokenize_into(d->tasks, &e->tasks);
      tokenize_into(d->raw, &e->body);
    }
  }

  /* Compute deterministic IDF for each query term across entries. */
  double total_weight = 0.0;
  for (size_t qi = 0; qi < qcount; ++qi) {
    size_t df1 = 0, df2 = 0;
    for (size_t ei = 0; ei < ecount; ++ei) {
      if (entry_contains_variant(&entries[ei], qterms[qi].v1)) df1++;
      if (strcmp(qterms[qi].v1, qterms[qi].v2) != 0 &&
          entry_contains_variant(&entries[ei], qterms[qi].v2)) df2++;
    }
    size_t best_df = df1;
    if (strcmp(qterms[qi].v1, qterms[qi].v2) != 0 && df2 > 0 && (best_df == 0 || df2 < best_df)) {
      best_df = df2;
    }
    qterms[qi].idf = (best_df == 0) ? 1.0 : (log2(((double)ecount + 1.0) / ((double)best_df + 1.0)) + 1.0);
    total_weight += qterms[qi].idf;
  }

  char qlow[MAX_STR_LEN];
  lowercase_copy(query, qlow, sizeof(qlow));
  trim_inplace(qlow);

  SearchEntry **hits = xcalloc(ecount ? ecount : 1, sizeof(SearchEntry *));
  size_t hcount = 0;

  for (size_t ei = 0; ei < ecount; ++ei) {
    SearchEntry *e = &entries[ei];
    double score = 0.0;
    double matched_weight = 0.0;
    size_t mterms = 0;

    if (bag_get(&e->exact_ids, qlow) > 0) score += 40.0;

    for (size_t qi = 0; qi < qcount; ++qi) {
      const char *v1 = qterms[qi].v1;
      const char *v2 = qterms[qi].v2;
      double w = qterms[qi].idf;
      double ts = 0.0;

      if (bag_has_any(&e->exact_ids, v1, v2)) {
        ts += 24.0 * w;
      } else if (bag_has_any(&e->sec_tags, v1, v2)) {
        ts += 18.0 * w;
      } else if (bag_has_any(&e->doc_tags, v1, v2)) {
        ts += 11.0 * w;
      }

      if (bag_has_any(&e->headings, v1, v2)) ts += 13.0 * w;
      if (bag_has_any(&e->tasks, v1, v2)) ts += 8.0 * w;

      uint16_t bf1 = bag_get(&e->body, v1);
      uint16_t bf2 = (strcmp(v1, v2) != 0) ? bag_get(&e->body, v2) : 0;
      uint16_t bf = (bf1 > bf2) ? bf1 : bf2;
      if (bf > 0) {
        if (bf > 3) bf = 3;
        ts += (double)bf * 2.5 * w;
      }

      if (ts > 0.0) {
        score += ts;
        mterms++;
        matched_weight += w;
      }
    }

    if (mterms == 0) continue;
    if (qcount > 1 && total_weight > 0.0) {
      double cov = matched_weight / total_weight;
      score *= (0.30 + 0.70 * cov);
    }
    e->score = floor(score * 100.0 + 0.5) / 100.0;
    e->matched_terms = mterms;
    hits[hcount++] = e;
  }

  qsort(hits, hcount, sizeof(SearchEntry *), cmp_entries);

  size_t shown = 0;
  double floor_score = (hcount > 0) ? fmax(12.0, hits[0]->score * 0.35) : 0.0;

  if (as_json) {
    StrBuf jb;
    sb_init(&jb);
    sb_append(&jb, "[");
    for (size_t i = 0; i < hcount && (int)shown < limit; ++i) {
      SearchEntry *e = hits[i];
      if (e->score < floor_score) break;
      if (shown > 0) sb_append(&jb, ",");
      sb_append(&jb, "{\"path\":");
      sb_append_json_escaped(&jb, e->doc->path);
      sb_append(&jb, ",\"section\":");
      if (e->sec) sb_append_json_escaped(&jb, e->sec->id);
      else sb_append(&jb, "null");
      sb_printf(&jb, ",\"start\":%zu,\"end\":%zu,\"tokens\":%zu,\"score\":%.2f,\"title\":",
                e->start_line, e->end_line, e->tokens, e->score);
      sb_append_json_escaped(&jb, e->title);
      sb_append(&jb, ",\"tasks\":");
      sb_append_json_escaped(&jb, e->sec ? e->sec->tasks : e->doc->tasks);
      sb_append(&jb, "}");
      shown++;
    }
    sb_append(&jb, "]\n");
    fputs(jb.data, stdout);
    sb_free(&jb);
  } else {
    if (hcount == 0 || hits[0]->score < floor_score) {
      printf("docs-index: no strong matches for \"%s\"\n", query);
    } else {
      for (size_t i = 0; i < hcount && (int)shown < limit; ++i) {
        SearchEntry *e = hits[i];
        if (e->score < floor_score) break;
        if (e->sec) {
          printf("%zu. %s:%zu-%zu (#%s) [~%zu tok, score=%.2f]\n   %s\n   %s\n",
                 shown + 1, e->doc->path, e->start_line, e->end_line,
                 e->sec->id, e->tokens, e->score, e->title, e->sec->tasks);
        } else {
          printf("%zu. %s:%zu-%zu [~%zu tok, score=%.2f]\n   %s\n   %s\n",
                 shown + 1, e->doc->path, e->start_line, e->end_line,
                 e->tokens, e->score, e->title, e->doc->tasks);
        }
        if (show) {
          printf("---\n%s\n---\n", e->sec ? e->sec->body : e->doc->raw);
        }
        shown++;
      }
    }
  }

  free(hits);
  for (size_t i = 0; i < ecount; ++i) {
    bag_free(&entries[i].exact_ids);
    bag_free(&entries[i].sec_tags);
    bag_free(&entries[i].doc_tags);
    bag_free(&entries[i].headings);
    bag_free(&entries[i].tasks);
    bag_free(&entries[i].body);
  }
  free(entries);
  free_corpus(docs, doc_count);
  return 0;
}

static int cmd_toc(const char *repo, const char *path_arg) {
  Doc *docs = NULL;
  size_t count = 0;
  load_corpus(repo, &docs, &count, false, NULL);

  const char *norm = path_arg;
  while (norm[0] == '.' && norm[1] == '/') norm += 2;
  const Doc *found = NULL;
  for (size_t i = 0; i < count; ++i) {
    if (strcmp(docs[i].path, norm) == 0) { found = &docs[i]; break; }
  }
  if (!found) {
    fprintf(stderr, "docs-index: unknown doc '%s'\n", path_arg);
    free_corpus(docs, count);
    return 1;
  }

  printf("# %s — %s (%zu lines, ~%zu tok)\n",
         found->path, found->h1, found->lines_count, found->tokens);
  if (found->section_count == 0) {
    printf("L1–L%zu (~%zu tok) — no ## sections (read full file)\n",
           found->lines_count, found->tokens);
  } else {
    printf("| Section | Lines | ~Tok | Use when… | Tags |\n");
    printf("| --- | --- | ---: | --- | --- |\n");
    for (size_t i = 0; i < found->section_count; ++i) {
      const Section *s = &found->sections[i];
      printf("| `%s` | L%zu–L%zu | %zu | %s | ",
             s->id, s->start_line, s->end_line, s->tokens, s->tasks);
      if (s->tag_count == 0) {
        printf("— |\n");
      } else {
        printf("`");
        for (size_t t = 0; t < s->tag_count; ++t) {
          if (t > 0) printf(", ");
          printf("%s", s->tags[t]);
        }
        printf("` |\n");
      }
    }
  }
  free_corpus(docs, count);
  return 0;
}

static int cmd_section(const char *repo, int argc, char **argv) {
  Doc *docs = NULL;
  size_t count = 0;
  load_corpus(repo, &docs, &count, false, NULL);
  int status = 0;

  for (int ai = 0; ai < argc; ++ai) {
    const char *spec = argv[ai];
    const char *hash = strchr(spec, '#');
    if (ai > 0) printf("\n");

    if (hash) {
      char path[MAX_PATH_LEN];
      size_t plen = (size_t)(hash - spec);
      if (plen >= sizeof(path)) {
        fprintf(stderr, "docs-index: path too long: %s\n", spec);
        status = 1;
        continue;
      }
      memcpy(path, spec, plen);
      path[plen] = '\0';
      const char *p = path;
      while (p[0] == '.' && p[1] == '/') p += 2;
      char want_id[MAX_ID_LEN];
      lowercase_copy(hash + 1, want_id, sizeof(want_id));

      const Doc *d = NULL;
      for (size_t i = 0; i < count; ++i) {
        if (strcmp(docs[i].path, p) == 0) { d = &docs[i]; break; }
      }
      if (!d) {
        fprintf(stderr, "docs-index: unknown doc '%s'\n", p);
        status = 1;
        continue;
      }
      const Section *s = NULL;
      for (size_t si = 0; si < d->section_count; ++si) {
        if (strcmp(d->sections[si].id, want_id) == 0) { s = &d->sections[si]; break; }
      }
      if (!s) {
        fprintf(stderr, "docs-index: unknown section '%s' in %s\n", want_id, p);
        status = 1;
        continue;
      }
      printf("# %s#%s [L%zu–L%zu] (~%zu tok)\n\n%s\n",
             d->path, s->id, s->start_line, s->end_line, s->tokens, s->body);
    } else {
      /* Match either an exact doc path or a globally unique section id. */
      const char *p = spec;
      while (p[0] == '.' && p[1] == '/') p += 2;
      const Doc *d = NULL;
      for (size_t i = 0; i < count; ++i) {
        if (strcmp(docs[i].path, p) == 0) { d = &docs[i]; break; }
      }
      if (d) {
        printf("# %s [L1–L%zu] (~%zu tok)\n\n%s",
               d->path, d->lines_count, d->tokens, d->raw);
        if (d->bytes == 0 || d->raw[d->bytes - 1] != '\n') printf("\n");
        continue;
      }

      char want_id[MAX_ID_LEN];
      lowercase_copy(spec, want_id, sizeof(want_id));
      const Doc *md = NULL;
      const Section *ms = NULL;
      size_t matches = 0;
      for (size_t i = 0; i < count; ++i) {
        for (size_t si = 0; si < docs[i].section_count; ++si) {
          if (strcmp(docs[i].sections[si].id, want_id) == 0) {
            md = &docs[i];
            ms = &docs[i].sections[si];
            matches++;
          }
        }
      }
      if (matches == 1) {
        printf("# %s#%s [L%zu–L%zu] (~%zu tok)\n\n%s\n",
               md->path, ms->id, ms->start_line, ms->end_line, ms->tokens, ms->body);
      } else if (matches > 1) {
        fprintf(stderr, "docs-index: section id '%s' is ambiguous (%zu matches); pass <path>#<id>\n",
                want_id, matches);
        status = 1;
      } else {
        fprintf(stderr, "docs-index: unknown doc or section '%s'\n", spec);
        status = 1;
      }
    }
  }

  free_corpus(docs, count);
  return status;
}

static void usage(void) {
  fprintf(stderr,
          "usage: docs-index [--root DIR] <command>\n"
          "  --write                                   Generate docs/DOCS_INDEX.md, docs/DOCS_SECTIONS_INDEX.md, docs/index.md\n"
          "  --check                                   Verify metadata, cold-start caps, links/anchors, and index parity\n"
          "  --search \"query\" [--limit N] [--show] [--json]\n"
          "  --toc <relative-path>                     Print exact section line ranges for one doc\n"
          "  --section <path>#<id> [...]               Print exact section slice (alias: --read)\n");
}

int main(int argc, char **argv) {
  const char *repo = ".";
  int i = 1;
  if (i + 1 < argc && strcmp(argv[i], "--root") == 0) {
    repo = argv[i + 1];
    i += 2;
  }
  if (i >= argc) {
    usage();
    return 2;
  }

  const char *cmd = argv[i++];
  if (strcmp(cmd, "--write") == 0) {
    return cmd_write_or_check(repo, true);
  }
  if (strcmp(cmd, "--check") == 0) {
    return cmd_write_or_check(repo, false);
  }
  if (strcmp(cmd, "--search") == 0) {
    if (i >= argc) { usage(); return 2; }
    const char *query = argv[i++];
    int limit = 8;
    bool show = false, as_json = false;
    while (i < argc) {
      if (strcmp(argv[i], "--limit") == 0 && i + 1 < argc) {
        limit = atoi(argv[++i]);
        if (limit < 1) limit = 1;
      } else if (strcmp(argv[i], "--show") == 0) {
        show = true;
      } else if (strcmp(argv[i], "--json") == 0) {
        as_json = true;
      } else {
        fprintf(stderr, "docs-index: unknown option '%s'\n", argv[i]);
        return 2;
      }
      i++;
    }
    return cmd_search(repo, query, limit, show, as_json);
  }
  if (strcmp(cmd, "--toc") == 0) {
    if (i >= argc) { usage(); return 2; }
    return cmd_toc(repo, argv[i]);
  }
  if (strcmp(cmd, "--section") == 0 || strcmp(cmd, "--read") == 0) {
    if (i >= argc) { usage(); return 2; }
    return cmd_section(repo, argc - i, argv + i);
  }

  usage();
  return 2;
}
