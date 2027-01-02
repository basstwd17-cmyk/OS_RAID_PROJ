// Device state files: save the NAND, mapping and SWANS zone state that a run leaves
// behind, and start another run from it at simulation time zero.
//
// Kept:  mapping tables, page contents (LPA), block/plane bookkeeping, free-block order,
//        write frontiers, erase counts, bad blocks, zone placement/valid data/popularity
//        and the cumulative writes used by the WRITE_BYTES wear metric.
// Reset: clock, queues, SWANS policy epoch, and every I/O, NAND, GC and migration statistic.
#include "RAID_Device.h"
#include "../nvm_chip/flash_memory/Flash_Chip.h"
#include "../ssd/Address_Mapping_Unit_Page_Level.h"
#include "../ssd/Device_Lifecycle_Monitor.h"
#include "../ssd/FTL.h"
#include "../ssd/GC_and_WL_Unit_Base.h"
#include "../ssd/NVM_PHY_ONFI.h"
#include "../utils/State_Archive.h"
#include "../utils/XMLWriter.h"
#include <algorithm>
#include <cstdio>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <sstream>

using Utils::State_Archive;

namespace NVM
{
	namespace FlashMemory
	{
		void Flash_Chip::Archive_state(State_Archive& archive)
		{
			for (unsigned int d = 0; d < die_no; ++d)
				for (unsigned int p = 0; p < plane_no_in_die; ++p)
					for (unsigned int b = 0; b < block_no_in_plane; ++b) {
						Block* block = Dies[d]->Planes[p]->Blocks[b];
						archive.Value(block->Completed_program_count);
						for (unsigned int page = 0; page < page_no_per_block; ++page)
							archive.Value(block->Pages[page].Metadata.LPA);
					}
		}
	}
}

