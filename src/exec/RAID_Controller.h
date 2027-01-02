#ifndef RAID_CONTROLLER_H
#define RAID_CONTROLLER_H

#include <functional>
#include <deque>
#include <limits>
#include <unordered_map>
#include <vector>
#include "../policy/migration_executor.h"
#include "../policy/wear_leveling_policy.h"
#include "../policy/zone_directory.h"
#include "../ssd/Data_Cache_Manager_Base.h"
#include "../ssd/SSD_Defs.h"
#include "../ssd/User_Request.h"

class SSD_Device;
namespace Utils { class XmlWriter; class State_Archive; }

struct RAID_Sub_Request
{
	unsigned int Disk_id;
	LHA_type Start_LBA;
	unsigned int LBA_count;
	uint64_t Zone_id;
	unsigned int Stripe_offset;
	page_status_type Page_sector_mask;
};

class RAID_Controller : public SSD_Components::Data_Cache_Manager_Base
{
public:
	RAID_Controller(const sim_object_id_type& id,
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
		LHA_type total_logical_lha_count, bool reserve_zone = false, LHA_type backend_lha_count = 0);

	void Set_backend_ssds(const std::vector<SSD_Device*>& ssds);
    void Register_trace_initial_sector(stream_id_type stream, LHA_type host_lba);
	void Register_preconditioned_data(unsigned int sectors_per_page);
	void Configure_wear_policy(const std::string& metric, const std::string& trigger,
		const std::string& selection, double precautionary, double critical, double pwl_alpha = 0.5);
	void Advance_zone_popularity(sim_time_type now) { zone_directory.Advance_popularity(now); }
	void Configure_zone_popularity(const std::string& mode, sim_time_type period);
	void Configure_migration_limits(const RAID_Policy::MigrationLimits& limits);
	// Replace only the provider to add a new lifetime estimator; trigger stays unchanged.
	void Set_wear_metric_provider(const std::string& name,
		std::function<RAID_Policy::WearSnapshot()> provider);
	void Set_submit_callback(std::function<void(unsigned int, SSD_Components::User_Request*)> callback);
	void Set_complete_callback(std::function<void(SSD_Components::User_Request*)> callback);

	void Submit(SSD_Components::User_Request* request);
	void Notify_sub_request_completed(SSD_Components::User_Request* sub_request);
	void Notify_sub_transaction_completed(unsigned int disk_id, SSD_Components::NVM_Transaction* transaction);
	void Observe_trace_prefill(stream_id_type stream, LHA_type global_lba);
	void Rebase_trace_measurement(sim_time_type offset);
	void Map(LHA_type lba, unsigned int& disk_id, LHA_type& physical_lba) const;
	std::vector<RAID_Sub_Request> Split(LHA_type lba, unsigned int lba_count, SSD_Components::UserRequestType type,
		stream_id_type stream_id, const io_request_id_type& request_id = {});
	void Do_warmup(std::vector<Utils::Workload_Statistics*> workload_stats) override;
	void Execute_simulator_event(MQSimEngine::Sim_Event* event) override;
	void Report_results_in_XML(std::string name_prefix, Utils::XmlWriter& xmlwriter) const;
	uint64_t Get_total_host_write_sectors() const;
	uint64_t Get_total_subrequest_write_sectors() const;
	uint64_t Get_ssd_subrequest_write_sectors(unsigned int disk_id) const;
	uint64_t Get_total_attributed_host_write_sectors() const;
	uint64_t Get_ssd_attributed_host_write_sectors(unsigned int disk_id) const;
	struct Observation {
		uint64_t Completed_requests, Completed_write_requests, Completed_write_bytes;
		uint64_t Queue_depth, Queue_bytes, Copy_buffer_bytes, Blocked_requests;
		uint64_t Migrations, Redirects;
		double Mu;
		std::string State;
	};
    bool Can_confirm_gc_no_space() const;
    bool Has_pending_host_write() const;
    std::function<bool()> No_space_check;
	Observation Get_observation();
	std::function<void(const std::string&, uint64_t)> Observation_event;
	std::function<bool()> Host_has_pending_io;
    std::function<void(uint64_t, const std::string&, uint64_t, uint64_t, uint64_t)> Progress_event;

