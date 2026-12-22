#pragma once
#include "../../firmware/diagnostics/owner.h"
#include <cassert>
#include <map>
#include <string>
#include <functional>
using namespace diagnostics;

struct Disk {
    Mount mounted{1};
    bool full{};
    unsigned writes{};
    std::map<unsigned,std::string> files{{1,"sentinel"}};
    std::function<void()> delay;
    bool current(Mount m) {return m && mounted==m;}
    unsigned create(Mount m,unsigned slot) {
        if(!current(m) || !files.emplace(slot+1,"").second) return 0;
        if(delay) delay();
        return slot+1;
    }
    bool write(Mount m,unsigned h,const char* data,unsigned n) {
        if(!current(m) || full) return false;
        ++writes;
        files.at(h).append(data,n);
        return true;
    }
    void close(Mount,unsigned) {}
};
