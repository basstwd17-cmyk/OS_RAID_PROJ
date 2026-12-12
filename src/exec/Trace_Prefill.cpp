#include "RAID_Device.h"
#include "../sim/Engine.h"
#include "../ssd/FTL.h"
#include "../ssd/NVM_Transaction_Flash_WR.h"
#include "../ssd/ONFI_Channel_Base.h"
#include "../ssd/Stats.h"
#include "../utils/Logical_Address_Partitioning_Unit.h"
#include <limits>
#include <stdexcept>

namespace {
unsigned sector_count(page_status_type mask)
{
    unsigned count = 0;
    while (mask) { mask &= mask - 1; ++count; }
    return count;
}
}

void RAID_Device::Configure_trace_prefill(const std::vector<Host_Components::IO_Flow_Base*>& flows)
{
    if (Host_interface->GetType() != HostInterface_Types::NVME)
        throw std::invalid_argument("Trace initialization currently requires NVMe");
    for (unsigned stream = 0; stream < flows.size(); ++stream) {
        auto flow = dynamic_cast<Host_Components::IO_Flow_Trace_Based*>(flows[stream]);
        if (!flow) throw std::invalid_argument("Trace initialization requires trace-only scenarios");
        if (ssd_configs[0].Address_Mapping != SSD_Components::Flash_Address_Mapping_Type::PAGE_LEVEL)
            throw std::invalid_argument("Trace initialization requires page-level mapping");
        trace_prefill_flows.push_back(flow);
        auto scan = std::make_shared<Prefill_Scan>();
        flow->Initialization_scan_record = [this, scan, stream](uint64_t ordinal, LHA_type address, unsigned count, bool write) {
            Scan_trace_prefill(*scan, stream, ordinal, address, count, write);
        };
        flow->Initialization_scan_finished = [this, scan](uint64_t total, uint64_t executed) {
            trace_prefill_file_requests += total;
            trace_prefill_executable_requests += executed;
            for (const auto& page : scan->First_reads)
                for (const auto& sector : page.second)
                    if (sector.second <= executed)
                        trace_prefill_required[page.first] |= page_status_type(1) << sector.first;
            scan->Written.clear();
            scan->First_reads.clear();
        };
    }
    trace_prefill_enabled = true;
    for (auto ssd : ssds) {
        auto ftl = static_cast<SSD_Components::FTL*>(ssd->Firmware);
        ftl->PHY->ConnectToTransactionServicedSignal([this](SSD_Components::NVM_Transaction_Flash* transaction) {
            auto& counts = Simulator->Is_initializing() ? trace_prefill_nand : trace_measured_nand;
            switch (transaction->Type) {
                case SSD_Components::Transaction_Type::READ: ++counts.Reads; break;
                case SSD_Components::Transaction_Type::WRITE: ++counts.Programs; break;
                case SSD_Components::Transaction_Type::ERASE: ++counts.Erases; break;
                default: break;
            }
        });
    }
    PRINT_MESSAGE("[TRACE_PREFILL] Scan started");
    Simulator->Set_initialization([this]() { Begin_trace_prefill(); }, [this]() { Finish_trace_prefill(); });
}

