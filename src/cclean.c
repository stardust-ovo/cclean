/*
 * cclean.exe —— C 盘可再生缓存清理器  v2.2.1 (2026-10-14 重写；2026-12-21 公共发布增强)
 *
 * 设计原则：
 *   1. 只按硬编码白名单清理「可再生缓存」，不扫描全盘、不用启发式猜目录。
 *   2. 默认只预览，用户确认后才删除；/yes 供计划任务静默调用。
 *   3. 四道安全闸：规则形状检查 -> 前缀/精确拒绝清单 -> 规范化路径复核 -> 重解析点跳过。
 *   4. 遇锁定/无权限的文件只跳过并计数，不强删、不中断。
 *   5. 所有递归层共用一份堆路径缓冲，长路径统一 \\?\ 前缀（v1 的爆栈教训）。
 *
 * 用法：
 *   cclean.exe                预览清单 -> 询问 -> 清理
 *   cclean.exe /preview       只列清单，不动任何文件
 *   cclean.exe /yes           不询问，直接清理
 *   cclean.exe /deep          额外清理「删后需重新下载/重建」的项目
 *   cclean.exe /elevate       以管理员身份重新运行
 *   cclean.exe /noelevate     交互模式下不询问提权
 *   cclean.exe /?             帮助
 */

#define _WIN32_WINNT 0x0601
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <wchar.h>
#include <wctype.h>
#include <conio.h>

/* ============================================================
 * 输出
 * ============================================================ */

static HANDLE g_out = INVALID_HANDLE_VALUE;
static int    g_is_console = 0;

static void wout(const wchar_t *s)
{
    DWORD written;
    if (g_out == INVALID_HANDLE_VALUE || !s) return;
    if (g_is_console) {
        WriteConsoleW(g_out, s, (DWORD)wcslen(s), &written, NULL);
    } else {
        /* 被重定向（管道/文件）时按 UTF-8 写出，否则中文全丢 */
        char buf[8192];
        int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, buf, (int)sizeof(buf) - 1, NULL, NULL);
        if (n > 1) {
            buf[n - 1] = '\0';
            WriteFile(g_out, buf, (DWORD)(n - 1), &written, NULL);
        }
    }
}

static void wfmt(const wchar_t *fmt, ...)
{
    wchar_t buf[4096];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(buf, 4095, fmt, ap);
    va_end(ap);
    buf[4095] = L'\0';
    wout(buf);
}

static void wline(const wchar_t *fmt, ...)
{
    wchar_t buf[4096];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(buf, 4095, fmt, ap);
    va_end(ap);
    buf[4095] = L'\0';
    wout(buf);
    wout(L"\n");
}

/* 显示宽度（CJK 算 2 列），让中文表格能对齐 */
static int wdisp_len(const wchar_t *s)
{
    int w = 0;
    for (; *s; s++) {
        wchar_t c = *s;
        if ((c >= 0x1100 && c <= 0x115F) || c == 0x2329 || c == 0x232A ||
            (c >= 0x2E80 && c <= 0xA4CF && c != 0x303F) ||
            (c >= 0xAC00 && c <= 0xD7A3) || (c >= 0xF900 && c <= 0xFAFF) ||
            (c >= 0xFE30 && c <= 0xFE6F) || (c >= 0xFF00 && c <= 0xFF60) ||
            (c >= 0xFFE0 && c <= 0xFFE6))
            w += 2;
        else
            w += 1;
    }
    return w;
}

static void wpad(const wchar_t *s, int width)
{
    int w;
    wout(s);
    w = wdisp_len(s);
    while (w++ < width) wout(L" ");
}

/* ============================================================
 * 路径工具
 * ============================================================ */

#define PATH_CAP 32768

/* 加 \\?\ 前缀以突破 260 字符；超长/失败返回 0 */
static int extend_path(const wchar_t *p, wchar_t *buf, size_t cap)
{
    size_t n = wcslen(p);
    if (wcsncmp(p, L"\\\\?\\", 4) == 0) {
        if (n + 1 > cap) return 0;
        wcscpy(buf, p);
        return 1;
    }
    if (n + 5 > cap) return 0;
    wcscpy(buf, L"\\\\?\\");
    wcscat(buf, p);
    return 1;
}

static int is_dir(const wchar_t *p)
{
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static int is_reparse(const wchar_t *p)
{
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT);
}

/* 展开 %LOCALAPPDATA% 这类环境变量 */
static int expand_env(const wchar_t *pattern, wchar_t *out, size_t cap)
{
    size_t oi = 0;
    const wchar_t *p = pattern;

    while (*p) {
        if (*p == L'%') {
            const wchar_t *end = wcschr(p + 1, L'%');
            if (end) {
                wchar_t name[128];
                size_t n = (size_t)(end - p - 1);
                if (n == 0 || n >= 128) return 0;
                wcsncpy(name, p + 1, n);
                name[n] = L'\0';
                wchar_t val[2048];
                DWORD got = GetEnvironmentVariableW(name, val, 2048);
                if (got == 0 || got >= 2048) return 0;   /* 变量不存在 */
                for (DWORD i = 0; i < got; i++) {
                    if (oi + 1 >= cap) return 0;
                    out[oi++] = val[i];
                }
                p = end + 1;
                continue;
            }
        }
        if (oi + 1 >= cap) return 0;
        out[oi++] = *p++;
    }
    out[oi] = L'\0';
    return oi > 0;
}

/* 大小写无关的通配匹配，支持 * 和 ? */
static int wildmatch(const wchar_t *s, const wchar_t *m)
{
    while (*m) {
        if (*m == L'*') {
            m++;
            if (!*m) return 1;
            for (; *s; s++)
                if (wildmatch(s, m)) return 1;
            return 0;
        }
        if (*m == L'?') {
            if (!*s) return 0;
            s++; m++;
            continue;
        }
        if (towlower(*s) != towlower(*m)) return 0;
        if (!*s) return 0;
        s++; m++;
    }
    return *s == 0;
}

