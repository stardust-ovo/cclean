#include "../src/cclean.c"
int main(void){
 for(int i=0;i<6;i++){
    serial_only=i==1||i==3;
    ULONGLONG t=GetTickCount64(),n=0,b=0;
    if(!scan_all(0,i>=4))return 1;
    for(int j=0;j<g_rule_count;j++){n+=g_rules[j].files;b+=g_rules[j].bytes;}
    printf("serial=%d low=%ld cached=%d ms=%llu files=%llu bytes=%llu temp_err=%d\n",serial_only,reduced,reused,GetTickCount64()-t,n,b,list[0].errors);
 }
 discard();return 0;
}
