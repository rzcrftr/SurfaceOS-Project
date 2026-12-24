#define main base_stress
#include "Native.c"
#undef main
#include <stdlib.h>
#include <stdio.h>
#include <assert.h>
static int stage,made;
static unsigned char owner[1024],blitter[64];
void originalShare(P s,P data){
    assert(s==owner&&data==owner);
    if(stage==0)WORD(s,0x12c)=0x2724;
    if(stage!=1)PTR(s,0x228)=owner;
    if(stage==2)PTR(s,0x220)=blitter;
}
P makeBlitter(P a,P b){
    assert(a==owner&&b==owner&&!PTR(b,0x220));made++;
    return stage==3?NULL:blitter;
}
int main(void){
    for(stage=0;stage<=4;stage++){
        made=0;PTR(owner,0x220)=PTR(owner,0x228)=0;WORD(owner,0x12c)=0;
        initializeShare(owner,owner);
        assert(made==(stage>=3));
        assert(PTR(owner,0x220)==((stage==2||stage==4)?blitter:NULL));
    }
    puts("PASS prior error, absent address library, existing interface, constructor failure and publication");
}
