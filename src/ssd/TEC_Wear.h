#ifndef MQSIM_TEC_WEAR_H
#define MQSIM_TEC_WEAR_H
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace SSD_Components {
struct TECWearSnapshot {
    bool Valid = false;
    std::string Error;
    uint64_t Total_blocks = 0, User_blocks = 0;
    uint64_t Reference_rank = 0, Reference_index = 0; // descending (1-based), ascending (0-based)
    unsigned int Tail_erase_count = 0, Erase_limit = 0;
    double Wear_percent = std::numeric_limits<double>::quiet_NaN();
};

// Largest integer reserve that satisfies Get_current_op_ratio() <= threshold.
// Correct for rounding near an integer (e.g. 100 * 0.29 is just below 29).
inline uint64_t TEC_eol_reserve(uint64_t total, double threshold)
{
    if (!total || !std::isfinite(threshold) || threshold < 0.0 || threshold >= 1.0)
        throw std::invalid_argument("TEC requires a positive block count and an EOL ratio in [0, 1)");
    uint64_t reserve = static_cast<uint64_t>(std::floor(total * threshold));
    if (reserve < total && static_cast<double>(reserve + 1) / total <= threshold) ++reserve;
    if (reserve && static_cast<double>(reserve) / total > threshold) --reserve;
    return reserve;
}

// Work on a copy: block locations and retired blocks must remain intact.
inline TECWearSnapshot Calculate_TEC(std::vector<unsigned int> counts,
    uint64_t initial_op_blocks, unsigned int erase_limit, uint64_t eol_reserve = 0)
{
    TECWearSnapshot s;
    s.Total_blocks = counts.size();
    s.Erase_limit = erase_limit;
    if (!erase_limit || !initial_op_blocks || initial_op_blocks >= counts.size()) {
        s.Error = "TEC requires positive endurance and 0 < initial OP blocks < total blocks";
        return s;
    }
    s.User_blocks = counts.size() - initial_op_blocks;
    if (eol_reserve >= initial_op_blocks) {
        s.Error = "TEC requires at least one block between initial OP and EOL";
        return s;
    }
    s.Reference_rank = initial_op_blocks - eol_reserve;
    s.Reference_index = counts.size() - s.Reference_rank;
    std::nth_element(counts.begin(), counts.begin() + s.Reference_index, counts.end());
    s.Tail_erase_count = counts[s.Reference_index];
    s.Wear_percent = 100.0 * s.Tail_erase_count / erase_limit;
    s.Valid = true;
    return s;
}
}
#endif
