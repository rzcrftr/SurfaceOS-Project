#include "RenoirDpm.hpp"
#include <cassert>
using namespace RenoirDpm;
int main() {
    for (unsigned d=0; d<=9; ++d) for (unsigned s=0; s<=9; ++s) {
        Table t{};
        for (unsigned i=0;i<8;++i) {
            if (i<d) t.dcf[i]={300+i*50,3200};
            if (i<s) t.soc[i]={500+i*100,3400};
        }
        t.dcfCount=d; t.socCount=s;
        t.fabricCount=t.memoryCount=1;
        t.fabric[0]=t.memory[0]={800,3200};
        for (unsigned flags=0;flags<32;++flags) {
            unsigned n=flags|0x80000000u;
            const bool change=d && d<s && s<=8 && (flags&0x16)==6;
            const unsigned result=corrected(t,n);
            assert(result==(change ? n|16 : n));
            assert(corrected(t,result)==result);
        }
        if (d && d<s && s<=8) {
            auto bad=t; bad.dcf[s-1].frequency=100;
            assert(corrected(bad,6)==6);
            bad=t; bad.memoryCount=5;
            assert(corrected(bad,6)==6);
            bad=t; bad.dcf[d-1].frequency=0;
            assert(corrected(bad,6)==6);
            bad=t; bad.fabric[0].voltage=0;
            assert(corrected(bad,6)==6);
            bad=t; bad.soc[1].frequency=1;
            assert(corrected(bad,6)==6);
        }
    }
}
