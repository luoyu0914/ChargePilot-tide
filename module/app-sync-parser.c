/* Private app-sync helper. No general XML/DTD processing: accept a bounded
 * UTF-8 XML 1.0 subset, validate even ignored subtrees, fail closed on unknown
 * syntax. Never open a file for writing; stdout is a provisional snapshot. */
#define _POSIX_C_SOURCE 200809L
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MAX_FILE (4U * 1024U * 1024U)
#define MAX_ROWS 8192
#define MAX_PKG 128
#define MAX_NAME 96
#define MAX_ATTR 64
#define MAX_DEPTH 32

enum mode { CLOUD, ROM_GAME, ROM_RHYTHM };
static const char *const tags[] = { "game_app_category_emotion", "game_app_category_night",
    "rhythmic_app_category_image", "rhythmic_app_category_read", "rhythmic_app_category_read_v3" };
static const char *const cats[] = { "game", "image", "read" };
static const int class_of[] = { 0, 0, 1, 2, 2 };
typedef struct { char pkg[MAX_PKG]; int cat; bool active; } row;
/* At most one full old and one full new set. Sort/dedupe before publishing. */
static row rows[2 * MAX_ROWS];
static size_t nrows;
static char *p;
static enum mode source;
static unsigned seen;

static _Noreturn void fail(const char *why) {
    fprintf(stderr, "app-sync: %s; not publishing\n", why);
    exit(1);
}
static bool ws(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
static bool letter(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
static bool digit(char c) { return c >= '0' && c <= '9'; }
static bool xmlchar(uint32_t c) {
    return c == 9 || c == 10 || c == 13 || (c >= 32 && c <= 0xd7ff) ||
           (c >= 0xe000 && c <= 0xfffd) || (c >= 0x10000 && c <= 0x10ffff);
}
static void validate_utf8(const unsigned char *s, size_t len) {
    for (size_t i = 0; i < len;) {
        uint32_t c = s[i++];
        if (c >= 128) {
            unsigned n = c < 224 ? 1 : c < 240 ? 2 : 3;
            if (c < 194 || c > 244 || i + n > len) fail("invalid UTF-8");
            c &= 127U >> (n + 1);
            for (unsigned j = 0; j < n; ++j) {
                if ((s[i] & 192) != 128) fail("invalid UTF-8");
                c = (c << 6) | (s[i++] & 63);
            }
            if ((n == 2 && c < 2048) || (n == 3 && c < 65536)) fail("invalid UTF-8");
        }
        if (!xmlchar(c)) fail("invalid character");
    }
}
static char *load(const char *file) {
    FILE *f = fopen(file, "rb");
    char *s = malloc(MAX_FILE + 1U);
    if (!s || !f) fail("unreadable input");
    size_t n = fread(s, 1, MAX_FILE + 1U, f);
    if (n > MAX_FILE || ferror(f) || fclose(f)) fail("unreadable or oversized input");
    validate_utf8((const unsigned char *)s, n);
    s[n] = 0;
    return s;
}
static void skipws(void) { while (ws(*p)) ++p; }
static bool take(const char *literal) {
    size_t n = strlen(literal);
    if (strncmp(p, literal, n)) return false;
    p += n;
    return true;
}
static void need(const char *s) { if (!take(s)) fail("unexpected XML syntax"); }
static void name(char out[MAX_NAME]) {
    char *s = p;
    if (!letter(*p) && *p != '_' && *p != ':') fail("bad XML name");
    while (letter(*p) || digit(*p) || *p == '_' || *p == ':' || *p == '-' || *p == '.') ++p;
    size_t n = (size_t)(p - s);
    if (n >= MAX_NAME) fail("oversized XML name");
    memcpy(out, s, n); out[n] = 0;
}
static void entity(void) {
    need("&");
    if (take("amp;") || take("lt;") || take("gt;") || take("quot;") || take("apos;")) return;
    need("#");
    unsigned base = take("x") ? 16 : 10, val = 0;
    char *start = p;
    while (*p != ';') {
        unsigned d;
        if (digit(*p)) d = (unsigned)(*p - '0');
        else if (*p >= 'a' && *p <= 'f') d = (unsigned)(*p - 'a' + 10);
        else if (*p >= 'A' && *p <= 'F') d = (unsigned)(*p - 'A' + 10);
        else fail("invalid entity");
        if (d >= base || val > (0x10ffff - d) / base) fail("invalid entity");
        val = val * base + d; ++p;
    }
    if (p == start || !xmlchar(val)) fail("invalid entity");
    ++p;
}
/* XML declaration and element attributes both use quoted values. */
static char *value(size_t *n) {
    skipws(); need("="); skipws();
    char q = *p;
    if (q != '\'' && q != '"') fail("unquoted attribute");
    char *start = ++p;
    while (*p != q) {
        if (!*p || *p == '<') fail("bad attribute value");
        if (*p == '&') entity(); else ++p;
    }
    *n = (size_t)(p - start); ++p;
    return start;
}
static bool equals(const char *s, size_t n, const char *v) { return n == strlen(v) && !memcmp(s, v, n); }
static void declaration(void) {
    if (!take("<?xml")) return;
    if (!ws(*p)) fail("bad XML declaration");
    skipws(); need("version");
    size_t n; char *s = value(&n);
    if (!equals(s, n, "1.0")) fail("unknown XML version");
    if (ws(*p)) {
        skipws();
        if (take("encoding")) {
            s = value(&n);
            if (n != 5 || strncasecmp(s, "utf-8", n)) fail("unsupported XML encoding");
            if (!ws(*p) && strncmp(p, "?>", 2)) fail("bad XML declaration");
            skipws();
        }
        if (take("standalone")) {
            s = value(&n);
            if (!equals(s,n,"yes") && !equals(s,n,"no")) fail("bad XML declaration");
            skipws();
        }
    }
    need("?>");
}
static bool comment(void) {
    if (!take("<!--")) return false;
    char *end = strstr(p, "--");
    if (!end || end[2] != '>') fail("invalid XML comment");
    p = end + 3;
    return true;
}
static void add(const char *pkg, size_t len, int cat, bool active) {
    bool dot = false, initial = true;
    if (!len || len >= MAX_PKG || nrows == 2 * MAX_ROWS) fail("package or row limit");
    for (size_t i = 0; i < len; ++i) {
        char c = pkg[i];
        if (!initial && c == '.') { initial = dot = true; continue; }
        if (!letter(c) && (initial || (!digit(c) && c != '_'))) fail("invalid package");
        initial = false;
    }
    if (!dot || initial) fail("invalid package");
    row *r = &rows[nrows++];
    memcpy(r->pkg, pkg, len); r->pkg[len] = 0; r->cat = cat; r->active = active;
}
static int tag_id(const char *s) {
    for (int i = 0; i < 5; ++i) if (!strcmp(s, tags[i])) return i;
    return -1;
}
/* ROM: exact display-config/list/category/item hierarchy. Dynamic: only
 * whitelisted category elements carry item/package, never arbitrary leaves. */
static void element(int depth, const char *parent, int rom_cat) {
    if (depth >= MAX_DEPTH) fail("XML depth limit");
    need("<");
    char tag[MAX_NAME], attrs[MAX_ATTR][MAX_NAME]; name(tag);
    int id = tag_id(tag), count = 0;
    bool rom = source != CLOUD, item = rom_cat >= 0;
    const char *list = source == ROM_GAME ? "game_app_category_list" : "rhythmic_app_category_list";
    if (!depth && strcmp(tag,"display-config")) fail("unknown XML root");
    if (item && strcmp(tag,"item")) fail("unexpected ROM category child");
    if (rom && id >= 0 && !(depth == 2 && !strcmp(parent,list) && (source == ROM_GAME ? id < 2 : id >= 2)))
        fail("misplaced ROM category");
    if (!rom && id == 4) id = -1; /* v3 is a ROM-only source */
    if (!rom && id >= 0 && (depth != 2 || strcmp(parent,
            id < 2 ? "game_app_category" : "rhythmic_app_category"))) fail("misplaced cloud category");
    char *pkg = NULL; size_t pkg_len = 0;
    while (ws(*p)) {
        skipws();
        if (*p == '>' || *p == '/') break;
        if (count == MAX_ATTR) fail("too many attributes");
        char *attr = attrs[count]; name(attr);
        for (int i = 0; i < count; ++i) if (!strcmp(attr,attrs[i])) fail("duplicate attribute");
        ++count;
        size_t n; char *v = value(&n);
        if (!rom && id >= 0 && (!strcmp(attr,"item") || !strcmp(attr,"package"))) {
            if (pkg) fail("ambiguous package");
            pkg = v; pkg_len = n;
        }
    }
    if (!rom && id >= 0) {
        if (!pkg || !depth) fail("missing category package");
        add(pkg, pkg_len, class_of[id], true); seen |= 1U << id;
    }
    if (take("/>")) {
        if (item || (rom && id >= 0)) fail("empty ROM category/item");
        return;
    }
    need(">");
    size_t before = nrows;
    if (item) {
        skipws(); char *s = p;
        while (*p && *p != '<' && !ws(*p)) ++p;
        add(s, (size_t)(p-s), class_of[rom_cat], true); skipws();
        seen |= 1U << rom_cat;
    } else {
        while (strncmp(p, "</", 2)) {
            if (comment()) continue;
            if (*p == '<') {
                if (!rom && id >= 0) fail("nested package content");
                element(depth + 1, tag, rom ? id : -1);
            } else if (ws(*p)) ++p;
            else if (!*p || id >= 0 || !strncmp(p,"]]>",3)) fail("bad XML content");
            else if (*p == '&') entity(); else ++p;
        }
        if (rom && id >= 0 && before == nrows) fail("empty ROM category");
    }
    need("</"); char end[MAX_NAME]; name(end); skipws(); need(">");
    if (strcmp(tag,end)) fail("mismatched end tag");
}
static void parse_xml(enum mode mode, const char *file, unsigned required) {
    char *s = load(file); p = s; source = mode; seen = 0;
    take("\xef\xbb\xbf"); declaration();
    do { skipws(); } while (comment());
    element(0,"",-1);
    do { skipws(); } while (comment());
    if (*p || seen != required) fail("trailing data or incomplete source");
    free(s);
}
static void history(const char *file) {
    char *s = load(file), *line = s;
    while (*line) {
        char *next = strchr(line,'\n'); if (next) *next++ = 0;
        char *tok[3], *save = NULL; size_t n = 0;
        for (char *v = strtok_r(line," \t\r",&save); v; v = strtok_r(NULL," \t\r",&save)) {
            if (n == 3) fail("invalid cache row");
            tok[n++] = v;
        }
        if (n != 3 || (strcmp(tok[2],"active") && strcmp(tok[2],"removed"))) fail("invalid cache row");
        int c = 0; while (c != 3 && strcmp(tok[1],cats[c])) ++c;
        if (c == 3 || nrows >= MAX_ROWS) fail("invalid cache category or size");
        add(tok[0],strlen(tok[0]),c,false);
        if (!next) break;
        line = next;
    }
    if (!nrows) fail("empty cache");
    free(s);
}
static int cmp(const void *a, const void *b) {
    const row *x = a, *y = b;
    int k = strcmp(x->pkg,y->pkg);
    return k ? k : x->cat - y->cat;
}
int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1],"cloud")) {
        if (strcmp(argv[3],"-")) history(argv[3]);
        parse_xml(CLOUD,argv[2],15);
    } else if (argc == 4 && !strcmp(argv[1],"rom")) {
        parse_xml(ROM_GAME,argv[2],3); parse_xml(ROM_RHYTHM,argv[3],28);
    } else fail("invalid arguments");
    qsort(rows,nrows,sizeof(*rows),cmp);
    size_t total = 0;
    for (size_t i = 0; i < nrows;) {
        row *r = &rows[i++];
        while (i < nrows && !cmp(r,&rows[i])) { r->active |= rows[i].active; ++i; }
        if (++total > MAX_ROWS || printf("%s\t%s\t%s\n", r->pkg, cats[r->cat],
                                         r->active ? "active" : "removed") < 0) fail("output limit/error");
    }
    return fflush(stdout) != 0;
}