void RAID_Device::Scan_trace_prefill(Prefill_Scan& scan, stream_id_type stream, uint64_t ordinal,
    LHA_type start, unsigned count, bool write)
{
    if (!count || start > std::numeric_limits<LHA_type>::max() - count)
        throw std::invalid_argument("Invalid trace initialization request range");
    // READ resolution is side-effect free: no redirect or host-write attribution.
    auto parts = raid_controller->Split(start, count, SSD_Components::UserRequestType::READ, stream);
    const LHA_type low = Utils::Logical_Address_Partitioning_Unit::Start_lha_available_to_flow(stream);
    const LHA_type high = Utils::Logical_Address_Partitioning_Unit::End_lha_available_to_flow(stream);
    for (const auto& part : parts) {
        if (part.Disk_id >= ssds.size()) throw std::out_of_range("Trace initialization disk");
        unsigned page_size = ssds[part.Disk_id]->Get_no_of_LHAs_in_an_NVM_write_unit();
        if (!page_size || page_size > 64) throw std::invalid_argument("Trace initialization bitmap width");
        LHA_type address = part.Start_LBA;
        unsigned remaining = part.LBA_count;
        while (remaining) {
            // Match backend NVMe segmentation, including its existing folding rule.
            if (address < low || address > high) {
                if (high <= low) throw std::out_of_range("Trace initialization flow range");
                address = low + address % (high - low);
            }
            const LHA_type internal = address - low;
            unsigned chunk = std::min(remaining, page_size - unsigned(address % page_size));
            const unsigned offset = unsigned(internal % page_size);
            if (offset + chunk > page_size) throw std::logic_error("Unaligned stream initialization page");
            auto ftl = static_cast<SSD_Components::FTL*>(ssds[part.Disk_id]->Firmware);
            const LPA_type lpa = internal / page_size;
            if (lpa >= ftl->Address_Mapping_Unit->Get_logical_pages_count(stream))
                throw std::out_of_range("Trace initialization LPA");
            Prefill_Key key(part.Disk_id, stream, lpa);
            const page_status_type mask = (chunk == 64 ? ~page_status_type(0) : (page_status_type(1) << chunk) - 1) << offset;
            if (write) scan.Written[key] |= mask;
            else {
                page_status_type missing = mask & ~scan.Written[key];
                for (unsigned bit = 0; bit < page_size; ++bit)
                    if ((missing & (page_status_type(1) << bit)) && !scan.First_reads[key].count(bit))
                        scan.First_reads[key][bit] = ordinal;
            }
            address += chunk;
            remaining -= chunk;
        }
    }
}

void RAID_Device::Begin_trace_prefill()
{
    for (const auto& item : trace_prefill_required) {
        const unsigned disk = std::get<0>(item.first);
        const stream_id_type stream = std::get<1>(item.first);
        auto ftl = static_cast<SSD_Components::FTL*>(ssds[disk]->Firmware);
        PPA_type ppa; page_status_type state;
        ftl->Address_Mapping_Unit->Get_data_mapping_info_for_gc(stream, std::get<2>(item.first), ppa, state);
        trace_prefill_sectors += sector_count(item.second);
        page_status_type missing = item.second & ~(ppa == NO_PPA ? page_status_type(0) : state);
        if (missing) trace_prefill_writes.push_back({item.first, missing});
    }
    PRINT_MESSAGE("[TRACE_PREFILL] Total trace requests = " << trace_prefill_file_requests);
    PRINT_MESSAGE("[TRACE_PREFILL] Executable first-pass requests = " << trace_prefill_executable_requests);
    PRINT_MESSAGE("[TRACE_PREFILL] Read-before-write addresses = " << trace_prefill_sectors);
    PRINT_MESSAGE("[TRACE_PREFILL] Unique sectors to initialize = " << trace_prefill_sectors);
    Submit_trace_prefill();
}

