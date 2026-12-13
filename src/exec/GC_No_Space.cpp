#include "RAID_Device.h"
#include "../ssd/Address_Mapping_Unit_Page_Level.h"
#include "../ssd/GC_and_WL_Unit_Base.h"
#include "../ssd/FTL.h"
#include "../sim/Engine.h"
#include <algorithm>
#include <iostream>

using namespace SSD_Components;

namespace SSD_Components {
bool GC_and_WL_Unit_Base::Count_greedy_gc_candidates(const NVM::FlashMemory::Physical_Page_Address& address, uint64_t& count)
{
    count = 0;
    // Unsupported policies are inconclusive, not evidence of no space.
    if (block_selection_policy != GC_Block_Selection_Policy_Type::GREEDY) return false;
    auto plane = block_manager->Get_plane_bookkeeping_entry(address);
    for (flash_block_ID_type id = 0; id < block_no_per_plane; ++id) {
        // Identical to Check_gc_required's GREEDY eligible(id, true, 1).
        if (is_safe_gc_wl_candidate(plane, id)
            && plane->Ongoing_erase_operations.count(id) == 0
            && plane->Blocks[id].Invalid_page_count >= std::max(1U, 1U)
            && plane->Blocks[id].Current_page_write_index == pages_no_per_block) ++count;
    }
    return true;
}

bool Address_Mapping_Unit_Page_Level::Collect_gc_no_space(std::vector<GC_No_Space_Diagnostic>& result) const
{
    if (running_retry || Pending_initialization_work()) return false;
    for (unsigned c=0; c<channel_count; ++c) for (unsigned w=0; w<chip_no_per_channel; ++w)
        for (unsigned d=0; d<die_no_per_chip; ++d) for (unsigned p=0; p<plane_no_per_die; ++p) {
            NVM::FlashMemory::Physical_Page_Address address(c,w,d,p,0,0);
            auto plane = block_manager->Get_plane_bookkeeping_entry(address);
            if (!plane->Ongoing_erase_operations.empty()) return false;
            for (unsigned b=0; b<block_no_per_plane; ++b)
                if (plane->Blocks[b].Ongoing_user_program_count || plane->Blocks[b].Ongoing_user_read_count
                    || plane->Blocks[b].Has_ongoing_gc_wl) return false;
        }
    for (unsigned c=0; c<channel_count; ++c) for (unsigned w=0; w<chip_no_per_channel; ++w)
        for (unsigned d=0; d<die_no_per_chip; ++d) for (unsigned p=0; p<plane_no_per_die; ++p) {
            const auto& waiting = Write_transactions_for_overfull_planes[c][w][d][p];
            if (waiting.empty()) continue;
            std::map<stream_id_type, uint64_t> writes;
            for (auto transaction : waiting) {
                if (transaction->Type != Transaction_Type::WRITE || transaction->Source != Transaction_Source_Type::USERIO) return false;
                ++writes[transaction->Stream_id];
            }
            NVM::FlashMemory::Physical_Page_Address address(c,w,d,p,0,0);
            auto plane = block_manager->Get_plane_bookkeeping_entry(address);
            uint64_t candidates = 0;
            if (!ftl->GC_and_WL_Unit->Count_greedy_gc_candidates(address, candidates) || candidates) return false;
            for (const auto& stream : writes) {
                uint64_t index = ((uint64_t(c)*chip_no_per_channel+w)*die_no_per_chip+d)*plane_no_per_die+p;
                auto recorded = allocation_failures.find(std::make_pair(index, stream.first));
                if (recorded == allocation_failures.end()) return false;
                auto failure = recorded->second;
                // No admitted GC exists anywhere on this SSD: reserved copy
                // capacity is exactly zero. Recompute the current need/pool.
                failure.Needed_blocks = plane->Data_wf[stream.first]->Current_page_write_index == pages_no_per_block;
                failure.Reserved_gc_copy_blocks = 0;
                failure.Free_blocks = plane->Free_block_pool.size();
                if (failure.Free_blocks >= failure.Needed_blocks + failure.Reserved_gc_copy_blocks + 1) return false;
                failure.Deferred_writes = stream.second;
                failure.GC_candidates = candidates;
                failure.GC_threshold = ftl->GC_and_WL_Unit->Get_gc_threshold_for_plane(address);
                failure.Free_pages = plane->Free_pages_count;
                failure.Valid_pages = plane->Valid_pages_count;
                failure.Invalid_pages = plane->Invalid_pages_count;
                result.push_back(failure);
            }
        }
    return true;
}
}

bool RAID_Controller::Has_pending_host_write() const
{
    for (const auto& item : subrequest_metadata_by_id)
        if (!item.second.Is_background && item.second.Type == SSD_Components::UserRequestType::WRITE) return true;
    return false;
}

bool RAID_Controller::Can_confirm_gc_no_space() const
{
    if (migration_executor.Has_inflight() || migration_executor.Has_active_copy() || !blocked_user_requests.empty()) return false;
    for (const auto& item : subrequest_metadata_by_id) if (item.second.Is_background) return false;
    if (swans_enabled) {
        // Evaluate a copy: a future valid migration must be allowed to run.
        // This never resets the real epoch or changes policy/zone state.
        auto preview = wear_leveling_policy;
        auto directory = zone_directory;
        directory.Advance_popularity(Simulator->Time());
        const auto wear = wear_metric_provider ? wear_metric_provider() : RAID_Policy::WearSnapshot();
        const bool fresh = preview.Total_observed_host_write_bytes() != last_migration_evaluation_host_bytes;
        auto decision = preview.Evaluate(directory, wear, nullptr, fresh);
        if (!Build_migration_tasks(decision.Migrations).empty()) return false;
    }
    return true;
}

