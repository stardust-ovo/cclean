/*
 * cclean_gui.c —— cclean 桌面版（纯 Win32，零第三方依赖）
 *
 * 直接复用 cclean.c 里的白名单规则表、度量与清理引擎：
 *   - 启动自动扫描（非深档），列出可清理项、体积、文件数
 *   - 勾选「包含深档」重新扫描深档项目
 *   - 「清理以上项目」先弹确认，再在后台线程清理，完成后弹结果并自动重扫
 *   - 「以管理员身份运行」通过 UAC 重启自身
 *
 * 构建见 build.ps1；入口 wWinMain，链接 comctl32（ListView）。
 */
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include "cclean.c"
#include <commctrl.h>

#define WM_APP_DONE (WM_APP + 1)

#define IDC_HEADER 1001
#define IDC_DEEP   1002
#define IDC_LIST   1003
#define IDC_TOTAL  1004
#define IDC_STATUS 1005
#define IDC_SCAN   1006
#define IDC_CLEAN  1007
#define IDC_ELEV   1008

static HWND g_hwnd = NULL;
static HWND g_header = NULL, g_deep = NULL, g_list = NULL, g_total = NULL, g_status = NULL;
static HWND g_scan = NULL, g_clean = NULL, g_elev = NULL;
static HFONT g_font = NULL, g_font_bold = NULL;
static int   g_dpi = 96;
static volatile LONG g_busy = 0;

typedef struct {
    int deep;
    int do_clean;
    unsigned long long total_bytes, total_files;
    unsigned long long freed, deleted, skipped;
    ULARGE_INTEGER f0, f1;
} Job;
static Job g_job;

static int S(int v) { return MulDiv(v, g_dpi, 96); }

static int rule_selected(const Rule *r)
{
    if (r->disabled) return 0;
    if (r->deep && !g_job.deep) return 0;
    return 1;
}

static void rules_reset(void)
{
    for (int i = 0; i < g_rule_count; i++) {
        Rule *r = &g_rules[i];
        r->bytes = 0;
        r->files = 0;
        r->freed = 0;
        r->deleted = 0;
        r->skipped = 0;
        r->dirs_matched = 0;
        r->blocked = 0;
        r->unsafe = 0;
        r->present = 0;
    }
    wl_free(&g_claimed);
    wl_init(&g_claimed);
}

static void apply_rule_safety(void)
{
    for (int i = 0; i < g_rule_count; i++) {
        if (!pattern_is_safe(g_rules[i].pattern)) g_rules[i].disabled = 1;
    }
}

static void write_gui_log(void)
{
    wchar_t exe[PATH_CAP], logpath[PATH_CAP];
    DWORD n = GetModuleFileNameW(NULL, exe, PATH_CAP - 1);
    wchar_t *slash;
    FILE *fp;
    SYSTEMTIME st;

    if (n == 0 || n >= PATH_CAP - 1) return;
    slash = wcsrchr(exe, L'\\');
    if (!slash) return;
    *slash = L'\0';
    _snwprintf(logpath, PATH_CAP - 1, L"%ls\\cclean.log", exe);
    logpath[PATH_CAP - 1] = L'\0';
    fp = _wfopen(logpath, L"a, ccs=UTF-8");
    if (!fp) return;

    GetLocalTime(&st);
    fwprintf(fp, L"[%04d-%02d-%02d %02d:%02d:%02d] 模式=桌面%ls 释放=%.2f GB 删除=%llu 跳过=%llu C盘可用=%.2f GB（前 %.2f GB）\n",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
             g_job.deep ? L"深档" : L"默认",
             gb(g_job.freed), g_job.deleted, g_job.skipped,
             gb(g_job.f1.QuadPart), gb(g_job.f0.QuadPart));
    for (int i = 0; i < g_rule_count; i++) {
        Rule *r = &g_rules[i];
        if (r->freed == 0 && r->deleted == 0) continue;
        fwprintf(fp, L"    %-34ls %7.2f GB / %llu 个\n",
                 r->label, gb(r->freed), r->deleted);
    }
    fclose(fp);
}