	struct Swans_Migration_Record
	{
		double Source_wear = 0, Destination_wear = 0, Wear_average = 0, Wear_threshold = 0;
		uint64_t Sequence = 0;
        uint64_t Completed_copy_read_sectors=0, Completed_copy_write_sectors=0, Discarded_range_sectors=0;
		sim_time_type Start_time = 0;
		sim_time_type End_time = 0;
		std::string Status = "ACTIVE";
		std::string Force_reason = "NONE";
		sim_time_type Force_time = 0;
		uint64_t Hot_zone = 0;
		uint64_t Cold_zone = 0;
		uint64_t Reserve_zone = RAID_Policy::INVALID_ZONE_ID;
		uint64_t Cold_copy_sectors = 0;
		unsigned int Hot_ssd = 0;
		unsigned int Cold_ssd = 0;
		unsigned int First_source_disk = 0;
		unsigned int First_destination_disk = 0;
		stream_id_type First_stream_id = 0;
		uint64_t Stream_count = 0;
		LHA_type First_source_lba = 0;
		LHA_type First_destination_lba = 0;
		uint64_t Copy_blocks = 0;
		uint64_t Copy_sectors = 0;
		uint64_t Initial_hot_valid_pages = 0;
		uint64_t Initial_cold_valid_pages = 0;
		uint64_t Initial_total_valid_pages() const { return Initial_hot_valid_pages + Initial_cold_valid_pages; }
	};
	const Swans_Migration_Record& Get_migration_record(uint64_t sequence) const {
		return swans_migration_history.at(sequence);
	}
	bool Lazy_migration_enabled() const { return migration_executor.On_demand(); }
	// Device state files (Device_State.cpp)
	bool Is_quiescent() const;
	bool Has_home_zone_placement() const { return !swans_enabled || zone_directory.Has_home_placement(); }
	const std::string& Zone_popularity_mode() const { return zone_directory.Popularity_mode(); }
	void Archive_state(Utils::State_Archive& archive);

private:
	struct Inflight_Entry
	{
		unsigned int Pending = 0;
		unsigned int Total_sub_requests = 0;
		sim_time_type Submit_time = 0;
		sim_time_type Min_subrequest_latency = std::numeric_limits<sim_time_type>::max();
		sim_time_type Max_subrequest_latency = 0;
	};

	struct Sub_Request_Metadata
	{
		SSD_Components::User_Request* Parent = nullptr;
		unsigned int Disk_id = 0;
		unsigned int Size_in_sectors = 0;
		uint64_t Zone_id = std::numeric_limits<uint64_t>::max();
		SSD_Components::UserRequestType Type = SSD_Components::UserRequestType::READ;
		sim_time_type Submit_time = 0;
		bool Is_background = false;
		uint64_t Migration_task_index = 0;
		bool Migration_is_write = false;
		uint64_t Lazy_generation = 0;
	};

	struct Per_SSD_Stats
	{
		uint64_t Submitted_subrequests = 0;
		uint64_t Completed_subrequests = 0;
		uint64_t Submitted_read_subrequests = 0;
		uint64_t Submitted_write_subrequests = 0;
		uint64_t Submitted_sectors = 0;
		uint64_t Completed_sectors = 0;
		uint64_t Submitted_read_sectors = 0;
		uint64_t Submitted_write_sectors = 0;
		uint64_t Attributed_host_write_sectors = 0;
		uint64_t Completed_read_sectors = 0;
		uint64_t Completed_write_sectors = 0;
		uint64_t Completed_read_transactions = 0;
		uint64_t Completed_write_transactions = 0;
		sim_time_type Sum_read_transaction_turnaround = 0;
		sim_time_type Sum_read_transaction_execution = 0;
		sim_time_type Sum_read_transaction_transfer = 0;
		sim_time_type Sum_read_transaction_waiting = 0;
		sim_time_type Sum_write_transaction_turnaround = 0;
		sim_time_type Sum_write_transaction_execution = 0;
		sim_time_type Sum_write_transaction_transfer = 0;
		sim_time_type Sum_write_transaction_waiting = 0;
		sim_time_type Sum_subrequest_latency = 0;
		sim_time_type Min_subrequest_latency = std::numeric_limits<sim_time_type>::max();
		sim_time_type Max_subrequest_latency = 0;
	};

	struct RAID_Request_Stats
	{
		uint64_t Submitted_requests = 0;
		uint64_t Completed_requests = 0;
		uint64_t Completed_write_requests = 0;
		uint64_t Submitted_read_requests = 0;
		uint64_t Submitted_write_requests = 0;
		uint64_t Total_subrequests_dispatched = 0;
		uint64_t Submitted_read_sectors = 0;
		uint64_t Submitted_write_sectors = 0;
		uint64_t Completed_read_sectors = 0;
		uint64_t Completed_write_sectors = 0;
		sim_time_type Sum_request_completion_latency = 0;
		sim_time_type Min_request_completion_latency = std::numeric_limits<sim_time_type>::max();
		sim_time_type Max_request_completion_latency = 0;
		sim_time_type Sum_completion_skew = 0;
		sim_time_type Max_completion_skew = 0;
	};

