#include "RAID_Controller.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <map>
#include <numeric>
#include <sstream>
#include "../sim/Sim_Defs.h"
#include "../utils/XMLWriter.h"
#include "SSD_Device.h"
#include "../ssd/Device_Lifecycle_Monitor.h"
#include "../ssd/FTL.h"

static const bool ENABLE_RAID_DEBUG_LOG = false;
static const bool ENABLE_RAID_WARN_LOG = true;
static const bool ENABLE_SWANS_TRACE_LOG = false;
static const int SWANS_EVENT_TYPE = 1;

namespace {
	double to_us(sim_time_type time_in_ns)
	{
		return (double)time_in_ns / (double)SIM_TIME_TO_MICROSECONDS_COEFF;
	}

	double avg_or_zero(uint64_t count, double sum)
	{
		return count == 0 ? 0.0 : sum / (double)count;
	}

	sim_time_type min_or_zero(sim_time_type min_val)
	{
		return min_val == std::numeric_limits<sim_time_type>::max() ? 0 : min_val;
	}

	sim_time_type request_start_time(const SSD_Components::User_Request* request, sim_time_type fallback)
	{
		if (request == nullptr || request->STAT_InitiationTime > fallback) {
			return fallback;
		}
		return request->STAT_InitiationTime;
	}

	std::string swans_state_to_string(RAID_Policy::PolicyState state)
	{
		switch (state) {
			case RAID_Policy::PolicyState::NORMAL:
				return "NORMAL";
			case RAID_Policy::PolicyState::REDIRECT:
				return "REDIRECT";
			case RAID_Policy::PolicyState::MIGRATION:
				return "MIGRATION";
			default:
				return "UNKNOWN";
		}
	}

	void swans_trace(const std::string& message)
	{
		if (!ENABLE_SWANS_TRACE_LOG) {
			return;
		}
		std::cerr << "[SWANS][TRACE] " << message << std::endl;
	}
}

RAID_Controller::RAID_Controller(const sim_object_id_type& id,
	SSD_Components::Host_Interface_Base* host_interface,
	unsigned int stream_count,
	unsigned int ssd_count,
	unsigned int stripe_unit_lba,
	unsigned int zone_block_lba,
	bool swans_enabled,
	unsigned int swans_zone_size_lba,
	unsigned int zone_stripe_multiplier,
	sim_time_type swans_epoch_default,
	sim_time_type swans_epoch_placement,
	sim_time_type swans_epoch_migration,
	double swans_th_precautionary_write_count,
	double swans_th_critical_write_count,
	unsigned int swans_max_concurrent_migrations,
	unsigned int swans_migration_buffer_limit,
	uint64_t swans_balance_unit_bytes,
	LHA_type total_logical_lha_count, bool reserve_zone, LHA_type backend_lha_count)
	: SSD_Components::Data_Cache_Manager_Base(id, host_interface, nullptr, 1, 1, 1, 0, 0, 0, nullptr,
			SSD_Components::Cache_Sharing_Mode::SHARED, stream_count),
	  ssd_count(ssd_count),
	  stripe_unit_lba(stripe_unit_lba),
	  swans_zone_size_lba(swans_zone_size_lba),
	  swans_balance_unit_bytes(swans_balance_unit_bytes == 0 ? 1024ULL * 1024ULL : swans_balance_unit_bytes),
	  swans_enabled(swans_enabled),
	  swans_epoch_default(swans_epoch_default == 0 ? 1 : swans_epoch_default),
	  swans_epoch_placement(swans_epoch_placement == 0 ? (swans_epoch_default == 0 ? 1 : swans_epoch_default) : swans_epoch_placement),
	  swans_epoch_migration(swans_epoch_migration == 0 ? (swans_epoch_default == 0 ? 1 : swans_epoch_default) : swans_epoch_migration),
	  swans_poll_interval((sim_time_type)1),
	  next_policy_evaluation_time(swans_epoch_default == 0 ? 1 : swans_epoch_default),
	  swans_scheduled_event(nullptr),
	  swans_scheduled_event_time(0),
	  swans_policy_state(RAID_Policy::PolicyState::NORMAL),
	  migration_executor(swans_migration_buffer_limit)
{
	per_ssd_stats.resize(ssd_count);
	wear_leveling_policy.Initialize(ssd_count, swans_th_precautionary_write_count, swans_th_critical_write_count,
		swans_max_concurrent_migrations, this->swans_balance_unit_bytes);
	migration_executor.Task_finished = [this](uint64_t hot_zone, bool aborted) {
		for (auto& record : swans_migration_history) {
			if (record.Hot_zone == hot_zone && record.Status == "ACTIVE") {
				record.End_time = Simulator->Time();
				record.Status = aborted ? "ABORTED_EOL" : "COMPLETED";
				if (Observation_event) Observation_event(aborted ? "migration_abort" : "migration_end", record.Sequence);
				break;
			}
		}
	};
    migration_executor.Task_progress = [this](uint64_t zone, const std::string& phase, uint64_t reads, uint64_t writes, uint64_t discards) {
        for (auto& record : swans_migration_history) {
            if (record.Hot_zone != zone || record.Status != "ACTIVE") continue;
            record.Completed_copy_read_sectors += reads;
            record.Completed_copy_write_sectors += writes;
            record.Discarded_range_sectors += discards;
            if (Progress_event) Progress_event(record.Sequence, phase, record.Completed_copy_read_sectors, record.Completed_copy_write_sectors, record.Discarded_range_sectors);
            break;
        }
    };
    migration_executor.Lazy_forced = [this](uint64_t hot_zone, const std::string& reason) {
		for (auto& record : swans_migration_history) {
			if (record.Hot_zone == hot_zone && record.Status == "ACTIVE") {
				record.Force_reason = reason;
				record.Force_time = Simulator->Time();
				if (Observation_event) Observation_event("migration_force", record.Sequence);
				break;
			}
		}
	};
	Set_complete_callback([this](SSD_Components::User_Request* request) {
		if (request->Transaction_list.size() != 0) {
			std::cerr << "[RAID] WARN: Completing request with non-empty Transaction_list! ID=" << request->ID
				<< " Transactions=" << request->Transaction_list.size() << std::endl;
		}
		this->broadcast_user_request_serviced_signal(request);
	});

	if (this->swans_enabled) {
		uint64_t zone_size_lba = this->swans_zone_size_lba;
		if (zone_size_lba == 0) {
			const unsigned int stripes_per_zone = zone_stripe_multiplier == 0 ? 1 : zone_stripe_multiplier;
			zone_size_lba = static_cast<uint64_t>(stripe_unit_lba) * static_cast<uint64_t>(stripes_per_zone);
		}
		try {
			zone_directory.Initialize(ssd_count, stripe_unit_lba, zone_size_lba, zone_block_lba,
				total_logical_lha_count, reserve_zone, backend_lha_count);
			this->swans_zone_size_lba = zone_directory.Zone_size_lba();
			swans_poll_interval = std::max((sim_time_type)1, this->swans_epoch_default / (sim_time_type)20);
			next_policy_evaluation_time = this->swans_epoch_default;
			Schedule_swans_event(next_policy_evaluation_time, false);
		} catch (const std::exception& ex) {
			throw std::invalid_argument(std::string("SWANS initialization failed: ") + ex.what());
		}
	}
}

void RAID_Controller::Register_trace_initial_sector(stream_id_type stream, LHA_type host_lba)
{
    if(!swans_enabled)return;
    RAID_Policy::ZoneResolveResult result;
    zone_directory.Resolve(host_lba,result);
    zone_directory.Observe_data(stream,result.Zone_id,result.Zone_lba_offset,1);
}

void RAID_Controller::Register_preconditioned_data(unsigned int sectors_per_page)
{
	// Called once before host I/O, while the directory still has its initial placement.
	const uint64_t zone_size = zone_directory.Zone_size_lba();
	const uint64_t visible = zone_directory.User_zone_count() / ssd_count * zone_size;
	for (unsigned int disk = 0; disk < backend_ssds.size(); ++disk) {
		auto ftl = static_cast<SSD_Components::FTL*>(backend_ssds[disk]->Firmware);
		auto mapping = ftl->Address_Mapping_Unit;
		for (stream_id_type stream = 0; stream < mapping->Get_no_of_input_streams(); ++stream) {
			for (LPA_type page = 0; page < mapping->Get_logical_pages_count(stream); ++page) {
				PPA_type ppa; page_status_type state;
				mapping->Get_data_mapping_info_for_gc(stream, page, ppa, state);
				if (ppa == NO_PPA || !state) continue;
				const LHA_type lba = page * sectors_per_page;
				if (lba >= visible) {
					backend_ssds[disk]->Discard_logical_range(stream, lba, sectors_per_page);
					continue;
				}
				for (unsigned int sector = 0; sector < sectors_per_page; ++sector) {
					if (state & (static_cast<page_status_type>(1) << sector)) {
						const LHA_type local = lba + sector;
						zone_directory.Observe_data(stream, local / zone_size * ssd_count + disk, local % zone_size, 1);
						preconditioned_valid_sectors++;
					}
				}
			}
		}
	}
}

void RAID_Controller::Set_backend_ssds(const std::vector<SSD_Device*>& ssds)
{
	backend_ssds = ssds;
	Set_wear_metric_provider("BAD_BLOCK_COUNT", [this]() {
		RAID_Policy::WearSnapshot snapshot;
		for (auto ssd : backend_ssds) {
			if (ssd == nullptr || ssd->Firmware == nullptr) return RAID_Policy::WearSnapshot();
			auto manager = static_cast<SSD_Components::FTL*>(ssd->Firmware)->BlockManager;
			if (manager == nullptr || !manager->Is_bad_block_retirement_enabled())
				return RAID_Policy::WearSnapshot();
			snapshot.Values.push_back(RAID_Policy::Bad_block_wear(manager->Get_bad_block_count(),
				manager->Get_total_block_count(), manager->Get_initial_op_block_budget(),
				manager->Get_end_of_life_threshold()));
		}
		return snapshot;
	});
	Set_submit_callback([this](unsigned int disk_id, SSD_Components::User_Request* sub_request) {
		if (disk_id >= backend_ssds.size() || backend_ssds[disk_id] == nullptr) {
			delete sub_request;
			return;
		}
		backend_ssds[disk_id]->Host_interface->Submit_io_request(sub_request, true);
	});
}

void RAID_Controller::Configure_wear_policy(const std::string& metric, const std::string& trigger,
	const std::string& selection, double precautionary, double critical, double pwl_alpha)
{
	wear_leveling_policy.Configure_metric(metric, trigger, selection, precautionary, critical, pwl_alpha);
	if (metric == "TEC" || trigger == "DYNAMIC_WEAR") {
		Set_wear_metric_provider("TEC", [this]() {
			RAID_Policy::WearSnapshot result;
			for (auto ssd : backend_ssds) {
				auto manager = static_cast<SSD_Components::FTL*>(ssd->Firmware)->BlockManager;
				const auto& snapshot = manager->Get_wear_snapshot();
				if (!snapshot.Valid) throw std::invalid_argument(snapshot.Error);
				result.Values.push_back(snapshot.Wear_percent / 100.0);
			}
			return result;
		});
	}
	wear_leveling_policy.Update_wear(wear_metric_provider());
}

void RAID_Controller::Configure_zone_popularity(const std::string& mode, sim_time_type period)
{
	zone_directory.Configure_popularity(mode, period == 0 ? swans_epoch_default : period);
}