/* 取目录的真实路径（解析 junction/symlink），失败返回 0 */
static int canonical_dir(const wchar_t *path, wchar_t *out, size_t cap)
{
    wchar_t full[PATH_CAP];
    HANDLE h;
    DWORD n;

    if (!extend_path(path, full, PATH_CAP)) return 0;
    h = CreateFileW(full, 0,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    n = GetFinalPathNameByHandleW(h, out, (DWORD)(cap - 1), FILE_NAME_NORMALIZED);
    CloseHandle(h);
    if (n == 0 || (size_t)n >= cap - 1) return 0;
    out[n] = L'\0';
    if (wcsncmp(out, L"\\\\?\\UNC\\", 8) == 0) {
        wchar_t tmp[PATH_CAP];
        _snwprintf(tmp, PATH_CAP - 1, L"\\\\%ls", out + 8);
        tmp[PATH_CAP - 1] = L'\0';
        wcscpy(out, tmp);
    } else if (wcsncmp(out, L"\\\\?\\", 4) == 0) {
        memmove(out, out + 4, (wcslen(out + 4) + 1) * sizeof(wchar_t));
    }
    return 1;
}

/* ============================================================
 * 拒绝清单：即使规则写错也不越界
 * ============================================================ */

/* 命中前缀 = 该目录及其所有子目录一律拒绝 */
static const wchar_t *g_deny_prefix[] = {
    L"c:\\windows\\winsxs",
    L"c:\\windows\\installer",
    L"c:\\windows\\system32",
    L"c:\\windows\\syswow64",
    L"c:\\windows\\servicing",
    L"c:\\windows\\assembly",
    L"c:\\windows\\microsoft.net",
    L"c:\\windows\\boot",
    L"c:\\windows\\fonts",
    L"c:\\windows\\inf",
    L"c:\\windows\\csc",
    L"c:\\windows\\speech",
    L"c:\\windows\\systemapps",
    L"c:\\windows\\systemresources",
    L"c:\\windows\\ime",
    L"c:\\windows\\schemas",
    L"c:\\program files",
    L"c:\\program files (x86)",
    L"c:\\programdata",
    L"c:\\recovery",
    L"c:\\$recycle.bin",
    L"c:\\system volume information",
    L"c:\\config.msi",
};

/*
 * 用户目录保护：按任意 Windows 账户名生效，不依赖当前用户名或环境变量。
 * 路径已由 is_denied 转成小写并统一反斜杠，这里匹配 c:\users\<name> 后的部分。
 */
static const wchar_t *g_user_deny_prefix[] = {
    L"\\documents",
    L"\\desktop",
    L"\\downloads",
    L"\\pictures",
    L"\\videos",
    L"\\music",
    L"\\onedrive",
    L"\\favorites",
    L"\\links",
    L"\\contacts",
    L"\\searches",
    L"\\saved games",
    L"\\.codex",
    L"\\.dsh",
    L"\\.ssh",
    L"\\.gnupg",
    L"\\.vscode",
    L"\\.cache\\codex-runtimes",
    L"\\.cache\\opencode",
    L"\\appdata\\local\\pnpm\\store",
    L"\\appdata\\local\\microsoft\\windows\\webcache",
};

/* 只拒绝该目录本身；其子目录仍可由白名单点名进入 */
static const wchar_t *g_user_deny_exact[] = {
    L"",
    L"\\appdata",
    L"\\appdata\\local",
    L"\\appdata\\roaming",
    L"\\appdata\\locallow",
    L"\\appdata\\local\\microsoft",
    L"\\appdata\\roaming\\microsoft",
    L"\\appdata\\local\\packages",
    L"\\.cache",
};

#define USER_DENY_PREFIX_N ((int)(sizeof(g_user_deny_prefix) / sizeof(g_user_deny_prefix[0])))
#define USER_DENY_EXACT_N  ((int)(sizeof(g_user_deny_exact) / sizeof(g_user_deny_exact[0])))

/* 只拒绝该目录本身（其子目录仍可点名清理） */
static const wchar_t *g_deny_exact[] = {
    L"c:\\",
    L"c:\\windows",
    L"c:\\windows\\temp",
    L"c:\\users",
};

#define DENY_PREFIX_N ((int)(sizeof(g_deny_prefix) / sizeof(g_deny_prefix[0])))
#define DENY_EXACT_N  ((int)(sizeof(g_deny_exact) / sizeof(g_deny_exact[0])))

/*
 * 受控例外：大区拒绝清单之下，只有这些点名目录允许清理。
 * 只是把「被大区拒绝误伤」的既有规则救回来，命中后仍需过规范化复核。
 */
static const wchar_t *g_allow_prefix[] = {
    L"c:\\windows\\temp",
    L"c:\\programdata\\microsoft\\windows\\wer\\reportqueue",
    L"c:\\programdata\\microsoft\\windows\\wer\\reportarchive",
    L"c:\\programdata\\package cache",
};
#define ALLOW_PREFIX_N ((int)(sizeof(g_allow_prefix) / sizeof(g_allow_prefix[0])))

static int is_denied(const wchar_t *path)
{
    wchar_t low[PATH_CAP];
    size_t i, len;

    for (i = 0; path[i] && i < PATH_CAP - 1; i++)
        low[i] = (path[i] == L'/') ? L'\\' : towlower(path[i]);
    low[i] = L'\0';
    len = wcslen(low);
    if (len < 10) return 1;                       /* 太短，肯定不对 */

    for (int k = 0; k < ALLOW_PREFIX_N; k++) {
        size_t n = wcslen(g_allow_prefix[k]);
        if (wcsncmp(low, g_allow_prefix[k], n) == 0 &&
            (low[n] == L'\0' || low[n] == L'\\'))
            return 0;
    }

    for (int k = 0; k < DENY_EXACT_N; k++)
        if (wcscmp(low, g_deny_exact[k]) == 0) return 1;

    for (int k = 0; k < DENY_PREFIX_N; k++) {
        size_t n = wcslen(g_deny_prefix[k]);
        if (wcsncmp(low, g_deny_prefix[k], n) == 0 &&
            (low[n] == L'\0' || low[n] == L'\\'))
            return 1;
    }

    /* 任意账户的敏感目录：c:\users\<name><tail> */
    {
        const wchar_t *root_prefix = L"c:\\users\\";
        size_t root_len = wcslen(root_prefix);
        if (wcsncmp(low, root_prefix, root_len) == 0) {
            const wchar_t *tail = low + root_len;
            const wchar_t *slash = wcschr(tail, L'\\');

            if (tail[0] == L'\0') return 1;                 /* c:\users\ */
            if (!slash) return 1;                           /* 账户根目录 */
            if (slash == tail) return 1;                    /* 空账户名，判异常 */
            if (slash[1] == L'\0') return 1;                /* 账户根目录带尾反斜杠 */

            for (int k = 0; k < USER_DENY_EXACT_N; k++)
                if (wcscmp(slash, g_user_deny_exact[k]) == 0) return 1;

            for (int k = 0; k < USER_DENY_PREFIX_N; k++) {
                size_t n = wcslen(g_user_deny_prefix[k]);
                if (wcsncmp(slash, g_user_deny_prefix[k], n) == 0 &&
                    (slash[n] == L'\0' || slash[n] == L'\\'))
                    return 1;
            }
        }
    }
    return 0;
}

/* ============================================================
 * 动态字符串数组
 * ============================================================ */

typedef struct {
    wchar_t **v;
    int n, cap;
} WList;

static void wl_init(WList *l) { l->v = NULL; l->n = 0; l->cap = 0; }

static void wl_free(WList *l)
{
    for (int i = 0; i < l->n; i++) free(l->v[i]);
    free(l->v);
    l->v = NULL; l->n = 0; l->cap = 0;
}

static int wl_add(WList *l, const wchar_t *s)
{
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 8;
        wchar_t **nv = (wchar_t **)realloc(l->v, (size_t)nc * sizeof(wchar_t *));
        if (!nv) return 0;
        l->v = nv;
        l->cap = nc;
    }
    /*
     * 多留 3 个字符的余量：路径展开时会在元素末尾追加 '\' 再截断，
     * 精确分配会在那里越界写坏堆（v2 首次编译后就是这样崩的）。
     */
    l->v[l->n] = (wchar_t *)calloc(wcslen(s) + 4, sizeof(wchar_t));
    if (!l->v[l->n]) return 0;
    wcscpy(l->v[l->n], s);
    l->n++;
    return 1;
}

/* ============================================================
 * 路径模式展开：%ENV% + 通配 + ';' 并列
 * ============================================================ */

/* 规则形状检查：末段必须有实义字符，禁止「扫光一整层」的模式 */
static int pattern_is_safe(const wchar_t *pattern)
{
    const wchar_t *p = pattern;

    while (*p) {
        const wchar_t *semi = wcschr(p, L';');
        size_t n = semi ? (size_t)(semi - p) : wcslen(p);
        wchar_t one[PATH_CAP];
        size_t L, j, ll;
        int has_literal = 0;

        if (n == 0 || n >= PATH_CAP) return 0;
        wcsncpy(one, p, n);
        one[n] = L'\0';

        L = n;
        while (L > 0 && (one[L - 1] == L'\\' || one[L - 1] == L'/')) L--;
        if (L >= 2 && L <= 3 && one[1] == L':') return 0;   /* 驱动器根不是目标 */
        j = L;
        while (j > 0 && one[j - 1] != L'\\' && one[j - 1] != L'/') j--;
        ll = L - j;
        if (ll == 0) return 0;
        for (size_t k = j; k < L; k++)
            if (one[k] != L'*' && one[k] != L'?') has_literal = 1;
        if (!has_literal) return 0;

        if (!semi) break;
        p = semi + 1;
    }
    return 1;
}