void RAID_Device::Submit_trace_prefill()
{
    if (trace_prefill_outstanding || trace_prefill_next == trace_prefill_writes.size()) return;
    const auto& item = trace_prefill_writes[trace_prefill_next++];
    const unsigned disk = std::get<0>(item.Key);
    const stream_id_type stream = std::get<1>(item.Key);
    const LPA_type lpa = std::get<2>(item.Key);
    const unsigned sectors = sector_count(item.Mask);
    auto request = new SSD_Components::User_Request;
    request->Priority_class = IO_Flow_Priority_Class::HIGH;
    request->Type = SSD_Components::UserRequestType::WRITE;
    request->Stream_id = stream;
    request->Start_LBA = lpa * ssds[disk]->Get_no_of_LHAs_in_an_NVM_write_unit();
    request->SizeInSectors = sectors;
    request->Size_in_byte = sectors * SECTOR_SIZE_IN_BYTE;
    request->STAT_InitiationTime = Simulator->Time();
    request->IO_command_info = nullptr;
    request->Data = nullptr;
    request->Is_trace_prefill = true;
    request->Transaction_list.push_back(new SSD_Components::NVM_Transaction_Flash_WR(
        SSD_Components::Transaction_Source_Type::USERIO, stream, request->Size_in_byte, lpa,
        request, request->Priority_class, 0, item.Mask, Simulator->Time()));
    trace_prefill_outstanding = true;
    trace_prefill_written_sectors += sectors;
    // Only occupancy metadata is initialized; SWANS host-write counters stay zero.
    for (unsigned bit = 0; bit < ssds[disk]->Get_no_of_LHAs_in_an_NVM_write_unit(); ++bit) {
        if (!(item.Mask & (page_status_type(1) << bit))) continue;
        const LHA_type local = request->Start_LBA + bit + Utils::Logical_Address_Partitioning_Unit::Start_lha_available_to_flow(stream);
        const LHA_type global = stripe_unit_lba ? ((local / stripe_unit_lba) * ssd_count + disk) * stripe_unit_lba + local % stripe_unit_lba : local;
        raid_controller->Observe_trace_prefill(stream, global);
    }
    auto ftl = static_cast<SSD_Components::FTL*>(ssds[disk]->Firmware);
    ftl->Address_Mapping_Unit->Translate_lpa_to_ppa_and_dispatch(request->Transaction_list);
}

void RAID_Device::Complete_trace_prefill(SSD_Components::User_Request* request)
{
    if (!Simulator->Is_initializing() || !trace_prefill_outstanding || !request->Transaction_list.empty())
        throw std::logic_error("Unexpected trace initialization completion");
    trace_prefill_outstanding = false;
    ++trace_prefill_completed;
    Simulator->Register_sim_event(Simulator->Time() + 1, this, nullptr, 100);
}

