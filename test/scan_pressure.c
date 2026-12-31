#define UNICODE
#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <psapi.h>
#include <stdio.h>
#include <assert.h>
static int mode,mb,pct;
static volatile LONG arrivals,parks,phase,resumed;
static void cancel_scan(void);
static void assert_handoff(void);
static int fail_create;
static HANDLE try_reader(LPSECURITY_ATTRIBUTES a,SIZE_T n,LPTHREAD_START_ROUTINE f,LPVOID p,DWORD flags,LPDWORD tid){
    if(fail_create)return NULL;
    return CreateThread(a,n,f,p,flags,tid);
}
#define CreateThread try_reader
static BOOL park(PCONDITION_VARIABLE cv,PSRWLOCK lock,DWORD ms,ULONG flags){
    InterlockedIncrement(&parks);
    return SleepConditionVariableSRW(cv,lock,ms,flags);
}
#define SleepConditionVariableSRW park
static void until(volatile LONG *v,LONG target){
    DWORD start=GetTickCount();
    while(*v<target){assert(GetTickCount()-start<3000);Sleep(2);}
}
static DWORD mainid;
typedef struct {int dirs,lo,normal,pauses,last;} Log;
static Log logs[2];
static Log *here(void){return &logs[GetCurrentThreadId()!=mainid];}
static BOOL sample(PPERFORMANCE_INFORMATION p,DWORD n){
    if(!mode)return GetPerformanceInfo(p,n);
    if(mode==2)return FALSE;
    int high=phase==1;
    p->PageSize=4096;
    p->PhysicalAvailable=(mode>=3?(high?1000:4000):mb)*256ULL;
    p->CommitLimit=10000;p->CommitTotal=(mode>=3?60:pct)*100ULL;
    return TRUE;
}
static BOOL setprio(HANDLE h,int level){
    assert(SetThreadPriority(h,level));
    Log *l=here();l->last=GetThreadPriority(h);
    assert(l->last==level);
    if(level==THREAD_PRIORITY_LOWEST)l->lo++;
    else {assert(level==THREAD_PRIORITY_BELOW_NORMAL);l->normal++;}
    return TRUE;
}
static HANDLE openfixture(LPCWSTR path,DWORD access,DWORD share,LPSECURITY_ATTRIBUTES sa,DWORD action,DWORD flags,HANDLE tmpl){
    assert(action==OPEN_EXISTING&&access==(FILE_LIST_DIRECTORY|FILE_READ_ATTRIBUTES));
    int count=++here()->dirs;
    if(mode>=3){
        int primary=GetCurrentThreadId()==mainid;
        if(count==1&&mode!=6){
            InterlockedIncrement(&arrivals);until(&arrivals,2);
            InterlockedExchange(&phase,1);Sleep(310);
        }
        if(mode==6&&primary&&count==1){InterlockedExchange(&phase,2);Sleep(310);}
        if(!primary&&count>1&&phase==1){assert(mode==4);assert_handoff();}
        if(!primary&&phase==2)InterlockedExchange(&resumed,1);
        if(primary&&count==2&&mode!=6){until(&parks,1);assert(GetThreadPriority(GetCurrentThread())==-2);}
        if(primary&&count==4){
            if(mode==5)cancel_scan();
            if(mode==3){until(&parks,2);InterlockedExchange(&phase,2);Sleep(310);}
        }
        if(primary&&count==6&&(mode==3||mode==6))until(&resumed,1);
    }
    return CreateFileW(path,access,share,sa,action,flags,tmpl);
}
static void pausecheck(DWORD ms){assert(ms==1);here()->pauses++;Sleep(ms);}
#undef GetPerformanceInfo
#define GetPerformanceInfo sample
#define SetThreadPriority setprio
#define CreateFileW openfixture
#define Sleep pausecheck
#include "../src/cclean.c"
#undef CreateFileW
#undef Sleep
static void assert_handoff(void){
    AcquireSRWLockExclusive(&scan_lock);
    assert(!temp_active&&reduced);
    ReleaseSRWLockExclusive(&scan_lock);
}
static void cancel_scan(void){InterlockedExchange(&stopped,1);}
static wchar_t paths[2][8][MAX_PATH];
static HANDLE markers[2];
static void fixture(int k){
    wchar_t base[MAX_PATH];
    DWORD n=GetEnvironmentVariableW(L"USERPROFILE",base,MAX_PATH);
    assert(n&&n<MAX_PATH-95&&!_wcsnicmp(base,L"C:\\",3));
    swprintf(paths[k][0],MAX_PATH,L"%ls\\AppData\\LocalLow\\cclean-sensor-%lu-%llu-%d",base,mainid,GetTickCount64(),k);
    for(int j=0;j<=6;j++){
        if(j)swprintf(paths[k][j],MAX_PATH,L"%ls\\d",paths[k][j-1]);
        assert(CreateDirectoryW(paths[k][j],NULL)&&plain(paths[k][j]));
    }
    swprintf(paths[k][7],MAX_PATH,L"%ls\\marker",paths[k][6]);
    markers[k]=CreateFileW(paths[k][7],GENERIC_WRITE|DELETE,FILE_SHARE_READ|FILE_SHARE_DELETE,NULL,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,NULL);
    assert(markers[k]!=INVALID_HANDLE_VALUE);
    DWORD wrote;assert(WriteFile(markers[k],"X",1,&wrote,NULL)&&wrote==1);
    assert(CloseHandle(markers[k]));
    g_rules[k]=(Rule){.pattern=paths[k][0],.label=L"fixture",.kind=K_DIR};
}
static void run(const char* tag,int m,int avail,int commit,int expected){
    mode=m;mb=avail;pct=commit;memset(logs,0,sizeof logs);
    parks=arrivals=resumed=0;phase=m==6;
    int ok=scan_all(0,0);
    if(m==5){assert(!ok&&!preview_valid&&parks&&logs[1].dirs==1&&!list[0].n&&!list[1].n);
        InterlockedExchange(&stopped,0);puts("cancel parked PASS");return;}
    assert(ok);Log a=logs[0],b=logs[1];
    int workers=1+(b.dirs>0);
    printf("%s low=%ld distinct_readers=%d priorities=%d,%d lowCalls=%d,%d waits=%d,%d dirs=%d files=%zu\n",tag,reduced,workers,a.last,b.last,a.lo,b.lo,a.pauses,b.pauses,a.dirs+b.dirs,list[0].n+list[1].n);
    assert(list[0].n==1&&list[1].n==1&&a.dirs+b.dirs==14);
    static U64 ids[2];
    for(int k=0;k<2;k++){
        Item *f=list[k].v[0];assert(f->bytes==1&&!_wcsicmp(f->name+4,paths[k][7]));
        if(!ids[k])ids[k]=f->id;
        assert(ids[k]==f->id);
    }
    if(fail_create){assert(workers==1&&!reduced);discard();return;}
    if(m>=3){
        printf("park waits=%ld resumed before main finished=%ld\n",parks,resumed);
        assert(reduced==expected&&workers==2&&a.lo);
        if(m==4)assert(parks&&a.last==-2&&b.last==-2);
        else assert(resumed&&a.last==-1&&b.last==-1&&(m==6||parks>=2));
        discard();return;
    }
    assert(reduced==expected&&workers==2-expected);
    if(expected)assert(a.last==-2&&a.pauses==4&&!a.normal);
    else assert(a.last==-1&&b.last==-1&&!a.pauses&&!b.pauses);
    discard();
}
int main(void){
    setbuf(stdout,NULL);mainid=GetCurrentThreadId();
    PERFORMANCE_INFORMATION p={0};assert(GetPerformanceInfo(&p,sizeof p));
    int avail=p.PhysicalAvailable*p.PageSize/1048576ULL,used=p.CommitTotal*100ULL/p.CommitLimit;
    printf("actual %d MiB %d%%\n",avail,used);
    if(avail<3072||used>80)return 5;
    for(int i=0;i<g_rule_count;i++)g_rules[i].disabled=1;
    temp_days=0;fixture(0);fixture(1);
    run("native",0,0,0,0);
    run("boundary",1,1536,89,0);
    run("physical",1,1535,60,1);
    run("hold",1,3071,60,1);
    run("recover",1,3072,80,0);
    run("commit",1,4096,90,1);
    run("hold2",1,4096,81,1);
    run("recover2",1,4096,80,0);
    run("sensor-fail",2,0,0,1);
    run("native-again",0,0,0,0);
    fail_create=1;run("create-fail",1,5000,50,0);fail_create=0;
    run("midscan",3,0,0,0);
    run("sustained",4,0,0,1);
    run("cancel",5,0,0,1);
    run("high-start-recover",6,0,0,0);
    for(int i=0;i<2;i++){assert(DeleteFileW(paths[i][7]));for(int j=6;j>=0;j--)assert(RemoveDirectoryW(paths[i][j]));}
    puts("PASS");return 0;
}