static void expand_one(const wchar_t *pat, WList *out)
{
    wchar_t full[PATH_CAP];
    wchar_t root[PATH_CAP];
    wchar_t comp[1024];
    size_t i = 0;
    WList cur;

    if (!expand_env(pat, full, PATH_CAP)) return;

    if (((full[0] >= L'A' && full[0] <= L'Z') || (full[0] >= L'a' && full[0] <= L'z')) &&
        full[1] == L':' && (full[2] == L'\\' || full[2] == L'/')) {
        root[0] = full[0]; root[1] = L':'; root[2] = L'\\'; root[3] = L'\0';
        i = 3;
    } else if (full[0] == L'\\' && full[1] == L'\\') {
        size_t j = 2;
        int bs = 0;
        for (; full[j]; j++) {
            if (full[j] == L'\\') {
                bs++;
                if (bs == 2) { j++; break; }
            }
        }
        if (j >= PATH_CAP) return;
        wcsncpy(root, full, j);
        root[j] = L'\0';
        i = j;
    } else {
        return;
    }

    wl_init(&cur);
    wl_add(&cur, root);

    while (full[i]) {
        size_t ci = 0;
        WList next;
        int has_wild;

        while (full[i] && full[i] != L'\\' && full[i] != L'/') {
            if (ci < 1023) comp[ci++] = full[i];
            i++;
        }
        while (full[i] == L'\\' || full[i] == L'/') i++;
        comp[ci] = L'\0';
        if (ci == 0) continue;

        has_wild = (wcschr(comp, L'*') != NULL) || (wcschr(comp, L'?') != NULL);
        wl_init(&next);

        for (int k = 0; k < cur.n; k++) {
            wchar_t base[PATH_CAP];
            _snwprintf(base, PATH_CAP - 1, L"%ls%ls", cur.v[k], comp);
            base[PATH_CAP - 1] = L'\0';

            if (!has_wild) {
                wl_add(&next, base);
            } else {
                WIN32_FIND_DATAW fd;
                HANDLE h = FindFirstFileW(base, &fd);
                if (h == INVALID_HANDLE_VALUE) continue;
                do {
                    wchar_t p2[PATH_CAP];
                    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                    if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                    _snwprintf(p2, PATH_CAP - 1, L"%ls%ls", cur.v[k], fd.cFileName);
                    p2[PATH_CAP - 1] = L'\0';
                    wl_add(&next, p2);
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
        }

        /* 补回分隔符，供下一轮拼接 */
        for (int k = 0; k < next.n; k++) {
            size_t len = wcslen(next.v[k]);
            if (len + 1 < PATH_CAP) {
                next.v[k][len] = L'\\';
                next.v[k][len + 1] = L'\0';
            }
        }

        wl_free(&cur);
        cur = next;
    }

    for (int k = 0; k < cur.n; k++) {
        size_t len = wcslen(cur.v[k]);
        if (len > 0 && cur.v[k][len - 1] == L'\\') cur.v[k][len - 1] = L'\0';
        if (is_dir(cur.v[k])) wl_add(out, cur.v[k]);   /* 只输出真实存在的目录 */
    }
    wl_free(&cur);
}

static void expand_pattern(const wchar_t *pattern, WList *out)
{
    const wchar_t *p = pattern;
    while (*p) {
        const wchar_t *semi = wcschr(p, L';');
        size_t n = semi ? (size_t)(semi - p) : wcslen(p);
        wchar_t one[PATH_CAP];
        if (n == 0 || n >= PATH_CAP) break;
        wcsncpy(one, p, n);
        one[n] = L'\0';
        expand_one(one, out);
        if (!semi) break;
        p = semi + 1;
    }
}

/* 已被前面规则认领的目录，避免重复统计与重复清理 */
static WList g_claimed;

static int claim_dir(const wchar_t *canon)
{
    for (int i = 0; i < g_claimed.n; i++)
        if (_wcsicmp(g_claimed.v[i], canon) == 0) return 0;
    return wl_add(&g_claimed, canon);
}

/* ============================================================
 * 统计与删除
 * ============================================================ */

typedef struct {
    unsigned long long bytes;
    unsigned long long files;
} Stat;

typedef struct {
    unsigned long long freed;
    unsigned long long deleted;
    unsigned long long skipped;
} DelStat;

/*
 * v1 每层递归在栈上放两个 32768 字符数组（约 128 KB/层），%TEMP% 里出现
 * 十几层深目录后就以 0xC00000FD（栈溢出）崩溃。现在所有递归层共用一份
 * 堆缓冲：进子目录追加，返回时截断，每层栈帧只有几百字节。
 */
static void stat_tree_rec(wchar_t *buf, size_t dirlen, Stat *st)
{
    WIN32_FIND_DATAW fd;
    HANDLE h;

    if (dirlen + 3 > PATH_CAP) return;
    wcscpy(buf + dirlen, L"\\*");
    h = FindFirstFileW(buf, &fd);
    buf[dirlen] = L'\0';
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        size_t nl;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        nl = wcslen(fd.cFileName);
        if (dirlen + 1 + nl > PATH_CAP) continue;
        buf[dirlen] = L'\\';
        wcscpy(buf + dirlen + 1, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                buf[dirlen] = L'\0';
                continue;
            }
            stat_tree_rec(buf, dirlen + 1 + nl, st);
        } else {
            st->bytes += ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            st->files++;
        }
        buf[dirlen] = L'\0';
    } while (FindNextFileW(h, &fd));

    FindClose(h);
    buf[dirlen] = L'\0';
}

static void stat_tree(const wchar_t *dir, Stat *st)
{
    wchar_t *buf = (wchar_t *)malloc(PATH_CAP * sizeof(wchar_t));
    if (!buf) return;
    if (!extend_path(dir, buf, PATH_CAP) || !is_dir(buf) || is_reparse(buf)) {
        free(buf);
        return;
    }
    stat_tree_rec(buf, wcslen(buf), st);
    free(buf);
}

/* 只读文件先清属性再删一次；仍失败就交给调用方计数跳过 */
static int delete_file_force(const wchar_t *path)
{
    DWORD a;
    if (DeleteFileW(path)) return 1;
    a = GetFileAttributesW(path);
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY)) {
        SetFileAttributesW(path, a & ~FILE_ATTRIBUTE_READONLY);
        if (DeleteFileW(path)) return 1;
    }
    return 0;
}

static void delete_tree_rec(wchar_t *buf, size_t dirlen, DelStat *d)
{
    WIN32_FIND_DATAW fd;
    HANDLE h;

    if (dirlen + 3 > PATH_CAP) return;
    wcscpy(buf + dirlen, L"\\*");
    h = FindFirstFileW(buf, &fd);
    buf[dirlen] = L'\0';
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        size_t nl;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        nl = wcslen(fd.cFileName);
        if (dirlen + 1 + nl > PATH_CAP) { d->skipped++; continue; }
        buf[dirlen] = L'\\';
        wcscpy(buf + dirlen + 1, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                d->skipped++;
                buf[dirlen] = L'\0';
                continue;
            }
            delete_tree_rec(buf, dirlen + 1 + nl, d);
            if (!RemoveDirectoryW(buf)) d->skipped++;
        } else {
            unsigned long long sz = ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            if (delete_file_force(buf)) {
                d->freed += sz;
                d->deleted++;
            } else {
                d->skipped++;
            }
        }
        buf[dirlen] = L'\0';
    } while (FindNextFileW(h, &fd));

    FindClose(h);
    buf[dirlen] = L'\0';
}

