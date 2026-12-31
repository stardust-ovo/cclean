/*
 * cclean 回归测试
 *
 * 覆盖：80 层深目录 + >260 字符长路径不爆栈、通配匹配、拒绝清单、规则形状检查、
 *       模式展开、掩码与天数过滤、被占用文件只跳过不中断。
 *
 * 编译与运行：在仓库根执行 build.ps1（会编译两个程序并运行本测试）。
 * 期望输出：PASS，退出码 0。
 */
#define CCLEAN_LEGACY_TEST
#include "../src/cclean.c"

/* 测试根放测试 exe 同目录，不绑定固定盘符或仓库路径 */
static wchar_t TESTROOT[4200];

static int g_fail = 0;

static void chk(int cond, const wchar_t *msg)
{
    if (!cond) {
        g_fail++;
        wprintf(L"  FAIL: %ls\n", msg);
    }
}

static int write_file(const wchar_t *path, const char *data, DWORD len)
{
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD wrote;
    if (h == INVALID_HANDLE_VALUE) return 0;
    WriteFile(h, data, len, &wrote, NULL);
    CloseHandle(h);
    return 1;
}

static void rm_root(void)
{
    DelStat d;
    d.freed = 0; d.deleted = 0; d.skipped = 0;
    if (is_dir(TESTROOT)) {
        delete_tree(TESTROOT, &d);
        RemoveDirectoryW(TESTROOT);
    }
}

