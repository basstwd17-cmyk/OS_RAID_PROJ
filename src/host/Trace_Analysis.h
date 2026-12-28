#ifndef MQSIM_TRACE_ANALYSIS_H
#define MQSIM_TRACE_ANALYSIS_H
#include <cstdint>
#include <map>
#include <string>
#include <vector>
#include "../ssd/SSD_Defs.h"
namespace Host_Components {
struct TraceRecord {
    uint64_t Time = 0, Device = 0, Lba = 0;
    unsigned int Sectors = 0;
    bool Write = false;
};
// What to do with a request that does not fit in the flow's logical range.
// Neither choice folds (wraps) the address.
enum class Out_Of_Range_Policy_Type {
    ERROR_STOP, // stop with an error
    SKIP        // drop the whole request; later requests keep their arrival times
};
struct TraceAnalysis {
    uint64_t Skipped = 0; // out-of-range requests, excluded from every count below
    uint64_t Requests = 0, Reads = 0, Writes = 0, Required_sectors = 0;
    // Absolute Host page -> sectors read before any preceding write.
    std::map<uint64_t,uint64_t> Initial_pages;
};
TraceRecord Parse_trace_record(const std::string&, const std::string& file, uint64_t line);
bool Trace_address_in_range(const TraceRecord&, LHA_type first, LHA_type last);
LHA_type Validate_trace_address(const TraceRecord&, LHA_type first, LHA_type last,
    const std::string& file, uint64_t line);
TraceAnalysis Analyze_trace(const std::string& file, LHA_type first, LHA_type last,
    unsigned int sectors_per_page, bool initialize, unsigned int percentage = 100,
    Out_Of_Range_Policy_Type policy = Out_Of_Range_Policy_Type::ERROR_STOP);
}
#endif
