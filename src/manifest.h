/* cclean 3: a preview is an immutable list of file identities. No delete-time globbing. */
#include <psapi.h>
#define NRULES (sizeof(g_rules)/sizeof(g_rules[0]))
#define DAY_TICKS 864000000000ULL
#define BLOCK_ATTR (FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_OFFLINE|FILE_ATTRIBUTE_DEVICE)
typedef unsigned long long U64;
typedef struct {
    U64 id, bytes, birth, write, change;
    wchar_t name[];
} Item;
typedef struct {
    Item **v;
    size_t n, cap, used;
    int errors, denied, excluded;
} Bucket;
static Bucket list[NRULES];
static DWORD c_volume;
static volatile LONG progress, reduced;
static volatile LONG64 bytes_reserved;
static int preview_valid, temp_days=3, reused;
static HANDLE watcher=INVALID_HANDLE_VALUE;
static wchar_t cached_root[PATH_CAP];
static int cached_days;
static U64 cache_until;
static int cache_allowed;
static int serial_only;
static U64 as_ticks(FILETIME f){return ((U64)f.dwHighDateTime<<32)|f.dwLowDateTime;}
static U64 clock_ticks(void){FILETIME f; GetSystemTimeAsFileTime(&f);return as_ticks(f);}
static int stop_now(void){return stopped||failed;}
static void clear_bucket(Bucket *b){
    for(size_t i=0;i<b->n;i++)free(b->v[i]);
    free(b->v); memset(b,0,sizeof *b);
}
static void drop_watch(void){
    if(watcher!=INVALID_HANDLE_VALUE)FindCloseChangeNotification(watcher);
    watcher=INVALID_HANDLE_VALUE;
}
static void discard(void){
    drop_watch();
    for(int i=0;i<g_rule_count;i++)clear_bucket(&list[i]);
    preview_valid=0;
}
static int pressure(int prior,U64 mb,U64 pct){
    if(mb<1536||pct>=90)return 1;
    if(mb>=3072&&pct<=80)return 0;
    return prior;
}
static void tune(void){
    PERFORMANCE_INFORMATION p={0};
    int low=1;
    if(GetPerformanceInfo(&p,sizeof p)&&p.CommitLimit)
        low=pressure(reduced,p.PhysicalAvailable*p.PageSize/1048576ULL,p.CommitTotal*100ULL/p.CommitLimit);
    InterlockedExchange(&reduced,low);
    SetThreadPriority(GetCurrentThread(),low?THREAD_PRIORITY_LOWEST:THREAD_PRIORITY_BELOW_NORMAL);
}
/* One scan per process. Keep each bucket on its original thread.
   A parked reader owns no lock. Do not suspend a thread inside an OS call. */
static SRWLOCK scan_lock=SRWLOCK_INIT;
static CONDITION_VARIABLE changed=CONDITION_VARIABLE_INIT;
static DWORD owner_id,last_sample;
static int temp_active,reader_attempted,scan_deep;
static HANDLE reader;
static DWORD WINAPI scan_rest(LPVOID arg);