int main(void)
{
    wchar_t buf[4200];
    wchar_t tmpdir[MAX_PATH];
    Stat st;
    DelStat d;
    WList l;

    {
        wchar_t *slash;
        DWORD mn = GetModuleFileNameW(NULL, tmpdir, MAX_PATH);
        if (mn == 0 || mn >= MAX_PATH) { wprintf(L"FAILED: GetModuleFileNameW\n"); return 2; }
        slash = wcsrchr(tmpdir, L'\\');
        if (!slash) { wprintf(L"FAILED: test exe path\n"); return 2; }
        slash[1] = L'\0';
        _snwprintf(TESTROOT, 4199, L"%lsselftest_root_%lu_%llu", tmpdir,GetCurrentProcessId(),GetTickCount64());
        TESTROOT[4199] = L'\0';
    }
    if(!CreateDirectoryW(TESTROOT,NULL))return 2;

    /* ---------- 1. 深目录 + 长路径 ---------- */
    {
        wchar_t deep[4200];
        int i, created = 1;
        CreateDirectoryW(TESTROOT, NULL);
        wcscpy(deep, L"\\\\?\\");
        wcscat(deep, TESTROOT);
        for (i = 0; i < 80; i++) {
            wchar_t num[16], f[4300];
            wcscat(deep, L"\\d");
            _snwprintf(num, 16, L"%d", i);
            wcscat(deep, num);
            if (!CreateDirectoryW(deep, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) { created = 0; break; }
            _snwprintf(f, 4300, L"%ls\\f%d.txt", deep, i);
            if (!write_file(f, "0123456789", 10)) { created = 0; break; }
        }
        chk(created, L"create 80-level deep tree");
        chk(wcslen(deep) > 260, L"deep path longer than 260 chars");

        st.bytes = 0; st.files = 0;
        stat_tree(TESTROOT, &st);
        chk(st.files == 80 && st.bytes == 800, L"deep stat = 80 files / 800 bytes");

        d.freed = 0; d.deleted = 0; d.skipped = 0;
        delete_tree(TESTROOT, &d);
        chk(d.deleted == 80 && d.skipped == 0 && d.freed == 800, L"deep delete = 80/0/800");
        chk(RemoveDirectoryW(TESTROOT) != 0, L"root removable after delete");
    }

    /* ---------- 2. 通配匹配 ---------- */
    chk(wildmatch(L"thumbcache_abc.db", L"thumbcache_*.db") == 1, L"wildmatch thumbcache hit");
    chk(wildmatch(L"iconcache_x.db", L"thumbcache_*.db") == 0, L"wildmatch thumbcache miss");
    chk(wildmatch(L"INSTALLER.EXE", L"installer.exe") == 1, L"mask case-insensitive");
    chk(wildmatch(L"temp-setup.exe", L"*.exe") == 1, L"wildmatch *.exe hit");
    chk(wildmatch(L"a/b", L"a?b") == 1, L"wildmatch ? single char");

    /* ---------- 3. 拒绝清单（机器级路径） ---------- */
    chk(is_denied(L"C:\\Windows\\System32") == 1, L"deny System32");
    chk(is_denied(L"C:\\Windows\\System32\\drivers") == 1, L"deny System32 child");
    chk(is_denied(L"C:\\ProgramData\\Foo") == 1, L"deny ProgramData");
    chk(is_denied(L"C:\\Windows\\Temp") == 0, L"allow Windows Temp target");
    chk(is_denied(L"C:\\Windows\\Temp\\x") == 0, L"allow Windows Temp child");
    chk(is_denied(L"C:\\ProgramData\\Microsoft\\Windows\\WER\\ReportQueue") == 0, L"allow WER ReportQueue");
    chk(is_denied(L"C:\\ProgramData\\Microsoft\\Windows\\WER\\ReportQueue\\x") == 0, L"allow WER child");
    chk(is_denied(L"C:\\ProgramData\\Microsoft\\Windows\\WER\\Other") == 1, L"deny WER Other");
    chk(is_denied(L"C:\\ProgramData\\Package Cache") == 0, L"allow ProgramData Package Cache");
    chk(is_denied(L"C:\\ProgramData\\Package Cache\\x") == 0, L"allow Package Cache child");
    chk(is_denied(L"C:\\ProgramData\\SomethingElse") == 1, L"deny other ProgramData");

    /* ---------- 3a. 用户目录保护：不绑定具体用户名 ---------- */
    chk(is_denied(L"C:\\Users\\alice\\Documents\\x") == 1, L"deny Documents (alice)");
    chk(is_denied(L"C:\\Users\\bob\\Desktop\\x") == 1, L"deny Desktop (bob)");
    chk(is_denied(L"C:\\Users\\张三\\Downloads\\x") == 1, L"deny Downloads (non-ASCII name)");
    chk(is_denied(L"C:\\Users\\alice\\.codex\\sessions") == 1, L"deny .codex");
    chk(is_denied(L"C:\\Users\\bob\\.dsh\\logs") == 1, L"deny .dsh");
    chk(is_denied(L"C:\\Users\\alice\\.ssh\\id_rsa") == 1, L"deny .ssh");
    chk(is_denied(L"C:\\Users\\alice\\.cache") == 1, L"deny .cache root");
    chk(is_denied(L"C:\\Users\\alice\\AppData\\Local\\pnpm\\store\\v3") == 1, L"deny pnpm store");
    chk(is_denied(L"C:\\Users\\alice\\AppData\\Local\\Microsoft\\Windows\\WebCache\\x") == 1, L"deny WebCache child");
    chk(is_denied(L"C:\\Users\\alice") == 1, L"deny profile root");
    chk(is_denied(L"C:\\Users\\alice\\") == 1, L"deny profile root with slash");
    chk(is_denied(L"C:\\Users\\alice\\AppData") == 1, L"deny AppData root");
    chk(is_denied(L"C:\\Users\\alice\\AppData\\Local") == 1, L"deny Local root");
    chk(is_denied(L"C:\\Users\\alice\\AppData\\Local\\Microsoft") == 1, L"deny Microsoft root");
    chk(is_denied(L"C:\\Users\\alice\\AppData\\Local\\Packages") == 1, L"deny Packages root");
    chk(is_denied(L"c:/users/carol/documents/taxes") == 1, L"deny forward-slash path");
    chk(is_denied(L"C:\\Users\\alice\\DocumentsBackup\\x") == 0, L"allow sibling DocumentsBackup");
    chk(is_denied(L"C:\\Users\\alice\\AppData\\Local\\Temp") == 0, L"allow Temp");
    chk(is_denied(L"C:\\Users\\alice\\AppData\\Local\\Temp\\x") == 0, L"allow Temp child");
    chk(is_denied(L"C:\\Users\\alice\\.cache\\huggingface") == 0, L"allow .cache child");
    chk(is_denied(L"C:\\Users\\alice\\AppData\\Local\\Packages\\X\\LocalCache") == 0, L"allow Packages LocalCache");
    chk(is_denied(L"C:\\Users\\alice\\AppData\\Local\\Microsoft\\EdgeUpdate\\Download") == 0, L"allow EdgeUpdate under Microsoft");

    /* ---------- 3b. 规则表形状全绿 ---------- */
    for (int i = 0; i < g_rule_count; i++)
        chk(pattern_is_safe(g_rules[i].pattern) == 1, g_rules[i].label);

    /* ---------- 4. 规则形状 ---------- */
    chk(pattern_is_safe(L"%LOCALAPPDATA%\\Temp") == 1, L"pattern safe: normal path");
    chk(pattern_is_safe(L"%LOCALAPPDATA%\\*") == 0, L"pattern unsafe: wildcard only");
    chk(pattern_is_safe(L"C:\\") == 0, L"pattern unsafe: drive root");
    chk(pattern_is_safe(L"%LOCALAPPDATA%\\*-updater") == 1, L"pattern safe: *-updater");
    chk(pattern_is_safe(L"%APPDATA%\\Code\\logs") == 1, L"pattern safe: logs");

    /* ---------- 5. 模式展开 ---------- */
    {
        wchar_t p[4200];
        CreateDirectoryW(TESTROOT, NULL);
        _snwprintf(buf, 4200, L"%ls\\x1", TESTROOT);              CreateDirectoryW(buf, NULL);
        _snwprintf(buf, 4200, L"%ls\\x1\\Cache", TESTROOT);       CreateDirectoryW(buf, NULL);
        _snwprintf(buf, 4200, L"%ls\\x2", TESTROOT);              CreateDirectoryW(buf, NULL);
        _snwprintf(buf, 4200, L"%ls\\x2\\Cache", TESTROOT);       CreateDirectoryW(buf, NULL);
        _snwprintf(buf, 4200, L"%ls\\x2\\Code Cache", TESTROOT);  CreateDirectoryW(buf, NULL);
        _snwprintf(buf, 4200, L"%ls\\x3", TESTROOT);              CreateDirectoryW(buf, NULL);

        wl_init(&l);
        _snwprintf(p, 4200, L"%ls\\*\\Cache", TESTROOT);
        expand_pattern(p, &l);
        chk(l.n == 2, L"expand root wildcard = 2 dirs");
        wl_free(&l);

        wl_init(&l);
        _snwprintf(p, 4200, L"%ls\\*\\Code Cache;%ls\\*\\Cache", TESTROOT, TESTROOT);
        expand_pattern(p, &l);
        chk(l.n == 3, L"expand semicolon list = 3 dirs");
        wl_free(&l);

        wl_init(&l);
        _snwprintf(p, 4200, L"%%NO_SUCH_ENV%%\\Temp");
        expand_pattern(p, &l);
        chk(l.n == 0, L"expand unknown env = 0");
        wl_free(&l);
    }

    /* ---------- 6. 掩码 + 天数过滤 + 占用文件 ---------- */
    {
        wchar_t base[4200], f1[4200], f2[4200], f3[4200], canon[PATH_CAP];
        FILETIME old;
        ULARGE_INTEGER u;
        HANDLE h;

        CreateDirectoryW(TESTROOT, NULL);
        _snwprintf(base, 4200, L"%ls\\filt", TESTROOT);
        CreateDirectoryW(base, NULL);
        _snwprintf(f1, 4200, L"%ls\\old.msi", base);
        _snwprintf(f2, 4200, L"%ls\\new.msi", base);
        _snwprintf(f3, 4200, L"%ls\\keep.txt", base);
        chk(write_file(f1, "0123456789", 10), L"create old.msi");
        chk(write_file(f2, "0123456789", 10), L"create new.msi");
        chk(write_file(f3, "0123456789", 10), L"create keep.txt");

        st.bytes = 0; st.files = 0;
        stat_files_matching(base, L"*.msi", 0, &st);
        chk(st.files == 2, L"age 0 counts both msi");

        GetSystemTimeAsFileTime(&old);
        u.LowPart = old.dwLowDateTime; u.HighPart = old.dwHighDateTime;
        u.QuadPart -= 30ULL * 24ULL * 3600ULL * 10000000ULL;
        old.dwLowDateTime = u.LowPart; old.dwHighDateTime = u.HighPart;
        h = CreateFileW(f1, FILE_WRITE_ATTRIBUTES, 0, NULL, OPEN_EXISTING, 0, NULL);
        chk(h != INVALID_HANDLE_VALUE, L"open old.msi to set time");
        if (h != INVALID_HANDLE_VALUE) { SetFileTime(h, NULL, NULL, &old); CloseHandle(h); }

        st.bytes = 0; st.files = 0;
        stat_files_matching(base, L"*.msi", 7, &st);
        chk(st.files == 1 && st.bytes == 10, L"age 7 keeps only old.msi");

        h = CreateFileW(f2, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
        chk(h != INVALID_HANDLE_VALUE, L"open new.msi exclusively");
        d.freed = 0; d.deleted = 0; d.skipped = 0;
        delete_files_matching(base, L"*.msi", 0, &d);
        chk(d.deleted == 1 && d.skipped == 1, L"locked file skipped, other deleted");
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);

        /* 只读文件：清属性后删除 */
        SetFileAttributesW(f3, FILE_ATTRIBUTE_READONLY);
        d.freed = 0; d.deleted = 0; d.skipped = 0;
        delete_files_matching(base, L"keep.txt", 0, &d);
        chk(d.deleted == 1 && d.skipped == 0, L"read-only file deleted after clearing attribute");

        chk(canonical_dir(base, canon, PATH_CAP) == 1, L"canonical dir ok");
        chk(wcsstr(canon, L"filt") != NULL, L"canonical points at filt");
        chk(wcsncmp(canon, L"\\\\?\\", 4) != 0, L"canonical strips device prefix");
    }

    rm_root();
    if (g_fail == 0) {
        wprintf(L"PASS\n");
        return 0;
    }
    wprintf(L"FAILED: %d 项\n", g_fail);
    return 1;
}