static void delete_tree(const wchar_t *dir, DelStat *d)
{
    wchar_t *buf = (wchar_t *)malloc(PATH_CAP * sizeof(wchar_t));
    if (!buf) return;
    if (!extend_path(dir, buf, PATH_CAP) || !is_dir(buf) || is_reparse(buf)) {
        free(buf);
        return;
    }
    delete_tree_rec(buf, wcslen(buf), d);
    free(buf);
}

static int file_older_than(const wchar_t *path, int days)
{
    HANDLE h = CreateFileW(path, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    FILETIME ft, now;
    ULARGE_INTEGER u, n;
    int ok;

    if (h == INVALID_HANDLE_VALUE) return 0;
    ok = GetFileTime(h, NULL, NULL, &ft);
    CloseHandle(h);
    if (!ok) return 0;

    u.LowPart = ft.dwLowDateTime;   u.HighPart = ft.dwHighDateTime;
    GetSystemTimeAsFileTime(&now);
    n.LowPart = now.dwLowDateTime;  n.HighPart = now.dwHighDateTime;
    if (n.QuadPart <= u.QuadPart) return 0;
    return (n.QuadPart - u.QuadPart) > (unsigned long long)days * 24ULL * 3600ULL * 10000000ULL;
}

static int mask_match_any(const wchar_t *name, const wchar_t *masks)
{
    const wchar_t *p = masks;
    while (p && *p) {
        const wchar_t *semi = wcschr(p, L';');
        size_t n = semi ? (size_t)(semi - p) : wcslen(p);
        wchar_t one[512];
        if (n > 0 && n < 512) {
            wcsncpy(one, p, n);
            one[n] = L'\0';
            if (wildmatch(name, one)) return 1;
        }
        if (!semi) break;
        p = semi + 1;
    }
    return 0;
}

/* 只处理 dir 的直接子文件（不递归），按掩码与最小天数过滤 */
static void files_in_dir(wchar_t *buf, size_t dirlen, const wchar_t *masks,
                         int min_age, int do_delete, Stat *st, DelStat *d)
{
    WIN32_FIND_DATAW fd;
    HANDLE h;

    if (dirlen + 3 > PATH_CAP) return;
    wcscpy(buf + dirlen, L"\\*");
    h = FindFirstFileW(buf, &fd);
    buf[dirlen] = L'\0';
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        size_t nl;
        unsigned long long sz;

        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (!mask_match_any(fd.cFileName, masks)) continue;

        nl = wcslen(fd.cFileName);
        if (dirlen + 1 + nl > PATH_CAP) { if (do_delete) d->skipped++; continue; }
        buf[dirlen] = L'\\';
        wcscpy(buf + dirlen + 1, fd.cFileName);

        if (min_age > 0 && !file_older_than(buf, min_age)) {
            buf[dirlen] = L'\0';
            continue;
        }

        sz = ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        if (do_delete) {
            if (delete_file_force(buf)) {
                d->freed += sz;
                d->deleted++;
            } else {
                d->skipped++;
            }
        } else {
            st->bytes += sz;
            st->files++;
        }
        buf[dirlen] = L'\0';
    } while (FindNextFileW(h, &fd));

    FindClose(h);
    buf[dirlen] = L'\0';
}

static void stat_files_matching(const wchar_t *dir, const wchar_t *masks, int min_age, Stat *st)
{
    wchar_t *buf = (wchar_t *)malloc(PATH_CAP * sizeof(wchar_t));
    if (!buf) return;
    if (!extend_path(dir, buf, PATH_CAP) || !is_dir(buf) || is_reparse(buf)) { free(buf); return; }
    files_in_dir(buf, wcslen(buf), masks, min_age, 0, st, NULL);
    free(buf);
}

static void delete_files_matching(const wchar_t *dir, const wchar_t *masks, int min_age, DelStat *d)
{
    wchar_t *buf = (wchar_t *)malloc(PATH_CAP * sizeof(wchar_t));
    if (!buf) return;
    if (!extend_path(dir, buf, PATH_CAP) || !is_dir(buf) || is_reparse(buf)) { free(buf); return; }
    files_in_dir(buf, wcslen(buf), masks, min_age, 1, NULL, d);
    free(buf);
}

/* ============================================================
 * 规则表
 * ============================================================ */

typedef enum { K_DIR, K_FILES } RuleKind;

typedef struct {
    const wchar_t *label;
    const wchar_t *pattern;   /* 支持 %ENV%、* ? 通配、';' 并列 */
    RuleKind       kind;
    const wchar_t *masks;     /* K_FILES：';' 分隔的通配掩码 */
    int            min_age;   /* K_FILES：只删 N 天前的，0 = 不限 */
    int            deep;      /* 1 = 仅 /deep 时清理 */
    int            admin;     /* 1 = 需要管理员权限 */

    /* 运行时 */
    unsigned long long bytes, files, freed, deleted, skipped;
    int dirs_matched, blocked, unsafe, present, disabled;
} Rule;

#define DIRR(l, p)   { .label = l, .pattern = p, .kind = K_DIR,   .masks = NULL, .min_age = 0, .deep = 0, .admin = 0 }
#define DIRA(l, p)   { .label = l, .pattern = p, .kind = K_DIR,   .masks = NULL, .min_age = 0, .deep = 0, .admin = 1 }
#define DIRD(l, p)   { .label = l, .pattern = p, .kind = K_DIR,   .masks = NULL, .min_age = 0, .deep = 1, .admin = 0 }
#define DIRDA(l, p)  { .label = l, .pattern = p, .kind = K_DIR,   .masks = NULL, .min_age = 0, .deep = 1, .admin = 1 }
#define FILR(l, p, m, a) { .label = l, .pattern = p, .kind = K_FILES, .masks = m, .min_age = a, .deep = 0, .admin = 0 }

#define CHROME_CACHE   L"%LOCALAPPDATA%\\Google\\Chrome\\User Data\\*\\Cache;" \
                       L"%LOCALAPPDATA%\\Google\\Chrome\\User Data\\*\\Code Cache;" \
                       L"%LOCALAPPDATA%\\Google\\Chrome\\User Data\\*\\GPUCache;" \
                       L"%LOCALAPPDATA%\\Google\\Chrome\\User Data\\*\\DawnCache;" \
                       L"%LOCALAPPDATA%\\Google\\Chrome\\User Data\\*\\DawnGraphiteCache;" \
                       L"%LOCALAPPDATA%\\Google\\Chrome\\User Data\\*\\DawnWebGPUCache;" \
                       L"%LOCALAPPDATA%\\Google\\Chrome\\User Data\\*\\GraphiteDawnCache;" \
                       L"%LOCALAPPDATA%\\Google\\Chrome\\User Data\\*\\GrShaderCache;" \
                       L"%LOCALAPPDATA%\\Google\\Chrome\\User Data\\*\\ShaderCache;" \
                       L"%LOCALAPPDATA%\\Google\\Chrome\\User Data\\*\\GPUPersistentCache;" \
                       L"%LOCALAPPDATA%\\Google\\Chrome\\User Data\\component_crx_cache;" \
                       L"%LOCALAPPDATA%\\Google\\Chrome\\User Data\\extensions_crx_cache;" \
                       L"%LOCALAPPDATA%\\Google\\Chrome\\User Data\\Crashpad;" \
                       L"%LOCALAPPDATA%\\Google\\Chrome\\User Data\\optimization_guide_model_store;" \
                       L"%LOCALAPPDATA%\\Google\\Chrome\\User Data\\OptGuideOnDeviceModel"