bool RAID_Device::Try_stop_for_gc_no_space()
{
    if (Simulator->Is_initializing() || Device_Lifecycle_Monitor::Has_reached_end_of_life()
        || !Simulator->Only_events_for(raid_controller, 1)
        || !raid_controller->Can_confirm_gc_no_space()) return false;
    for (auto ssd : ssds) {
        auto ftl = static_cast<FTL*>(ssd->Firmware);
        if (ftl->TSU->Pending_transaction_count()) return false;
        for (unsigned c=0; c<ssd->Channel_count; ++c) for (unsigned w=0; w<ssd->Chip_no_per_channel; ++w) {
            auto chip = ftl->PHY->Get_chip(c,w);
            if (ftl->PHY->GetChipStatus(chip) != ChipStatus::IDLE || ftl->PHY->HasSuspendedCommand(chip)) return false;
        }
    }
    std::vector<GC_No_Space_Diagnostic> failures;
    Flash_Block_Manager_Base* first_manager = nullptr;
    for (unsigned i=0; i<ssds.size(); ++i) {
        auto ftl = static_cast<FTL*>(ssds[i]->Firmware);
        std::vector<GC_No_Space_Diagnostic> local;
        if (!ftl->Address_Mapping_Unit->Collect_gc_no_space(local)) return false;
        for (auto failure : local) {
            if (!first_manager) first_manager = ftl->BlockManager;
            failure.Device_id = ssds[i]->ID();
            failure.Configured_op_ratio = ssd_configs[i].Overprovisioning_Ratio;
            failures.push_back(failure);
        }
    }
    uint64_t pending_ssd = 0;
    for (const auto& failure : failures) pending_ssd += failure.Deferred_writes;
    if (failures.empty() || (!raid_controller->Has_pending_host_write() && pending_ssd == 0)) return false;
    uint64_t pending_host = 0;
    for (auto flow : gc_no_space_flows) pending_host += flow->Generated_host_writes() - flow->Completed_host_writes();
    bool stopped = Device_Lifecycle_Monitor::Report_gc_no_space(failures.front().Device_id, Simulator->Time(),
        first_manager->Get_bad_block_count(), first_manager->Get_total_block_count(),
        first_manager->Get_remaining_usable_block_count(), first_manager->Get_current_op_ratio(), pending_host, failures);
    if (stopped) std::cout << "[GC_NO_SPACE] time_ns=" << Simulator->Time()
        << " pending_host_writes=" << pending_host << " planes=" << failures.size() << std::endl;
    return stopped;
}

void RAID_Device::Report_gc_no_space_XML(Utils::XmlWriter& writer) const
{
    uint64_t generated_writes=0, completed_writes=0, generated_reads=0, completed_reads=0;
    for (auto flow : gc_no_space_flows) {
        generated_writes += flow->Generated_host_writes(); completed_writes += flow->Completed_host_writes();
        generated_reads += flow->Generated_host_reads(); completed_reads += flow->Completed_host_reads();
    }
    auto status = Device_Lifecycle_Monitor::Get_status();
    writer.Write_attribute_string("Partial_Completion", status.Reason == "GC_NO_SPACE" || generated_writes+generated_reads > completed_writes+completed_reads ? "true" : "false");
    writer.Write_attribute_string("Generated_Host_Write_Requests", std::to_string(generated_writes));
    writer.Write_attribute_string("Serviced_Host_Write_Requests", std::to_string(completed_writes));
    writer.Write_attribute_string("Uncompleted_Host_Write_Requests", std::to_string(generated_writes-completed_writes));
    writer.Write_attribute_string("Serviced_Host_Read_Requests", std::to_string(completed_reads));
    if (status.Reason != "GC_NO_SPACE") return;
    writer.Write_attribute_string("GC_No_Space_Pending_SSD_Writes", std::to_string(status.Pending_ssd_writes));
    for (const auto& p : status.No_space_planes) {
        writer.Write_open_tag("GC_No_Space_Plane");
        writer.Write_attribute_string("SSD_ID", p.Device_id);
        writer.Write_attribute_string("Channel", std::to_string(p.Channel)); writer.Write_attribute_string("Chip", std::to_string(p.Chip));
        writer.Write_attribute_string("Die", std::to_string(p.Die)); writer.Write_attribute_string("Plane", std::to_string(p.Plane));
        writer.Write_attribute_string("Stream_ID", std::to_string(p.Stream)); writer.Write_attribute_string("Free_Blocks", std::to_string(p.Free_blocks));
        writer.Write_attribute_string("Needed_Blocks", std::to_string(p.Needed_blocks)); writer.Write_attribute_string("Reserved_GC_Copy_Blocks", std::to_string(p.Reserved_gc_copy_blocks));
        writer.Write_attribute_string("GC_Candidates", std::to_string(p.GC_candidates)); writer.Write_attribute_string("GC_Threshold_Blocks", std::to_string(p.GC_threshold));
        writer.Write_attribute_string("Deferred_Write_Transactions", std::to_string(p.Deferred_writes));
        writer.Write_attribute_string("Free_Pages", std::to_string(p.Free_pages)); writer.Write_attribute_string("Valid_Pages", std::to_string(p.Valid_pages));
        writer.Write_attribute_string("Invalid_Pages", std::to_string(p.Invalid_pages)); writer.Write_attribute_string("Configured_OP", std::to_string(p.Configured_op_ratio));
        writer.Write_attribute_string("First_Allocation_Failure_ns", std::to_string(p.First_failure_time));
        writer.Write_attribute_string("Ongoing_Program_Read_GC_Erase", "0");
        writer.Write_close_tag();
    }
}