namespace SSD_Components
{
	void Flash_Block_Manager_Base::Archive_state(State_Archive& archive)
	{
		const bool loading = archive.Loading();
		if (loading) total_erase_count = 0;
		for (unsigned int c = 0; c < channel_count; ++c) for (unsigned int w = 0; w < chip_no_per_channel; ++w)
			for (unsigned int d = 0; d < die_no_per_chip; ++d) for (unsigned int p = 0; p < plane_no_per_die; ++p) {
				PlaneBookKeepingType& plane = plane_manager[c][w][d][p];
				archive.Value(plane.Total_pages_count);
				archive.Value(plane.Free_pages_count);
				archive.Value(plane.Valid_pages_count);
				archive.Value(plane.Invalid_pages_count);
				for (unsigned int b = 0; b < block_no_per_plane; ++b) {
					Block_Pool_Slot_Type& block = plane.Blocks[b];
					block.Current_page_write_index = static_cast<flash_page_ID_type>(
						archive.Bounded(block.Current_page_write_index, pages_no_per_block));
					archive.Value(block.Invalid_page_count);
					archive.Value(block.Erase_count);
					if (loading) total_erase_count += block.Erase_count;
					for (unsigned int i = 0; i < Block_Pool_Slot_Type::Page_vector_size; ++i)
						archive.Value(block.Invalid_page_bitmap[i]);
					archive.Value(block.Stream_id);
					archive.Value(block.Holds_mapping_data);
					archive.Value(block.Hot_block);
					archive.Value(block.Is_bad);
				}

				// Blocks with equal keys are allocated in insertion order, which is kept.
				const uint64_t pool_size = archive.Bounded(plane.Free_block_pool.size(), block_no_per_plane);
				std::vector<std::pair<unsigned int, flash_block_ID_type>> pool;
				if (!loading)
					for (const auto& entry : plane.Free_block_pool) pool.emplace_back(entry.first, entry.second->BlockID);
				pool.resize(static_cast<size_t>(pool_size));
				for (auto& entry : pool) {
					archive.Value(entry.first);
					entry.second = static_cast<flash_block_ID_type>(archive.Bounded(entry.second, block_no_per_plane - 1));
				}
				if (loading) {
					plane.Free_block_pool.clear();
					for (const auto& entry : pool) plane.Free_block_pool.emplace(entry.first, &plane.Blocks[entry.second]);
				}

				for (unsigned int stream = 0; stream < total_concurrent_streams_no; ++stream)
					for (Block_Pool_Slot_Type** frontier : { plane.Data_wf, plane.GC_wf, plane.Translation_wf })
						frontier[stream] = &plane.Blocks[archive.Bounded(frontier[stream]->BlockID, block_no_per_plane - 1)];

				std::queue<flash_block_ID_type> history;
				uint64_t history_size = plane.Block_usage_history.size();
				archive.Value(history_size);
				for (uint64_t i = 0; i < history_size; ++i) {
					flash_block_ID_type id = 0;
					if (!loading) { id = plane.Block_usage_history.front(); plane.Block_usage_history.pop(); }
					history.push(static_cast<flash_block_ID_type>(archive.Bounded(id, block_no_per_plane - 1)));
				}
				plane.Block_usage_history.swap(history);

				plane.Last_greedy_victim_block = static_cast<flash_block_ID_type>(
					archive.Bounded(plane.Last_greedy_victim_block, block_no_per_plane - 1));
				archive.Value(plane.Has_last_greedy_victim);
				// The thresholds follow this run's configuration, not the saved run's.
				if (loading)
					gc_and_wl_unit->Update_gc_thresholds_for_plane(NVM::FlashMemory::Physical_Page_Address(c, w, d, p, 0, 0));
			}

		bad_block_count = archive.Bounded(bad_block_count, total_block_count);
		bad_block_pool.resize(static_cast<size_t>(archive.Bounded(bad_block_pool.size(), total_block_count)));
		for (auto& record : bad_block_pool) {
			archive.Value(record.Address.ChannelID);
			archive.Value(record.Address.ChipID);
			archive.Value(record.Address.DieID);
			archive.Value(record.Address.PlaneID);
			archive.Value(record.Address.BlockID);
			archive.Value(record.Erase_count);
			if (loading) record.Retirement_time = 0; // already bad when this run starts
		}
		if (loading) Invalidate_wear_snapshot();
	}

	void Cached_Mapping_Table::Archive_state(State_Archive& archive)
	{
		// Least recently used first, so that loading can push each entry to the front.
		std::vector<std::pair<LPA_type, CMTSlotType>> slots;
		if (!archive.Loading())
			for (auto it = lruList.rbegin(); it != lruList.rend(); ++it) {
				if (it->second->Status != CMTEntryStatus::VALID) archive.Fail("a mapping entry is still being read");
				slots.emplace_back(it->first, *it->second);
			}
		slots.resize(static_cast<size_t>(archive.Bounded(slots.size(), capacity)));
		for (auto& slot : slots) {
			archive.Value(slot.first);
			archive.Value(slot.second.PPA);
			archive.Value(slot.second.WrittenStateBitmap);
			archive.Value(slot.second.Dirty);
			archive.Value(slot.second.Stream_id);
			if (archive.Loading()) {
				CMTSlotType* entry = new CMTSlotType(slot.second);
				entry->Status = CMTEntryStatus::VALID;
				lruList.push_front(std::make_pair(slot.first, entry));
				entry->listPtr = lruList.begin();
				addressMap[slot.first] = entry;
			}
		}
	}