#define EDGE_CACHE     L"%LOCALAPPDATA%\\Microsoft\\Edge\\User Data\\*\\Cache;" \
                       L"%LOCALAPPDATA%\\Microsoft\\Edge\\User Data\\*\\Code Cache;" \
                       L"%LOCALAPPDATA%\\Microsoft\\Edge\\User Data\\*\\GPUCache;" \
                       L"%LOCALAPPDATA%\\Microsoft\\Edge\\User Data\\*\\DawnCache;" \
                       L"%LOCALAPPDATA%\\Microsoft\\Edge\\User Data\\*\\DawnGraphiteCache;" \
                       L"%LOCALAPPDATA%\\Microsoft\\Edge\\User Data\\*\\DawnWebGPUCache;" \
                       L"%LOCALAPPDATA%\\Microsoft\\Edge\\User Data\\*\\GraphiteDawnCache;" \
                       L"%LOCALAPPDATA%\\Microsoft\\Edge\\User Data\\*\\GrShaderCache;" \
                       L"%LOCALAPPDATA%\\Microsoft\\Edge\\User Data\\*\\ShaderCache;" \
                       L"%LOCALAPPDATA%\\Microsoft\\Edge\\User Data\\*\\GPUPersistentCache;" \
                       L"%LOCALAPPDATA%\\Microsoft\\Edge\\User Data\\component_crx_cache;" \
                       L"%LOCALAPPDATA%\\Microsoft\\Edge\\User Data\\extensions_crx_cache;" \
                       L"%LOCALAPPDATA%\\Microsoft\\Edge\\User Data\\Crashpad;" \
                       L"%LOCALAPPDATA%\\Microsoft\\Edge\\User Data\\optimization_guide_model_store"

#define QUARK_CACHE    L"%LOCALAPPDATA%\\Quark\\User Data\\*\\Cache;" \
                       L"%LOCALAPPDATA%\\Quark\\User Data\\*\\Code Cache;" \
                       L"%LOCALAPPDATA%\\Quark\\User Data\\*\\GPUCache;" \
                       L"%LOCALAPPDATA%\\Quark\\User Data\\*\\GraphiteDawnCache;" \
                       L"%LOCALAPPDATA%\\Quark\\User Data\\*\\DawnGraphiteCache;" \
                       L"%LOCALAPPDATA%\\Quark\\User Data\\*\\DawnWebGPUCache;" \
                       L"%LOCALAPPDATA%\\Quark\\User Data\\*\\GrShaderCache;" \
                       L"%LOCALAPPDATA%\\Quark\\User Data\\*\\ShaderCache;" \
                       L"%LOCALAPPDATA%\\Quark\\User Data\\*\\GPUPersistentCache;" \
                       L"%LOCALAPPDATA%\\Quark\\User Data\\Crashpad;" \
                       L"%LOCALAPPDATA%\\Quark\\User Data\\component_crx_cache;" \
                       L"%LOCALAPPDATA%\\Quark\\User Data\\extensions_crx_cache"

#define VSCODE_CACHE   L"%APPDATA%\\Code\\Cache;" \
                       L"%APPDATA%\\Code\\CachedData;" \
                       L"%APPDATA%\\Code\\Code Cache;" \
                       L"%APPDATA%\\Code\\GPUCache;" \
                       L"%APPDATA%\\Code\\DawnCache;" \
                       L"%APPDATA%\\Code\\DawnGraphiteCache;" \
                       L"%APPDATA%\\Code\\DawnWebGPUCache;" \
                       L"%APPDATA%\\Code\\GraphiteDawnCache;" \
                       L"%APPDATA%\\Code\\GrShaderCache;" \
                       L"%APPDATA%\\Code\\ShaderCache;" \
                       L"%APPDATA%\\Code\\CachedExtensionVSIXs;" \
                       L"%APPDATA%\\Code\\Crashpad;" \
                       L"%APPDATA%\\Code\\logs;" \
                       L"%APPDATA%\\Code\\User\\workspaceStorage\\*\\redhat.java"

#define TENANT_CACHE(n) L"%APPDATA%\\" n L"\\Cache;" \
                        L"%APPDATA%\\" n L"\\Code Cache;" \
                        L"%APPDATA%\\" n L"\\GPUCache;" \
                        L"%APPDATA%\\" n L"\\DawnCache;" \
                        L"%APPDATA%\\" n L"\\DawnGraphiteCache;" \
                        L"%APPDATA%\\" n L"\\DawnWebGPUCache;" \
                        L"%APPDATA%\\" n L"\\GraphiteDawnCache;" \
                        L"%APPDATA%\\" n L"\\GrShaderCache;" \
                        L"%APPDATA%\\" n L"\\ShaderCache;" \
                        L"%APPDATA%\\" n L"\\Crashpad;" \
                        L"%APPDATA%\\" n L"\\log"

/* Chromium/Electron 应用的缓存目录名（AppData 下一层收口；末段是固定名字） */
#define GENERIC_APPDATA_CACHE \
    L"%LOCALAPPDATA%\\*\\Cache;%APPDATA%\\*\\Cache;" \
    L"%LOCALAPPDATA%\\*\\Code Cache;%APPDATA%\\*\\Code Cache;" \
    L"%LOCALAPPDATA%\\*\\GPUCache;%APPDATA%\\*\\GPUCache;" \
    L"%LOCALAPPDATA%\\*\\DawnCache;%APPDATA%\\*\\DawnCache;" \
    L"%LOCALAPPDATA%\\*\\DawnGraphiteCache;%APPDATA%\\*\\DawnGraphiteCache;" \
    L"%LOCALAPPDATA%\\*\\DawnWebGPUCache;%APPDATA%\\*\\DawnWebGPUCache;" \
    L"%LOCALAPPDATA%\\*\\GraphiteDawnCache;%APPDATA%\\*\\GraphiteDawnCache;" \
    L"%LOCALAPPDATA%\\*\\GrShaderCache;%APPDATA%\\*\\GrShaderCache;" \
    L"%LOCALAPPDATA%\\*\\ShaderCache;%APPDATA%\\*\\ShaderCache;" \
    L"%LOCALAPPDATA%\\*\\Crashpad;%APPDATA%\\*\\Crashpad"

#define GENERIC_APPDATA_CACHE2 \
    L"%LOCALAPPDATA%\\*\\*\\Cache;%APPDATA%\\*\\*\\Cache"

