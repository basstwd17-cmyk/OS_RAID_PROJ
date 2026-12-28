#include "Trace_Analysis.h"
#include <algorithm>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
namespace Host_Components {
namespace {
uint64_t number(const std::string& value) {
    if (value.empty() || value[0]=='-' || value[0]=='+') throw std::invalid_argument("unsigned number expected");
    size_t end=0;
    const int base=value.size()>2 && value[0]=='0' && (value[1]=='x'||value[1]=='X') ? 16 : 10;
    const auto result=std::stoull(value,&end,base);
    if (end!=value.size()) throw std::invalid_argument("invalid numeric token");
    return result;
}
}
TraceRecord Parse_trace_record(const std::string& text, const std::string& file, uint64_t line) {
    try {
        std::istringstream in(text);std::string t,d,l,n,op,extra;
        if (!(in>>t>>d>>l>>n>>op) || (in>>extra)) throw std::invalid_argument("expected five MQSim columns");
        TraceRecord r;r.Time=number(t);r.Device=number(d);r.Lba=number(l);
        auto count=number(n);
        if (!count || count>std::numeric_limits<unsigned int>::max()) throw std::invalid_argument("invalid sector count");
        r.Sectors=static_cast<unsigned int>(count);
        if (op!="0" && op!="1") throw std::invalid_argument("operation must be 0(write) or 1(read)");
        r.Write=op=="0";return r;
    } catch (const std::exception& e) {
        throw std::invalid_argument("Trace format error: "+file+":"+std::to_string(line)+": "+e.what());
    }
}
bool Trace_address_in_range(const TraceRecord& r,LHA_type first,LHA_type last) {
    return last>=first && r.Sectors && r.Lba<=last-first && uint64_t(r.Sectors-1)<=last-first-r.Lba;
}
LHA_type Validate_trace_address(const TraceRecord& r,LHA_type first,LHA_type last,const std::string& file,uint64_t line) {
    // Trace addresses are relative to their flow. Never silently fold them.
    if (!Trace_address_in_range(r,first,last)) {
        throw std::out_of_range("Trace address out of range: "+file+":"+std::to_string(line)
            +" start="+std::to_string(r.Lba)+" sectors="+std::to_string(r.Sectors)
            +" flow_relative_max="+std::to_string(last>=first?last-first:0)
            +" host_range=["+std::to_string(first)+","+std::to_string(last)+"] (no wrap or compression)");
    }
    return first+r.Lba;
}
TraceAnalysis Analyze_trace(const std::string& file,LHA_type first,LHA_type last,unsigned int spp,bool initialize,unsigned int percentage,Out_Of_Range_Policy_Type policy) {
    if (!spp || spp>64 || !percentage || percentage>100) throw std::invalid_argument("Invalid Trace analysis geometry/percentage");
    const bool skip=policy==Out_Of_Range_Policy_Type::SKIP;
    TraceAnalysis result;std::ifstream input(file);
    if (!input) throw std::invalid_argument("Cannot open Trace: "+file);
    std::string text;uint64_t line=0,previous=0;
    // Validate the entire file before any physical initialization or Host I/O.
    while (std::getline(input,text)) {
        auto r=Parse_trace_record(text,file,++line);
        const bool skipped=skip && !Trace_address_in_range(r,first,last);
        if (!skipped) Validate_trace_address(r,first,last,file,line);
        if (r.Time<previous) throw std::invalid_argument("Trace time reversal: "+file+":"+std::to_string(line));
        previous=r.Time;
        if (skipped) { ++result.Skipped; continue; }
        ++result.Requests;if(r.Write)++result.Writes;else ++result.Reads;
    }
    if (!result.Requests) throw std::invalid_argument("Empty Trace: "+file);
    if (!initialize) return result;
    const uint64_t limit=result.Requests*percentage/100;
    input.clear();input.seekg(0);line=0;
    uint64_t kept=0;
    std::unordered_map<uint64_t,uint64_t> written;
    while (kept<limit && std::getline(input,text)) {
        auto r=Parse_trace_record(text,file,++line);
        if (skip && !Trace_address_in_range(r,first,last)) continue;
        ++kept;uint64_t lba=Validate_trace_address(r,first,last,file,line);
        unsigned remaining=r.Sectors;
        while (remaining) {
            const auto page=lba/spp;const unsigned offset=lba%spp,count=std::min(remaining,spp-offset);
            const uint64_t mask=(count==64?~uint64_t(0):((uint64_t(1)<<count)-1))<<offset;
            if (r.Write) written[page]|=mask;
            else {
                const uint64_t missing=mask&~written[page];
                if (missing) result.Initial_pages[page]|=missing;
            }
            lba+=count;remaining-=count;
        }
    }
    for (const auto& page:result.Initial_pages) {
        uint64_t mask=page.second;while(mask){mask&=mask-1;++result.Required_sectors;}
    }
    return result;
}
}