	void Address_Mapping_Unit_Page_Level::Archive_state(State_Archive& archive)
	{
		for (unsigned int stream = 0; stream < no_of_input_streams; ++stream) {
			AddressMappingDomain* domain = domains[stream];
			for (LPA_type lpa = 0; lpa < domain->Total_logical_pages_no; ++lpa) {
				GMTEntryType& entry = domain->GlobalMappingTable[lpa];
				archive.Value(entry.PPA);
				archive.Value(entry.WrittenStateBitmap);
				if (archive.Loading()) entry.TimeStamp = 0;
			}
			for (MVPN_type mvpn = 0; mvpn < domain->Total_translation_pages_no; ++mvpn) {
				archive.Value(domain->GlobalTranslationDirectory[mvpn].MPPN);
				if (archive.Loading()) domain->GlobalTranslationDirectory[mvpn].TimeStamp = 0;
			}
			if (ideal_mapping_table) continue;
			for (LPA_type lpa = 0; lpa < domain->Total_logical_pages_no; ++lpa) {
				archive.Value(domain->Mapping_versions[lpa]);
				archive.Value(domain->Committed_versions[lpa]);
			}
			if (domain->Owns_CMT || stream == 0) domain->CMT->Archive_state(archive);
		}
		// The saved state already holds the translation pages that are written at startup.
		if (archive.Loading()) mapping_table_stored_on_flash = true;
	}

	void Address_Mapping_Unit_Page_Level::Check_state_consistency() const
	{
		const uint64_t pages_per_plane = uint64_t(block_no_per_plane) * pages_no_per_block;
		const uint64_t physical_pages = pages_per_plane * plane_no_per_die * die_no_per_chip * chip_no_per_channel * channel_count;
		auto* self = const_cast<Address_Mapping_Unit_Page_Level*>(this); // address conversion is not const-qualified
		uint64_t mapped = 0, valid = 0;
		auto check = [&](PPA_type ppa, LPA_type owner, bool translation) {
			if (ppa >= physical_pages) throw std::runtime_error("Inconsistent device state: physical page out of range");
			const auto address = self->Convert_ppa_to_address(ppa);
			auto& block = block_manager->Get_plane_bookkeeping_entry(address)->Blocks[address.BlockID];
			if (address.PageID >= block.Current_page_write_index || block.Is_bad || block.Holds_mapping_data != translation
				|| !block_manager->Is_page_valid(&block, address.PageID)
				|| flash_controller->Get_metadata(address.ChannelID, address.ChipID, address.DieID, address.PlaneID,
					address.BlockID, address.PageID) != owner)
				throw std::runtime_error("Inconsistent device state: logical page " + std::to_string(owner)
					+ " does not match its physical page");
			++mapped;
		};
		for (unsigned int stream = 0; stream < no_of_input_streams; ++stream) {
			const AddressMappingDomain* domain = domains[stream];
			for (LPA_type lpa = 0; lpa < domain->Total_logical_pages_no; ++lpa) {
				PPA_type ppa = domain->GlobalMappingTable[lpa].PPA;
				if (!ideal_mapping_table) {
					const auto cached = domain->CMT->addressMap.find(LPN_TO_UNIQUE_KEY(stream, lpa));
					if (cached != domain->CMT->addressMap.end()) ppa = cached->second->PPA;
				}
				if (ppa != NO_PPA) check(ppa, lpa, false);
			}
			for (MVPN_type mvpn = 0; mvpn < domain->Total_translation_pages_no; ++mvpn)
				if (domain->GlobalTranslationDirectory[mvpn].MPPN != NO_MPPN)
					check(domain->GlobalTranslationDirectory[mvpn].MPPN, mvpn, true);
		}
		for (unsigned int c = 0; c < channel_count; ++c) for (unsigned int w = 0; w < chip_no_per_channel; ++w)
			for (unsigned int d = 0; d < die_no_per_chip; ++d) for (unsigned int p = 0; p < plane_no_per_die; ++p) {
				const auto* plane = block_manager->Get_plane_bookkeeping_entry(NVM::FlashMemory::Physical_Page_Address(c, w, d, p, 0, 0));
				if (plane->Total_pages_count != plane->Free_pages_count + plane->Valid_pages_count + plane->Invalid_pages_count)
					throw std::runtime_error("Inconsistent device state: plane page counts");
				for (const auto& entry : plane->Free_block_pool)
					if (entry.second->Is_bad || entry.second->Current_page_write_index)
						throw std::runtime_error("Inconsistent device state: a used block is in the free pool");
				valid += plane->Valid_pages_count;
			}
		if (valid != mapped)
			throw std::runtime_error("Inconsistent device state: " + std::to_string(valid) + " valid pages but "
				+ std::to_string(mapped) + " mapped pages");
	}
}