void RAID_Controller::Configure_migration_limits(const RAID_Policy::MigrationLimits& limits)
{
    migration_executor.Configure_limits(limits);
    SSD_Components::Device_Lifecycle_Monitor::Register_end_of_life_handler([this]() { Handle_end_of_life(); });
    if (limits.On_demand) wear_leveling_policy.Require_single_zone_epochs();
}

void RAID_Controller::Set_wear_metric_provider(const std::string& name,
	std::function<RAID_Policy::WearSnapshot()> provider)
{
	if (name.empty() || !provider) throw std::invalid_argument("A wear metric needs a name and provider");
	wear_metric_name = name;
	wear_metric_provider = provider;
}

void RAID_Controller::Set_submit_callback(std::function<void(unsigned int, SSD_Components::User_Request*)> callback)
{
	submit_callback = callback;
}

void RAID_Controller::Set_complete_callback(std::function<void(SSD_Components::User_Request*)> callback)
{
	complete_callback = callback;
}

void RAID_Controller::Map(LHA_type lba, unsigned int& disk_id, LHA_type& physical_lba) const
{
	if (ssd_count == 0 || stripe_unit_lba == 0) {
		disk_id = 0;
		physical_lba = lba;
		return;
	}
	LHA_type stripe_index = lba / stripe_unit_lba;
	disk_id = static_cast<unsigned int>(stripe_index % ssd_count);
	LHA_type stripe_row = stripe_index / ssd_count;
	LHA_type in_stripe_offset = lba % stripe_unit_lba;
	physical_lba = stripe_row * stripe_unit_lba + in_stripe_offset;
}

bool RAID_Controller::Maybe_apply_redirect(uint64_t zone_id)
{
	if (!swans_enabled || swans_policy_state != RAID_Policy::PolicyState::REDIRECT || !swans_last_decision.Redirect.Valid) {
		swans_trace("redirect skip: policy inactive");
		return false;
	}
	if (zone_directory.Is_migrating(zone_id) || !zone_directory.Is_empty(zone_id)) {
		std::ostringstream oss;
		oss << "redirect skip zone=" << zone_id
			<< " reason=not_empty_or_migrating"
			<< " empty=" << (zone_directory.Is_empty(zone_id) ? 1 : 0)
			<< " migrating=" << (zone_directory.Is_migrating(zone_id) ? 1 : 0);
		swans_trace(oss.str());
		return false;
	}
	// Algorithm 2 evaluates the hottest and coldest SSD for every arriving
	// write.  Do not keep using the pair captured at the start of the epoch:
	// earlier redirects in the same placement epoch may already have changed
	// the SIT ordering.
	if (wear_leveling_policy.Metric() == "TEC") wear_leveling_policy.Update_wear(wear_metric_provider());
	const unsigned int live_hot_ssd = wear_leveling_policy.Current_hottest_ssd();
	const unsigned int live_cold_ssd = wear_leveling_policy.Current_coldest_ssd();
	const unsigned int owner = zone_directory.Owner_ssd(zone_id);
	if (live_hot_ssd == live_cold_ssd || owner != live_hot_ssd) {
		std::ostringstream oss;
		oss << "redirect skip zone=" << zone_id
			<< " reason=owner_not_hot"
			<< " owner_ssd=" << owner
			<< " hot_ssd=" << live_hot_ssd
			<< " cold_ssd=" << live_cold_ssd;
		swans_trace(oss.str());
		return false;
	}

	std::vector<uint64_t> reserved;
	uint64_t cold_zone = zone_directory.Find_empty_zone_on_ssd(live_cold_ssd, reserved);
	if (cold_zone == RAID_Policy::INVALID_ZONE_ID || cold_zone == zone_id || zone_directory.Is_migrating(cold_zone)) {
		std::ostringstream oss;
		oss << "redirect skip zone=" << zone_id
			<< " reason=no_valid_cold_empty_zone"
			<< " cold_zone=" << cold_zone;
		swans_trace(oss.str());
		return false;
	}

	zone_directory.Swap_placement(zone_id, cold_zone);
	swans_stats.Redirect_operations++;
	{
		std::ostringstream oss;
		oss << "redirect apply logical_zone=" << zone_id
			<< " from_hot_ssd=" << live_hot_ssd
			<< " to_cold_ssd=" << live_cold_ssd
			<< " swapped_with_zone=" << cold_zone
			<< " reason=empty_zone&&owner_hot";
		swans_trace(oss.str());
	}
	return true;
}

std::vector<RAID_Sub_Request> RAID_Controller::Split(LHA_type lba, unsigned int lba_count, SSD_Components::UserRequestType type,
	stream_id_type stream_id, const io_request_id_type& request_id)
{
	std::vector<RAID_Sub_Request> parts;
	if (lba_count == 0 || ssd_count == 0) {
		if (lba_count > 0) {
			parts.push_back({ 0, lba, lba_count, 0, 0, 0 });
		}
		return parts;
	}

	if (swans_enabled && zone_directory.Is_initialized()) {
		zone_directory.Advance_popularity(Simulator->Time());
		LHA_type current_lba = lba;
		unsigned int remaining = lba_count;
		std::vector<uint64_t> counted_zone_ids;
		while (remaining > 0) {
			RAID_Policy::ZoneResolveResult resolved;
			zone_directory.Resolve(current_lba, resolved);
			const unsigned int chunk = Swans_mapping_chunk_length(resolved, remaining);

			uint64_t zone_id = resolved.Zone_id;
			if (type == SSD_Components::UserRequestType::WRITE && swans_policy_state == RAID_Policy::PolicyState::REDIRECT) {
				Maybe_apply_redirect(zone_id);
				zone_directory.Resolve(current_lba, resolved);
				zone_id = resolved.Zone_id;
			}
			migration_executor.Resolve_on_demand(resolved);
			page_status_type page_mask = 0;

			if (type == SSD_Components::UserRequestType::WRITE) {
				page_mask = migration_executor.Resolve_host_page_write(request_id, resolved);
				const bool first_touch_in_request =
					std::find(counted_zone_ids.begin(), counted_zone_ids.end(), zone_id) == counted_zone_ids.end();
				zone_directory.Observe_write(stream_id, zone_id, resolved.Zone_lba_offset, chunk, first_touch_in_request);
				if (first_touch_in_request) {
					counted_zone_ids.push_back(zone_id);
				}
				wear_leveling_policy.Observe_host_write(resolved.Disk_id,
					static_cast<uint64_t>(chunk) * SECTOR_SIZE_IN_BYTE);
			} else if (!migration_executor.Limits().Ignore_unmapped_reads) {
				// MQSim initializes an unmapped read as logical data. It must not look empty.
				zone_directory.Observe_data(stream_id, zone_id, resolved.Zone_lba_offset, chunk);
			}

			if (type == SSD_Components::UserRequestType::READ && migration_executor.Limits().Ignore_unmapped_reads
				&& zone_directory.Is_migrating(zone_id) && zone_directory.Is_empty(zone_id)) {
				// The empty logical destination may temporarily contain hot-page copies.
				ignored_unmapped_read_sectors += chunk;
			} else {
				parts.push_back({ resolved.Disk_id, resolved.Local_lba, chunk, zone_id, resolved.Stripe_offset, page_mask });
			}
			current_lba += chunk;
			remaining -= chunk;
		}
		return parts;
	}

	if (stripe_unit_lba == 0) {
		parts.push_back({ 0, lba, lba_count, 0, 0, 0 });
		return parts;
	}

	LHA_type current_lba = lba;
	unsigned int remaining = lba_count;
	while (remaining > 0) {
		unsigned int base_disk = 0;
		LHA_type base_lba = 0;
		Map(current_lba, base_disk, base_lba);
		unsigned int in_stripe_offset = static_cast<unsigned int>(current_lba % stripe_unit_lba);
		unsigned int stripe_remaining = stripe_unit_lba - in_stripe_offset;
		unsigned int chunk = remaining < stripe_remaining ? remaining : stripe_remaining;

		parts.push_back({ base_disk, base_lba, chunk, 0, 0, 0 });
		if (type == SSD_Components::UserRequestType::WRITE)
			wear_leveling_policy.Observe_host_write(base_disk, static_cast<uint64_t>(chunk) * SECTOR_SIZE_IN_BYTE);
		current_lba += chunk;
		remaining -= chunk;
	}
	return parts;
}

SSD_Components::User_Request* RAID_Controller::Create_sub_request(const SSD_Components::User_Request* original, const RAID_Sub_Request& part) const
{
	SSD_Components::User_Request* sub_request = new SSD_Components::User_Request;
	sub_request->Priority_class = original->Priority_class;
	sub_request->Start_LBA = part.Start_LBA;
	sub_request->Page_sector_mask = part.Page_sector_mask;
	sub_request->SizeInSectors = part.Page_sector_mask ? count_sector_no_from_status_bitmap(part.Page_sector_mask) : part.LBA_count;
	sub_request->Size_in_byte = sub_request->SizeInSectors * SECTOR_SIZE_IN_BYTE;
	sub_request->Type = original->Type;
	sub_request->Stream_id = original->Stream_id;
	sub_request->ToBeIgnored = original->ToBeIgnored;
	sub_request->STAT_InitiationTime = original->STAT_InitiationTime;
	sub_request->IO_command_info = nullptr;
	sub_request->Data = nullptr;
	return sub_request;
}

io_request_id_type RAID_Controller::Submit_background_copy(const RAID_Policy::StripeCopyPlan& copy, bool is_write, uint64_t task_index)
{
	if (!submit_callback) {
		return io_request_id_type();
	}
	SSD_Components::User_Request* req = new SSD_Components::User_Request;
	req->Priority_class = IO_Flow_Priority_Class::Priority::LOW;
	req->Start_LBA = is_write ? copy.Destination_lba : copy.Source_lba;
	req->SizeInSectors = copy.Lba_count;
	req->Page_sector_mask = copy.Page_sector_mask;
	req->Size_in_byte = copy.Lba_count * SECTOR_SIZE_IN_BYTE;
	req->Type = is_write ? SSD_Components::UserRequestType::WRITE : SSD_Components::UserRequestType::READ;
	req->Stream_id = copy.Stream_id;
	req->ToBeIgnored = true;
	req->Is_migration = true;
	req->STAT_InitiationTime = Simulator->Time();
	req->IO_command_info = nullptr;
	req->Data = nullptr;

	Sub_Request_Metadata metadata;
	metadata.Parent = nullptr;
	metadata.Disk_id = is_write ? copy.Destination_disk_id : copy.Source_disk_id;
	metadata.Size_in_sectors = copy.Lba_count;
	metadata.Type = req->Type;
	metadata.Submit_time = Simulator->Time();
	metadata.Is_background = true;
	metadata.Migration_task_index = task_index;
	metadata.Migration_is_write = is_write;
	subrequest_metadata_by_id[req->ID] = metadata;

	if (is_write) {
		swans_stats.Background_write_ios++;
	} else {
		swans_stats.Background_read_ios++;
	}

	submit_callback(metadata.Disk_id, req);
	return req->ID;
}

bool RAID_Controller::Discard_migration_source(const RAID_Policy::StripeCopyPlan& copy, uint64_t)
{
	if (copy.Lba_count == 0 || copy.Source_disk_id >= backend_ssds.size() || backend_ssds[copy.Source_disk_id] == nullptr) {
		return false;
	}
	backend_ssds[copy.Source_disk_id]->Discard_logical_range(copy.Stream_id, copy.Source_lba, copy.Lba_count);
	swans_stats.Source_discard_requests++;
	swans_stats.Source_discard_sectors += copy.Lba_count;
	auto ssd = backend_ssds[copy.Source_disk_id];
	if (ssd->Memory_Type != NVM::NVM_Type::FLASH || !ssd->Firmware) return false;
	return static_cast<SSD_Components::FTL*>(ssd->Firmware)->Address_Mapping_Unit
		->Is_discard_complete(copy.Stream_id, copy.Source_lba, copy.Lba_count);
}

