#include "RenoirCpImage.hpp"
#include <cassert>
using namespace RenoirRlc;
constexpr uint32_t image[]={
#include "RenoirRestoreReference.inc"
};
int main() {
    uint32_t memory[512]{}, pointer=1;
    unsigned writes=0,reads=0,different=~0u;
    bool current=true;
    auto valid=[&]{return current;};
    auto address=[&]{return pointer;};
    auto read=[&](uint32_t offset){assert(!(offset&3)&&offset<2048); ++reads;return memory[offset/4];};
    auto write=[&](uint32_t offset,uint32_t value){assert(offset==4*writes++);memory[offset/4]=value;};
    assert(!loadImage(image,valid,address,read,write,different)&&!writes&&!reads);
    pointer=0;
    assert(!loadImage(image,valid,address,read,[&](uint32_t o,uint32_t v){
        write(o,v);if(writes==83) current=false;
    },different)&&writes==83&&!reads);
    current=true;
    writes=0;
    assert(loadImage(image,valid,address,read,write,different)&&!different&&writes==512&&reads==512);
    pointer=0x100;
    memory[111]^=1;
    assert(compareImage(image,pointer,valid,address,read,different)&&different==1);
    assert(!compareImage(image,pointer,valid,address,[&](uint32_t offset){
        if(offset==2044) pointer=0;
        return read(offset);
    },different));
    assert(writes==512);
}
