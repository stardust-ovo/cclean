/* Exercise production code only against a fresh, caller-owned scratch root. */
#define _WIN32_WINNT 0x0601
#define UNICODE
#include <windows.h>
#include <assert.h>
static int response=IDNO,prompts=0;
static int mock_box(HWND w,LPCWSTR body,LPCWSTR title,UINT flags){
    (void)w;(void)body;(void)title;
    if(flags&MB_YESNO){prompts++;return response;}
    return IDOK;
}
#define CCLEAN_TEST_UI
#define MessageBoxW mock_box
#include "../src/cclean_gui.c"

static wchar_t root[MAX_PATH], nested[MAX_PATH], temp[MAX_PATH], other[MAX_PATH];
static wchar_t scratchPath[512];
static wchar_t *at(const wchar_t *tail){
    assert(swprintf(scratchPath,512,L"%ls\\%ls",root,tail)>0);
    return scratchPath;
}
static void make(const wchar_t *tail,int bytes,int age){
    HANDLE h=CreateFileW(at(tail),GENERIC_WRITE,0,NULL,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,NULL);
    assert(h!=INVALID_HANDLE_VALUE);
    DWORD written; char data[64]={0};
    assert(bytes<=64&&WriteFile(h,data,bytes,&written,NULL)&&written==(DWORD)bytes);
    U64 t=clock_ticks()-DAY_TICKS*age;
    FILETIME ft={(DWORD)t,(DWORD)(t>>32)};
    assert(SetFileTime(h,NULL,NULL,&ft));CloseHandle(h);
}
static int exists(const wchar_t *tail){return GetFileAttributesW(at(tail))!=INVALID_FILE_ATTRIBUTES;}
static void use(int index,const wchar_t *path){
    g_rules[index]=(Rule){.pattern=path,.label=L"fixture",.kind=K_DIR};
}
static void pump(void){
    MSG msg;DWORD start=GetTickCount();
    while(g_busy){
        assert(GetTickCount()-start<15000);
        if(PeekMessageW(&msg,NULL,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}
        else Sleep(5);
    }
}
static void ui(void){
    INITCOMMONCONTROLSEX cc={sizeof cc,ICC_LISTVIEW_CLASSES|ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&cc);
    WNDCLASSW c={0};c.lpfnWndProc=wnd_proc;c.hInstance=GetModuleHandleW(NULL);c.lpszClassName=L"ccleanFixture";
    assert(RegisterClassW(&c));
    g_hwnd=CreateWindowW(c.lpszClassName,L"test",WS_OVERLAPPEDWINDOW,0,0,940,660,NULL,NULL,c.hInstance,NULL);
    assert(g_hwnd);
    start_job(0);pump();
    start_job(0);pump();assert(reused);
    assert(preview_valid&&!IsWindowEnabled(g_clean)&&ListView_GetItemCount(g_list)==2);
    SendMessageW(g_hwnd,WM_COMMAND,IDC_ALL,0);
    assert(selected_files==2&&IsWindowEnabled(g_clean));
    SendMessageW(g_hwnd,WM_COMMAND,IDC_INVERT,0);
    assert(!selected_files&&!IsWindowEnabled(g_clean));
    ListView_SetCheckState(g_list,0,TRUE);
    assert(g_job.selected[3]&&!g_job.selected[2]&&selected_files==1);
    show_detail(0);assert(detail_win&&ListView_GetItemCount(detail_list)==1);
    DestroyWindow(detail_win);
    request_clean();assert(prompts==1&&!g_busy&&exists(L"both\\large"));
    make(L"both\\added",10,0);
    response=IDYES;request_clean();pump();
    assert(prompts==2&&!exists(L"both\\large")&&exists(L"both\\added")&&exists(L"both\\child\\one"));
    assert(!IsWindowEnabled(g_clean));
    start_job(0);SendMessageW(g_hwnd,WM_COMMAND,IDC_SCAN,0);pump();
    assert(!preview_valid&&!IsWindowEnabled(g_clean));
    DestroyWindow(g_hwnd);
}
int main(void){
    wchar_t base[MAX_PATH];
    DWORD n=GetEnvironmentVariableW(L"USERPROFILE",base,MAX_PATH);
    assert(n&&n<MAX_PATH-70&&!_wcsnicmp(base,L"C:\\",3));
    swprintf(root,MAX_PATH,L"%ls\\AppData\\LocalLow\\cclean-fixture-%lu-%llu",base,GetCurrentProcessId(),GetTickCount64());
    assert(CreateDirectoryW(root,NULL)&&plain(root));
    wcscpy(temp,at(L"Temp"));wcscpy(nested,at(L"both\\child"));wcscpy(other,at(L"both"));
    assert(CreateDirectoryW(temp,NULL)&&CreateDirectoryW(other,NULL)&&CreateDirectoryW(nested,NULL));
    for(int i=0;i<g_rule_count;i++)g_rules[i].disabled=1;
    use(0,temp);use(2,nested);use(3,other);use(4,nested);use(5,L"D:\\Windows\\Temp");
    wchar_t link[MAX_PATH];
    if(GetEnvironmentVariableW(L"CCLEAN_FIXTURE_JUNCTION",link,MAX_PATH)){
        assert((GetFileAttributesW(link)&FILE_ATTRIBUTE_REPARSE_POINT)&&!plain(link));
        use(6,link);assert(scan_all(0,0)&&!list[6].n);g_rules[6].disabled=1;
        puts("PASS C-to-D junction");
    }
    wchar_t alias[MAX_PATH];
    GetModuleFileNameW(NULL,alias,MAX_PATH); *wcsrchr(alias,L'\\')=0;
    assert(!plain(alias)||!_wcsnicmp(alias,L"C:\\",3));
    make(L"Temp\\new",1,0);make(L"Temp\\middle",2,4);make(L"Temp\\old",4,8);
    make(L"both\\large",21,0);make(L"both\\child\\one",1,0);
    assert(scan_all(0,1)&&!reused&&g_rules[0].bytes==6&&g_rules[2].bytes==1&&g_rules[3].bytes==21&&!g_rules[4].files&&!g_rules[5].files);
    for(int tries=0;tries<5&&!reused;tries++){Sleep(100);assert(scan_all(0,1));}assert(reused);
    U64 ids[]={list[0].v[0]->id,list[0].v[1]->id,list[2].v[0]->id,list[3].v[0]->id};
    serial_only=1;assert(scan_all(0,0)&&list[0].n==2&&list[0].v[0]->id==ids[0]&&list[0].v[1]->id==ids[1]&&list[2].v[0]->id==ids[2]&&list[3].v[0]->id==ids[3]);serial_only=0;
    temp_days=7;assert(scan_all(0,1)&&!reused&&g_rules[0].bytes==4);
    temp_days=0;assert(scan_all(0,1)&&!reused&&g_rules[0].bytes==7);
    assert(CreateDirectoryW(at(L"Temp\\sub"),NULL));make(L"Temp\\sub\\x",1,0);
    assert(WaitForSingleObject(watcher,2500)==WAIT_OBJECT_0);
    assert(scan_all(0,1)&&!reused&&g_rules[0].bytes==8);
    drop_watch();assert(scan_all(0,1)&&!reused);
    temp_days=3;
    assert(pressure(0,1535,30)&&pressure(0,5000,90)&&pressure(1,2300,75)&&!pressure(1,3072,80));
    assert(!old_enough(DAY_TICKS*4,DAY_TICKS,3)&&old_enough(DAY_TICKS*4+1,DAY_TICKS,3));
    puts("PASS exact/nested ownership, age, cache reuse+invalidation, pressure");
    make(L"Temp\\replace",2,8);make(L"Temp\\locked",4,8);make(L"Temp\\modified",5,8);
    assert(scan_all(0,0));
    assert(DeleteFileW(at(L"Temp\\replace"))); make(L"Temp\\replace",2,8);
    make(L"Temp\\modified",6,8);make(L"Temp\\arrived",2,8);
    HANDLE lock=CreateFileW(at(L"Temp\\locked"),GENERIC_READ,0,NULL,OPEN_EXISTING,0,NULL);
    assert(lock!=INVALID_HANDLE_VALUE);
    InterlockedExchange(&stopped,1);rule_clean(&g_rules[0]);assert(exists(L"Temp\\old"));
    InterlockedExchange(&stopped,0);rule_clean(&g_rules[0]);CloseHandle(lock);
    printf("deleted=%llu skipped=%llu\n",g_rules[0].deleted,g_rules[0].skipped);
    assert(g_rules[0].deleted==2&&g_rules[0].skipped==3&&exists(L"Temp\\arrived")&&exists(L"Temp\\locked")&&exists(L"Temp\\replace")&&exists(L"Temp\\modified")&&exists(L"Temp\\new"));
    puts("PASS added, changed, replaced, locked, stopped and isolated deletion");
    wchar_t empty[MAX_PATH];wcscpy(empty,at(L"empty"));assert(CreateDirectoryW(empty,NULL));use(0,empty);
    ui();
    puts("PASS GUI sort, selection, details, cancel, confirm, rescan, unselected survival");
    const wchar_t *tail[]={L"Temp\\new",L"Temp\\arrived",L"Temp\\locked",L"Temp\\modified",L"Temp\\replace",L"Temp\\sub\\x",L"both\\added",L"both\\child\\one"};
    for(int j=0;j<8;j++)assert(DeleteFileW(at(tail[j])));
    assert(RemoveDirectoryW(at(L"Temp\\sub"))&&RemoveDirectoryW(temp)&&RemoveDirectoryW(nested)&&RemoveDirectoryW(other)&&RemoveDirectoryW(empty)&&RemoveDirectoryW(root));
    return 0;
}