void RAID_Controller::Observe_buffered_hot_write(const RAID_Policy::MigrationTask& task, const SSD_Components::User_Request* request)
{
	if (request == nullptr || request->Type != SSD_Components::UserRequestType::WRITE || request->SizeInSectors == 0
		|| !zone_directory.Is_initialized()) {
		return;
	}

	zone_directory.Advance_popularity(Simulator->Time());
	LHA_type current_lba = request->Start_LBA;
	unsigned int remaining = request->SizeInSectors;
	bool counted_hot_zone_touch = false;
	while (remaining > 0) {
		RAID_Policy::ZoneResolveResult resolved;
		zone_directory.Resolve(current_lba, resolved);
		const unsigned int chunk = Swans_mapping_chunk_length(resolved, remaining);
		if (resolved.Zone_id == task.Op.Hot_zone && chunk > 0) {
			zone_directory.Observe_write(request->Stream_id, resolved.Zone_id, resolved.Zone_lba_offset, chunk,
				!counted_hot_zone_touch);
			if (!counted_hot_zone_touch) {
				counted_hot_zone_touch = true;
			}
			wear_leveling_policy.Observe_host_write(task.Op.Cold_ssd,
				static_cast<uint64_t>(chunk) * SECTOR_SIZE_IN_BYTE);
			if (task.Op.Cold_ssd < per_ssd_stats.size()) {
				per_ssd_stats[task.Op.Cold_ssd].Attributed_host_write_sectors += chunk;
			}
		}
		current_lba += chunk;
		remaining -= chunk;
	}
}

void RAID_Controller::Submit(SSD_Components::User_Request* request)
{
	sim_time_type now = Simulator->Time();
	const sim_time_type request_start = request_start_time(request, now);
	std::vector<RAID_Sub_Request> parts = Split(request->Start_LBA, request->SizeInSectors, request->Type, request->Stream_id, request->ID);

	raid_request_stats.Submitted_requests++;
	if (request->Type == SSD_Components::UserRequestType::READ) {
		raid_request_stats.Submitted_read_requests++;
		raid_request_stats.Submitted_read_sectors += request->SizeInSectors;
	} else {
		raid_request_stats.Submitted_write_requests++;
		raid_request_stats.Submitted_write_sectors += request->SizeInSectors;
	}
	raid_request_stats.Total_subrequests_dispatched += parts.size();

	Inflight_Entry entry;
	entry.Pending = (unsigned int)parts.size();
	entry.Total_sub_requests = (unsigned int)parts.size();
	entry.Submit_time = request_start;
	inflight[request->ID] = entry;

	if (!submit_callback) {
		return;
	}
	if (parts.empty()) {
		if (request->Type == SSD_Components::UserRequestType::READ) {
			raid_request_stats.Completed_read_sectors += request->SizeInSectors;
		}
		const sim_time_type completion_latency = now >= request_start ? now - request_start : 0;
		inflight.erase(request->ID);
		raid_request_stats.Completed_requests++;
		raid_request_stats.Sum_request_completion_latency += completion_latency;
		raid_request_stats.Min_request_completion_latency = std::min(raid_request_stats.Min_request_completion_latency, completion_latency);
		if (completion_latency > raid_request_stats.Max_request_completion_latency) {
			raid_request_stats.Max_request_completion_latency = completion_latency;
		}
		if (complete_callback) {
			complete_callback(request);
		}
		return;
	}

	for (size_t i = 0; i < parts.size(); i++) {
		RAID_Sub_Request& part = parts[i];
		SSD_Components::User_Request* sub_request = Create_sub_request(request, part);
		Sub_Request_Metadata metadata;
		metadata.Parent = request;
		metadata.Disk_id = part.Disk_id;
		metadata.Size_in_sectors = sub_request->SizeInSectors;
		metadata.Zone_id = part.Zone_id;
		metadata.Type = sub_request->Type;
		metadata.Submit_time = now;
		if (metadata.Type == SSD_Components::UserRequestType::WRITE)
			metadata.Lazy_generation = migration_executor.Lazy_write_generation(part.Zone_id);
		subrequest_metadata_by_id[sub_request->ID] = metadata;

		if (part.Disk_id < per_ssd_stats.size()) {
			Per_SSD_Stats& stats = per_ssd_stats[part.Disk_id];
			stats.Submitted_subrequests++;
			stats.Submitted_sectors += sub_request->SizeInSectors;
			if (sub_request->Type == SSD_Components::UserRequestType::READ) {
				stats.Submitted_read_subrequests++;
				stats.Submitted_read_sectors += part.LBA_count;
			} else {
				stats.Submitted_write_subrequests++;
				stats.Submitted_write_sectors += sub_request->SizeInSectors;
				stats.Attributed_host_write_sectors += part.LBA_count;
			}
		}
		submit_callback(part.Disk_id, sub_request);
	}
}

void RAID_Controller::Complete_buffered_user_request(SSD_Components::User_Request* request)
{
	if (request == nullptr) {
		return;
	}

	sim_time_type now = Simulator->Time();
	const sim_time_type request_start = request_start_time(request, now);
	raid_request_stats.Submitted_requests++;
	if (request->Type == SSD_Components::UserRequestType::READ) {
		raid_request_stats.Submitted_read_requests++;
		raid_request_stats.Submitted_read_sectors += request->SizeInSectors;
		raid_request_stats.Completed_read_sectors += request->SizeInSectors;
	} else {
		raid_request_stats.Submitted_write_requests++;
		raid_request_stats.Submitted_write_sectors += request->SizeInSectors;
		raid_request_stats.Completed_write_sectors += request->SizeInSectors;
		raid_request_stats.Completed_write_requests++;
	}
	raid_request_stats.Completed_requests++;

	const sim_time_type latency = now >= request_start ? now - request_start : 0;
	raid_request_stats.Sum_request_completion_latency += latency;
	if (latency < raid_request_stats.Min_request_completion_latency) {
		raid_request_stats.Min_request_completion_latency = latency;
	}
	if (latency > raid_request_stats.Max_request_completion_latency) {
		raid_request_stats.Max_request_completion_latency = latency;
	}

	if (complete_callback) {
		complete_callback(request);
	}
}

unsigned int RAID_Controller::Swans_mapping_chunk_length(const RAID_Policy::ZoneResolveResult& resolved, unsigned int remaining) const
{
	if (remaining == 0) {
		return 0;
	}
	const uint64_t stripe_size = zone_directory.Stripe_unit_lba();
	const uint64_t zone_size = zone_directory.Zone_size_lba();
	const uint64_t stripe_remaining = stripe_size > resolved.In_stripe_offset
		? stripe_size - resolved.In_stripe_offset : 1;
	const uint64_t zone_remaining = zone_size > resolved.Zone_lba_offset
		? zone_size - resolved.Zone_lba_offset : 1;
	const uint64_t chunk = std::min<uint64_t>(remaining, std::min<uint64_t>(stripe_remaining, zone_remaining));
	const uint64_t bounded = std::min<uint64_t>(chunk, zone_directory.Block_unit_lba() - resolved.Zone_lba_offset % zone_directory.Block_unit_lba());
	return static_cast<unsigned int>(bounded == 0 ? 1 : bounded);
}

std::vector<uint64_t> RAID_Controller::Collect_zone_ids(LHA_type lba, unsigned int lba_count,
	bool read) const
{
	std::vector<uint64_t> zone_ids;
	if (!swans_enabled || !zone_directory.Is_initialized() || lba_count == 0) {
		return zone_ids;
	}

	LHA_type current_lba = lba;
	unsigned int remaining = lba_count;
	while (remaining > 0) {
		RAID_Policy::ZoneResolveResult resolved;
		zone_directory.Resolve(current_lba, resolved);
		const unsigned int chunk = Swans_mapping_chunk_length(resolved, remaining);
		const bool ignored = read && migration_executor.Limits().Ignore_unmapped_reads
			&& zone_directory.Is_empty(resolved.Zone_id);
		if (!ignored && std::find(zone_ids.begin(), zone_ids.end(), resolved.Zone_id) == zone_ids.end()) {
			zone_ids.push_back(resolved.Zone_id);
		}
		current_lba += chunk;
		remaining -= chunk;
	}
	return zone_ids;
}

std::vector<RAID_Policy::MigrationTask> RAID_Controller::Build_migration_tasks(const std::vector<RAID_Policy::MigrationOp>& ops) const
{
    std::vector<RAID_Policy::MigrationTask> tasks;
    const auto unit = zone_directory.Block_unit_lba();
    for (const auto& op : ops) {
        RAID_Policy::MigrationTask task; task.Op = op;
        auto plan = [&](uint64_t source, uint64_t destination, std::vector<RAID_Policy::StripeCopyPlan>& copies) -> uint64_t {
            uint64_t valid_pages = 0;
            for (const auto& stream : zone_directory.Written_block_offsets_by_stream(source)) {
                for (auto page : stream.second) {
                    const uint64_t offset = uint64_t(page) * unit;
                    const auto count = static_cast<unsigned int>(std::min<uint64_t>(unit, zone_directory.Zone_size_lba() - offset));
                    const auto runs = zone_directory.Valid_sector_runs(stream.first, source, offset, count);
                    // Each (stream, page) occurs once, even when it has several disjoint runs.
                    if (!runs.empty()) ++valid_pages;
                    for (auto run : runs) {
                        RAID_Policy::StripeCopyPlan copy;
                        copy.Stream_id = stream.first; copy.Stripe_offset = page; copy.Lba_count = run.second;
                        zone_directory.Resolve_zone_lba(source, offset + run.first, copy.Source_disk_id, copy.Source_lba);
                        zone_directory.Resolve_zone_lba(destination, offset + run.first, copy.Destination_disk_id, copy.Destination_lba);
                        copies.push_back(copy);
                    }
                }
            }
            return valid_pages;
        };
        task.Initial_hot_valid_pages = plan(op.Hot_zone, op.Cold_zone, task.Copies);
        if (op.Reserve_zone != RAID_Policy::INVALID_ZONE_ID)
            task.Initial_cold_valid_pages = plan(op.Cold_zone, op.Reserve_zone, task.Cold_copies);
        if (!task.Copies.empty() && (op.Reserve_zone == RAID_Policy::INVALID_ZONE_ID || !task.Cold_copies.empty())) tasks.push_back(task);
    }
    return tasks;
}

bool RAID_Controller::Has_inflight_user_io_on_migrating_zone() const
{
	for (const auto& item : subrequest_metadata_by_id) {
		const Sub_Request_Metadata& metadata = item.second;
		if (!metadata.Is_background
			&& (metadata.Lazy_generation == 0 || metadata.Lazy_generation != migration_executor.Active_lazy_generation())
			&& metadata.Zone_id != std::numeric_limits<uint64_t>::max()
			&& zone_directory.Is_migrating(metadata.Zone_id)) {
			return true;
		}
	}
	return false;
}

void RAID_Controller::Handle_end_of_life()
{
	if (!migration_executor.Has_inflight()) {
		return;
	}
	const RAID_Policy::MigrationExecutor::AbortSummary summary = migration_executor.Abort_all(zone_directory);
	swans_stats.Migration_aborted_by_eol += summary.Task_count;
	swans_stats.Migration_deferred_requests_aborted_by_eol += summary.Deferred_request_count;
	swans_trace("migration abort reason=end_of_life task_count=" + std::to_string(summary.Task_count));
}