namespace RAID_Policy
{
	void ZoneDirectory::Archive_state(State_Archive& archive)
	{
		for (ZoneEntry& zone : zones) {
			zone.Physical_ssd = archive.Bounded(zone.Physical_ssd, ssd_count - 1);
			zone.Physical_zone = archive.Bounded(zone.Physical_zone, zone_count / ssd_count - 1);
			archive.Value(zone.Number_of_writes);
			archive.Value(zone.Written_sectors);
			archive.Value(zone.Epoch_write_sectors);
			archive.Real(zone.Popularity);
			archive.Value(zone.Empty);
			archive.Value(zone.Reserve);
			for (auto* bitmaps : { &zone.Valid_sectors_by_stream, &zone.Written_blocks_by_stream }) {
				std::vector<stream_id_type> streams;
				for (const auto& entry : *bitmaps) streams.push_back(entry.first);
				streams.resize(static_cast<size_t>(archive.Bounded(streams.size(), NO_STREAM)));
				for (stream_id_type stream : streams) {
					archive.Value(stream);
					archive.Bits((*bitmaps)[stream], zone_size_lba);
				}
			}
		}
		if (archive.Loading()) {
			popularity_epoch = 0;
			if (Duplicate_physical_location_count()) archive.Fail("two zones share one physical location");
		}
	}

	bool ZoneDirectory::Has_home_placement() const
	{
		for (uint64_t zone = 0; zone < zones.size(); ++zone)
			if (zones[zone].Physical_ssd != zone % ssd_count || zones[zone].Physical_zone != zone / ssd_count) return false;
		return true;
	}

	void WearLevelingPolicy::Archive_state(State_Archive& archive)
	{
		for (uint64_t& bytes : actual_write_bytes) archive.Value(bytes);
	}
}

bool RAID_Controller::Is_quiescent() const
{
	return inflight.empty() && subrequest_metadata_by_id.empty() && blocked_user_requests.empty()
		&& !migration_executor.Has_inflight() && !migration_executor.Has_active_copy() && !migration_executor.Buffered_count()
		&& !zone_directory.Migrating_zone_count() && !(Host_has_pending_io && Host_has_pending_io());
}

void RAID_Controller::Archive_state(State_Archive& archive)
{
	zone_directory.Archive_state(archive);
	wear_leveling_policy.Archive_state(archive);
	if (archive.Loading() && wear_metric_provider) wear_leveling_policy.Update_wear(wear_metric_provider());
}

namespace
{
	const char* const FORMAT = "MQSIM_DEVICE_STATE_1";

	void Archive_properties(State_Archive& archive, std::vector<std::pair<std::string, std::string>>& properties)
	{
		properties.resize(static_cast<size_t>(archive.Bounded(properties.size(), 256)));
		for (auto& property : properties) { archive.Text(property.first); archive.Text(property.second); }
	}

	const std::string* Find(const std::vector<std::pair<std::string, std::string>>& properties, const std::string& name)
	{
		for (const auto& property : properties) if (property.first == name) return &property.second;
		return nullptr;
	}

	std::string Escape_XML(const std::string& value)
	{
		std::string result;
		for (char c : value) {
			if (c == '&') result += "&amp;";
			else if (c == '<') result += "&lt;";
			else if (c == '>') result += "&gt;";
			else result += c;
		}
		return result;
	}