	struct Swans_Stats
	{
		uint64_t Epoch_evaluations = 0;
		uint64_t Normal_epochs = 0;
		uint64_t Redirect_epochs = 0;
		uint64_t Migration_epochs = 0;
		uint64_t State_transitions = 0;
		uint64_t Redirect_operations = 0;
		uint64_t Migration_operations = 0;
		uint64_t Migration_aborted_by_eol = 0;
		uint64_t Migration_deferred_requests_aborted_by_eol = 0;
		uint64_t Migration_barrier_waits = 0;
		uint64_t Buffered_requests = 0;
		uint64_t Buffered_write_requests = 0;
		uint64_t Buffered_write_sectors = 0;
		uint64_t Replay_requests = 0;
		uint64_t Replay_requests_reblocked = 0;
		uint64_t Buffered_write_completions = 0;
		uint64_t Migration_waiting_read_requests = 0;
		uint64_t Migration_waiting_write_requests = 0;
		sim_time_type Migration_total_waiting_time = 0;
		sim_time_type Migration_max_waiting_time = 0;
		uint64_t Background_read_ios = 0;
		uint64_t Background_write_ios = 0;
		uint64_t Source_discard_requests = 0;
		uint64_t Source_discard_sectors = 0;
		double Last_mu = 0.0;
	};



	unsigned int ssd_count;
	unsigned int stripe_unit_lba;
	uint64_t swans_zone_size_lba;
	uint64_t swans_balance_unit_bytes;
	std::function<void(unsigned int, SSD_Components::User_Request*)> submit_callback;
	std::function<void(SSD_Components::User_Request*)> complete_callback;
	std::unordered_map<io_request_id_type, Inflight_Entry> inflight;
	std::unordered_map<io_request_id_type, Sub_Request_Metadata> subrequest_metadata_by_id;
	std::vector<SSD_Device*> backend_ssds;
	std::vector<Per_SSD_Stats> per_ssd_stats;
	RAID_Request_Stats raid_request_stats;

	bool swans_enabled;
	sim_time_type swans_epoch_default;
	sim_time_type swans_epoch_placement;
	sim_time_type swans_epoch_migration;
	sim_time_type swans_poll_interval;
	sim_time_type next_policy_evaluation_time;
    uint64_t last_migration_evaluation_host_bytes = 0;
	MQSimEngine::Sim_Event* swans_scheduled_event;
	sim_time_type swans_scheduled_event_time;
	RAID_Policy::PolicyState swans_policy_state;
	RAID_Policy::PolicyDecision swans_last_decision;
	bool lazy_handoff_pending = false;
	RAID_Policy::ZoneDirectory zone_directory;
	RAID_Policy::WearLevelingPolicy wear_leveling_policy;
	std::string wear_metric_name = "BAD_BLOCK_COUNT";
	std::function<RAID_Policy::WearSnapshot()> wear_metric_provider;
	RAID_Policy::MigrationExecutor migration_executor;
	Swans_Stats swans_stats;
	std::vector<Swans_Migration_Record> swans_migration_history;
	std::deque<SSD_Components::User_Request*> blocked_user_requests;
	uint64_t peak_blocked_requests = 0;
	uint64_t preconditioned_valid_sectors = 0;
	uint64_t ignored_unmapped_read_sectors = 0;

	SSD_Components::User_Request* Create_sub_request(const SSD_Components::User_Request* original, const RAID_Sub_Request& part) const;
	io_request_id_type Submit_background_copy(const RAID_Policy::StripeCopyPlan& copy, bool is_write, uint64_t task_index);
	bool Discard_migration_source(const RAID_Policy::StripeCopyPlan& copy, uint64_t task_index);
	void Observe_buffered_hot_write(const RAID_Policy::MigrationTask& task, const SSD_Components::User_Request* request);
	void Complete_buffered_user_request(SSD_Components::User_Request* request);
	void Try_replay_blocked_requests();
	unsigned int Swans_mapping_chunk_length(const RAID_Policy::ZoneResolveResult& resolved, unsigned int remaining) const;
	std::vector<uint64_t> Collect_zone_ids(LHA_type lba, unsigned int lba_count,
		bool read = false) const;
	bool Maybe_apply_redirect(uint64_t zone_id);
	std::vector<RAID_Policy::MigrationTask> Build_migration_tasks(const std::vector<RAID_Policy::MigrationOp>& ops) const;
	bool Has_inflight_user_io_on_migrating_zone() const;
	void Handle_end_of_life();
	void Schedule_swans_event(sim_time_type fire_time, bool progress = true);
	void Evaluate_swans_policy(sim_time_type now);
	bool Start_swans_migrations(const std::vector<RAID_Policy::MigrationOp>& ops, sim_time_type now);
	void Handle_swans_event();
	void process_new_user_request(SSD_Components::User_Request* user_request) override;
};

#endif