void RAID_Device::Finish_trace_prefill()
{
    if (trace_prefill_outstanding || trace_prefill_completed != trace_prefill_writes.size())
        throw std::logic_error("Trace initialization writes did not complete");
    for (const auto& item : trace_prefill_required) {
        auto ftl = static_cast<SSD_Components::FTL*>(ssds[std::get<0>(item.first)]->Firmware);
        PPA_type ppa; page_status_type state;
        ftl->Address_Mapping_Unit->Get_data_mapping_info_for_gc(std::get<1>(item.first), std::get<2>(item.first), ppa, state);
        if (ppa == NO_PPA || (state & item.second) != item.second) ++trace_prefill_mapping_errors;
        else {
            auto address = ftl->Address_Mapping_Unit->Convert_ppa_to_address(ppa);
            auto plane = ftl->BlockManager->Get_plane_bookkeeping_entry(address);
            if (!ftl->BlockManager->Is_page_valid(&plane->Blocks[address.BlockID], address.PageID)
                || ftl->PHY->Get_metadata(address.ChannelID, address.ChipID, address.DieID, address.PlaneID,
                    address.BlockID, address.PageID) != std::get<2>(item.first))
                ++trace_prefill_mapping_errors;
        }
    }
    if (trace_prefill_mapping_errors) throw std::logic_error("Trace initialization mapping/bitmap validation failed");
    for (unsigned disk = 0; disk < ssds.size(); ++disk) {
        auto ssd = ssds[disk];
        auto ftl = static_cast<SSD_Components::FTL*>(ssd->Firmware);
        if (ftl->TSU->Pending_transaction_count() || ftl->Address_Mapping_Unit->Pending_initialization_work()
            || ftl->Address_Mapping_Unit->Get_free_block_pool_statistics().Current_deferred_program_transactions)
            throw std::logic_error("Trace initialization still has queued mapping/NAND work");
        const auto& cfg = ssd_configs[disk].Flash_Parameters;
        uint64_t valid = 0, free_pages = 0, free_blocks = 0;
        for (unsigned ch = 0; ch < ssd->Channel_count; ++ch) for (unsigned chip = 0; chip < ssd->Chip_no_per_channel; ++chip) {
            if (ftl->PHY->GetChipStatus(ftl->PHY->Get_chip(ch, chip)) != SSD_Components::ChipStatus::IDLE)
                throw std::logic_error("Trace initialization NAND is not idle");
            for (unsigned die = 0; die < cfg.Die_No_Per_Chip; ++die) for (unsigned plane = 0; plane < cfg.Plane_No_Per_Die; ++plane) {
                auto p = ftl->BlockManager->Get_plane_bookkeeping_entry(NVM::FlashMemory::Physical_Page_Address(ch, chip, die, plane, 0, 0));
                valid += p->Valid_pages_count; free_pages += p->Free_pages_count; free_blocks += p->Free_block_pool.size();
                if (!p->Ongoing_erase_operations.empty()) throw std::logic_error("Trace initialization erase remains");
                for (unsigned block = 0; block < cfg.Block_No_Per_Plane; ++block)
                    if (p->Blocks[block].Ongoing_user_read_count || p->Blocks[block].Ongoing_user_program_count || p->Blocks[block].Has_ongoing_gc_wl)
                        throw std::logic_error("Trace initialization block operation remains");
            }
        }
        PRINT_MESSAGE("[TRACE_PREFILL] SSD=" << disk << " ValidPages=" << valid << " FreePages=" << free_pages << " FreeBlocks=" << free_blocks << " Pending=0");
    }
    trace_prefill_baseline = Capture_snapshot(Simulator->Time(), true);
    trace_prefill_gc = SSD_Components::Stats::Total_gc_executions;
    trace_prefill_wl = SSD_Components::Stats::Total_wl_executions;
    trace_prefill_map_reads = SSD_Components::Stats::Total_flash_reads_for_mapping;
    trace_prefill_map_writes = SSD_Components::Stats::Total_flash_writes_for_mapping;
    for (auto flow : trace_prefill_flows) flow->Rebase_trace_start(Simulator->Time());
    raid_controller->Rebase_trace_measurement(Simulator->Time());
    next_telemetry_time += Simulator->Time();
    PRINT_MESSAGE("[TRACE_PREFILL] Initialization writes completed = " << trace_prefill_completed);
    PRINT_MESSAGE("[TRACE_PREFILL] Initialization NAND reads/programs/erases = "
        << trace_prefill_nand.Reads << "/" << trace_prefill_nand.Programs << "/" << trace_prefill_nand.Erases);
    PRINT_MESSAGE("[TRACE_PREFILL] Initialization completed at ns=" << Simulator->Time());
    PRINT_MESSAGE("[TRACE_PREFILL] Measurement started");
}