void RAID_Controller::Notify_sub_request_completed(SSD_Components::User_Request* sub_request)
{
	sim_time_type now = Simulator->Time();
	auto metadata_it = subrequest_metadata_by_id.find(sub_request->ID);
	if (metadata_it == subrequest_metadata_by_id.end()) {
		if (ENABLE_RAID_WARN_LOG) {
			std::cerr << "[RAID] WARN: completion for unknown sub_request ID=" << sub_request->ID << std::endl;
		}
		return;
	}
	Sub_Request_Metadata metadata = metadata_it->second;
	subrequest_metadata_by_id.erase(metadata_it);

	if (metadata.Is_background) {
		// Migration must contribute only the destination LBA range that actually
		// completed. Do not transfer historical host-write bytes from the source.
		if (metadata.Migration_is_write) {
			wear_leveling_policy.Observe_completed_migration_write(metadata.Disk_id,
				static_cast<uint64_t>(metadata.Size_in_sectors) * SECTOR_SIZE_IN_BYTE);
		}
		if (migration_executor.Notify_request_completed(sub_request->ID, zone_directory)) {
			Schedule_swans_event(now + 1);
		}
		return;
	}

	// A migration may be waiting for user I/O that was issued before its zones
	// were marked.  The completion event is the precise wake-up signal; polling
	// at a short epoch-derived interval creates millions of no-op events while
	// a flash command is executing.
	if (swans_enabled && migration_executor.Has_inflight()) {
		Schedule_swans_event(now + 1);
	}

	SSD_Components::User_Request* original_request = metadata.Parent;
	if (sub_request->Page_sector_mask && metadata.Type == SSD_Components::UserRequestType::WRITE)
		migration_executor.Notify_host_page_completed(original_request->ID, sub_request->Start_LBA);
	sim_time_type sub_latency = now >= metadata.Submit_time ? now - metadata.Submit_time : 0;
	if (metadata.Disk_id < per_ssd_stats.size()) {
		Per_SSD_Stats& stats = per_ssd_stats[metadata.Disk_id];
		stats.Completed_subrequests++;
		stats.Completed_sectors += metadata.Size_in_sectors;
		if (metadata.Type == SSD_Components::UserRequestType::READ) {
			stats.Completed_read_sectors += metadata.Size_in_sectors;
		} else {
			stats.Completed_write_sectors += metadata.Size_in_sectors;
		}
		stats.Sum_subrequest_latency += sub_latency;
		if (sub_latency < stats.Min_subrequest_latency) {
			stats.Min_subrequest_latency = sub_latency;
		}
		if (sub_latency > stats.Max_subrequest_latency) {
			stats.Max_subrequest_latency = sub_latency;
		}
	}

	auto it = inflight.find(original_request->ID);
	if (it == inflight.end()) {
		if (ENABLE_RAID_WARN_LOG) {
			std::cerr << "[RAID] WARN: inflight entry missing for parent ID=" << original_request->ID << std::endl;
		}
		return;
	}

	if (it->second.Pending > 0) {
		it->second.Pending--;
	}
	if (sub_latency < it->second.Min_subrequest_latency) {
		it->second.Min_subrequest_latency = sub_latency;
	}
	if (sub_latency > it->second.Max_subrequest_latency) {
		it->second.Max_subrequest_latency = sub_latency;
	}

	if (it->second.Pending == 0) {
		sim_time_type request_completion_latency = now >= it->second.Submit_time ? now - it->second.Submit_time : 0;
		sim_time_type min_sub = min_or_zero(it->second.Min_subrequest_latency);
		sim_time_type completion_skew = it->second.Total_sub_requests > 0 && it->second.Max_subrequest_latency >= min_sub
			? it->second.Max_subrequest_latency - min_sub : 0;

		raid_request_stats.Completed_requests++;
		if (original_request->Type == SSD_Components::UserRequestType::READ) {
			raid_request_stats.Completed_read_sectors += original_request->SizeInSectors;
		} else {
			raid_request_stats.Completed_write_sectors += original_request->SizeInSectors;
			raid_request_stats.Completed_write_requests++;
		}
		raid_request_stats.Sum_request_completion_latency += request_completion_latency;
		if (request_completion_latency < raid_request_stats.Min_request_completion_latency) {
			raid_request_stats.Min_request_completion_latency = request_completion_latency;
		}
		if (request_completion_latency > raid_request_stats.Max_request_completion_latency) {
			raid_request_stats.Max_request_completion_latency = request_completion_latency;
		}
		raid_request_stats.Sum_completion_skew += completion_skew;
		if (completion_skew > raid_request_stats.Max_completion_skew) {
			raid_request_stats.Max_completion_skew = completion_skew;
		}

		inflight.erase(it);
		migration_executor.Notify_host_completed(original_request->ID);
		if (complete_callback) {
			complete_callback(original_request);
		}
	}
}

void RAID_Controller::Notify_sub_transaction_completed(unsigned int disk_id, SSD_Components::NVM_Transaction* transaction)
{
	if (disk_id < per_ssd_stats.size() && transaction != nullptr) {
		Per_SSD_Stats& stats = per_ssd_stats[disk_id];
		sim_time_type now = Simulator->Time();
		sim_time_type turnaround = now >= transaction->Issue_time ? now - transaction->Issue_time : 0;
		sim_time_type execution = transaction->STAT_execution_time == INVALID_TIME ? 0 : transaction->STAT_execution_time;
		sim_time_type transfer = transaction->STAT_transfer_time == INVALID_TIME ? 0 : transaction->STAT_transfer_time;
		sim_time_type waiting = turnaround >= execution + transfer ? turnaround - execution - transfer : 0;

		if (transaction->Type == SSD_Components::Transaction_Type::READ) {
			stats.Completed_read_transactions++;
			stats.Sum_read_transaction_turnaround += turnaround;
			stats.Sum_read_transaction_execution += execution;
			stats.Sum_read_transaction_transfer += transfer;
			stats.Sum_read_transaction_waiting += waiting;
		} else if (transaction->Type == SSD_Components::Transaction_Type::WRITE) {
			stats.Completed_write_transactions++;
			stats.Sum_write_transaction_turnaround += turnaround;
			stats.Sum_write_transaction_execution += execution;
			stats.Sum_write_transaction_transfer += transfer;
			stats.Sum_write_transaction_waiting += waiting;
		}
	}
	broadcast_user_memory_transaction_serviced_signal(transaction);
}

void RAID_Controller::Try_replay_blocked_requests()
{
	if (blocked_user_requests.empty()) {
		return;
	}

	const size_t initial = blocked_user_requests.size();
	for (size_t i = 0; i < initial; i++) {
		SSD_Components::User_Request* request = blocked_user_requests.front();
		blocked_user_requests.pop_front();
		if (request == nullptr) {
			continue;
		}

		if (swans_enabled && migration_executor.Has_inflight()) {
			std::vector<uint64_t> zones = Collect_zone_ids(request->Start_LBA, request->SizeInSectors, request->Type == SSD_Components::UserRequestType::READ);
			RAID_Policy::MigrationExecutor::InterceptResult intercepted =
				migration_executor.Maybe_intercept(request, zones, zone_directory,
					[this](const RAID_Policy::MigrationTask& task, const SSD_Components::User_Request* buffered_request) {
						this->Observe_buffered_hot_write(task, buffered_request);
					}, Simulator->Time());
			if (intercepted == RAID_Policy::MigrationExecutor::InterceptResult::SUBMITTED) {
				Submit(request);
				continue;
			}
			if (intercepted == RAID_Policy::MigrationExecutor::InterceptResult::BUFFERED) {
				swans_stats.Buffered_requests++;
				if (request->Type == SSD_Components::UserRequestType::WRITE) {
					swans_stats.Buffered_write_requests++;
					swans_stats.Buffered_write_sectors += request->SizeInSectors;
				}
				continue;
			}

			// BACKPRESSURE persists: keep order and stop retrying in this round.
			blocked_user_requests.push_front(request);
			break;
		}

		Submit(request);
	}
}

void RAID_Controller::Schedule_swans_event(sim_time_type fire_time, bool progress)
{
	if (!swans_enabled) {
		return;
	}
	sim_time_type now = Simulator->Time();
	if (fire_time <= now) {
		fire_time = now + 1;
	}
	if (swans_scheduled_event != nullptr) {
		if (swans_scheduled_event_time <= fire_time) {
            if (progress) Simulator->Promote_to_progress_event(swans_scheduled_event);
			return;
		}
		Simulator->Ignore_sim_event(swans_scheduled_event);
	}
	swans_scheduled_event = Simulator->Register_sim_event(fire_time, this, nullptr, SWANS_EVENT_TYPE, progress);
	swans_scheduled_event_time = fire_time;
}

void RAID_Controller::Evaluate_swans_policy(sim_time_type now)
{
	zone_directory.Advance_popularity(now);
	const auto wear = wear_metric_provider ? wear_metric_provider() : RAID_Policy::WearSnapshot();
	const auto host_bytes = wear_leveling_policy.Total_observed_host_write_bytes();
    const bool can_consider = !migration_executor.Has_inflight() || migration_executor.On_demand();
    const bool fresh_writes = can_consider && host_bytes != last_migration_evaluation_host_bytes;
    swans_last_decision = wear_leveling_policy.Evaluate(zone_directory, wear, migration_executor.Active_lazy_migration(), fresh_writes);
    if (can_consider) last_migration_evaluation_host_bytes = host_bytes;
	swans_stats.Epoch_evaluations++;
	swans_stats.Last_mu = swans_last_decision.Mu;

	if (swans_policy_state != swans_last_decision.State) {
		swans_stats.State_transitions++;
	}
	swans_policy_state = swans_last_decision.State;
	{
		std::ostringstream oss;
		oss << "epoch_eval t=" << now
			<< " mu=" << swans_last_decision.Mu
			<< " state=" << swans_state_to_string(swans_policy_state);
		if (swans_policy_state == RAID_Policy::PolicyState::REDIRECT && swans_last_decision.Redirect.Valid) {
			oss << " hot_ssd=" << swans_last_decision.Redirect.Hot_ssd
				<< " cold_ssd=" << swans_last_decision.Redirect.Cold_ssd;
		}
		if (swans_policy_state == RAID_Policy::PolicyState::MIGRATION) {
			oss << " migration_candidates=" << swans_last_decision.Migrations.size();
			if (!swans_last_decision.Migrations.empty()) {
				oss << " first_hot_zone=" << swans_last_decision.Migrations[0].Hot_zone
					<< " first_cold_zone=" << swans_last_decision.Migrations[0].Cold_zone
					<< " hot_ssd=" << swans_last_decision.Migrations[0].Hot_ssd
					<< " cold_ssd=" << swans_last_decision.Migrations[0].Cold_ssd;
			}
		}
		swans_trace(oss.str());
	}

	switch (swans_policy_state) {
		case RAID_Policy::PolicyState::NORMAL:
			swans_stats.Normal_epochs++;
			break;
		case RAID_Policy::PolicyState::REDIRECT:
			swans_stats.Redirect_epochs++;
			break;
		case RAID_Policy::PolicyState::MIGRATION:
			swans_stats.Migration_epochs++;
			break;
	}
}

