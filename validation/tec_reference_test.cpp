// Link with the MQSim objects except main.o. No simulation or host I/O is started.
#include "../src/exec/SWANS_Parameter_Set.h"
#include "../src/ssd/Flash_Block_Manager.h"
#include <cassert>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

using namespace SSD_Components;

static Device_Parameter_Set parse(std::string xml)
{
    rapidxml::xml_document<> doc;
    doc.parse<rapidxml::parse_validate_closing_tags>(&xml[0]);
    auto root = doc.first_node();
    if (std::string(root->name()) == "Execution_Parameter_Set")
        root = root->first_node("Device_Parameter_Set");
    assert(root);
    Device_Parameter_Set p;
    p.XML_deserialize(root);
    return p;
}

static void reject(const std::string& settings)
{
    try {
        parse("<Device_Parameter_Set>" + settings + "</Device_Parameter_Set>");
    } catch (const std::invalid_argument&) {
        return;
    }
    throw std::runtime_error("Accepted invalid TEC settings");
}

int main(int argc, char** argv)
{
    const std::string adjusted = "<TEC_Reference_Mode>EOL_ADJUSTED</TEC_Reference_Mode>";
    assert(parse("<Device_Parameter_Set/>").TEC_Reference_Mode == "INITIAL_OP");
    assert(parse("<Device_Parameter_Set><TEC_Reference_Mode>INITIAL_OP</TEC_Reference_Mode></Device_Parameter_Set>").TEC_Reference_Mode == "INITIAL_OP");
    reject("<TEC_Reference_Mode>UNKNOWN</TEC_Reference_Mode>");
    reject(adjusted + adjusted);
    reject(adjusted + "<End_of_Life_Mode>TEC</End_of_Life_Mode>");
    reject(adjusted + "<End_of_Life_Mode>GC_NO_SPACE</End_of_Life_Mode>");

    const auto reserve = TEC_eol_reserve(3648, 0.05);
    assert(reserve == 182 && TEC_eol_reserve(100, 0.29) == 29);
    assert(TEC_eol_reserve(100, 0.0) == 0);
    std::vector<unsigned int> counts(3648, 35);
    std::fill_n(counts.begin(), 546, 50);
    counts[546] = 49;
    assert(Calculate_TEC(counts, 729, 50, reserve).Wear_percent == 98);
    counts[546] = 50;
    const auto old = Calculate_TEC(counts, 729, 50);
    const auto next = Calculate_TEC(counts, 729, 50, reserve);
    assert(old.Valid && old.Reference_rank == 729 && old.Reference_index == 2919 && old.Wear_percent == 70);
    assert(next.Valid && next.Reference_rank == 547 && next.Reference_index == 3101 && next.Wear_percent == 100);
    assert(next.User_blocks == old.User_blocks && next.User_blocks == 2919);
    assert(!Calculate_TEC(counts, 729, 50, 729).Valid);
    assert(!Calculate_TEC(counts, 729, 50, 730).Valid);
    assert(Calculate_TEC(counts, 729, 50, TEC_eol_reserve(3648, 0.10)).Reference_rank == 365);

    // Check that switching the reference refreshes the snapshot without touching OP.
    Flash_Block_Manager manager("unit", nullptr, 50, 1, 4, 1, 1, 2, 456, 576, 0.20, true, 0.05);
    const double op = manager.Get_current_op_ratio();
    manager.Configure_end_of_life("OP_RATIO", 100);
    assert(manager.Get_wear_snapshot().Reference_rank == 729);
    manager.Configure_end_of_life("OP_RATIO_OR_GC_NO_SPACE", 100, "EOL_ADJUSTED");
    assert(manager.Get_wear_snapshot().Reference_rank == 547);
    manager.Configure_end_of_life("OP_RATIO", 100, "INITIAL_OP");
    assert(manager.Get_wear_snapshot().Reference_rank == 729 && manager.Get_current_op_ratio() == op);
    for (int i = 1; i < argc; ++i) {
        std::ifstream input(argv[i]);
        assert(input);
        auto cfg = parse(std::string(std::istreambuf_iterator<char>(input), {}));
        Resolve_swans_state_evaluation(cfg);
        assert(cfg.TEC_Reference_Mode == "EOL_ADJUSTED" && cfg.SWANS_PWL_Alpha == 0.25);
        assert(cfg.End_of_Life_Mode == "OP_RATIO_OR_GC_NO_SPACE" && cfg.End_of_Life_Threshold == 0.05);
        assert(cfg.GC_Exec_Threshold == 0.10 && cfg.Overprovisioning_Ratio == 0.20);
        manager.Configure_end_of_life(cfg.End_of_Life_Mode, cfg.End_of_Life_TEC_Threshold_Percent, cfg.TEC_Reference_Mode);
        assert(manager.Get_wear_snapshot().Reference_rank == 547);
    }
    std::cout << "TEC reference checks passed (" << argc - 1 << " Park profiles)" << std::endl;
}