static DWORD WINAPI job_thread(LPVOID param)
{
    unsigned long long tb = 0, tf = 0;
    (void)param;

    GetDiskFreeSpaceExW(L"C:\\", &g_job.f0, NULL, NULL);
    rules_reset();

    for (int i = 0; i < g_rule_count; i++) {
        Rule *r = &g_rules[i];
        if (!rule_selected(r)) continue;
        rule_measure(r);
        if (r->present) {
            tb += r->bytes;
            tf += r->files;
        }
    }
    g_job.total_bytes = tb;
    g_job.total_files = tf;

    if (g_job.do_clean) {
        unsigned long long freed = 0, deleted = 0, skipped = 0;
        for (int i = 0; i < g_rule_count; i++) {
            Rule *r = &g_rules[i];
            if (!rule_selected(r) || !r->present) continue;
            rule_clean(r);
            freed += r->freed;
            deleted += r->deleted;
            skipped += r->skipped;
        }
        g_job.freed = freed;
        g_job.deleted = deleted;
        g_job.skipped = skipped;
        GetDiskFreeSpaceExW(L"C:\\", &g_job.f1, NULL, NULL);
        write_gui_log();
    } else {
        GetDiskFreeSpaceExW(L"C:\\", &g_job.f1, NULL, NULL);
    }

    PostMessageW(g_hwnd, WM_APP_DONE, 0, 0);
    return 0;
}

static void start_job(int do_clean)
{
    HANDLE th;

    if (InterlockedCompareExchange(&g_busy, 1, 0) != 0) return;
    g_job.deep = (SendMessageW(g_deep, BM_GETCHECK, 0, 0) == BST_CHECKED);
    g_job.do_clean = do_clean;

    EnableWindow(g_scan, FALSE);
    EnableWindow(g_clean, FALSE);
    EnableWindow(g_deep, FALSE);
    EnableWindow(g_elev, FALSE);
    SetWindowTextW(g_status, do_clean ? L"正在清理..." : L"正在扫描...");

    th = CreateThread(NULL, 0, job_thread, NULL, 0, NULL);
    if (th) {
        CloseHandle(th);
    } else {
        InterlockedExchange(&g_busy, 0);
        EnableWindow(g_scan, TRUE);
        EnableWindow(g_clean, TRUE);
        EnableWindow(g_deep, TRUE);
        EnableWindow(g_elev, !is_elevated());
        SetWindowTextW(g_status, L"无法启动工作线程");
    }
}

static void update_header(void)
{
    ULARGE_INTEGER f, t;
    wchar_t buf[256];

    GetDiskFreeSpaceExW(L"C:\\", &f, &t, NULL);
    _snwprintf(buf, 255, L"C 盘可用 %.2f GB / %.2f GB   ·   %ls",
               gb(f.QuadPart), gb(t.QuadPart),
               is_elevated() ? L"管理员权限" : L"普通权限（系统级项目需管理员）");
    buf[255] = L'\0';
    SetWindowTextW(g_header, buf);
}

static void fill_list(void)
{
    Rule *sel[256];
    int n = 0;

    ListView_DeleteAllItems(g_list);

    for (int i = 0; i < g_rule_count; i++) {
        Rule *r = &g_rules[i];
        if (!rule_selected(r)) continue;
        if (!r->present && !(r->admin && r->blocked > 0)) continue;
        if (n < 256) sel[n++] = r;
    }

    for (int i = 1; i < n; i++) {
        Rule *key = sel[i];
        int j = i - 1;
        while (j >= 0 && sel[j]->bytes < key->bytes) {
            sel[j + 1] = sel[j];
            j--;
        }
        sel[j + 1] = key;
    }

    for (int i = 0; i < n; i++) {
        Rule *r = sel[i];
        wchar_t sz[32], fc[32], note[64];
        LVITEMW it;

        if (r->present) {
            _snwprintf(sz, 31, L"%.2f GB", gb(r->bytes));
            _snwprintf(fc, 31, L"%llu", r->files);
        } else {
            wcscpy(sz, L"—");
            wcscpy(fc, L"—");
        }
        sz[31] = L'\0';
        fc[31] = L'\0';

        note[0] = L'\0';
        if (!r->present && r->admin && r->blocked > 0) wcscpy(note, L"需管理员");
        else if (r->deep && r->admin) wcscpy(note, L"深档 · 系统级");
        else if (r->deep) wcscpy(note, L"深档");
        else if (r->admin) wcscpy(note, L"系统级");

        memset(&it, 0, sizeof(it));
        it.mask = LVIF_TEXT;
        it.iItem = i;
        it.pszText = (LPWSTR)r->label;
        ListView_InsertItem(g_list, &it);
        ListView_SetItemText(g_list, i, 1, sz);
        ListView_SetItemText(g_list, i, 2, fc);
        ListView_SetItemText(g_list, i, 3, note);
    }
}