bool RAID_Controller::Start_swans_migrations(const std::vector<RAID_Policy::MigrationOp>& ops, sim_time_type now)
{
	const auto tasks = Build_migration_tasks(ops);
	if (tasks.empty()) return false;
	swans_stats.Migration_operations += tasks.size();
	for (const RAID_Policy::MigrationTask& task : tasks) {
		Swans_Migration_Record record;
		if (swans_last_decision.Wear_valid) {
			record.Source_wear = swans_last_decision.Wear_values[task.Op.Hot_ssd];
			record.Destination_wear = swans_last_decision.Wear_values[task.Op.Cold_ssd];
		}
		record.Wear_average = swans_last_decision.Wear_average;
		record.Wear_threshold = swans_last_decision.Wear_threshold;
		record.Sequence = swans_migration_history.size();
		record.Start_time = now;
		record.Hot_zone = task.Op.Hot_zone;
		record.Cold_zone = task.Op.Cold_zone;
		record.Reserve_zone = task.Op.Reserve_zone;
		for (const auto& copy : task.Cold_copies) record.Cold_copy_sectors += copy.Lba_count;
		record.Hot_ssd = task.Op.Hot_ssd;
		record.Cold_ssd = task.Op.Cold_ssd;
		record.Copy_blocks = task.Copies.size();
		record.Initial_hot_valid_pages = task.Initial_hot_valid_pages;
		record.Initial_cold_valid_pages = task.Initial_cold_valid_pages;
		std::vector<stream_id_type> seen_streams;
		for (const RAID_Policy::StripeCopyPlan& copy : task.Copies) {
			record.Copy_sectors += copy.Lba_count;
			if (std::find(seen_streams.begin(), seen_streams.end(), copy.Stream_id) == seen_streams.end()) {
				seen_streams.push_back(copy.Stream_id);
			}
		}
		record.Stream_count = seen_streams.size();
		if (!task.Copies.empty()) {
			const RAID_Policy::StripeCopyPlan& first_copy = task.Copies.front();
			record.First_stream_id = first_copy.Stream_id;
			record.First_source_disk = first_copy.Source_disk_id;
			record.First_destination_disk = first_copy.Destination_disk_id;
			record.First_source_lba = first_copy.Source_lba;
			record.First_destination_lba = first_copy.Destination_lba;
		}
		swans_migration_history.push_back(record);
	}
	migration_executor.Start(tasks, zone_directory, now);
	if (Observation_event) {
		for (size_t i = swans_migration_history.size() - tasks.size(); i < swans_migration_history.size(); ++i)
			Observation_event("migration_start", swans_migration_history[i].Sequence);
	}
	Schedule_swans_event(now + 1);
	{
		std::ostringstream oss;
		oss << "migration start task_count=" << tasks.size();
		swans_trace(oss.str());
	}
	return true;
}

void RAID_Controller::Handle_swans_event()
{
	if (!swans_enabled) {
		return;
	}
	if (SSD_Components::Device_Lifecycle_Monitor::Has_reached_end_of_life()) {
		Handle_end_of_life();
		return;
	}

	const sim_time_type now = Simulator->Time();
	const bool on_demand = migration_executor.On_demand();
    const bool host_finished = Host_has_pending_io && !Host_has_pending_io()
        && inflight.empty() && blocked_user_requests.empty() && !migration_executor.Buffered_count();
    if (host_finished) {
        lazy_handoff_pending = false;
        if (on_demand) migration_executor.Force_finish("HOST_EOF");
        if (!migration_executor.Has_inflight()) return;
    }
    if (!host_finished && !lazy_handoff_pending && now >= next_policy_evaluation_time) {
        Evaluate_swans_policy(now);
        const auto interval = swans_policy_state == RAID_Policy::PolicyState::NORMAL ? swans_epoch_default
            : swans_policy_state == RAID_Policy::PolicyState::REDIRECT ? swans_epoch_placement : swans_epoch_migration;
        next_policy_evaluation_time = now + std::max(sim_time_type(1), interval);
        if (const auto* active = migration_executor.Active_lazy_migration()) {
            if (!swans_last_decision.Migrations.empty()) {
                const auto& target = swans_last_decision.Migrations.front();
                if (target.Hot_zone != active->Hot_zone || target.Cold_ssd != active->Cold_ssd) {
                    lazy_handoff_pending = true;
                    migration_executor.Force_finish();
                }
            }
        } else if (!migration_executor.Has_inflight()) {
            Start_swans_migrations(swans_last_decision.Migrations, now);
        }
    }
	if (migration_executor.Has_inflight()) {
		// Start marks both zones first. New requests are buffered, while requests
		// dispatched before the mark drain before the first source copy begins.
		if (Has_inflight_user_io_on_migrating_zone()) {
			swans_stats.Migration_barrier_waits++;
			// Notify_sub_request_completed schedules the next event when the
			// last pre-migration user request makes progress.
			if (!host_finished && !lazy_handoff_pending) Schedule_swans_event(next_policy_evaluation_time, false);
			return;
		}
		migration_executor.Poll(zone_directory,
			[this](const RAID_Policy::StripeCopyPlan& copy, bool is_write, uint64_t task_index) -> io_request_id_type {
				return this->Submit_background_copy(copy, is_write, task_index);
			},
			[this](const RAID_Policy::StripeCopyPlan& copy, uint64_t task_index) -> bool {
				return this->Discard_migration_source(copy, task_index);
			}, now);

		std::vector<RAID_Policy::MigrationExecutor::DeferredRequest> replay = migration_executor.Drain_replay_requests();
		for (size_t i = 0; i < replay.size(); i++) {
			if (replay[i].Request != nullptr && migration_executor.Has_inflight()) {
				const std::vector<uint64_t> zones = Collect_zone_ids(replay[i].Request->Start_LBA, replay[i].Request->SizeInSectors, replay[i].Request->Type == SSD_Components::UserRequestType::READ);
				if (migration_executor.Intersects_inflight_zones(zones) && !migration_executor.Replay_ready(replay[i].Request)) {
					// This request may have been released by one completed task while
					// still touching another migrating zone.  Keep it out of the
					// normal mapping path until every currently active zone is stable.
					blocked_user_requests.push_back(replay[i].Request);
					swans_stats.Replay_requests_reblocked++;
					continue;
				}
			}
			swans_stats.Replay_requests++;
			const sim_time_type wait_time = now >= replay[i].Enqueue_time ? now - replay[i].Enqueue_time : 0;
			swans_stats.Migration_total_waiting_time += wait_time;
			if (wait_time > swans_stats.Migration_max_waiting_time) {
				swans_stats.Migration_max_waiting_time = wait_time;
			}
			if (replay[i].Request != nullptr && replay[i].Request->Type == SSD_Components::UserRequestType::READ) {
				swans_stats.Migration_waiting_read_requests++;
			} else {
				swans_stats.Migration_waiting_write_requests++;
			}
			if (replay[i].Complete_without_dispatch) {
				swans_stats.Buffered_write_completions++;
				Complete_buffered_user_request(replay[i].Request);
			} else {
				const io_request_id_type replay_id = replay[i].Request->ID;
				Submit(replay[i].Request);
				migration_executor.Notify_host_dispatched(replay_id);
				if (on_demand && migration_executor.Has_inflight() && migration_executor.Buffered_count())
					Schedule_swans_event(now + 1);
			}
		}

		if (migration_executor.Has_inflight()) {
			if (on_demand) Try_replay_blocked_requests();
			const sim_time_type wakeup = migration_executor.Next_wakeup(now + swans_poll_interval);
			if (wakeup != std::numeric_limits<sim_time_type>::max()) {
				// The executor has no submitted copy (for example a future
				// resource-admission retry). Advance it once without spinning
				// while a real flash request is outstanding.
				Schedule_swans_event(wakeup);
			}
			if (!host_finished && !lazy_handoff_pending && ((Host_has_pending_io && Host_has_pending_io())
				|| wear_leveling_policy.Has_epoch_writes() || migration_executor.Buffered_count())) {
				Schedule_swans_event(next_policy_evaluation_time, false);
			}
			return;
		}
	}

	Try_replay_blocked_requests();
    if (host_finished) return;
	if (lazy_handoff_pending) {
		lazy_handoff_pending = false;
		const auto& target = swans_last_decision.Migrations.front();
		// Resolve placement again after the old task commits and releases its zones.
		const auto op = wear_leveling_policy.Plan_migration(zone_directory, target.Hot_zone, target.Cold_ssd);
		if (op.Cold_zone != RAID_Policy::INVALID_ZONE_ID && Start_swans_migrations({op}, now)) {
			next_policy_evaluation_time = now + swans_epoch_migration;
			return;
		}
		swans_trace("lazy handoff skipped: target no longer has an admissible copy plan");
	}

    if (No_space_check && No_space_check()) return;
	const bool has_inflight_user_or_background = !inflight.empty() || !subrequest_metadata_by_id.empty();
	const bool has_epoch_writes = wear_leveling_policy.Has_epoch_writes();
	if (migration_executor.Has_inflight()) {
		Schedule_swans_event(now + swans_poll_interval);
	} else if (has_inflight_user_or_background || has_epoch_writes || (Host_has_pending_io && Host_has_pending_io())) {
		Schedule_swans_event(next_policy_evaluation_time, false);
	}
}

void RAID_Controller::Do_warmup(std::vector<Utils::Workload_Statistics*>)
{
}

void RAID_Controller::Execute_simulator_event(MQSimEngine::Sim_Event* event)
{
	if (event == nullptr || event->Type != SWANS_EVENT_TYPE || event != swans_scheduled_event) {
		return;
	}
	swans_scheduled_event = nullptr;
	swans_scheduled_event_time = 0;
	Handle_swans_event();
}

void RAID_Controller::process_new_user_request(SSD_Components::User_Request* user_request)
{
	if (swans_enabled && user_request->Type == SSD_Components::UserRequestType::WRITE && swans_scheduled_event == nullptr) {
		Schedule_swans_event(Simulator->Time() + swans_poll_interval);
	}

	if (swans_enabled && migration_executor.Has_inflight()) {
		std::vector<uint64_t> zones = Collect_zone_ids(user_request->Start_LBA, user_request->SizeInSectors, user_request->Type == SSD_Components::UserRequestType::READ);
		RAID_Policy::MigrationExecutor::InterceptResult intercepted =
			migration_executor.Maybe_intercept(user_request, zones, zone_directory,
				[this](const RAID_Policy::MigrationTask& task, const SSD_Components::User_Request* buffered_request) {
					this->Observe_buffered_hot_write(task, buffered_request);
				}, Simulator->Time());
		if (intercepted == RAID_Policy::MigrationExecutor::InterceptResult::BUFFERED) {
			swans_stats.Buffered_requests++;
			if (user_request->Type == SSD_Components::UserRequestType::WRITE) {
				swans_stats.Buffered_write_requests++;
				swans_stats.Buffered_write_sectors += user_request->SizeInSectors;
			}
			if (migration_executor.On_demand()) {
				Schedule_swans_event(Simulator->Time() + 1);
			} else if (swans_scheduled_event == nullptr) {
				Schedule_swans_event(Simulator->Time() + swans_poll_interval);
			}
			return;
		}
		if (intercepted == RAID_Policy::MigrationExecutor::InterceptResult::BACKPRESSURE) {
			blocked_user_requests.push_back(user_request);
			peak_blocked_requests = std::max<uint64_t>(peak_blocked_requests, blocked_user_requests.size());
			if (migration_executor.On_demand()) {
				Schedule_swans_event(Simulator->Time() + 1);
			} else if (swans_scheduled_event == nullptr) {
				Schedule_swans_event(Simulator->Time() + swans_poll_interval);
			}
			return;
		}
	}
	Submit(user_request);
}

