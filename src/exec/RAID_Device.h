#ifndef RAID_DEVICE_H
#define RAID_DEVICE_H

#include <vector>
#include <map>
#include <tuple>
#include <memory>
#include "../host/IO_Flow_Trace_Based.h"
#include <fstream>
#include "../ssd/TEC_Wear.h"
#include "../sim/Sim_Object.h"
#include "../sim/Sim_Reporter.h"
#include "../ssd/Host_Interface_Base.h"
#include "../host/PCIe_Switch.h"
#include "../utils/Workload_Statistics.h"
#include "Device_Parameter_Set.h"
#include "IO_Flow_Parameter_Set.h"
#include "RAID_Controller.h"
#include "SSD_Device.h"
#include "Storage_Device.h"

class RAID_Device : public MQSimEngine::Sim_Object, public MQSimEngine::Sim_Reporter, public Storage_Device
{
public:
	RAID_Device(Device_Parameter_Set* parameters, std::vector<IO_Flow_Parameter_Set*>* io_flows);
	~RAID_Device();

	SSD_Components::Host_Interface_Base* Host_interface;
	SSD_Components::Host_Interface_Base* Get_host_interface() override { return Host_interface; }

	void Attach_to_host(Host_Components::PCIe_Switch* pcie_switch) override;
	void Perform_preconditioning(std::vector<Utils::Workload_Statistics*> workload_stats) override;
	void Initialize_io_streams(const std::vector<Host_Components::IO_Flow_Base*>& io_flows,
		Host_Components::SATA_HBA* sata_hba) override;
    void Prepare_trace_data(const std::vector<Host_Components::IO_Flow_Base*>& flows);
	// Device state files (Device_State.cpp): a later run can start at time zero from
	// the NAND, mapping and SWANS zone state that this run leaves behind.
	void Load_initial_state(const std::vector<IO_Flow_Parameter_Set*>& flows);
	void Check_final_state_request(const std::vector<IO_Flow_Parameter_Set*>& flows) const;
	void Save_final_state(const std::vector<IO_Flow_Parameter_Set*>& flows);
	void Start_simulation();
	void Configure_trace_prefill(const std::vector<Host_Components::IO_Flow_Base*>& flows);
	void Configure_telemetry_output(const std::string& prefix);
	void Validate_simulation_config();
	void Execute_simulator_event(MQSimEngine::Sim_Event* event);
	void Report_results_in_XML(std::string name_prefix, Utils::XmlWriter& xmlwriter) override;
	unsigned int Get_no_of_LHAs_in_an_NVM_write_unit() override;
	LPA_type Convert_host_logical_address_to_device_address(LHA_type lha) override;
	page_status_type Find_NVM_subunit_access_bitmap(LHA_type lha) override;

private:
    uint64_t trace_analyzed_requests=0, trace_initial_pages=0, trace_initial_sectors=0;
    std::ofstream task_progress;
    bool Try_stop_for_gc_no_space();
    void Report_gc_no_space_XML(Utils::XmlWriter&) const;
    std::vector<Host_Components::IO_Flow_Base*> gc_no_space_flows;
	struct SSD_Observation {
		uint64_t Programs = 0, Erases = 0, Bad_blocks = 0, Host_bytes = 0, Programmed_bytes = 0;
		uint64_t Valid_pages = 0, Free_pages = 0, Free_blocks = 0;
		double Block_program_SD = 0, Block_erase_SD = 0;
		unsigned int Min_erase_count = 0, Max_erase_count = 0;
		double Mean_erase_count = 0, Bad_block_wear_percent = 0;
		SSD_Components::TECWearSnapshot Wear;
		double Remaining_op_ratio = 0;
	};
	struct Snapshot {
		sim_time_type Time = 0;
		RAID_Controller::Observation Host{};
		std::vector<SSD_Observation> SSDs;
	};
	using State_Properties = std::vector<std::pair<std::string, std::string>>;
	State_Properties State_layout(const std::vector<IO_Flow_Parameter_Set*>& flows) const;
	void Archive_devices(Utils::State_Archive& archive);
	void Report_initial_state(const std::string& name, Utils::XmlWriter& writer) const;
	bool initial_state_loaded = false;
	State_Properties initial_state_info;
	Snapshot initial_state_snapshot;
	double logical_blocks_per_ssd = 0;
	bool telemetry_enabled = false, eol_captured = false;
	sim_time_type telemetry_period = 0, next_telemetry_time = 0;
	uint64_t telemetry_samples = 0;
	std::string telemetry_path;
	std::ofstream telemetry;
	std::ofstream migration_events;
	uint64_t migration_event_samples = 0;
	Snapshot eol_snapshot;
	Snapshot Capture_snapshot(sim_time_type time, bool detailed) const;
	void Emit_snapshot(const std::string& event, uint64_t migration, const Snapshot& sample);
	void Emit_migration_event(const std::string& event, uint64_t migration, const Snapshot& sample);
	void Write_snapshot_XML(const std::string& tag, const Snapshot& sample, Utils::XmlWriter& xmlwriter) const;
    using Prefill_Key = std::tuple<unsigned int, stream_id_type, LPA_type>;
    struct Prefill_Scan {
        std::map<Prefill_Key, page_status_type> Written;
        std::map<Prefill_Key, std::map<unsigned, uint64_t>> First_reads;
    };
    struct Prefill_Write { Prefill_Key Key; page_status_type Mask; };
    bool trace_prefill_enabled = false;
    std::vector<Host_Components::IO_Flow_Trace_Based*> trace_prefill_flows;
    std::map<Prefill_Key, page_status_type> trace_prefill_required;
    std::vector<Prefill_Write> trace_prefill_writes;
    uint64_t trace_prefill_file_requests = 0, trace_prefill_executable_requests = 0;
    uint64_t trace_prefill_sectors = 0, trace_prefill_written_sectors = 0, trace_prefill_completed = 0;
    uint64_t trace_prefill_mapping_errors = 0;
    struct Prefill_NAND_Statistics { uint64_t Reads = 0, Programs = 0, Erases = 0; };
    Prefill_NAND_Statistics trace_prefill_nand, trace_measured_nand;
    size_t trace_prefill_next = 0;
    bool trace_prefill_outstanding = false;
    Snapshot trace_prefill_baseline;
    uint64_t trace_prefill_gc = 0, trace_prefill_wl = 0, trace_prefill_map_reads = 0, trace_prefill_map_writes = 0;
    void Scan_trace_prefill(Prefill_Scan& scan, stream_id_type stream, uint64_t ordinal, LHA_type start, unsigned count, bool write);
    void Begin_trace_prefill();
    void Submit_trace_prefill();
    void Complete_trace_prefill(SSD_Components::User_Request* request);
    void Finish_trace_prefill();
    void Report_trace_prefill(const std::string& name, Utils::XmlWriter& writer) const;
	unsigned int ssd_count;
	unsigned int stripe_unit_lba;
	std::vector<Device_Parameter_Set> ssd_configs;
	std::vector<SSD_Device*> ssds;
	RAID_Controller* raid_controller;
};

#endif