static Rule g_rules[] = {
    /* —— 临时文件与系统 —— */
    DIRR (L"用户临时文件", L"%LOCALAPPDATA%\\Temp"),
    DIRA (L"Windows 临时文件", L"%WINDIR%\\Temp"),
    DIRA (L"Windows 更新下载缓存", L"%WINDIR%\\SoftwareDistribution\\Download"),
    DIRA (L"传递优化缓存", L"%WINDIR%\\ServiceProfiles\\NetworkService\\AppData\\Local\\Microsoft\\Windows\\DeliveryOptimization\\Cache"),
    DIRA (L"Windows 日志", L"%WINDIR%\\Logs"),
    DIRR (L"错误报告队列 (WER)", L"%LOCALAPPDATA%\\Microsoft\\Windows\\WER"),
    DIRR (L"崩溃转储", L"%LOCALAPPDATA%\\CrashDumps"),
    DIRR (L"系统网页缓存 (INetCache)", L"%LOCALAPPDATA%\\Microsoft\\Windows\\INetCache"),
    FILR (L"缩略图/图标缓存", L"%LOCALAPPDATA%\\Microsoft\\Windows\\Explorer", L"thumbcache_*.db;iconcache_*.db", 0),

    /* —— 图形着色器缓存 —— */
    DIRR (L"NVIDIA 着色器缓存", L"%LOCALAPPDATA%\\NVIDIA\\DXCache;%LOCALAPPDATA%\\NVIDIA\\GLCache;%LOCALAPPDATA%\\NVIDIA Corporation\\NV_Cache"),
    DIRR (L"DirectX 着色器缓存", L"%LOCALAPPDATA%\\D3DSCache;%LOCALAPPDATA%\\Microsoft\\DirectX Shader Cache"),
    DIRR (L"AMD/Intel 着色器缓存", L"%LOCALAPPDATA%\\AMD\\DxCache;%LOCALAPPDATA%\\AMD\\GLCache;%LOCALAPPDATA%\\AMD\\DxcCache;%LOCALAPPDATA%\\Intel\\ShaderCache"),

    /* —— 浏览器（Chromium 系）—— */
    DIRR (L"Chrome 缓存", CHROME_CACHE),
    DIRR (L"Edge 缓存", EDGE_CACHE),
    DIRR (L"夸克浏览器缓存", QUARK_CACHE),
    DIRR (L"Steam 内嵌浏览器缓存", L"%LOCALAPPDATA%\\Steam\\htmlcache"),

    /* —— 编辑器 —— */
    DIRR (L"VS Code 缓存", VSCODE_CACHE),

    /* —— 聊天/音乐/视频客户端 —— */
    DIRR (L"QQ 缓存", TENANT_CACHE(L"QQ")),
    DIRR (L"QQEX 缓存", TENANT_CACHE(L"QQEX")),
    DIRR (L"QQ 内嵌浏览器缓存",
          L"%APPDATA%\\QQ\\Partitions\\*\\Cache;%APPDATA%\\QQ\\Partitions\\*\\Code Cache;"
          L"%APPDATA%\\QQ\\Partitions\\*\\GPUCache;%APPDATA%\\QQ\\Partitions\\*\\DawnCache;"
          L"%APPDATA%\\QQ\\Partitions\\*\\DawnGraphiteCache;%APPDATA%\\QQ\\Partitions\\*\\DawnWebGPUCache;"
          L"%APPDATA%\\QQ\\Partitions\\*\\GrShaderCache;%APPDATA%\\QQ\\Partitions\\*\\ShaderCache;"
          L"%APPDATA%\\QQ\\Partitions\\*\\GPUPersistentCache;%APPDATA%\\QQ\\Partitions\\*\\Crashpad"),
    DIRR (L"微信新客户端日志与临时", L"%APPDATA%\\Tencent\\xwechat\\log;%APPDATA%\\Tencent\\xwechat\\crashinfo;%APPDATA%\\Tencent\\xwechat\\update"),
    DIRR (L"微信旧版日志", L"%APPDATA%\\Tencent\\WeChat\\log"),
    DIRR (L"QQ 临时目录", L"%APPDATA%\\Tencent\\QQNT\\STemp;%APPDATA%\\Tencent\\QQTempSys"),
    DIRR (L"腾讯系日志", L"%APPDATA%\\Tencent\\Logs;%APPDATA%\\Tencent\\QQLive\\Log"),
    DIRR (L"网易云音乐缓存", L"%LOCALAPPDATA%\\NetEase\\CloudMusic\\Cache;%LOCALAPPDATA%\\NetEase\\CloudMusic\\Temp;%LOCALAPPDATA%\\NetEase\\CloudMusic\\TempD;%LOCALAPPDATA%\\NetEase\\CloudMusic\\Log;%LOCALAPPDATA%\\NetEase\\CloudMusic\\dumps"),
    DIRR (L"哔哩哔哩直播姬缓存", L"%LOCALAPPDATA%\\bililive\\User Data\\Cache;%LOCALAPPDATA%\\bililive\\User Data\\Browser Cache *;%LOCALAPPDATA%\\bililive\\User Data\\Crash Reports"),
    DIRR (L"剪映缓存", L"%LOCALAPPDATA%\\JianyingPro\\User Data\\Cache;%LOCALAPPDATA%\\JianyingPro\\User Data\\Log;%LOCALAPPDATA%\\JianyingPro\\User Data\\Crash;%LOCALAPPDATA%\\JianyingPro\\User Data\\LVOPTmp"),
    DIRR (L"Lenovo Device Center 浏览器缓存", L"%LOCALAPPDATA%\\Lenovo\\devicecenter\\cefcache\\Cache;%LOCALAPPDATA%\\Lenovo\\devicecenter\\cefcache\\Code Cache"),

    /* —— 包管理器与开发者缓存 —— */
    DIRR (L"pnpm 元数据缓存", L"%LOCALAPPDATA%\\pnpm-cache"),
    DIRR (L"pip / uv 缓存", L"%LOCALAPPDATA%\\pip\\cache;%LOCALAPPDATA%\\uv\\cache"),
    DIRR (L"Yarn / Go 构建缓存", L"%LOCALAPPDATA%\\Yarn\\Cache;%LOCALAPPDATA%\\go-build"),
    DIRR (L"Tectonic 字体/宏包缓存", L"%LOCALAPPDATA%\\TectonicProject\\Tectonic\\cache"),

    /* —— 通用 Electron/Chromium 缓存（放在具体规则之后，避免重复统计）—— */
    DIRR (L"通用应用缓存（AppData 下一层）", GENERIC_APPDATA_CACHE),
    DIRR (L"通用应用缓存（AppData 下两层）", GENERIC_APPDATA_CACHE2),

    /* —— Windows 应用商店 —— */
    DIRR (L"Microsoft Store 应用缓存", L"%LOCALAPPDATA%\\Packages\\*\\LocalCache;%LOCALAPPDATA%\\Packages\\*\\TempState;%LOCALAPPDATA%\\Packages\\*\\AC\\Temp;%LOCALAPPDATA%\\Packages\\*\\AC\\INetCache"),

    /* —— 安装包残留 —— */
    FILR (L"更新器残留安装包（7 天前）",
          L"%LOCALAPPDATA%\\*-updater;%LOCALAPPDATA%\\*-updater\\pending;%LOCALAPPDATA%\\*-updater\\updater\\pending",
          L"*.exe;*.msi", 7),

    /* —— 第三方阅读器缩略图 —— */
    DIRR (L"PDF 阅读器缩略图缓存", L"%LOCALAPPDATA%\\fastpdf\\thumbpics;%LOCALAPPDATA%\\*\\thumbpics"),

    /* —— 2026-11-14 新增 —— */
    DIRR (L"Edge 更新器下载缓存", L"%LOCALAPPDATA%\\Microsoft\\EdgeUpdate\\Download;%LOCALAPPDATA%\\Microsoft\\EdgeUpdate\\Install"),
    DIRR (L"npm / Yarn 缓存", L"%LOCALAPPDATA%\\npm-cache;%APPDATA%\\npm-cache;%LOCALAPPDATA%\\Yarn\\Cache"),
    DIRR (L"Windows 安装器缓存", L"%LOCALAPPDATA%\\Downloaded Installations;%LOCALAPPDATA%\\Package Cache"),
    DIRA (L"系统错误报告队列", L"%PROGRAMDATA%\\Microsoft\\Windows\\WER\\ReportQueue;%PROGRAMDATA%\\Microsoft\\Windows\\WER\\ReportArchive"),
    DIRD (L"Rust / Gradle 依赖缓存", L"%USERPROFILE%\\.cargo\\registry\\cache;%USERPROFILE%\\.gradle\\caches"),
    DIRDA(L"旧系统回滚目录", L"%SystemDrive%\\Windows.old;%SystemDrive%\\$Windows.~BT;%SystemDrive%\\$Windows.~WS"),

    /* —— 深档：删后需要重新下载/重建 —— */
    DIRD (L"剪映素材组件库", L"%LOCALAPPDATA%\\JianyingPro\\User Data\\ComponentStore"),
    DIRD (L"Mamba/Conda 包缓存", L"%APPDATA%\\mamba\\pkgs;%USERPROFILE%\\.conda\\pkgs"),
    DIRDA(L"安装器包缓存 (ProgramData Package Cache)", L"%PROGRAMDATA%\\Package Cache"),
    DIRDA(L"Windows 预读取 (Prefetch)", L"%WINDIR%\\Prefetch"),
    DIRDA(L"字体缓存", L"%WINDIR%\\ServiceProfiles\\LocalService\\AppData\\Local\\FontCache"),
    DIRDA(L"Windows 安装日志 (Panther)", L"%WINDIR%\\Panther"),
    DIRD (L"Playwright 浏览器", L"%LOCALAPPDATA%\\ms-playwright"),
    DIRD (L"HuggingFace 模型缓存", L"%USERPROFILE%\\.cache\\huggingface"),
    DIRD (L"PyTorch Hub 缓存", L"%USERPROFILE%\\.cache\\torch"),
    DIRD (L"gdown 下载缓存", L"%USERPROFILE%\\.cache\\gdown"),
};