static int scan_checkpoint(void){
    if(stop_now())return 0;
    DWORD id=GetCurrentThreadId();
    AcquireSRWLockExclusive(&scan_lock);
    while(!stop_now()){
        DWORD now=GetTickCount();
        if(now-last_sample>=250){
            LONG prior=reduced;
            tune();last_sample=now;
            if(prior&&!reduced)WakeAllConditionVariable(&changed);
        }
        if(!reduced||!temp_active||id==owner_id)break;
        /* Timed wake also handles cancellation and a blocked primary. */
        SleepConditionVariableSRW(&changed,&scan_lock,80,0);
    }
    int ok=!stop_now();
    if(ok&&temp_active&&id==owner_id&&!reduced&&!reader_attempted&&!serial_only){
        reader_attempted=1;
        reader=CreateThread(NULL,0,scan_rest,&scan_deep,0,NULL);
    }
    LONG low=reduced;
    ReleaseSRWLockExclusive(&scan_lock);
    int level=low?THREAD_PRIORITY_LOWEST:THREAD_PRIORITY_BELOW_NORMAL;
    if(ok&&GetThreadPriority(GetCurrentThread())!=level)SetThreadPriority(GetCurrentThread(),level);
    return ok;
}
static int old_enough(U64 now,U64 t,int days){
    return !days||(t&&now>t&&now-t>(U64)days*DAY_TICKS);
}
/* Reject every link component, not just a junction at the leaf. */
static int plain(wchar_t *path){
    if(_wcsnicmp(path,L"C:\\",3)||wcschr(path+2,L':')||wcschr(path,L'/'))return 0;
    for(wchar_t *q=path+3;;q++){
        if(*q && *q!=L'\\')continue;
        wchar_t saved=*q; *q=0;
        DWORD a=GetFileAttributesW(path); *q=saved;
        if(a==INVALID_FILE_ATTRIBUTES||(a&BLOCK_ATTR))return 0;
        if(!saved)return 1;
    }
}
static int same_path(HANDLE h,const wchar_t *extended,wchar_t *resolved){
    DWORD n=GetFinalPathNameByHandleW(h,resolved,PATH_CAP,FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
    return n&&n<PATH_CAP&&!_wcsicmp(resolved,extended);
}
static int save_file(Bucket *b,const wchar_t *path,size_t len,const FILE_ID_BOTH_DIR_INFO *f){
    size_t size=sizeof(Item)+(len+1)*sizeof(wchar_t);
    if(InterlockedAdd64(&bytes_reserved,size)>96LL*1024*1024||b->n>=300000)return 0;
    if(b->n==b->cap){
        size_t cap=b->cap?b->cap*2:128;
        Item **v=realloc(b->v,cap*sizeof *v);
        if(!v)return 0;
        b->v=v;b->cap=cap;
    }
    Item *r=malloc(size);
    if(!r)return 0;
    r->id=f->FileId.QuadPart; r->bytes=f->EndOfFile.QuadPart;
    r->birth=f->CreationTime.QuadPart;r->write=f->LastWriteTime.QuadPart;r->change=f->ChangeTime.QuadPart;
    memcpy(r->name,path,(len+1)*sizeof(wchar_t));
    b->v[b->n++]=r;b->used+=size;
    return 1;
}
typedef struct {
    wchar_t path[PATH_CAP],resolved[PATH_CAP];
    int index,days;
    U64 now;

} Walk;
static void enumerate(Walk *w,size_t len,int depth){
    if(stop_now())return;
    Bucket *b=&list[w->index];
    Rule *r=&g_rules[w->index];
    if(depth>256){b->errors++;return;}
    if(!scan_checkpoint())return;
    if(reduced&&!(depth%4))Sleep(1);
    HANDLE dir=CreateFileW(w->path,FILE_LIST_DIRECTORY|FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,NULL,OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,NULL);
    if(dir==INVALID_HANDLE_VALUE){
        if(depth&&GetLastError()==ERROR_ACCESS_DENIED)b->denied++;
        b->errors++;return;
    }
    BY_HANDLE_FILE_INFORMATION info;
    if(!GetFileInformationByHandle(dir,&info)||info.dwVolumeSerialNumber!=c_volume||
       (info.dwFileAttributes&BLOCK_ATTR)||!(info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)||
       !same_path(dir,w->path,w->resolved)){
        b->excluded++;CloseHandle(dir);return;
    }
    BYTE *buf=malloc(16384);
    if(!buf){InterlockedExchange(&failed,1);CloseHandle(dir);return;}
    while(scan_checkpoint()){
        if(!GetFileInformationByHandleEx(dir,FileIdBothDirectoryInfo,buf,16384)){
            if(GetLastError()!=ERROR_NO_MORE_FILES)b->errors++;
            break;
        }
        FILE_ID_BOTH_DIR_INFO *f=(void*)buf;
        for(;;){
            size_t n=f->FileNameLength/sizeof(wchar_t);
            if(stop_now())break;
            if(len+n+2>PATH_CAP||!n){b->errors++;}
            else if(f->FileAttributes&BLOCK_ATTR)b->excluded++;
            else{
                wchar_t *name=w->path+len+1;
                w->path[len]=L'\\';memcpy(name,f->FileName,f->FileNameLength);name[n]=0;
                if(f->FileAttributes&FILE_ATTRIBUTE_DIRECTORY){
                    if(r->kind==K_DIR&&wcscmp(name,L".")&&wcscmp(name,L".."))
                        enumerate(w,len+1+n,depth+1);
                }else if((r->kind==K_DIR||mask_match_any(name,r->masks))&&
                         old_enough(w->now,f->LastWriteTime.QuadPart,w->days)){
                    if(!f->FileId.QuadPart)b->excluded++;
                    else if(!save_file(b,w->path,len+n+1,f))InterlockedExchange(&failed,1);
                }
                w->path[len]=0;
            }
            if(!f->NextEntryOffset)break;
            f=(void*)((BYTE*)f+f->NextEntryOffset);
        }
    }
    free(buf);CloseHandle(dir);
}
static int under(const wchar_t *root,const wchar_t *p){
    size_t n=wcslen(root);
    return n&&!_wcsnicmp(root,p,n)&&(p[n]==0||p[n]==L'\\');
}
static wchar_t temp_roots[2][PATH_CAP];
/* The requesting thread must outlive the notification. */
#define WM_ARM_WATCH (WM_APP+5)
static HWND watch_owner;
static HANDLE arm_watch(void){
    wchar_t p[PATH_CAP];
    if(!extend_path(temp_roots[0],p,PATH_CAP))return INVALID_HANDLE_VALUE;
    return FindFirstChangeNotificationW(p,TRUE,FILE_NOTIFY_CHANGE_FILE_NAME|
                FILE_NOTIFY_CHANGE_DIR_NAME|FILE_NOTIFY_CHANGE_SIZE|FILE_NOTIFY_CHANGE_ATTRIBUTES|
                FILE_NOTIFY_CHANGE_LAST_WRITE|FILE_NOTIFY_CHANGE_CREATION|FILE_NOTIFY_CHANGE_SECURITY);
}
static void scan_rule(int index){
    Rule *r=&g_rules[index]; Bucket *b=&list[index];
    if(!scan_checkpoint())return;
    WList dirs;wl_init(&dirs);expand_pattern(r->pattern,&dirs);
    Walk *w=calloc(1,sizeof *w);
    if(!w){InterlockedExchange(&failed,1);wl_free(&dirs);return;}
    w->index=index;w->now=clock_ticks();
    for(int i=0;i<dirs.n&&scan_checkpoint();i++){
        wchar_t *p=dirs.v[i];
        if(is_denied(p)||!plain(p)||!extend_path(p,w->path,PATH_CAP)){b->excluded++;continue;}
        w->days=r->min_age;
        if((index<2||under(temp_roots[0],p)||under(temp_roots[1],p))&&temp_days>w->days)w->days=temp_days;
        int cached=index==0&&cache_allowed&&dirs.n==1;
        if(cached){
            if(watcher!=INVALID_HANDLE_VALUE&&cached_days==temp_days&&!_wcsicmp(p,cached_root)&&
               GetTickCount64()<cache_until&&WaitForSingleObject(watcher,0)==WAIT_TIMEOUT){
                reused=1;r->dirs_matched++;break;
            }
            drop_watch();InterlockedAdd64(&bytes_reserved,-(LONG64)b->used);clear_bucket(b);
            watcher=watch_owner?(HANDLE)SendMessageW(watch_owner,WM_ARM_WATCH,0,0):arm_watch();
            wcscpy(cached_root,p);cached_days=temp_days;cache_until=GetTickCount64()+30000;
        }
        r->dirs_matched++;
        enumerate(w,wcslen(w->path),0);
        /* Inaccessible subtrees remain absent and counted. Watch includes ACL changes. */
        if(cached&&b->errors!=b->denied)drop_watch();
    }
    if(index==0&&!reused&&!r->dirs_matched){drop_watch();clear_bucket(b);}
    free(w);wl_free(&dirs);InterlockedIncrement(&progress);
}
static DWORD WINAPI scan_rest(LPVOID arg){
    int deep=*(int*)arg;
    for(int i=1;i<g_rule_count&&scan_checkpoint();i++){
        if(!g_rules[i].disabled&&(deep||!g_rules[i].deep))scan_rule(i);
        else InterlockedIncrement(&progress);
    }
    return 0;
}

/* Resolve duplicate file identities only after joining the reader. The first
   rule owns a file even if only a later, broader rule is selected. */
static int finish_scan(void){
    size_t n=0,cap=16;
    for(int i=0;i<g_rule_count;i++)n+=list[i].n;
    while(cap<n*2)cap*=2;
    U64 *ids=calloc(cap,sizeof *ids);
    if(!ids)return 0;
    for(int i=0;i<g_rule_count;i++){
        Rule *r=&g_rules[i];Bucket *b=&list[i];size_t keep=0;
        for(size_t j=0;j<b->n;j++){
            Item *f=b->v[j];size_t at=((f->id^(f->id>>32))*2654435761u)&(cap-1);
            while(ids[at]&&ids[at]!=f->id)at=(at+1)&(cap-1);
            if(ids[at]){free(f);continue;}
            ids[at]=f->id;b->v[keep++]=f;r->bytes+=f->bytes;
        }
        b->n=keep;r->files=keep;r->present=keep>0;
        r->blocked=b->errors;r->unsafe=b->excluded;
    }
    free(ids);return 1;
}
static int scan_all(int deep,int cache){
    preview_valid=reused=0;cache_allowed=cache;
    InterlockedExchange(&failed,0);InterlockedExchange(&progress,0);
    if(!GetVolumeInformationW(L"C:\\",NULL,0,&c_volume,NULL,NULL,NULL,0)){discard();return 0;}
    for(int i=0;i<g_rule_count;i++){
        Rule *r=&g_rules[i];
        r->bytes=r->files=r->freed=r->deleted=r->skipped=0;
        r->present=r->blocked=r->unsafe=r->dirs_matched=0;
        if(i||!cache||r->disabled)clear_bucket(&list[i]);
        if(i<2&&!expand_env(r->pattern,temp_roots[i],PATH_CAP))temp_roots[i][0]=0;
    }
    if(!cache||g_rules[0].disabled)drop_watch();
    bytes_reserved=(LONG64)list[0].used;
    tune();
    last_sample=GetTickCount();owner_id=GetCurrentThreadId();
    reader=NULL;reader_attempted=0;scan_deep=deep;
    temp_active=!g_rules[0].disabled&&!stop_now();
    if(temp_active){
        scan_rule(0);
        AcquireSRWLockExclusive(&scan_lock);
        temp_active=0;
        WakeAllConditionVariable(&changed);
        ReleaseSRWLockExclusive(&scan_lock);
    }
    if(!reader)scan_rest(&scan_deep);
    else{WaitForSingleObject(reader,INFINITE);CloseHandle(reader);reader=NULL;}
    if(stop_now()||!finish_scan()){discard();return 0;}
    preview_valid=1;return 1;
}
static int erase_item(Item *f,wchar_t *resolved){
    const wchar_t *p=f->name;
    if(_wcsnicmp(p,L"\\\\?\\C:\\",7)||is_denied(p+4)||stop_now())return 0;
    HANDLE h=CreateFileW(p,DELETE|FILE_READ_ATTRIBUTES,FILE_SHARE_READ,NULL,OPEN_EXISTING,
                         FILE_FLAG_OPEN_REPARSE_POINT,NULL);
    if(h==INVALID_HANDLE_VALUE)return 0;
    BY_HANDLE_FILE_INFORMATION info;
    FILE_BASIC_INFO times;
    FILE_DISPOSITION_INFO disposition={TRUE};
    int ok=GetFileInformationByHandle(h,&info)&&info.dwVolumeSerialNumber==c_volume&&
        info.nNumberOfLinks==1&&!(info.dwFileAttributes&(BLOCK_ATTR|FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_READONLY))&&
        (((U64)info.nFileIndexHigh<<32)|info.nFileIndexLow)==f->id&&
        (((U64)info.nFileSizeHigh<<32)|info.nFileSizeLow)==f->bytes&&
        as_ticks(info.ftCreationTime)==f->birth&&as_ticks(info.ftLastWriteTime)==f->write&&
        GetFileInformationByHandleEx(h,FileBasicInfo,&times,sizeof times)&&(U64)times.ChangeTime.QuadPart==f->change&&
        same_path(h,p,resolved)&&!stop_now()&&
        SetFileInformationByHandle(h,FileDispositionInfo,&disposition,sizeof disposition);
    CloseHandle(h);
    return ok;
}
static void rule_clean(Rule *r){
    if(!preview_valid||!r->present||r->disabled)return;
    drop_watch();
    Bucket *b=&list[r-g_rules];
    wchar_t *resolved=malloc(PATH_CAP*sizeof *resolved);
    if(!resolved){r->skipped+=b->n;return;}
    for(size_t i=0;i<b->n&&!stop_now();i++){
        if(erase_item(b->v[i],resolved)){r->deleted++;r->freed+=b->v[i]->bytes;}
        else r->skipped++;
        InterlockedIncrement(&progress);
    }
    free(resolved);
}
