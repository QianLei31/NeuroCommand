// Fixed source-relative slot matching; no dependence on the display pair.
#include "service/session_hub.h"
#include <iostream>

int main(){
    using ccv2::SessionHub;
    for(int slot=-1;slot<=4;++slot)for(qint64 frame=0;frame<32;++frame){
        const bool expected=slot==-1 || frame%4==slot;
        if(SessionHub::triggerFrameMatchesSlot(frame,slot)!=expected)return 1;
    }
    std::cout << "fixed relative trigger slots OK\n";
    return 0;
}
