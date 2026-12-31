/*
 * cclean_gui.c —— cclean 桌面版（纯 Win32，零第三方依赖）
 *
 * 直接复用 cclean.c 里的白名单规则表、度量与清理引擎：
 *   - 启动自动扫描（非深档），列出可清理项、体积、文件数
 *   - 勾选「包含深档」重新扫描深档项目
 *   - 「清理勾选项」先弹确认，再在后台线程清理，完成后弹结果并自动重扫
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
    unsigned char selected[sizeof(g_rules) / sizeof(g_rules[0])];
    unsigned long long total_bytes, total_files;
    unsigned long long freed, deleted, skipped;
    ULARGE_INTEGER f0, f1;
} Job;
static Job g_job;

static int S(int v) { return MulDiv(v, g_dpi, 96); }

static int rule_selected(const Rule *r)
{
    if (r->disabled) return 0;
    if (g_job.do_clean && !g_job.selected[r - g_rules]) return 0;
    if (r->deep && !g_job.deep) return 0;
    return 1;
}


#define IDC_DAYS 1010
#define IDC_ALL 1011
#define IDC_INVERT 1012
#define IDC_DETAIL 1013
static HWND age_box,all_btn,invert_btn,detail_btn,detail_win,detail_list;
static int closing,bulk,detail_index;
static U64 selected_files;
static void size_text(wchar_t *s,size_t n,U64 v){
    if(v>=1073741824ULL)swprintf(s,n,L"%.2f GiB",gb(v));
    else if(v>=1048576)swprintf(s,n,L"%.2f MiB",v/1048576.);
    else if(v>=1024)swprintf(s,n,L"%.1f KiB",v/1024.);
    else swprintf(s,n,L"%llu B",v);
}
static LRESULT CALLBACK detail_proc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp){
    switch(msg){
    case WM_CREATE:{
        detail_list=CreateWindowExW(0,WC_LISTVIEWW,L"",WS_CHILD|WS_VISIBLE|LVS_REPORT|LVS_OWNERDATA|LVS_NOSORTHEADER,
            0,0,0,0,hwnd,NULL,NULL,NULL);
        if(!detail_list)return -1;
        SendMessageW(detail_list,WM_SETFONT,(WPARAM)g_font,TRUE);
        ListView_SetExtendedListViewStyle(detail_list,LVS_EX_FULLROWSELECT|LVS_EX_DOUBLEBUFFER|LVS_EX_LABELTIP);
        LVCOLUMNW col={0};col.mask=LVCF_TEXT|LVCF_WIDTH;col.pszText=L"文件大小";col.cx=S(120);
        ListView_InsertColumn(detail_list,0,&col);
        col.pszText=L"预览路径 · 仅查看";col.cx=S(1080);ListView_InsertColumn(detail_list,1,&col);
        ListView_SetItemCount(detail_list,(int)list[detail_index].n);
        return 0;
    }
    case WM_SIZE:MoveWindow(detail_list,0,0,LOWORD(lp),HIWORD(lp),TRUE);return 0;
    case WM_NOTIFY:{
        NMHDR *hdr=(NMHDR*)lp;
        if(hdr->hwndFrom==detail_list&&hdr->code==LVN_GETDISPINFOW){
            LVITEMW *it=&((NMLVDISPINFOW*)lp)->item;
            if((it->mask&LVIF_TEXT)&&it->cchTextMax>0&&(size_t)it->iItem<list[detail_index].n){
                Item *f=list[detail_index].v[it->iItem];
                if(it->iSubItem)lstrcpynW(it->pszText,f->name+4,it->cchTextMax);
                else {wchar_t s[40];size_text(s,40,f->bytes);lstrcpynW(it->pszText,s,it->cchTextMax);}
            }
            return 0;
        }
        break;
    }
    case WM_DESTROY:detail_win=NULL;return 0;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}
static void show_detail(int row){
    if(row<0)for(int i=0;i<ListView_GetItemCount(g_list);i++)if(ListView_GetCheckState(g_list,i)){row=i;break;}
    LVITEMW it={0};it.mask=LVIF_PARAM;it.iItem=row;
    if(g_busy||!preview_valid||row<0||!ListView_GetItem(g_list,&it)||it.lParam<0||it.lParam>=g_rule_count)return;
    if(detail_win)DestroyWindow(detail_win);
    detail_index=(int)it.lParam;
    WNDCLASSW c={0};c.lpfnWndProc=detail_proc;c.lpszClassName=L"CcleanFilePreview";
    c.hInstance=GetModuleHandleW(NULL);c.hCursor=LoadCursor(NULL,IDC_ARROW);
    RegisterClassW(&c);
    wchar_t title[200];
    swprintf(title,200,L"%ls · %llu 个文件",g_rules[detail_index].label,g_rules[detail_index].files);
    detail_win=CreateWindowExW(0,c.lpszClassName,title,WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT,CW_USEDEFAULT,S(900),S(530),g_hwnd,NULL,c.hInstance,NULL);
    if(detail_win&&IsWindowVisible(g_hwnd))ShowWindow(detail_win,SW_SHOW);
}
static void controls(int ready){
    EnableWindow(g_list,ready);
    EnableWindow(g_deep,ready);
    EnableWindow(age_box,ready);
    EnableWindow(all_btn,ready&&preview_valid);
    EnableWindow(invert_btn,ready&&preview_valid);
    EnableWindow(detail_btn,ready&&preview_valid);
    EnableWindow(g_elev,ready&&!is_elevated());
    SetWindowTextW(g_scan,ready?L"重新扫描":L"取消");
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
    fwprintf(fp, L"[%04d-%02d-%02d %02d:%02d:%02d] 模式=桌面%ls 释放=%.2f GiB 删除=%llu 跳过=%llu C盘可用=%.2f GiB（前 %.2f GiB）\n",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
             g_job.deep ? L"深档" : L"默认",
             gb(g_job.freed), g_job.deleted, g_job.skipped,
             gb(g_job.f1.QuadPart), gb(g_job.f0.QuadPart));
    for (int i = 0; i < g_rule_count; i++) {
        Rule *r = &g_rules[i];
        if (r->freed == 0 && r->deleted == 0) continue;
        fwprintf(fp, L"    %-34ls %7.2f GiB / %llu 个\n",
                 r->label, gb(r->freed), r->deleted);
    }
    fclose(fp);
}

static DWORD WINAPI job_thread(LPVOID param)
{
    (void)param;
    GetDiskFreeSpaceExW(L"C:\\",&g_job.f0,NULL,NULL);
    if(g_job.do_clean){
        tune();
        for(int i=0;i<g_rule_count&&!stopped;i++){
            Rule *r=&g_rules[i];
            if(!rule_selected(r)||!r->present)continue;
            rule_clean(r);
            g_job.freed+=r->freed;
            g_job.deleted+=r->deleted;
            g_job.skipped+=r->skipped;
        }
        discard();
    }else if(scan_all(g_job.deep,1)){
        for(int i=0;i<g_rule_count;i++){
            g_job.total_bytes+=g_rules[i].bytes;
            g_job.total_files+=g_rules[i].files;
        }
    }
    GetDiskFreeSpaceExW(L"C:\\",&g_job.f1,NULL,NULL);
    #ifndef CCLEAN_TEST_UI
    if(g_job.do_clean)write_gui_log();
#endif
    PostMessageW(g_hwnd,WM_APP_DONE,0,0);
    return 0;
}

static void start_job(int clean)
{
    if(InterlockedCompareExchange(&g_busy,1,0))return;
    if(detail_win)DestroyWindow(detail_win);
    InterlockedExchange(&stopped,0);InterlockedExchange(&progress,0);
    if(!clean){
        memset(&g_job,0,sizeof g_job);
        ListView_DeleteAllItems(g_list);
        SetWindowTextW(g_total,L"正在生成文件清单，扫描结束后可勾选");
        g_job.deep=IsDlgButtonChecked(g_hwnd,IDC_DEEP)==BST_CHECKED;
        LRESULT i=SendMessageW(age_box,CB_GETCURSEL,0,0);
        temp_days=i==2?0:i==1?7:3;
    }
    watch_owner=g_hwnd;
    g_job.do_clean=clean;
    EnableWindow(g_clean,FALSE);controls(0);
    SetWindowTextW(g_status,clean?L"正在清理…":L"正在扫描…");
    HANDLE h=CreateThread(NULL,0,job_thread,NULL,0,NULL);
    if(h){CloseHandle(h);SetTimer(g_hwnd,1,160,NULL);}
    else{
        discard();ListView_DeleteAllItems(g_list);
        InterlockedExchange(&g_busy,0);controls(1);
        SetWindowTextW(g_total,L"无法启动工作线程，请重新扫描");
    }
}

static void update_header(void)
{
    ULARGE_INTEGER f, t;
    wchar_t buf[256];

    GetDiskFreeSpaceExW(L"C:\\", &f, &t, NULL);
    _snwprintf(buf, 255, L"C 盘可用 %.2f GiB / %.2f GiB   ·   %ls",
               gb(f.QuadPart), gb(t.QuadPart),
               is_elevated() ? L"管理员权限" : L"普通权限（系统级项目需管理员）");
    buf[255] = L'\0';
    SetWindowTextW(g_header, buf);
}

static void fill_list(void)
{
    Rule *sel[sizeof(g_rules) / sizeof(g_rules[0])];
    int n = 0;

    ListView_DeleteAllItems(g_list);

    for (int i = 0; i < g_rule_count; i++) {
        Rule *r = &g_rules[i];
        if (!rule_selected(r)) continue;
        if (!r->present && !(r->admin && r->blocked > 0)) continue;
        sel[n++] = r;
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
            size_text(sz,32,r->bytes);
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
        it.mask = LVIF_TEXT | LVIF_PARAM;
        it.lParam = (LPARAM)(r - g_rules);
        it.iItem = i;
        it.pszText = (LPWSTR)r->label;
        if (ListView_InsertItem(g_list, &it) != i) break;
        ListView_SetItemText(g_list, i, 1, sz);
        ListView_SetItemText(g_list, i, 2, fc);
        ListView_SetItemText(g_list, i, 3, note);
    }
}

static int collect_selection(unsigned long long *bytes)
{
    unsigned long long files = 0;
    int count = 0;
    wchar_t text[256];
    LVITEMW item = {0};
    item.mask = LVIF_PARAM;
    *bytes = 0;
    memset(g_job.selected, 0, sizeof(g_job.selected));
    int rows = ListView_GetItemCount(g_list);
    for (int i = 0; i < rows; ++i) {
        if (!ListView_GetCheckState(g_list, i)) continue;
        item.iItem = i;
        if (!ListView_GetItem(g_list, &item) || item.lParam < 0 || item.lParam >= g_rule_count) continue;
        int index = (int)item.lParam;
        Rule *r = &g_rules[index];
        if (!r->present || !rule_selected(r) || g_job.selected[index]) continue;
        g_job.selected[index] = 1;
        *bytes += r->bytes;
        files += r->files;
        ++count;
    }
    wchar_t amount[40];size_text(amount,40,*bytes);
    _snwprintf(text,255,L"共 %.2f GiB   ·   已勾选 %d 项，%ls / %llu 个文件",gb(g_job.total_bytes),count,amount,files);
    text[255] = 0;
    SetWindowTextW(g_total, text);
    selected_files=files;
    EnableWindow(g_clean, count > 0 && preview_valid);
    return count;
}

static void request_clean(void)
{
    unsigned long long tb;
    wchar_t msg[512];
    if (g_busy || g_job.do_clean || !preview_valid) return;
    int cnt = collect_selection(&tb);
    if (cnt == 0) {
        MessageBoxW(g_hwnd, L"没有可清理的项目。", L"cclean", MB_OK | MB_ICONINFORMATION);
        return;
    }
    wchar_t amount[40];size_text(amount,40,tb);
    _snwprintf(msg, 511,
               L"确认永久清理 %d 项、%llu 个文件（%ls）？\n\n不进回收站。仅处理当前清单，新增、替换、修改、占用的文件将跳过。深档内容可能需要重新下载或重建。",
               cnt, selected_files, amount);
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
    MoveWindow(g_deep,pad,S(44),S(260),S(27),TRUE);
    MoveWindow(age_box,pad+S(262),S(42),S(196),S(160),TRUE);
    MoveWindow(all_btn,W-pad-S(268),S(40),S(74),S(30),TRUE);
    MoveWindow(invert_btn,W-pad-S(186),S(40),S(74),S(30),TRUE);
    MoveWindow(detail_btn,W-pad-S(104),S(40),S(104),S(30),TRUE);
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
        g_deep = CreateWindowExW(0, L"BUTTON", L"包含深档（可能需重新下载）",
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
        g_clean = CreateWindowExW(0, L"BUTTON", L"清理勾选项", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                  0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_CLEAN, NULL, NULL);
        g_elev = CreateWindowExW(0, L"BUTTON", L"以管理员身份运行", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                 0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)IDC_ELEV, NULL, NULL);

        age_box=CreateWindowExW(0,L"COMBOBOX",L"",WS_CHILD|WS_VISIBLE|CBS_DROPDOWNLIST|WS_VSCROLL,0,0,0,0,hwnd,(HMENU)IDC_DAYS,NULL,NULL);
        SendMessageW(age_box,CB_ADDSTRING,0,(LPARAM)L"临时文件 · 保护 3 天");
        SendMessageW(age_box,CB_ADDSTRING,0,(LPARAM)L"临时文件 · 保护 7 天");
        SendMessageW(age_box,CB_ADDSTRING,0,(LPARAM)L"临时文件 · 不限时间");
        SendMessageW(age_box,CB_SETCURSEL,0,0);
        all_btn=CreateWindowW(L"BUTTON",L"全选",WS_CHILD|WS_VISIBLE,0,0,0,0,hwnd,(HMENU)IDC_ALL,NULL,NULL);
        invert_btn=CreateWindowW(L"BUTTON",L"反选",WS_CHILD|WS_VISIBLE,0,0,0,0,hwnd,(HMENU)IDC_INVERT,NULL,NULL);
        detail_btn=CreateWindowW(L"BUTTON",L"文件明细",WS_CHILD|WS_VISIBLE,0,0,0,0,hwnd,(HMENU)IDC_DETAIL,NULL,NULL);
        if(!g_list||!age_box||!g_deep||!g_scan||!g_clean)return -1;
        if (g_list) {
            LVCOLUMNW col;
            DWORD ex = LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_CHECKBOXES;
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
            HWND kids[] = { g_header, g_deep, g_list, g_total, g_status, g_scan, g_clean, g_elev, age_box, all_btn, invert_btn, detail_btn };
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
    case WM_NOTIFY: {
        NMHDR *hdr = (NMHDR *)lp;
        if (hdr->hwndFrom == g_list && !g_busy && !g_job.do_clean && preview_valid) {
            NMLISTVIEW *lv = (NMLISTVIEW *)lp;
            if (hdr->code == LVN_ITEMCHANGING && (lv->uNewState & LVIS_STATEIMAGEMASK) == INDEXTOSTATEIMAGEMASK(2)
                && (lv->lParam < 0 || lv->lParam >= g_rule_count || !g_rules[lv->lParam].present)) return TRUE;
            if(hdr->code==NM_DBLCLK){show_detail(((NMITEMACTIVATE*)lp)->iItem);return 0;}
            if (!bulk && hdr->code == LVN_ITEMCHANGED && ((lv->uNewState ^ lv->uOldState) & LVIS_STATEIMAGEMASK)) {
                unsigned long long bytes;
                collect_selection(&bytes);
            }
        }
        break;
    }
    case WM_TIMER:{
        if(!g_busy)return 0;
        wchar_t text[128];
        if(stopped)wcscpy(text,L"正在停止，请稍候…");
        else swprintf(text,128,L"%ls %ld / %llu%ls",g_job.do_clean?L"已处理文件":L"已扫描规则",
            progress,g_job.do_clean?selected_files:(U64)g_rule_count,reduced?L" · 内存紧张，已降载":L"");
        SetWindowTextW(g_status,text);return 0;
    }
    case WM_CLOSE:
        if(g_busy){closing=1;InterlockedExchange(&stopped,1);return 0;}
        DestroyWindow(hwnd);return 0;
    case WM_COMMAND:{
        int id=LOWORD(wp);
        if(g_busy){
            if(id==IDC_SCAN)InterlockedExchange(&stopped,1);
            return 0;
        }
        if(id==IDC_DAYS&&HIWORD(wp)==CBN_SELCHANGE){start_job(0);return 0;}
        if(HIWORD(wp)!=BN_CLICKED)return 0;
        if(id==IDC_SCAN||id==IDC_DEEP)start_job(0);
        else if(id==IDC_CLEAN)request_clean();
        else if(id==IDC_ELEV)gui_relaunch_elevated();
        else if(id==IDC_DETAIL)show_detail(ListView_GetNextItem(g_list,-1,LVNI_SELECTED));
        else if((id==IDC_ALL||id==IDC_INVERT)&&preview_valid){
            bulk=1;
            for(int i=0;i<ListView_GetItemCount(g_list);i++){
                BOOL check=id==IDC_ALL||!ListView_GetCheckState(g_list,i);
                ListView_SetCheckState(g_list,i,check);
            }
            bulk=0;U64 bytes;collect_selection(&bytes);
        }
        return 0;
    }
    case WM_ARM_WATCH:return (LRESULT)arm_watch();
    case WM_APP_DONE:{
        KillTimer(hwnd,1);
        if(closing){DestroyWindow(hwnd);return 0;}
        update_header();
        if(g_job.do_clean){
            wchar_t msg[512],sz[40];size_text(sz,40,g_job.freed);
            swprintf(msg,512,L"%ls\n\n已删除 %llu 个文件（逻辑大小 %ls），跳过 %llu 个。\n未处理 %llu 个。已删除的文件无法恢复。\nC 盘可用 %.2f GiB（之前 %.2f GiB）",
                stopped?L"已停止":L"清理结束",g_job.deleted,sz,g_job.skipped,
                selected_files-g_job.deleted-g_job.skipped,gb(g_job.f1.QuadPart),gb(g_job.f0.QuadPart));
            MessageBoxW(hwnd,msg,L"cclean 3.0",MB_OK|MB_ICONINFORMATION);
            InterlockedExchange(&g_busy,0);start_job(0);
        }else{
            if(stopped||!preview_valid){
                discard();SetWindowTextW(g_total,L"当前没有可执行的清单");
                SetWindowTextW(g_status,stopped?L"已取消扫描":L"清单生成失败，请重新扫描");
            }else{
                fill_list();U64 bytes;collect_selection(&bytes);
                wchar_t result[180];int blocked=0,excluded=0;
                for(int i=0;i<g_rule_count;i++){blocked+=g_rules[i].blocked;excluded+=g_rules[i].unsafe;}
                swprintf(result,180,L"%ls · 未读 %d 处 · 排除 %d 处 · 双击查看明细",
                    reused?L"临时目录已复用":L"扫描完成",blocked,excluded);
                SetWindowTextW(g_status,result);
            }
            InterlockedExchange(&g_busy,0);controls(1);
        }
        return 0;
    }
    case WM_DESTROY:
        discard();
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

    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"cclean 3.0 · C 盘缓存清理",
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