	std::string Hex(uint64_t value)
	{
		std::ostringstream text;
		text << std::hex << std::setw(16) << std::setfill('0') << value;
		return text.str();
	}

	SSD_Components::Address_Mapping_Unit_Page_Level* Page_mapping(SSD_Device* ssd)
	{
		return static_cast<SSD_Components::Address_Mapping_Unit_Page_Level*>(
			static_cast<SSD_Components::FTL*>(ssd->Firmware)->Address_Mapping_Unit);
	}
}

// Everything that decides where data is placed or how blocks are counted must match.
// Timing, GC thresholds, EOL conditions and SWANS policies may differ between the runs.
RAID_Device::State_Properties RAID_Device::State_layout(const std::vector<IO_Flow_Parameter_Set*>& flows) const
{
	const Device_Parameter_Set& cfg = ssd_configs.front();
	const Flash_Parameter_Set& flash = cfg.Flash_Parameters;
	State_Properties layout;
	auto add = [&layout](const std::string& name, uint64_t value) { layout.emplace_back(name, std::to_string(value)); };
	std::ostringstream ratio;
	ratio << std::setprecision(17) << cfg.Overprovisioning_Ratio;
	add("SSD_Count", ssd_count);
	add("Stripe_Unit_LBA", stripe_unit_lba);
	add("Flash_Channel_Count", cfg.Flash_Channel_Count);
	add("Chip_No_Per_Channel", cfg.Chip_No_Per_Channel);
	add("Die_No_Per_Chip", flash.Die_No_Per_Chip);
	add("Plane_No_Per_Die", flash.Plane_No_Per_Die);
	add("Block_No_Per_Plane", flash.Block_No_Per_Plane);
	add("Page_No_Per_Block", flash.Page_No_Per_Block);
	add("Page_Capacity", flash.Page_Capacity);
	layout.emplace_back("Overprovisioning_Ratio", ratio.str());
	add("Block_PE_Cycles_Limit", flash.Block_PE_Cycles_Limit);
	add("Bad_Block_Retirement_Enabled", cfg.Bad_Block_Retirement_Enabled);
	add("Dynamic_Wearleveling_Enabled", cfg.Dynamic_Wearleveling_Enabled);
	add("Plane_Allocation_Scheme", static_cast<uint64_t>(cfg.Plane_Allocation_Scheme));
	add("Ideal_Mapping_Table", cfg.Ideal_Mapping_Table);
	if (!cfg.Ideal_Mapping_Table) {
		add("CMT_Capacity", cfg.CMT_Capacity);
		add("CMT_Sharing_Mode", static_cast<uint64_t>(cfg.CMT_Sharing_Mode));
	}
	add("IO_Flow_Count", flows.size());
	for (size_t i = 0; i < flows.size(); ++i) {
		const IO_Flow_Parameter_Set* flow = flows[i];
		std::ostringstream ids;
		auto list = [&ids](const char* name, const uint32_t* values, int count) {
			ids << name;
			for (int n = 0; n < count; ++n) ids << (n ? "," : "=") << values[n];
		};
		list("channels", flow->Channel_IDs, flow->Channel_No);
		list(" chips", flow->Chip_IDs, flow->Chip_No);
		list(" dies", flow->Die_IDs, flow->Die_No);
		list(" planes", flow->Plane_IDs, flow->Plane_No);
		layout.emplace_back("IO_Flow_" + std::to_string(i) + "_Resources", ids.str());
	}
	if (cfg.SWANS_Enabled) {
		add("SWANS_Zone_Size_LBA", cfg.SWANS_Zone_Size_LBA);
		add("SWANS_Zone_Stripe_Multiplier", cfg.Zone_Stripe_Multiplier);
		add("SWANS_Reserve_Zone", cfg.SWANS_Reserve_Zone_Enabled);
		layout.emplace_back("SWANS_Zone_Popularity_Mode", raid_controller->Zone_popularity_mode());
	}
	return layout;
}