static void request_clean(void)
{
    unsigned long long tb = 0;
    int cnt = 0;
    wchar_t msg[512];

    if (g_busy) return;
    for (int i = 0; i < g_rule_count; i++) {
        Rule *r = &g_rules[i];
        if (!rule_selected(r) || !r->present) continue;
        tb += r->bytes;
        cnt++;
    }
    if (cnt == 0) {
        MessageBoxW(g_hwnd, L"没有可清理的项目。", L"cclean", MB_OK | MB_ICONINFORMATION);
        return;
    }
    _snwprintf(msg, 511,
               L"确认清理以上 %d 项（约 %.2f GB）？\n\n清理的都是可再生缓存，被占用或无权限的文件会跳过，不中断。",
               cnt, gb(tb));
    msg[511] = L'\0';
    if (MessageBoxW(g_hwnd, msg, L"确认清理", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES) {
        start_job(1);
    }
}

static void gui_relaunch_elevated(void)
{
    wchar_t exe[PATH_CAP];
    INT_PTR rc;

    if (!GetModuleFileNameW(NULL, exe, PATH_CAP - 1)) return;
    rc = (INT_PTR)ShellExecuteW(NULL, L"runas", exe, L"", NULL, SW_SHOWNORMAL);
    if (rc <= 32) {
        MessageBoxW(g_hwnd, L"提权失败或已取消。", L"cclean", MB_OK | MB_ICONWARNING);
    } else {
        PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
    }
}

static void layout_controls(int W, int H)
{
    int pad = S(16);
    int list_y = S(80);
    int bottom = S(90);
    int bw, scan_x, clean_x, elev_x, btn_h = S(34), btn_y;

    if (!g_list) return;
    MoveWindow(g_header, pad, S(14), W - pad * 2, S(24), TRUE);
    MoveWindow(g_deep, pad, S(46), S(430), S(24), TRUE);
    MoveWindow(g_list, pad, list_y, W - pad * 2, H - list_y - bottom, TRUE);

    ListView_SetColumnWidth(g_list, 0, W - pad * 2 - S(400));
    ListView_SetColumnWidth(g_list, 1, S(110));
    ListView_SetColumnWidth(g_list, 2, S(95));
    ListView_SetColumnWidth(g_list, 3, S(150));

    MoveWindow(g_total, pad, H - S(86), W - pad * 2, S(22), TRUE);

    bw = S(156);
    elev_x = W - pad - bw;
    clean_x = elev_x - S(12) - S(100);
    scan_x = clean_x - S(8) - S(100);
    btn_y = H - S(60);

    MoveWindow(g_elev, elev_x, btn_y, bw, btn_h, TRUE);
    MoveWindow(g_clean, clean_x, btn_y, S(100), btn_h, TRUE);
    MoveWindow(g_scan, scan_x, btn_y, S(100), btn_h, TRUE);

    MoveWindow(g_status, pad, H - S(52), scan_x - pad - S(12), S(24), TRUE);
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        HDC dc = GetDC(NULL);
        NONCLIENTMETRICSW ncm;
        LOGFONTW lf;
        RECT rc;

        if (dc) {
            g_dpi = GetDeviceCaps(dc, LOGPIXELSX);
            if (g_dpi <= 0) g_dpi = 96;
            ReleaseDC(NULL, dc);
        }
        memset(&ncm, 0, sizeof(ncm));
        ncm.cbSize = sizeof(ncm);
        if (!SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
            memset(&ncm.lfMessageFont, 0, sizeof(ncm.lfMessageFont));
            wcscpy(ncm.lfMessageFont.lfFaceName, L"Microsoft YaHei UI");
            ncm.lfMessageFont.lfHeight = -S(14);
        }
        g_font = CreateFontIndirectW(&ncm.lfMessageFont);
        lf = ncm.lfMessageFont;
        lf.lfWeight = FW_BOLD;
        g_font_bold = CreateFontIndirectW(&lf);

        g_header = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT,
                                   0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_HEADER, NULL, NULL);
        g_deep = CreateWindowExW(0, L"BUTTON", L"包含深档（删后需重新下载/重建）",
                                 WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                 0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_DEEP, NULL, NULL);
        g_list = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                                 WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER,
                                 0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_LIST, NULL, NULL);
        g_total = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT,
                                  0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_TOTAL, NULL, NULL);
        g_status = CreateWindowExW(0, L"STATIC", L"就绪", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS,
                                   0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_STATUS, NULL, NULL);
        g_scan = CreateWindowExW(0, L"BUTTON", L"扫描", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                 0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_SCAN, NULL, NULL);
        g_clean = CreateWindowExW(0, L"BUTTON", L"清理以上项目", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                  0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_CLEAN, NULL, NULL);
        g_elev = CreateWindowExW(0, L"BUTTON", L"以管理员身份运行", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                 0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_ELEV, NULL, NULL);

        if (g_list) {
            LVCOLUMNW col;
            DWORD ex = LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER;
            ListView_SetExtendedListViewStyle(g_list, ex);
            memset(&col, 0, sizeof(col));
            col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
            col.fmt = LVCFMT_LEFT;
            col.cx = S(300);
            col.pszText = L"项目";
            ListView_InsertColumn(g_list, 0, &col);
            col.fmt = LVCFMT_RIGHT;
            col.cx = S(110);
            col.pszText = L"可清理";
            ListView_InsertColumn(g_list, 1, &col);
            col.cx = S(95);
            col.pszText = L"文件数";
            ListView_InsertColumn(g_list, 2, &col);
            col.fmt = LVCFMT_LEFT;
            col.cx = S(150);
            col.pszText = L"备注";
            ListView_InsertColumn(g_list, 3, &col);
        }

        {
            HWND kids[] = { g_header, g_deep, g_list, g_total, g_status, g_scan, g_clean, g_elev };
            for (int i = 0; i < (int)(sizeof(kids) / sizeof(kids[0])); i++) {
                if (kids[i]) SendMessageW(kids[i], WM_SETFONT, (WPARAM)g_font, TRUE);
            }
        }
        if (g_header && g_font_bold) SendMessageW(g_header, WM_SETFONT, (WPARAM)g_font_bold, TRUE);

        GetClientRect(hwnd, &rc);
        layout_controls(rc.right - rc.left, rc.bottom - rc.top);
        update_header();
        if (is_elevated()) {
            EnableWindow(g_elev, FALSE);
            SetWindowTextW(g_elev, L"已是管理员权限");
        }
        return 0;
    }
    case WM_SIZE:
        layout_controls(LOWORD(lp), HIWORD(lp));
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mmi = (MINMAXINFO *)lp;
        mmi->ptMinTrackSize.x = S(860);
        mmi->ptMinTrackSize.y = S(560);
        return 0;
    }
    case WM_CTLCOLORSTATIC:
        SetBkMode((HDC)wp, TRANSPARENT);
        return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id == IDC_SCAN && HIWORD(wp) == BN_CLICKED) {
            start_job(0);
            return 0;
        }
        if (id == IDC_CLEAN && HIWORD(wp) == BN_CLICKED) {
            request_clean();
            return 0;
        }
        if (id == IDC_DEEP && HIWORD(wp) == BN_CLICKED) {
            start_job(0);
            return 0;
        }
        if (id == IDC_ELEV && HIWORD(wp) == BN_CLICKED) {
            gui_relaunch_elevated();
            return 0;
        }
        return 0;
    }
    case WM_APP_DONE: {
        InterlockedExchange(&g_busy, 0);
        EnableWindow(g_scan, TRUE);
        EnableWindow(g_clean, TRUE);
        EnableWindow(g_deep, TRUE);
        EnableWindow(g_elev, !is_elevated());
        update_header();
        if (g_job.do_clean) {
            wchar_t msg[512];
            _snwprintf(msg, 511,
                       L"清理完成\n\n释放 %.2f GB，删除 %llu 个文件，跳过 %llu 个（被占用/无权限）\nC 盘可用 %.2f GB（清理前 %.2f GB）",
                       gb(g_job.freed), g_job.deleted, g_job.skipped,
                       gb(g_job.f1.QuadPart), gb(g_job.f0.QuadPart));
            msg[511] = L'\0';
            MessageBoxW(hwnd, msg, L"cclean", MB_OK | MB_ICONINFORMATION);
            start_job(0);
        } else {
            wchar_t t[256];
            fill_list();
            _snwprintf(t, 255, L"可清理合计: %.2f GB / %llu 个文件（%ls）",
                       gb(g_job.total_bytes), g_job.total_files,
                       g_job.deep ? L"含深档" : L"未含深档，勾选上方复选框可查看深档");
            t[255] = L'\0';
            SetWindowTextW(g_total, t);
            SetWindowTextW(g_status, L"扫描完成");
        }
        return 0;
    }
    case WM_DESTROY:
        if (g_font) DeleteObject(g_font);
        if (g_font_bold) DeleteObject(g_font_bold);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR cmd, int nShow)
{
    WNDCLASSEXW wc;
    MSG msg;
    HICON icon;
    (void)hPrev;
    (void)cmd;

    {
        INITCOMMONCONTROLSEX icc;
        icc.dwSize = sizeof(icc);
        icc.dwICC = ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES;
        InitCommonControlsEx(&icc);
    }
    apply_rule_safety();

    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = hInst;
    icon = LoadIconW(hInst, MAKEINTRESOURCEW(1));
    wc.hIcon = icon;
    wc.hIconSm = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                   GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"CCleanGuiWindow";
    if (!RegisterClassExW(&wc)) return 1;

    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"cclean · C 盘可再生缓存清理器",
                             WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 940, 660,
                             NULL, NULL, hInst, NULL);
    if (!g_hwnd) return 1;

    (void)nShow;
    ShowWindow(g_hwnd, SW_SHOWNORMAL);
    UpdateWindow(g_hwnd);

    start_job(0);

    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