static const int g_rule_count = (int)(sizeof(g_rules) / sizeof(g_rules[0]));

/* ============================================================
 * 规则执行
 * ============================================================ */

static double gb(unsigned long long b) { return (double)b / 1073741824.0; }

static int is_elevated(void)
{
    HANDLE tok;
    TOKEN_ELEVATION e;
    DWORD sz = 0;
    BOOL ok;

    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return 0;
    ok = GetTokenInformation(tok, TokenElevation, &e, sizeof(e), &sz);
    CloseHandle(tok);
    return ok && e.TokenIsElevated;
}

static void relaunch_elevated(int deep)
{
    wchar_t exe[PATH_CAP];
    const wchar_t *args = deep ? L"/elevated /deep" : L"/elevated";
    INT_PTR rc;

    if (!GetModuleFileNameW(NULL, exe, PATH_CAP - 1)) {
        wline(L"  无法定位自身路径，改以当前权限继续。");
        return;
    }
    rc = (INT_PTR)ShellExecuteW(NULL, L"runas", exe, args, NULL, SW_SHOWNORMAL);
    if (rc <= 32) {
        wline(L"  提权失败（代码 %lld），改以当前权限继续。", (long long)rc);
    } else {
        wline(L"  已请求管理员权限，请在新窗口继续。");
    }
}

/* 安全过滤：返回 1 表示这个目录可以动 */
static int dir_is_cleanable(const wchar_t *d, int *why)
{
    wchar_t canon[PATH_CAP];
    if (!is_dir(d)) { *why = 0; return 0; }
    if (is_reparse(d)) { *why = 1; return 0; }          /* 重解析点：不跟 */
    if (is_denied(d)) { *why = 2; return 0; }           /* 拒绝清单 */
    if (!canonical_dir(d, canon, PATH_CAP)) { *why = 3; return 0; }  /* 打不开：多半无权限 */
    if (is_denied(canon)) { *why = 2; return 0; }       /* 规范化后仍在拒绝区 */
    return 1;
}

static void rule_measure(Rule *r)
{
    WList dirs;
    wl_init(&dirs);
    expand_pattern(r->pattern, &dirs);

    for (int i = 0; i < dirs.n; i++) {
        wchar_t canon[PATH_CAP];
        Stat st;
        int why = 0;

        if (!dir_is_cleanable(dirs.v[i], &why)) {
            if (why == 1) r->unsafe++;
            else if (why == 2) r->unsafe++;
            else if (why == 3) r->blocked++;
            continue;
        }
        if (!canonical_dir(dirs.v[i], canon, PATH_CAP)) { r->blocked++; continue; }
        if (!claim_dir(canon)) continue;                /* 已被前面的规则认领 */

        st.bytes = 0; st.files = 0;
        if (r->kind == K_DIR) stat_tree(dirs.v[i], &st);
        else stat_files_matching(dirs.v[i], r->masks, r->min_age, &st);

        r->bytes += st.bytes;
        r->files += st.files;
        r->dirs_matched++;
        if (st.files > 0) r->present = 1;
    }
    wl_free(&dirs);
}

static void rule_clean(Rule *r)
{
    WList dirs;
    wl_init(&dirs);
    expand_pattern(r->pattern, &dirs);

    for (int i = 0; i < dirs.n; i++) {
        DelStat ds;
        int why = 0;

        if (!dir_is_cleanable(dirs.v[i], &why)) continue;
        ds.freed = 0; ds.deleted = 0; ds.skipped = 0;
        if (r->kind == K_DIR) delete_tree(dirs.v[i], &ds);
        else delete_files_matching(dirs.v[i], r->masks, r->min_age, &ds);
        r->freed += ds.freed;
        r->deleted += ds.deleted;
        r->skipped += ds.skipped;
    }
    wl_free(&dirs);
}

/* ============================================================
 * 主流程
 * ============================================================ */

static void print_help(void)
{
    wline(L"");
    wline(L"  cclean.exe —— C 盘可再生缓存清理器");
    wline(L"");
    wline(L"  cclean.exe              预览清单 -> 询问 -> 清理");
    wline(L"  cclean.exe /preview     只列清单，不动任何文件");
    wline(L"  cclean.exe /yes         不询问，直接清理（计划任务用）");
    wline(L"  cclean.exe /deep        额外清理「删后需重新下载/重建」的项目");
    wline(L"  cclean.exe /elevate     以管理员身份重新运行");
    wline(L"  cclean.exe /dism        清理后跑一次 DISM 组件清理（需管理员）");
    wline(L"  cclean.exe /?           本帮助");
    wline(L"");
}