void RAID_Device::Archive_devices(State_Archive& archive)
{
	for (SSD_Device* ssd : ssds) {
		auto ftl = static_cast<SSD_Components::FTL*>(ssd->Firmware);
		archive.Section(ssd->ID());
		ftl->BlockManager->Archive_state(archive);
		Page_mapping(ssd)->Archive_state(archive);
		for (unsigned int c = 0; c < ssd->Channel_count; ++c)
			for (unsigned int w = 0; w < ssd->Chip_no_per_channel; ++w)
				ftl->PHY->Get_chip(c, w)->Archive_state(archive);
		Page_mapping(ssd)->Check_state_consistency();
	}
}

void RAID_Device::Check_final_state_request(const std::vector<IO_Flow_Parameter_Set*>& flows) const
{
	// Fail before a long run rather than after it.
	const std::string& path = ssd_configs.front().Final_Device_State_File;
	if (ssd_configs.front().Address_Mapping != SSD_Components::Flash_Address_Mapping_Type::PAGE_LEVEL)
		throw std::invalid_argument("Final_Device_State_File requires PAGE_LEVEL address mapping");
	for (const auto* flow : flows)
		if (flow->Device_Level_Data_Caching_Mode != SSD_Components::Caching_Mode::TURNED_OFF)
			throw std::invalid_argument("Final_Device_State_File requires Device_Level_Data_Caching_Mode=TURNED_OFF; cached data is not saved");
	if (std::ifstream(path)) throw std::invalid_argument("Final_Device_State_File already exists: " + path);
	State_Archive(path + ".partial", false);
	std::remove((path + ".partial").c_str());
}

void RAID_Device::Save_final_state(const std::vector<IO_Flow_Parameter_Set*>& flows)
{
	const std::string& path = ssd_configs.front().Final_Device_State_File;
	if (SSD_Components::Device_Lifecycle_Monitor::Has_reached_end_of_life())
		throw std::runtime_error("Final_Device_State_File was not written: the run stopped at end of life with I/O in flight");
	bool idle = raid_controller->Is_quiescent();
	for (SSD_Device* ssd : ssds) {
		auto ftl = static_cast<SSD_Components::FTL*>(ssd->Firmware);
		idle = idle && !ftl->TSU->Pending_transaction_count() && !ftl->BlockManager->Has_pending_flash_operations()
			&& !ftl->Address_Mapping_Unit->Pending_initialization_work()
			&& !ftl->Address_Mapping_Unit->Get_free_block_pool_statistics().Current_deferred_program_transactions;
	}
	if (!idle) throw std::runtime_error("Final_Device_State_File was not written: I/O, GC or a migration is unfinished");

	const auto observation = raid_controller->Get_observation();
	State_Properties layout = State_layout(flows);
	State_Properties info;
	info.emplace_back("Saved_Run_Time_ns", std::to_string(Simulator->Time()));
	info.emplace_back("Saved_Run_Host_Requests", std::to_string(observation.Completed_requests));
	info.emplace_back("Saved_Run_Host_Write_Bytes", std::to_string(observation.Completed_write_bytes));
	info.emplace_back("Saved_Run_Migrations", std::to_string(observation.Migrations));
	info.emplace_back("Home_Zone_Placement", raid_controller->Has_home_zone_placement() ? "1" : "0");
	for (size_t i = 0; i < flows.size(); ++i)
		if (flows[i]->Type == Flow_Type::TRACE) {
			const auto* trace = static_cast<const IO_Flow_Parameter_Set_Trace_Based*>(flows[i]);
			info.emplace_back("Saved_Run_Workload_" + std::to_string(i),
				trace->Trace_Directory.empty() ? trace->File_Path : trace->Trace_Directory);
		}

	const std::string partial = path + ".partial";
	uint64_t checksum = 0;
	try {
		State_Archive archive(partial, false);
		archive.Section(FORMAT);
		Archive_properties(archive, layout);
		Archive_properties(archive, info);
		archive.Close_part();
		Archive_devices(archive);
		if (ssd_configs.front().SWANS_Enabled) raid_controller->Archive_state(archive);
		checksum = archive.Close_part();
		archive.Finish();
		if (std::rename(partial.c_str(), path.c_str())) archive.Fail("cannot rename the finished file to " + path);
	} catch (...) {
		std::remove(partial.c_str());
		throw;
	}
	std::cout << "[DEVICE_STATE] Saved " << path << " Checksum=" << Hex(checksum) << std::endl;
}

