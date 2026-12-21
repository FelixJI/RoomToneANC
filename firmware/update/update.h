#pragma once
#if ROOMTONE_LAUNCHER
#error "Launcher owns its partitions"
#endif
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace update {
using Byte = unsigned char;
using Str = std::string_view;
constexpr unsigned capacity = 0x3f0000;
struct Region { const char* name; unsigned type, subtype, offset, size; };
constexpr Region expected[] = {
    {"nvs",1,2,0x9000,0x4000}, {"otadata",1,0,0xd000,0x2000},
    {"phy_init",1,1,0xf000,0x1000}, {"ota_0",0,16,0x10000,capacity},
    {"ota_1",0,17,0x400000,capacity}
};

inline bool identity(Str name, Str prefix) {
    return name.size()==31 && name.substr(0,4)==prefix &&
           name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")==Str::npos;
}
struct Policy {
    Str prefix, current, target;
    unsigned revision;
    bool trusted;
    bool permits() const {
        return trusted && (prefix=="adv-" || prefix=="a16-" || prefix=="ADV-" || prefix=="A16-") &&
               current!=target &&
               identity(current,prefix) && identity(target,prefix);
    }
};

inline unsigned word(const Byte* p) {
    return p[0] | (unsigned(p[1])<<8) | (unsigned(p[2])<<16) | (unsigned(p[3])<<24);
}
// The first segment begins with esp_app_desc_t. This is a preflight only.
// Never use unverified header data as proof of authenticity.
inline bool header(const Byte* p,const Policy& policy) {
    return p[0]==0xe9 && p[1] && p[1]<=16 && word(p+28)>=256 &&
           word(p+32)==0xabcd5432 && word(p+36)>policy.revision &&
           Str(reinterpret_cast<const char*>(p+48),31)==policy.target && !p[79] &&
           !std::memcmp(p+80,"roomtone",9);
}

template<class Flash, class Reader>
const char* install(Flash& flash, Reader& stream, const Policy& policy, unsigned size) {
    if (!policy.permits()) return "trust";
    if (size<288 || size>capacity) return "size";
    if (!flash.safe()) return "usb";
    Byte buffer[1024]{};
    unsigned used=0;
    auto read = [&](unsigned n) {
        for (unsigned i=0; i<n;) {
            int got=stream.read(buffer+i,n-i);
            if (got<=0 || unsigned(got)>n-i) return false;
            i+=got;
        }
        return true;
    };
    if (!read(288) || !header(buffer,policy)) return "package";
    if (!stream.live() || !flash.begin(size)) return "begin";
    unsigned n=288;
    for (;;) {
        if (!stream.live() || !flash.write(buffer,n)) {
            flash.abort();
            return "write";
        }
        used+=n;
        if (used==size) break;
        n=std::min<unsigned>(sizeof buffer,size-used);
        if (!read(n)) {
            flash.abort();
            return "interrupted";
        }
    }
    if (!flash.verify(size,policy)) return "signature";
    if (!stream.live() || !flash.select()) return "selection";
    return "restart";
}

enum class Boot { Normal, Confirmed, Rollback, Recovery };
template<class Flash>
Boot first_boot(Flash& flash, bool pending, bool self_test) {
    if (!pending) return Boot::Normal;
    if (!flash.recoverable()) return Boot::Recovery;
    if (self_test && flash.confirm()) return Boot::Confirmed;
    return flash.rollback() ? Boot::Rollback : Boot::Recovery;
}
} // namespace update