RAID_Controller::Observation RAID_Controller::Get_observation()
{
	Observation o{};
	o.Completed_requests = raid_request_stats.Completed_requests;
	o.Completed_write_requests = raid_request_stats.Completed_write_requests;
	o.Completed_write_bytes = raid_request_stats.Completed_write_sectors * SECTOR_SIZE_IN_BYTE;
	o.Queue_depth = migration_executor.Buffered_count();
	o.Queue_bytes = migration_executor.Queued_request_bytes();
	o.Copy_buffer_bytes = migration_executor.Copy_buffer_bytes();
	o.Blocked_requests = blocked_user_requests.size();
	o.Migrations = swans_stats.Migration_operations;
	o.Redirects = swans_stats.Redirect_operations;
	if (wear_leveling_policy.Metric() == "TEC") wear_leveling_policy.Update_wear(wear_metric_provider());
	o.Mu = wear_leveling_policy.Current_mu();
	o.State = swans_enabled ? swans_state_to_string(swans_policy_state) : "OFF";
	return o;
}

void RAID_Controller::Report_results_in_XML(std::string name_prefix, Utils::XmlWriter& xmlwriter) const
{
	std::string tag = name_prefix + ".RAIDController";
	xmlwriter.Write_open_tag(tag);

	xmlwriter.Write_attribute_string("SSD_Count", std::to_string(ssd_count));
	xmlwriter.Write_attribute_string("Stripe_Unit_LBA", std::to_string(stripe_unit_lba));
	xmlwriter.Write_attribute_string("SWANS_Zone_Size_LBA", std::to_string(swans_zone_size_lba));
	xmlwriter.Write_attribute_string("SWANS_Zone_Popularity_Mode", zone_directory.Popularity_mode());
	xmlwriter.Write_attribute_string("SWANS_Zone_Popularity_Period", std::to_string(zone_directory.Popularity_period()));
	xmlwriter.Write_attribute_string("SWANS_Zone_Popularity_Update", zone_directory.Popularity_mode() == "HALF_DECAY"
		? "LIVE_WRITES_HALF_ALL_ZONES_PER_COMPLETED_MIGRATION"
		: (zone_directory.Popularity_mode() == "HALF_EPOCH" ? "LIVE_SECTORS_HALF_PER_FIXED_EPOCH" : "LAST_TIME_WINDOW"));
	xmlwriter.Write_attribute_string("SWANS_Zone_Selection", wear_leveling_policy.Selection());
	xmlwriter.Write_attribute_string("SWANS_Copy_Unit_LBA", std::to_string(zone_directory.Block_unit_lba()));
	xmlwriter.Write_attribute_string("SWANS_Preconditioned_Valid_Sectors", std::to_string(preconditioned_valid_sectors));
	xmlwriter.Write_attribute_string("SWANS_Exported_Sectors", std::to_string(zone_directory.Exported_sectors()));
	xmlwriter.Write_attribute_string("SWANS_User_Zone_Count", std::to_string(zone_directory.User_zone_count()));
	xmlwriter.Write_attribute_string("SWANS_Reserve_Zone_Count", std::to_string(zone_directory.Zone_count() - zone_directory.User_zone_count()));
	xmlwriter.Write_attribute_string("SWANS_Exchange_Cold_Stages_Completed", std::to_string(migration_executor.Cold_stages_completed()));
	xmlwriter.Write_attribute_string("SWANS_Migration_Completion", "ALL_VALID_DATA_MOVED");
	xmlwriter.Write_attribute_string("SWANS_Migration_Slice_Time", std::to_string(migration_executor.Limits().Slice_time));
	xmlwriter.Write_attribute_string("SWANS_Migration_Slice_Sectors", std::to_string(migration_executor.Limits().Slice_sectors));
	xmlwriter.Write_attribute_string("SWANS_Migration_Pause_Duration", std::to_string(migration_executor.Limits().Pause_duration));
	xmlwriter.Write_attribute_string("SWANS_Migration_Pause_On_Read", migration_executor.Limits().Pause_on_read ? "true" : "false");
	xmlwriter.Write_attribute_string("SWANS_Migration_Time_Pauses", std::to_string(migration_executor.Time_pauses()));
	xmlwriter.Write_attribute_string("SWANS_Migration_Sector_Pauses", std::to_string(migration_executor.Sector_pauses()));
	xmlwriter.Write_attribute_string("SWANS_Migration_Read_Pauses", std::to_string(migration_executor.Read_pauses()));
	xmlwriter.Write_attribute_string("Submitted_Requests", std::to_string(raid_request_stats.Submitted_requests));
	xmlwriter.Write_attribute_string("Completed_Requests", std::to_string(raid_request_stats.Completed_requests));
	xmlwriter.Write_attribute_string("Completed_Write_Requests", std::to_string(raid_request_stats.Completed_write_requests));
	xmlwriter.Write_attribute_string("Submitted_Read_Requests", std::to_string(raid_request_stats.Submitted_read_requests));
	xmlwriter.Write_attribute_string("Submitted_Write_Requests", std::to_string(raid_request_stats.Submitted_write_requests));
	xmlwriter.Write_attribute_string("Inflight_Requests", std::to_string(inflight.size()));
	xmlwriter.Write_attribute_string("Inflight_SubRequests", std::to_string(subrequest_metadata_by_id.size()));
	xmlwriter.Write_attribute_string("Total_SubRequests_Dispatched", std::to_string(raid_request_stats.Total_subrequests_dispatched));
	xmlwriter.Write_attribute_string("Submitted_Read_Sectors", std::to_string(raid_request_stats.Submitted_read_sectors));
	xmlwriter.Write_attribute_string("Submitted_Write_Sectors", std::to_string(raid_request_stats.Submitted_write_sectors));
	xmlwriter.Write_attribute_string("Completed_Read_Sectors", std::to_string(raid_request_stats.Completed_read_sectors));
	xmlwriter.Write_attribute_string("Completed_Write_Sectors", std::to_string(raid_request_stats.Completed_write_sectors));

	double avg_split = raid_request_stats.Submitted_requests == 0 ? 0.0
		: (double)raid_request_stats.Total_subrequests_dispatched / (double)raid_request_stats.Submitted_requests;
	xmlwriter.Write_attribute_string("Average_Split_Count_Per_Request", std::to_string(avg_split));
	double write_request_split_amp = raid_request_stats.Submitted_write_requests == 0 ? 0.0
		: (double)Get_total_subrequest_write_sectors() / (double)raid_request_stats.Submitted_write_sectors;
	double write_subrequest_per_request = raid_request_stats.Submitted_write_requests == 0 ? 0.0 :
		(double)std::accumulate(per_ssd_stats.begin(), per_ssd_stats.end(), (uint64_t)0,
			[](uint64_t acc, const Per_SSD_Stats& s) { return acc + s.Submitted_write_subrequests; })
		/ (double)raid_request_stats.Submitted_write_requests;
	xmlwriter.Write_attribute_string("Logical_Write_Sector_Amplification", std::to_string(write_request_split_amp));
	xmlwriter.Write_attribute_string("Average_Write_SubRequests_Per_Write_Request", std::to_string(write_subrequest_per_request));

	xmlwriter.Write_attribute_string("Average_Request_Completion_Latency_us",
		std::to_string(avg_or_zero(raid_request_stats.Completed_requests, to_us(raid_request_stats.Sum_request_completion_latency))));
	xmlwriter.Write_attribute_string("Min_Request_Completion_Latency_us",
		std::to_string(to_us(min_or_zero(raid_request_stats.Min_request_completion_latency))));
	xmlwriter.Write_attribute_string("Max_Request_Completion_Latency_us",
		std::to_string(to_us(raid_request_stats.Max_request_completion_latency)));
	xmlwriter.Write_attribute_string("Average_SubRequest_Completion_Skew_us",
		std::to_string(avg_or_zero(raid_request_stats.Completed_requests, to_us(raid_request_stats.Sum_completion_skew))));
	xmlwriter.Write_attribute_string("Max_SubRequest_Completion_Skew_us",
		std::to_string(to_us(raid_request_stats.Max_completion_skew)));

	for (unsigned int disk_id = 0; disk_id < per_ssd_stats.size(); disk_id++) {
		const Per_SSD_Stats& stats = per_ssd_stats[disk_id];
		std::string disk_tag = tag + ".SSD";
		xmlwriter.Write_open_tag(disk_tag);

		xmlwriter.Write_attribute_string("SSD_ID", std::to_string(disk_id));
		xmlwriter.Write_attribute_string("Submitted_SubRequests", std::to_string(stats.Submitted_subrequests));
		xmlwriter.Write_attribute_string("Completed_SubRequests", std::to_string(stats.Completed_subrequests));
		xmlwriter.Write_attribute_string("Submitted_Read_SubRequests", std::to_string(stats.Submitted_read_subrequests));
		xmlwriter.Write_attribute_string("Submitted_Write_SubRequests", std::to_string(stats.Submitted_write_subrequests));
		xmlwriter.Write_attribute_string("Submitted_Sectors", std::to_string(stats.Submitted_sectors));
		xmlwriter.Write_attribute_string("Completed_Sectors", std::to_string(stats.Completed_sectors));
		xmlwriter.Write_attribute_string("Submitted_Read_Sectors", std::to_string(stats.Submitted_read_sectors));
		xmlwriter.Write_attribute_string("Submitted_Write_Sectors", std::to_string(stats.Submitted_write_sectors));
		xmlwriter.Write_attribute_string("Attributed_Host_Write_Sectors", std::to_string(stats.Attributed_host_write_sectors));
		xmlwriter.Write_attribute_string("Completed_Read_Sectors", std::to_string(stats.Completed_read_sectors));
		xmlwriter.Write_attribute_string("Completed_Write_Sectors", std::to_string(stats.Completed_write_sectors));
		xmlwriter.Write_attribute_string("Completed_Read_Transactions", std::to_string(stats.Completed_read_transactions));
		xmlwriter.Write_attribute_string("Completed_Write_Transactions", std::to_string(stats.Completed_write_transactions));
		xmlwriter.Write_attribute_string("Average_Read_Transaction_Turnaround_us", std::to_string(avg_or_zero(stats.Completed_read_transactions, to_us(stats.Sum_read_transaction_turnaround))));
		xmlwriter.Write_attribute_string("Average_Read_Transaction_Execution_us", std::to_string(avg_or_zero(stats.Completed_read_transactions, to_us(stats.Sum_read_transaction_execution))));
		xmlwriter.Write_attribute_string("Average_Read_Transaction_Transfer_us", std::to_string(avg_or_zero(stats.Completed_read_transactions, to_us(stats.Sum_read_transaction_transfer))));
		xmlwriter.Write_attribute_string("Average_Read_Transaction_Waiting_us", std::to_string(avg_or_zero(stats.Completed_read_transactions, to_us(stats.Sum_read_transaction_waiting))));
		xmlwriter.Write_attribute_string("Average_Write_Transaction_Turnaround_us", std::to_string(avg_or_zero(stats.Completed_write_transactions, to_us(stats.Sum_write_transaction_turnaround))));
		xmlwriter.Write_attribute_string("Average_Write_Transaction_Execution_us", std::to_string(avg_or_zero(stats.Completed_write_transactions, to_us(stats.Sum_write_transaction_execution))));
		xmlwriter.Write_attribute_string("Average_Write_Transaction_Transfer_us", std::to_string(avg_or_zero(stats.Completed_write_transactions, to_us(stats.Sum_write_transaction_transfer))));
		xmlwriter.Write_attribute_string("Average_Write_Transaction_Waiting_us", std::to_string(avg_or_zero(stats.Completed_write_transactions, to_us(stats.Sum_write_transaction_waiting))));
		xmlwriter.Write_attribute_string("Average_SubRequest_Latency_us",
			std::to_string(avg_or_zero(stats.Completed_subrequests, to_us(stats.Sum_subrequest_latency))));
		xmlwriter.Write_attribute_string("Min_SubRequest_Latency_us",
			std::to_string(to_us(min_or_zero(stats.Min_subrequest_latency))));
		xmlwriter.Write_attribute_string("Max_SubRequest_Latency_us",
			std::to_string(to_us(stats.Max_subrequest_latency)));

		xmlwriter.Write_close_tag();
	}

	xmlwriter.Write_attribute_string("SWANS_Enabled", swans_enabled ? "true" : "false");
	xmlwriter.Write_attribute_string("SWANS_State", swans_state_to_string(swans_policy_state));
	xmlwriter.Write_attribute_string("SWANS_State_Evaluation", wear_leveling_policy.Evaluation_name());
	xmlwriter.Write_attribute_string("SWANS_Redirect_Enabled", swans_enabled ? "true" : "false");
	xmlwriter.Write_attribute_string("SWANS_Extra_Zone_Enabled", zone_directory.Zone_count() > zone_directory.User_zone_count() ? "true" : "false");
	xmlwriter.Write_attribute_string("SWANS_Migration_Mode", migration_executor.On_demand() ? "ON_DEMAND" : "EAGER");
	xmlwriter.Write_attribute_string("Unmapped_Read_Policy", migration_executor.Limits().Ignore_unmapped_reads ? "IGNORE" : "INITIALIZE");
	xmlwriter.Write_attribute_string("RAID_Ignored_Unmapped_Read_Sectors", std::to_string(ignored_unmapped_read_sectors));
	xmlwriter.Write_attribute_string("SWANS_Migration_Fixed_Period", "0"); // Both modes use the common state-dependent epoch schedule.
	xmlwriter.Write_attribute_string("SWANS_Lazy_Offloaded_Pages", std::to_string(migration_executor.Lazy_offloaded_pages()));
	xmlwriter.Write_attribute_string("SWANS_Lazy_Preserved_Sectors", std::to_string(migration_executor.Lazy_preserved_sectors()));
	xmlwriter.Write_attribute_string("SWANS_Lazy_Copied_Pages", std::to_string(migration_executor.Lazy_copied_pages()));
	xmlwriter.Write_attribute_string("SWANS_Lazy_Deadline_Drains", "0");
	xmlwriter.Write_attribute_string("SWANS_Lazy_Handoff_Drains", std::to_string(migration_executor.Lazy_handoff_drains()));
	xmlwriter.Write_attribute_string("SWANS_Lazy_Cold_Write_Drains", std::to_string(migration_executor.Lazy_cold_write_drains()));
	xmlwriter.Write_attribute_string("SWANS_Lazy_Remaining_Pages", std::to_string(migration_executor.Lazy_remaining_pages()));
	xmlwriter.Write_attribute_string("SWANS_Mu_Unit", wear_leveling_policy.Metric() == "TEC"
		? "percent_points" : "write_bytes_normalized_by_balance_unit");
	xmlwriter.Write_attribute_string("SWANS_Last_Mu", std::to_string(swans_stats.Last_mu));
	xmlwriter.Write_attribute_string(wear_leveling_policy.Metric() == "TEC" ? "SWANS_Final_Mu_PctPoint" : "SWANS_Final_Mu_SDW", std::to_string(wear_leveling_policy.Current_mu()));
	xmlwriter.Write_attribute_string("SWANS_Epoch_Evaluations", std::to_string(swans_stats.Epoch_evaluations));
	xmlwriter.Write_attribute_string("SWANS_Normal_Epochs", std::to_string(swans_stats.Normal_epochs));
	xmlwriter.Write_attribute_string("SWANS_Redirect_Epochs", std::to_string(swans_stats.Redirect_epochs));
	xmlwriter.Write_attribute_string("SWANS_Migration_Epochs", std::to_string(swans_stats.Migration_epochs));
	xmlwriter.Write_attribute_string("SWANS_State_Transitions", std::to_string(swans_stats.State_transitions));
	xmlwriter.Write_attribute_string("SWANS_Redirect_Operations", std::to_string(swans_stats.Redirect_operations));
	xmlwriter.Write_attribute_string("SWANS_Migration_Operations", std::to_string(swans_stats.Migration_operations));
	xmlwriter.Write_attribute_string("SWANS_Migration_Aborted_By_EOL", std::to_string(swans_stats.Migration_aborted_by_eol));
	xmlwriter.Write_attribute_string("SWANS_Migration_Deferred_Requests_Aborted_By_EOL", std::to_string(swans_stats.Migration_deferred_requests_aborted_by_eol));
	xmlwriter.Write_attribute_string("SWANS_Migration_Barrier_Waits", std::to_string(swans_stats.Migration_barrier_waits));
	xmlwriter.Write_attribute_string("SWANS_Migration_History_Count", std::to_string(swans_migration_history.size()));
	xmlwriter.Write_attribute_string("SWANS_Buffered_Requests", std::to_string(swans_stats.Buffered_requests));
	xmlwriter.Write_attribute_string("SWANS_DMH_Buffered_Write_Requests", std::to_string(swans_stats.Buffered_write_requests));
	xmlwriter.Write_attribute_string("SWANS_DMH_Buffered_Write_Sectors", std::to_string(swans_stats.Buffered_write_sectors));
	xmlwriter.Write_attribute_string("SWANS_Replay_Requests", std::to_string(swans_stats.Replay_requests));
	xmlwriter.Write_attribute_string("SWANS_Replay_Requests_Reblocked", std::to_string(swans_stats.Replay_requests_reblocked));
	xmlwriter.Write_attribute_string("SWANS_Buffered_Write_Completions", std::to_string(swans_stats.Buffered_write_completions));
	xmlwriter.Write_attribute_string("SWANS_Migration_Waiting_Read_Requests", std::to_string(swans_stats.Migration_waiting_read_requests));
	xmlwriter.Write_attribute_string("SWANS_Migration_Waiting_Write_Requests", std::to_string(swans_stats.Migration_waiting_write_requests));
	xmlwriter.Write_attribute_string("SWANS_Migration_Total_Waiting_Time_us", std::to_string(to_us(swans_stats.Migration_total_waiting_time)));
	const uint64_t migration_waiting_requests = swans_stats.Migration_waiting_read_requests
		+ swans_stats.Migration_waiting_write_requests;
	xmlwriter.Write_attribute_string("SWANS_Migration_Average_Waiting_Time_us",
		std::to_string(migration_waiting_requests == 0 ? 0.0
			: to_us(swans_stats.Migration_total_waiting_time) / static_cast<double>(migration_waiting_requests)));
	xmlwriter.Write_attribute_string("SWANS_Migration_Max_Waiting_Time_us", std::to_string(to_us(swans_stats.Migration_max_waiting_time)));
	xmlwriter.Write_attribute_string("SWANS_Background_Read_IOs", std::to_string(swans_stats.Background_read_ios));
	xmlwriter.Write_attribute_string("SWANS_Background_Write_IOs", std::to_string(swans_stats.Background_write_ios));
	xmlwriter.Write_attribute_string("SWANS_Source_Discard_Requests", std::to_string(swans_stats.Source_discard_requests));
	xmlwriter.Write_attribute_string("SWANS_Source_Discard_Sectors", std::to_string(swans_stats.Source_discard_sectors));
	xmlwriter.Write_attribute_string("SWANS_Grabbed_Blocks", std::to_string(migration_executor.Grabbed_blocks()));
	xmlwriter.Write_attribute_string("SWANS_Restored_Blocks", std::to_string(migration_executor.Restored_blocks()));
	xmlwriter.Write_attribute_string("SWANS_Discarded_Source_Blocks", std::to_string(migration_executor.Discarded_source_blocks()));
	xmlwriter.Write_attribute_string("SWANS_Discarded_Source_Sectors", std::to_string(migration_executor.Discarded_source_sectors()));
	xmlwriter.Write_attribute_string("SWANS_Dirty_Buffer_Blocks", std::to_string(migration_executor.Dirty_blocks()));
	xmlwriter.Write_attribute_string("SWANS_Working_Queue_Max_Depth", std::to_string(migration_executor.Max_queue_depth()));
	xmlwriter.Write_attribute_string("SWANS_Buffered_Inflight", std::to_string(migration_executor.Buffered_count()));
	xmlwriter.Write_attribute_string("SWANS_Working_Queue_Limit_Requests_Per_Task", std::to_string(migration_executor.Queue_limit()));
	xmlwriter.Write_attribute_string("SWANS_Working_Queue_Total_Max_Depth", std::to_string(migration_executor.Peak_total_queue_depth()));
	xmlwriter.Write_attribute_string("SWANS_Working_Queue_Peak_Request_Bytes", std::to_string(migration_executor.Peak_queued_request_bytes()));
	xmlwriter.Write_attribute_string("SWANS_Working_Queue_Current_Request_Bytes", std::to_string(migration_executor.Queued_request_bytes()));
	xmlwriter.Write_attribute_string("SWANS_Copy_Buffer_Peak_Logical_Bytes", std::to_string(migration_executor.Peak_copy_buffer_bytes()));
	xmlwriter.Write_attribute_string("SWANS_Copy_Buffer_Current_Logical_Bytes", std::to_string(migration_executor.Copy_buffer_bytes()));
	xmlwriter.Write_attribute_string("SWANS_Blocked_Requests_Peak", std::to_string(peak_blocked_requests));
	xmlwriter.Write_attribute_string("SWANS_Buffered_Write_Completion_Mode", "DEFERRED");
	xmlwriter.Write_attribute_string("SWANS_Backpressure_Events", std::to_string(migration_executor.Backpressure_events()));
	xmlwriter.Write_attribute_string("SWANS_Blocked_Requests", std::to_string(blocked_user_requests.size()));
	xmlwriter.Write_attribute_string("SWANS_Migration_Active", migration_executor.Has_inflight() ? "true" : "false");
	xmlwriter.Write_attribute_string("SWANS_Migrating_Zones", std::to_string(zone_directory.Migrating_zone_count()));
	xmlwriter.Write_attribute_string("SWANS_Mapping_Entries", std::to_string(zone_directory.Zone_count()));
	uint64_t empty_user_zones = 0, valid_user_sectors = 0;
	for (uint64_t zone = 0; zone < zone_directory.User_zone_count(); ++zone) {
		if (zone_directory.Is_empty(zone)) ++empty_user_zones;
		valid_user_sectors += zone_directory.Zone_valid_sectors(zone);
	}
	xmlwriter.Write_attribute_string("SWANS_Empty_User_Zones", std::to_string(empty_user_zones));
	xmlwriter.Write_attribute_string("SWANS_Valid_User_Sectors", std::to_string(valid_user_sectors));
	xmlwriter.Write_attribute_string("SWANS_Mapping_Duplicate_Physical_Locations",
		std::to_string(zone_directory.Duplicate_physical_location_count()));

	const uint64_t actual_write_bytes = wear_leveling_policy.Total_actual_write_bytes();
	std::string policy_stats_tag = tag + ".SWANSPolicyStatistics";
	xmlwriter.Write_open_tag(policy_stats_tag);
	xmlwriter.Write_attribute_string("Statistics_Domain", "OBSERVED_HOST_AND_COMPLETED_MIGRATION_LOGICAL_WRITES");
	xmlwriter.Write_attribute_string("Count_Unit", "byte");
	xmlwriter.Write_attribute_string("Balance_Unit_Bytes", std::to_string(wear_leveling_policy.Balance_unit_bytes()));
	xmlwriter.Write_attribute_string("Threshold_Unit", wear_leveling_policy.Mu_unit());
	xmlwriter.Write_attribute_string("Mu_Calculation", "population_standard_deviation");
	xmlwriter.Write_attribute_string("Precautionary_Threshold",
		std::to_string(wear_leveling_policy.Precautionary_threshold()));
	xmlwriter.Write_attribute_string(wear_leveling_policy.Trigger() == "DYNAMIC_WEAR" ? "Legacy_Critical_Threshold_Unused" : "Critical_Threshold",
		std::to_string(wear_leveling_policy.Critical_threshold()));
	xmlwriter.Write_attribute_string("Migration_Wear_Metric", wear_leveling_policy.Trigger() == "DYNAMIC_WEAR" ? wear_metric_name : wear_leveling_policy.Metric());
	xmlwriter.Write_attribute_string("Selection_Metric", wear_leveling_policy.Metric());
    xmlwriter.Write_attribute_string("Placement_Redirect_Metric", wear_leveling_policy.Metric());
    xmlwriter.Write_attribute_string("Evaluation_Schedule", "COMMON_STATE_EPOCHS_FRESH_HOST_WRITES_FOR_NEW_MIGRATION");
	xmlwriter.Write_attribute_string("Mu_Unit", wear_leveling_policy.Mu_unit());
	xmlwriter.Write_attribute_string("Zone_Selection", wear_leveling_policy.Selection());
	if (wear_leveling_policy.Trigger() == "DYNAMIC_WEAR") {
		const double alpha = wear_leveling_policy.Pwl_alpha();
		xmlwriter.Write_attribute_double("PWL_Alpha", alpha);
		xmlwriter.Write_attribute_double("PWL_Initial_Threshold_Percent", 100.0 * alpha);
		xmlwriter.Write_attribute_string("Migration_Trigger", "Wear_i &gt; (1 - PWL_Alpha) * Wear_avg + PWL_Alpha * Wear_max");
	} else {
		xmlwriter.Write_attribute_string("Migration_Trigger", "Mu &gt;= Critical_Threshold");
	}
	xmlwriter.Write_attribute_string("Wear_Unit", "lifetime_consumed_fraction");
	xmlwriter.Write_attribute_string("Wear_Max", std::to_string(RAID_Policy::WearSnapshot::Maximum()));
	xmlwriter.Write_attribute_string("Last_Evaluation_Wear_Valid", swans_last_decision.Wear_valid ? "true" : "false");
	if (swans_last_decision.Wear_valid) {
		xmlwriter.Write_attribute_string("Last_Evaluation_Wear_Average", std::to_string(swans_last_decision.Wear_average));
		xmlwriter.Write_attribute_double("Last_Evaluation_Wear_Threshold", swans_last_decision.Wear_threshold);
	}
	xmlwriter.Write_attribute_string("Last_Mu", std::to_string(swans_stats.Last_mu));
	xmlwriter.Write_attribute_string(wear_leveling_policy.Metric() == "TEC" ? "Final_Mu_PctPoint" : "Final_Mu_SDW", std::to_string(wear_leveling_policy.Current_mu()));
	xmlwriter.Write_attribute_string("Total_Observed_Host_Write_Bytes",
		std::to_string(wear_leveling_policy.Total_observed_host_write_bytes()));
	xmlwriter.Write_attribute_string("Total_Completed_Migration_Write_Bytes",
		std::to_string(wear_leveling_policy.Total_observed_migration_write_bytes()));
	xmlwriter.Write_attribute_string("Total_Actual_Write_Bytes", std::to_string(actual_write_bytes));
	for (unsigned int disk_id = 0; disk_id < ssd_count; disk_id++) {
		std::string policy_ssd_tag = policy_stats_tag + ".SSD";
		xmlwriter.Write_open_tag(policy_ssd_tag);
		xmlwriter.Write_attribute_string("SSD_ID", std::to_string(disk_id));
		xmlwriter.Write_attribute_string("Actual_Write_Bytes",
			std::to_string(wear_leveling_policy.Actual_write_bytes(disk_id)));
		if (swans_last_decision.Wear_valid)
			xmlwriter.Write_attribute_string("Last_Evaluation_Wear", std::to_string(swans_last_decision.Wear_values[disk_id]));
		xmlwriter.Write_attribute_string("Observed_Host_Write_Bytes",
			std::to_string(wear_leveling_policy.Observed_host_write_bytes(disk_id)));
		xmlwriter.Write_attribute_string("Completed_Migration_Write_Bytes",
			std::to_string(wear_leveling_policy.Observed_migration_write_bytes(disk_id)));
		xmlwriter.Write_close_tag();
	}
	xmlwriter.Write_close_tag();

	std::string physical_io_tag = tag + ".SWANSPhysicalIOStatistics";
	xmlwriter.Write_open_tag(physical_io_tag);
	xmlwriter.Write_attribute_string("Statistics_Domain", "COMPLETED_MIGRATION_LBA_IO_NOT_NAND");
	xmlwriter.Write_attribute_string("NAND_Wear_Statistics_Location", "RAIDDevice.WearLeveling");
	xmlwriter.Write_attribute_string("Total_Migration_Restore_Write_Bytes",
		std::to_string(wear_leveling_policy.Total_observed_migration_write_bytes()));
	for (unsigned int disk_id = 0; disk_id < ssd_count; disk_id++) {
		std::string physical_io_ssd_tag = physical_io_tag + ".SSD";
		xmlwriter.Write_open_tag(physical_io_ssd_tag);
		xmlwriter.Write_attribute_string("SSD_ID", std::to_string(disk_id));
		xmlwriter.Write_attribute_string("Host_Write_Sectors_Attributed",
			std::to_string(Get_ssd_attributed_host_write_sectors(disk_id)));
		xmlwriter.Write_attribute_string("Completed_Migration_Restore_Write_Bytes",
			std::to_string(wear_leveling_policy.Observed_migration_write_bytes(disk_id)));
		xmlwriter.Write_close_tag();
	}
	xmlwriter.Write_close_tag();

	for (size_t i = 0; i < swans_migration_history.size(); i++) {
		const Swans_Migration_Record& record = swans_migration_history[i];
		const std::string record_tag = "SWANS_Migration_Record_" + std::to_string(i);
		xmlwriter.Write_open_tag(record_tag);
        xmlwriter.Write_attribute_string("Completed_Copy_Read_Sectors", std::to_string(record.Completed_copy_read_sectors));
        xmlwriter.Write_attribute_string("Completed_Copy_Write_Sectors", std::to_string(record.Completed_copy_write_sectors));
        xmlwriter.Write_attribute_string("Discarded_Source_Range_Sectors", std::to_string(record.Discarded_range_sectors));
        xmlwriter.Write_attribute_string("Sequence", std::to_string(record.Sequence));
		xmlwriter.Write_attribute_string("Start_Time", std::to_string(record.Start_time));
		xmlwriter.Write_attribute_string("End_Time", std::to_string(record.End_time));
		xmlwriter.Write_attribute_string("Status", record.Status);
		xmlwriter.Write_attribute_string("Mode", record.Reserve_zone == RAID_Policy::INVALID_ZONE_ID ? "EMPTY_DESTINATION" : "op_zone_migration");
		xmlwriter.Write_attribute_string("Execution_Mode", migration_executor.On_demand() ? "ON_DEMAND" : "EAGER");
		xmlwriter.Write_attribute_string("Forced_Drain", record.Force_reason == "NONE" ? "false" : "true");
		xmlwriter.Write_attribute_string("Force_Reason", record.Force_reason);
		xmlwriter.Write_attribute_string("Force_Time_ns", std::to_string(record.Force_time));
		xmlwriter.Write_attribute_string("Reserve_Zone", record.Reserve_zone == RAID_Policy::INVALID_ZONE_ID ? "NONE" : std::to_string(record.Reserve_zone));
		xmlwriter.Write_attribute_string("Cold_Copy_Sectors", std::to_string(record.Cold_copy_sectors));
		xmlwriter.Write_attribute_string("Duration_ns", std::to_string(record.End_time >= record.Start_time ? record.End_time - record.Start_time : 0));
		xmlwriter.Write_attribute_string("Hot_SSD", std::to_string(record.Hot_ssd));
		xmlwriter.Write_attribute_string("Source_Wear", std::to_string(record.Source_wear));
		xmlwriter.Write_attribute_string("Destination_Wear", std::to_string(record.Destination_wear));
		xmlwriter.Write_attribute_string("Wear_Average", std::to_string(record.Wear_average));
		xmlwriter.Write_attribute_double("Wear_Threshold", record.Wear_threshold);
		xmlwriter.Write_attribute_string("Cold_SSD", std::to_string(record.Cold_ssd));
		xmlwriter.Write_attribute_string("Hot_Zone", std::to_string(record.Hot_zone));
		xmlwriter.Write_attribute_string("Cold_Zone", std::to_string(record.Cold_zone));
		xmlwriter.Write_attribute_string("First_Stream_ID", std::to_string(record.First_stream_id));
		xmlwriter.Write_attribute_string("Stream_Count", std::to_string(record.Stream_count));
		xmlwriter.Write_attribute_string("First_Source_Disk", std::to_string(record.First_source_disk));
		xmlwriter.Write_attribute_string("First_Destination_Disk", std::to_string(record.First_destination_disk));
		xmlwriter.Write_attribute_string("First_Source_LBA", std::to_string(record.First_source_lba));
		xmlwriter.Write_attribute_string("First_Destination_LBA", std::to_string(record.First_destination_lba));
		xmlwriter.Write_attribute_string("Copy_Blocks", std::to_string(record.Copy_blocks));
		xmlwriter.Write_attribute_string("Copy_Sectors", std::to_string(record.Copy_sectors));
		xmlwriter.Write_attribute_string("Initial_Hot_Valid_Pages", std::to_string(record.Initial_hot_valid_pages));
		xmlwriter.Write_attribute_string("Initial_Cold_Valid_Pages", std::to_string(record.Initial_cold_valid_pages));
		xmlwriter.Write_attribute_string("Initial_Total_Valid_Pages", std::to_string(record.Initial_total_valid_pages()));
		xmlwriter.Write_close_tag();
	}

	xmlwriter.Write_close_tag();
}