void RAID_Device::Load_initial_state(const std::vector<IO_Flow_Parameter_Set*>& flows)
{
	const Device_Parameter_Set& cfg = ssd_configs.front();
	const std::string& path = cfg.Initial_Device_State_File;
	if (Simulator->Has_started()) throw std::logic_error("The device state must be loaded before simulation starts");
	if (cfg.Enabled_Preconditioning || cfg.Trace_Read_Initialization_Enabled || trace_prefill_enabled)
		throw std::invalid_argument("Initial_Device_State_File replaces Enabled_Preconditioning, Trace_Read_Initialization_Enabled "
			"and Trace_Read_Before_Write_Initialization; set all three to false");
	if (cfg.Address_Mapping != SSD_Components::Flash_Address_Mapping_Type::PAGE_LEVEL)
		throw std::invalid_argument("Initial_Device_State_File requires PAGE_LEVEL address mapping");

	State_Archive archive(path, true);
	archive.Section(FORMAT);
	State_Properties saved;
	Archive_properties(archive, saved);
	Archive_properties(archive, initial_state_info);
	archive.Close_part();
	for (const auto& property : State_layout(flows)) {
		const std::string* value = Find(saved, property.first);
		if (!value || *value != property.second)
			archive.Fail(property.first + " differs: saved " + (value ? *value : "none") + ", configured " + property.second);
	}

	Archive_devices(archive);
	if (cfg.SWANS_Enabled) {
		raid_controller->Archive_state(archive);
	} else {
		// Plain RAID0 can use a SWANS state only while every zone is still in its RAID0 place.
		const std::string* home = Find(initial_state_info, "Home_Zone_Placement");
		if (!home || *home != "1") archive.Fail("zones were migrated; SWANS_Enabled=false cannot address them");
		archive.Skip_to_checksum();
	}
	initial_state_info.emplace_back("Checksum", Hex(archive.Close_part()));
	archive.Finish();
	for (SSD_Device* ssd : ssds)
		if (static_cast<SSD_Components::FTL*>(ssd->Firmware)->BlockManager->Meets_end_of_life_condition())
			archive.Fail(ssd->ID() + " already meets the configured end-of-life condition");

	initial_state_loaded = true;
	initial_state_snapshot = Capture_snapshot(0, true);
	if (telemetry_enabled) Emit_snapshot("initial", 0, initial_state_snapshot);
	std::cout << "[DEVICE_STATE] Loaded " << path << " Checksum=" << initial_state_info.back().second
		<< "; the workload starts at time 0" << std::endl;
}

void RAID_Device::Report_initial_state(const std::string& name, Utils::XmlWriter& writer) const
{
	const std::string tag = name + ".InitialDeviceState";
	writer.Write_open_tag(tag);
	writer.Write_attribute_string("File", Escape_XML(ssd_configs.front().Initial_Device_State_File));
	for (const auto& property : initial_state_info) writer.Write_attribute_string(property.first, Escape_XML(property.second));
	writer.Write_attribute_string("Semantics", "MAPPING_WEAR_AND_ZONES_KEPT_TIME_AND_IO_STATISTICS_FROM_ZERO");
	Write_snapshot_XML(tag + ".Snapshot", initial_state_snapshot, writer);
	writer.Write_close_tag();
}