void RAID_Device::Report_trace_prefill(const std::string& name, Utils::XmlWriter& w) const
{
    w.Write_open_tag(name + ".TracePrefill");
    w.Write_attribute_string("Trace_Read_Before_Write_Initialization", "true");
    w.Write_attribute_string("Total_Trace_Requests", std::to_string(trace_prefill_file_requests));
    w.Write_attribute_string("Executable_First_Pass_Requests", std::to_string(trace_prefill_executable_requests));
    w.Write_attribute_string("Read_Before_Write_Sectors", std::to_string(trace_prefill_sectors));
    w.Write_attribute_string("Initialization_Writes", std::to_string(trace_prefill_writes.size()));
    w.Write_attribute_string("Initialization_Writes_Completed", std::to_string(trace_prefill_completed));
    w.Write_attribute_string("Initialization_Write_Sectors", std::to_string(trace_prefill_written_sectors));
    w.Write_attribute_string("Initialization_Host_Requests", "0");
    w.Write_attribute_string("Initialization_Host_Write_Bytes", "0");
    w.Write_attribute_string("Mapping_Errors", std::to_string(trace_prefill_mapping_errors));
    w.Write_attribute_string("Initialization_NAND_Reads_Completed", std::to_string(trace_prefill_nand.Reads));
    w.Write_attribute_string("Initialization_NAND_Programs_Completed", std::to_string(trace_prefill_nand.Programs));
    w.Write_attribute_string("Initialization_NAND_Erases_Completed", std::to_string(trace_prefill_nand.Erases));
    w.Write_attribute_string("Measured_NAND_Reads_Completed", std::to_string(trace_measured_nand.Reads));
    w.Write_attribute_string("Measured_NAND_Programs_Completed", std::to_string(trace_measured_nand.Programs));
    w.Write_attribute_string("Measured_NAND_Erases_Completed", std::to_string(trace_measured_nand.Erases));
    w.Write_attribute_string("Initialization_Pending_Work", "0");
    uint64_t pending = 0;
    for (auto ssd : ssds) {
        auto ftl = static_cast<SSD_Components::FTL*>(ssd->Firmware);
        pending += ftl->TSU->Pending_transaction_count() + ftl->Address_Mapping_Unit->Pending_initialization_work();
        pending += ftl->Address_Mapping_Unit->Get_free_block_pool_statistics().Current_deferred_program_transactions;
        for (unsigned ch = 0; ch < ssd->Channel_count; ++ch)
            for (unsigned chip = 0; chip < ssd->Chip_no_per_channel; ++chip)
                pending += ftl->PHY->GetChipStatus(ftl->PHY->Get_chip(ch, chip)) != SSD_Components::ChipStatus::IDLE;
    }
    w.Write_attribute_string("Final_Pending_Work", std::to_string(pending));
    w.Write_attribute_string("Measurement_Start_ns", std::to_string(trace_prefill_baseline.Time));
    w.Write_attribute_string("Measurement_Duration_ns", std::to_string(Simulator->Measurement_time()));
    w.Write_attribute_string("Initialization_GC", std::to_string(trace_prefill_gc));
    w.Write_attribute_string("Initialization_WL", std::to_string(trace_prefill_wl));
    w.Write_attribute_string("Measured_GC", std::to_string(SSD_Components::Stats::Total_gc_executions - trace_prefill_gc));
    w.Write_attribute_string("Measured_WL", std::to_string(SSD_Components::Stats::Total_wl_executions - trace_prefill_wl));
    w.Write_attribute_string("Initialization_Mapping_Reads", std::to_string(trace_prefill_map_reads));
    w.Write_attribute_string("Initialization_Mapping_Writes", std::to_string(trace_prefill_map_writes));
    w.Write_attribute_string("Measured_Mapping_Reads", std::to_string(SSD_Components::Stats::Total_flash_reads_for_mapping - trace_prefill_map_reads));
    w.Write_attribute_string("Measured_Mapping_Writes", std::to_string(SSD_Components::Stats::Total_flash_writes_for_mapping - trace_prefill_map_writes));
    for (unsigned disk = 0; disk < ssds.size(); ++disk) {
        const auto& b = trace_prefill_baseline.SSDs[disk];
        w.Write_open_tag(name + ".TracePrefill.SSD");
        w.Write_attribute_string("SSD_ID", std::to_string(disk));
        w.Write_attribute_string("Initialization_NAND_Programs", std::to_string(b.Programs));
        w.Write_attribute_string("Initialization_NAND_Erases", std::to_string(b.Erases));
        w.Write_attribute_string("Initialization_NAND_Programmed_Bytes", std::to_string(b.Programmed_bytes));
        w.Write_attribute_string("Initialization_Valid_Pages", std::to_string(b.Valid_pages));
        w.Write_attribute_string("Initialization_Free_Pages", std::to_string(b.Free_pages));
        w.Write_attribute_string("Initialization_Free_Blocks", std::to_string(b.Free_blocks));
        w.Write_attribute_string("Initialization_Bad_Blocks", std::to_string(b.Bad_blocks));
        w.Write_attribute_string("Lifetime_Wear_State_Preserved", "true");
        w.Write_close_tag();
    }
    w.Write_close_tag();
}