uint64_t RAID_Controller::Get_total_host_write_sectors() const
{
	return raid_request_stats.Submitted_write_sectors;
}

uint64_t RAID_Controller::Get_total_subrequest_write_sectors() const
{
	uint64_t total = 0;
	for (size_t i = 0; i < per_ssd_stats.size(); i++) {
		total += per_ssd_stats[i].Submitted_write_sectors;
	}
	return total;
}

uint64_t RAID_Controller::Get_ssd_subrequest_write_sectors(unsigned int disk_id) const
{
	if (disk_id >= per_ssd_stats.size()) {
		return 0;
	}
	return per_ssd_stats[disk_id].Submitted_write_sectors;
}

uint64_t RAID_Controller::Get_total_attributed_host_write_sectors() const
{
	uint64_t total = 0;
	for (size_t i = 0; i < per_ssd_stats.size(); i++) {
		total += per_ssd_stats[i].Attributed_host_write_sectors;
	}
	return total;
}

uint64_t RAID_Controller::Get_ssd_attributed_host_write_sectors(unsigned int disk_id) const
{
	if (disk_id >= per_ssd_stats.size()) {
		return 0;
	}
	return per_ssd_stats[disk_id].Attributed_host_write_sectors;
}

void RAID_Controller::Observe_trace_prefill(stream_id_type stream, LHA_type global_lba)
{
    if (!swans_enabled) return;
    Register_trace_initial_sector(stream, global_lba);
}

void RAID_Controller::Rebase_trace_measurement(sim_time_type offset)
{
    next_policy_evaluation_time += offset;
    if (swans_scheduled_event) swans_scheduled_event_time += offset;
}