int wmain(int argc, wchar_t **argv)
{
    int             run_dism = 0;
    int preview = 0, assume_yes = 0, deep = 0;
    int want_elevate = 0, elevated_marker = 0, no_elevate = 0;
    int elevated;
    Rule *sorted[256];
    int sorted_n = 0, active_n = 0;
    unsigned long long total_bytes = 0, total_files = 0;
    ULARGE_INTEGER free0, free1, total0;
    const wchar_t *mode;

    for (int i = 1; i < argc; i++) {
        const wchar_t *a = argv[i];
        if (!_wcsicmp(a, L"/preview") || !_wcsicmp(a, L"-p") || !_wcsicmp(a, L"/list")) preview = 1;
        else if (!_wcsicmp(a, L"/yes") || !_wcsicmp(a, L"-y")) assume_yes = 1;
        else if (!_wcsicmp(a, L"/deep") || !_wcsicmp(a, L"-d")) deep = 1;
        else if (!_wcsicmp(a, L"/elevate")) want_elevate = 1;
        else if (!_wcsicmp(a, L"/elevated")) elevated_marker = 1;
        else if (!_wcsicmp(a, L"/dism")) run_dism = 1;
        else if (!_wcsicmp(a, L"/noelevate")) no_elevate = 1;
        else if (!_wcsicmp(a, L"/?") || !_wcsicmp(a, L"/help") || !_wcsicmp(a, L"-h")) {
            g_out = GetStdHandle(STD_OUTPUT_HANDLE);
            DWORD m;
            g_is_console = GetConsoleMode(g_out, &m) ? 1 : 0;
            if (g_is_console) SetConsoleOutputCP(CP_UTF8);
            print_help();
            return 0;
        }
    }

    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    {
        DWORD m;
        g_is_console = GetConsoleMode(g_out, &m) ? 1 : 0;
        if (g_is_console) SetConsoleOutputCP(CP_UTF8);
    }

    /* 规则形状检查：不安全的模式直接禁用，宁少做不多做 */
    for (int i = 0; i < g_rule_count; i++) {
        if (!pattern_is_safe(g_rules[i].pattern)) {
            g_rules[i].disabled = 1;
            wline(L"  [警告] 规则「%ls」的形状不安全，本次已禁用。", g_rules[i].label);
        }
    }

    elevated = is_elevated();

    if (want_elevate && !elevated && !elevated_marker) {
        relaunch_elevated(deep);
        return 0;
    }

    mode = preview ? L"预览" : (assume_yes ? L"静默" : L"交互");
    GetDiskFreeSpaceExW(L"C:\\", &free0, &total0, NULL);

    wline(L"");
    wline(L"  C 盘可再生缓存清理器  v2.2.1    %ls模式%ls", mode, elevated ? L"（管理员）" : L"");
    wline(L"  ----------------------------------------------------------------");
    wline(L"  清理前 C 盘可用: %.2f GB / %.2f GB", gb(free0.QuadPart), gb(total0.QuadPart));
    wline(L"");

    /* 建立本次要跑的规则列表 */
    for (int i = 0; i < g_rule_count; i++) {
        Rule *r = &g_rules[i];
        if (r->disabled) continue;
        if (r->deep && !deep) continue;
        sorted[sorted_n++] = r;            /* 先借用，测量后再排序 */
        active_n++;
        if (sorted_n >= 256) break;
    }

    /* 测量 */
    for (int i = 0; i < active_n; i++) {
        if (g_is_console) wfmt(L"\r  正在测量 %2d/%d ...            ", i + 1, active_n);
        rule_measure(sorted[i]);
    }
    if (g_is_console && active_n > 0) wout(L"\r                                                        \r");

    /* 按体积降序（简单插入排序，规则数量级很小） */
    for (int i = 1; i < sorted_n; i++) {
        Rule *key = sorted[i];
        int j = i - 1;
        while (j >= 0 && sorted[j]->bytes < key->bytes) {
            sorted[j + 1] = sorted[j];
            j--;
        }
        sorted[j + 1] = key;
    }
    /* 把 present 的、以及「需管理员却没测到」的排在前面，其余不显示 */
    wline(L"  序号  项目                                可清理        文件数   备注");
    wline(L"  ----  ----------------------------------  ------------  --------  ----------");

    {
        int shown = 0;
        for (int i = 0; i < sorted_n; i++) {
            Rule *r = sorted[i];
            const wchar_t *note = L"";
            if (!r->present && !(r->admin && r->blocked > 0)) continue;
            if (r->present && r->admin) note = L"系统级";
            else if (r->present && r->deep) note = L"深档";
            else if (!r->present && r->admin && r->blocked > 0) note = L"需管理员";
            else if (r->admin) note = L"系统级";

            wfmt(L"  %3d  ", ++shown);
            wpad(r->label, 34);
            if (r->present)
                wfmt(L"  %8.2f GB  %8llu  %ls\n", gb(r->bytes), r->files, note);
            else
                wfmt(L"  %11ls  %8ls  %ls\n", L"—", L"—", note);

            if (r->present) {
                total_bytes += r->bytes;
                total_files += r->files;
            }
        }
        if (shown == 0) wline(L"      （没有命中任何已登记的可清理目录）");
    }

    wline(L"");
    wline(L"  可清理合计: %.2f GB / %llu 个文件", gb(total_bytes), total_files);

    /* 非深档模式：顺带量一下深档规模（只显示，不进本次清理） */
    if (!deep) {
        unsigned long long deep_bytes = 0, deep_files = 0;
        for (int i = 0; i < g_rule_count; i++) {
            Rule *r = &g_rules[i];
            if (r->disabled || !r->deep) continue;
            rule_measure(r);
            if (r->present) { deep_bytes += r->bytes; deep_files += r->files; }
        }
        if (deep_bytes > 0)
            wline(L"  深档另有可清理: %.2f GB / %llu 个文件（加 /deep 查看并清理）",
                  gb(deep_bytes), deep_files);
    }
    wline(L"");

    if (preview) {
        wline(L"  预览模式：未删除任何文件。");
        wline(L"");
        return 0;
    }
    if (total_bytes == 0 && !assume_yes) {
        wline(L"  没有可清理的内容。");
        wline(L"");
        return 0;
    }

    /* 询问 */
    if (!assume_yes) {
        int proceed = 0;
        if (!elevated && !no_elevate) {
            wout(L"  [e] 以管理员身份重新运行并清理   [y] 以当前权限清理   [N] 取消 > ");
            if (g_is_console) {
                int c = _getch();
                wout(L"\n\n");
                if (c == L'e' || c == L'E') {
                    relaunch_elevated(deep);
                    return 0;
                }
                proceed = (c == L'y' || c == L'Y');
            } else {
                char line[64] = { 0 };
                wout(L"\n\n");
                if (fgets(line, sizeof(line), stdin)) {
                    if (line[0] == 'e' || line[0] == 'E') { relaunch_elevated(deep); return 0; }
                    proceed = (line[0] == 'y' || line[0] == 'Y');
                }
            }
        } else {
            wout(L"  确认清理以上内容？(y/N) ");
            if (g_is_console) {
                int c = _getch();
                proceed = (c == L'y' || c == L'Y');
            } else {
                char line[64] = { 0 };
                if (fgets(line, sizeof(line), stdin)) proceed = (line[0] == 'y' || line[0] == 'Y');
            }
            wout(L"\n\n");
        }
        if (!proceed) {
            wline(L"  已取消，未删除任何文件。");
            wline(L"");
            return 0;
        }
    }

    /* 清理 */
    {
        unsigned long long freed = 0, deleted = 0, skipped = 0;
        for (int i = 0; i < sorted_n; i++) {
            Rule *r = sorted[i];
            if (!r->present) continue;
            rule_clean(r);
            wfmt(L"  ");
            wpad(r->label, 34);
            wfmt(L"  释放 %7.2f GB  (删除 %llu, 跳过 %llu)\n",
                 gb(r->freed), r->deleted, r->skipped);
            freed += r->freed;
            deleted += r->deleted;
            skipped += r->skipped;
        }

        GetDiskFreeSpaceExW(L"C:\\", &free1, &total0, NULL);

        wline(L"");
        wline(L"  ----------------------------------------------------------------");
        wline(L"  本次释放: %.2f GB（删除 %llu 个文件，跳过 %llu 个被占用/无权限的）",
              gb(freed), deleted, skipped);
        wline(L"  清理后 C 盘可用: %.2f GB（清理前 %.2f GB，增加 %.2f GB）",
              gb(free1.QuadPart), gb(free0.QuadPart),
              gb(free1.QuadPart > free0.QuadPart ? free1.QuadPart - free0.QuadPart : 0));
        wline(L"");

        /* 追加日志，便于日后对账 */
        {
            wchar_t logpath[PATH_CAP];
            wchar_t exe[PATH_CAP];
            DWORD n = GetModuleFileNameW(NULL, exe, PATH_CAP - 1);
            if (n > 0) {
                wchar_t *slash = wcsrchr(exe, L'\\');
                if (slash) *slash = L'\0';
                _snwprintf(logpath, PATH_CAP - 1, L"%ls\\cclean.log", exe);
                logpath[PATH_CAP - 1] = L'\0';
                FILE *fp = _wfopen(logpath, L"a, ccs=UTF-8");
                if (fp) {
                    SYSTEMTIME st;
                    GetLocalTime(&st);
                    fwprintf(fp, L"[%04d-%02d-%02d %02d:%02d:%02d] 模式=%ls 释放=%.2f GB 删除=%llu 跳过=%llu C盘可用=%.2f GB（前 %.2f GB）\n",
                             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
                             mode, gb(freed), deleted, skipped,
                             gb(free1.QuadPart), gb(free0.QuadPart));
                    for (int i = 0; i < sorted_n; i++) {
                        if (!sorted[i]->present || sorted[i]->deleted == 0) continue;
                        fwprintf(fp, L"    %-34ls %7.2f GB / %llu 个\n",
                                 sorted[i]->label, gb(sorted[i]->freed), sorted[i]->deleted);
                    }
                    fclose(fp);
                }
            }
        }
    }

    if (run_dism) {
        wline(L"");
        wline(L"  正在运行 DISM 组件清理（几分钟，别关窗口）...");
        int rc = _wsystem(L"dism.exe /Online /Cleanup-Image /StartComponentCleanup");
        wline(L"  DISM 退出码 %d%ls", rc, rc == 0 ? L"" : L"（多半是缺管理员权限）");
        wline(L"");
    }
    if (g_is_console) {
        wline(L"  按任意键退出...");
        _getch();
    }
    return 0;
}
