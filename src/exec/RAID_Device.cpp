#include "RAID_Device.h"
#include "../host/IO_Flow_Trace_Based.h"
#include "../ssd/Address_Mapping_Unit_Page_Level.h"
#include <map>
#include <tuple>
#include "SWANS_Parameter_Set.h"
#include <cmath>
#include <limits>
#include <map>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include "../host/IO_Flow_Base.h"
#include "../host/SATA_HBA.h"
#include "../ssd/Host_Interface_NVMe.h"
#include "../ssd/Host_Interface_SATA.h"
#include "../ssd/FTL.h"
#include "../ssd/Device_Lifecycle_Monitor.h"
#include "../ssd/ONFI_Channel_Base.h"
#include "../utils/Logical_Address_Partitioning_Unit.h"
#include "../nvm_chip/flash_memory/Physical_Page_Address.h"

namespace {
	// Keep RAID result XML compact by default.
	// Enable these when deep diagnostics are needed.
	static const bool RAID_REPORT_INCLUDE_HOST_INTERFACE = false;
	static const bool RAID_REPORT_INCLUDE_PLANE_DETAILS = false;
	static const bool RAID_REPORT_INCLUDE_HISTOGRAM_BINS = true;
	static const bool RAID_REPORT_INCLUDE_BACKEND_SSD_DETAILS = true;
	// The agreed write unit is cumulative bytes / SWANS_Balance_Unit_Bytes.

	struct Erase_Distribution_Summary
	{
		uint64_t Block_count = 0;
		uint64_t Sum_erase_count = 0;
		double Sum_square_erase_count = 0.0;
		unsigned int Min_erase_count = std::numeric_limits<unsigned int>::max();
		unsigned int Max_erase_count = 0;
	};

	void update_erase_summary(Erase_Distribution_Summary& summary, unsigned int erase_count)
	{
		summary.Block_count++;
		summary.Sum_erase_count += erase_count;
		summary.Sum_square_erase_count += (double)erase_count * (double)erase_count;
		if (erase_count < summary.Min_erase_count) {
			summary.Min_erase_count = erase_count;
		}
		if (erase_count > summary.Max_erase_count) {
			summary.Max_erase_count = erase_count;
		}
	}

	double erase_avg(const Erase_Distribution_Summary& summary)
	{
		return summary.Block_count == 0 ? 0.0 : (double)summary.Sum_erase_count / (double)summary.Block_count;
	}

	double erase_stddev(const Erase_Distribution_Summary& summary)
	{
		if (summary.Block_count == 0) {
			return 0.0;
		}
		double avg = erase_avg(summary);
		double variance = (summary.Sum_square_erase_count / (double)summary.Block_count) - (avg * avg);
		if (variance < 0) {
			variance = 0;
		}
		return std::sqrt(variance);
	}

	unsigned int erase_min_or_zero(const Erase_Distribution_Summary& summary)
	{
		return summary.Block_count == 0 ? 0 : summary.Min_erase_count;
	}
}

RAID_Device::RAID_Device(Device_Parameter_Set* parameters, std::vector<IO_Flow_Parameter_Set*>* io_flows)
	: MQSimEngine::Sim_Object("RAIDDevice")
{
	Resolve_swans_state_evaluation(*parameters);
	const bool on_demand = parameters->SWANS_Migration_Mode == "ON_DEMAND";
	if (parameters->SWANS_Migration_Mode != "EAGER" && !on_demand)
		throw std::invalid_argument("Invalid SWANS_Migration_Mode");
	if (on_demand) {
		const uint64_t page = parameters->Flash_Parameters.Page_Capacity / SECTOR_SIZE_IN_BYTE;
		const uint64_t zone = parameters->SWANS_Zone_Size_LBA ? parameters->SWANS_Zone_Size_LBA
			: static_cast<uint64_t>(parameters->Stripe_Unit_LBA) * parameters->Zone_Stripe_Multiplier;
		if (!parameters->SWANS_Enabled || parameters->Enabled_Preconditioning || parameters->SSD_Count < 2 || io_flows->size() != 1
			|| parameters->Address_Mapping != SSD_Components::Flash_Address_Mapping_Type::PAGE_LEVEL
			|| io_flows->front()->Device_Level_Data_Caching_Mode != SSD_Components::Caching_Mode::TURNED_OFF
			|| !page || !zone || zone != parameters->Stripe_Unit_LBA || zone % page
			|| parameters->SWANS_Max_Concurrent_Migrations != 1 || !parameters->SWANS_Epoch_Migration)
			throw std::invalid_argument("ON_DEMAND requires preconditioning off, RAID0 >=2 SSDs, one flow, PAGE_LEVEL, cache off, stripe=zone aligned to pages, concurrency=1 and positive period");
	}
	if (parameters->SWANS_Reserve_Zone_Enabled) {
		if (!parameters->SWANS_Enabled) throw std::invalid_argument("Reserve zones require SWANS_Enabled=true");
		if (io_flows->size() != 1) throw std::invalid_argument("Reserve exchange currently requires one I/O flow (one backend address domain)");
		if (parameters->Memory_Type != NVM::NVM_Type::FLASH)
			throw std::invalid_argument("Reserve exchange requires a flash backend");
		if (parameters->Address_Mapping != SSD_Components::Flash_Address_Mapping_Type::PAGE_LEVEL)
			throw std::invalid_argument("Reserve exchange requires PAGE_LEVEL address mapping with discard support");
		if (io_flows->front()->Device_Level_Data_Caching_Mode != SSD_Components::Caching_Mode::TURNED_OFF)
			throw std::invalid_argument("Reserve exchange currently requires Device_Level_Data_Caching_Mode=TURNED_OFF");
	}
	Simulator->AddObject(this);
	telemetry_enabled = parameters->RAID_Telemetry_Enabled;
	telemetry_period = parameters->RAID_Telemetry_Period;
	next_telemetry_time = telemetry_period;
	ssd_count = parameters->SSD_Count > 0 ? parameters->SSD_Count : 1;  // SSD 개수 저장
	stripe_unit_lba = parameters->Stripe_Unit_LBA;  // 스트라이프 크기 저장
	ssd_configs = std::vector<Device_Parameter_Set>(ssd_count, *parameters);
	parameters->Apply_per_ssd_overprovisioning(ssd_configs);
	ssds.reserve(ssd_count);  // SSD 개수만큼 메모리 할당
	for (unsigned int i = 0; i < ssd_count; i++) {  // SSD 개수만큼 반복
		ssds.push_back(new SSD_Device(&ssd_configs[i], io_flows, "SSDDevice_" + std::to_string(i))); // 각 SSD는 SSDDevice_i 이름으로 생성
		ssds.back()->Host_interface->Set_internal_submission(true);
	}
	LHA_type per_ssd_lha_count = Utils::Logical_Address_Partitioning_Unit::Get_total_device_lha_count();
	LHA_type per_ssd_visible = per_ssd_lha_count;
	if (parameters->SWANS_Reserve_Zone_Enabled) {
		const uint64_t zone = parameters->SWANS_Zone_Size_LBA ? parameters->SWANS_Zone_Size_LBA
			: static_cast<uint64_t>(parameters->Stripe_Unit_LBA) * std::max(1U, parameters->Zone_Stripe_Multiplier);
		const uint64_t page = parameters->Flash_Parameters.Page_Capacity / SECTOR_SIZE_IN_BYTE;
		if (!zone || !page || zone % page || !parameters->Stripe_Unit_LBA || zone % parameters->Stripe_Unit_LBA
			|| per_ssd_lha_count / zone < 2)
			throw std::invalid_argument("Reserve requires at least two full zones per SSD, aligned to pages and stripes");
		per_ssd_visible = (per_ssd_lha_count / zone - 1) * zone;
	}
	LHA_type raid_visible_lha_count = per_ssd_visible;
	if (ssd_count > 1 && per_ssd_visible > 0) {
		if (per_ssd_visible > std::numeric_limits<LHA_type>::max() / ssd_count) {
			raid_visible_lha_count = std::numeric_limits<LHA_type>::max();
		} else {
			raid_visible_lha_count = per_ssd_visible * ssd_count;
		}
	}
	uint64_t page_lba_count = parameters->Flash_Parameters.Page_Capacity / SECTOR_SIZE_IN_BYTE;
	if (page_lba_count == 0) {
		page_lba_count = 1;
	}
	uint64_t zone_block_lba_64 = page_lba_count * parameters->Flash_Parameters.Page_No_Per_Block;
	if (zone_block_lba_64 == 0 || zone_block_lba_64 > std::numeric_limits<unsigned int>::max()) {
		zone_block_lba_64 = parameters->Stripe_Unit_LBA == 0 ? 1 : parameters->Stripe_Unit_LBA;
	}
	unsigned int zone_block_lba = static_cast<unsigned int>(zone_block_lba_64);
	// MQSim initializes unmapped pages on read. Reading whole erase blocks
	// would therefore create new data in unused pages during migration.
	// Reserve exchange tracks/copies touched pages, never untouched pages.
	zone_block_lba = static_cast<unsigned int>(page_lba_count); // Common page unit for every policy combination.

	raid_controller = new RAID_Controller(ID() + ".RAIDController", nullptr, (unsigned int)io_flows->size(), ssd_count,
		parameters->Stripe_Unit_LBA,
		zone_block_lba,
		parameters->SWANS_Enabled,
		parameters->SWANS_Zone_Size_LBA,
		parameters->Zone_Stripe_Multiplier,
		parameters->SWANS_Epoch_Default,
		parameters->SWANS_Epoch_Placement,
		parameters->SWANS_Epoch_Migration,
		parameters->SWANS_TH_Precautionary,
		parameters->SWANS_TH_Critical,
		parameters->SWANS_Max_Concurrent_Migrations,
		parameters->SWANS_Migration_Working_Queue_Limit,
		parameters->SWANS_Balance_Unit_Bytes,
		raid_visible_lha_count, parameters->SWANS_Reserve_Zone_Enabled, per_ssd_lha_count);
	Simulator->AddObject(raid_controller); // 시뮬레이터에 등록
	raid_controller->Configure_zone_popularity(parameters->SWANS_Zone_Popularity_Mode,
		parameters->SWANS_Zone_Popularity_Period);
	RAID_Policy::MigrationLimits limits;
	limits.On_demand = on_demand;
	limits.Ignore_unmapped_reads = parameters->Unmapped_Read_Policy == "IGNORE";
	limits.Period = parameters->SWANS_Epoch_Migration;
	limits.Slice_time = parameters->SWANS_Migration_Slice_Time;
	limits.Slice_sectors = parameters->SWANS_Migration_Slice_Sectors;
	limits.Pause_duration = parameters->SWANS_Migration_Pause_Duration;
	limits.Pause_on_read = parameters->SWANS_Migration_Pause_On_Read;
	raid_controller->Configure_migration_limits(limits);

	switch (parameters->HostInterface_Type) {
		case HostInterface_Types::NVME:
			Host_interface = new SSD_Components::Host_Interface_NVMe(ID() + ".HostInterface",
				raid_visible_lha_count, parameters->IO_Queue_Depth, parameters->IO_Queue_Depth,
				(unsigned int)io_flows->size(), parameters->Queue_Fetch_Size, parameters->Flash_Parameters.Page_Capacity / SECTOR_SIZE_IN_BYTE, raid_controller);
			break;
		case HostInterface_Types::SATA:
			Host_interface = new SSD_Components::Host_Interface_SATA(ID() + ".HostInterface",
				parameters->IO_Queue_Depth, raid_visible_lha_count,
				parameters->Flash_Parameters.Page_Capacity / SECTOR_SIZE_IN_BYTE, raid_controller);
			break;
		default:
			Host_interface = nullptr;
			break;
	}
	if (Host_interface != nullptr) {
		Simulator->AddObject(Host_interface);
		Host_interface->Set_segmentation_enabled(false);
	}
	raid_controller->Set_host_interface(Host_interface);
	raid_controller->Set_backend_ssds(ssds);
	raid_controller->Configure_wear_policy(parameters->SWANS_Wear_Metric, parameters->SWANS_Migration_Trigger,
		parameters->SWANS_Zone_Selection, parameters->SWANS_TEC_TH_Precautionary_PctPoint,
		parameters->SWANS_TEC_TH_Critical_PctPoint, parameters->SWANS_PWL_Alpha);
	logical_blocks_per_ssd = static_cast<double>(per_ssd_lha_count) / (page_lba_count * parameters->Flash_Parameters.Page_No_Per_Block);
    Simulator->Set_progress_failure_checker([this]() { return Try_stop_for_gc_no_space(); });
    raid_controller->No_space_check = [this]() { return Try_stop_for_gc_no_space(); };
	for (unsigned int ssd_idx = 0; ssd_idx < ssds.size(); ssd_idx++) {
		SSD_Device* ssd = ssds[ssd_idx];
		ssd->Cache_manager->Connect_to_user_request_serviced_signal([this](SSD_Components::User_Request* sub_request) {
			if (sub_request->Is_trace_prefill) this->Complete_trace_prefill(sub_request);
			else this->raid_controller->Notify_sub_request_completed(sub_request);
		});
		ssd->Cache_manager->Connect_to_user_memory_transaction_serviced_signal([this, ssd_idx](SSD_Components::NVM_Transaction* transaction) {
			this->raid_controller->Notify_sub_transaction_completed(ssd_idx, transaction);
		});
	} // 각 SSD의 캐시 매니저에 완료 알림 등록
	raid_controller->Observation_event = [this](const std::string& event, uint64_t migration) {
		if (migration_events.is_open()) {
			const auto snapshot = Capture_snapshot(Simulator->Time(), true);
			Emit_migration_event(event, migration, snapshot);
			if (telemetry_enabled) Emit_snapshot(event, migration, snapshot);
		} else if (telemetry_enabled) {
			Emit_snapshot(event, migration, Capture_snapshot(Simulator->Time(), false));
		}
	};
	SSD_Components::Device_Lifecycle_Monitor::Register_end_of_life_handler([this]() {
		if (eol_captured) return;
		eol_snapshot = Capture_snapshot(Simulator->Time(), true);
		eol_captured = true;
		if (telemetry_enabled) Emit_snapshot("eol", 0, eol_snapshot);
	});
}

RAID_Device::~RAID_Device()
{
	Simulator->Set_time_advance_observer(std::function<void(sim_time_type)>());
	delete Host_interface;
	delete raid_controller;
	for (auto &ssd : ssds) {
		delete ssd;
	}
}

void RAID_Device::Attach_to_host(Host_Components::PCIe_Switch* pcie_switch)
{
	if (Host_interface != nullptr) {
		Host_interface->Attach_to_device(pcie_switch); // 호스트 인터페이스에 피어 연결
	}
}

void RAID_Device::Perform_preconditioning(std::vector<Utils::Workload_Statistics*> workload_stats)
{
	if (ssd_configs.front().SWANS_Reserve_Zone_Enabled) {
		// The host statistics describe the array namespace. Each FTL needs the
		// corresponding local namespace, not the entire array's LBA range.
		const LHA_type backend = Utils::Logical_Address_Partitioning_Unit::Get_total_device_lha_count();
		const LHA_type visible = Host_interface->Get_max_logical_sector_address() / ssd_count;
		for (unsigned int disk = 0; disk < ssds.size(); ++disk) {
			std::vector<Utils::Workload_Statistics> local;
			for (auto original : workload_stats) {
				if (original->Type != Utils::Workload_Type::SYNTHETIC)
					throw std::invalid_argument("Reserve preconditioning requires a synthetic workload; trace preconditioning is unsupported by this FTL");
				local.push_back(*original);
				auto& stat = local.back();
				auto prefix = [&](LHA_type end) {
					const uint64_t row = static_cast<uint64_t>(stripe_unit_lba) * ssd_count;
					const LHA_type remainder = end % row;
					const LHA_type offset = static_cast<LHA_type>(disk) * stripe_unit_lba;
					return end / row * stripe_unit_lba + (remainder > offset ? std::min<LHA_type>(stripe_unit_lba, remainder - offset) : 0);
				};
				stat.Min_LHA = prefix(original->Min_LHA);
				const LHA_type local_end = std::min(visible, prefix(original->Max_LHA + 1));
				if (local_end <= stat.Min_LHA) { local.pop_back(); continue; }
				stat.Max_LHA = local_end - 1;
				stat.Initial_occupancy_ratio *= static_cast<double>(visible) / backend;
			}
			std::vector<Utils::Workload_Statistics*> pointers;
			for (auto& stat : local) pointers.push_back(&stat);
			if (!pointers.empty()) ssds[disk]->Perform_preconditioning(pointers);
		}
		if (ssd_configs.front().Enabled_Preconditioning)
			raid_controller->Register_preconditioned_data(ssd_configs.front().Flash_Parameters.Page_Capacity / SECTOR_SIZE_IN_BYTE);
		return;
	}
	for (auto &ssd : ssds) {
		ssd->Perform_preconditioning(workload_stats);  // 각 SSD에 대해 워밍업 수행
	}
	if (ssd_configs.front().SWANS_Enabled && ssd_configs.front().Enabled_Preconditioning
		&& ssd_configs.front().Unmapped_Read_Policy == "IGNORE") {
		raid_controller->Register_preconditioned_data(ssd_configs.front().Flash_Parameters.Page_Capacity / SECTOR_SIZE_IN_BYTE);
	}
} 

void RAID_Device::Prepare_trace_data(const std::vector<Host_Components::IO_Flow_Base*>& flows)
{
    if(Simulator->Has_started())throw std::logic_error("Trace preparation must precede Simulator start");
    const auto& config=ssd_configs.front();
    if((config.Trace_Read_Initialization_Enabled || trace_prefill_enabled) && config.Enabled_Preconditioning)
        throw std::invalid_argument("Trace read initialization and Preconditioning are separate modes");
    const unsigned spp=config.Flash_Parameters.Page_Capacity/SECTOR_SIZE_IN_BYTE;
    std::vector<Host_Components::TraceAnalysis> analysis(flows.size());
    for(unsigned stream=0;stream<flows.size();++stream) {
        auto* trace=dynamic_cast<Host_Components::IO_Flow_Trace_Based*>(flows[stream]);
        if(!trace)continue;
        analysis[stream]=trace->Analyze_input(spp,config.Trace_Read_Initialization_Enabled || trace_prefill_enabled);
        trace_analyzed_requests+=analysis[stream].Requests;
    }
    // The measured NAND prefill path supersedes direct metadata placement only
    // when explicitly enabled. Existing initialization behavior remains default.
    if(trace_prefill_enabled || !config.Trace_Read_Initialization_Enabled)return;
    for(auto* ssd:ssds)
        static_cast<SSD_Components::Address_Mapping_Unit_Page_Level*>(static_cast<SSD_Components::FTL*>(ssd->Firmware)->Address_Mapping_Unit)->Store_mapping_table_on_flash_at_start();
    std::map<std::tuple<unsigned,stream_id_type,LPA_type>,page_status_type> initial;
    for(stream_id_type stream=0;stream<analysis.size();++stream) {
        const auto first=Utils::Logical_Address_Partitioning_Unit::Start_lha_available_to_flow(stream);
        const auto last=Utils::Logical_Address_Partitioning_Unit::End_lha_available_to_flow(stream);
        for(const auto& entry:analysis[stream].Initial_pages)for(unsigned sector=0;sector<spp;++sector) {
            if(!(entry.second&(uint64_t(1)<<sector)))continue;
            const auto host=entry.first*spp+sector;
            unsigned disk;LHA_type local;raid_controller->Map(host,disk,local);
            if(local<first || local>last)throw std::out_of_range("Initial Trace sector outside backend stream");
            const auto relative=local-first;
            initial[std::make_tuple(disk,stream,relative/spp)]|=page_status_type(1)<<(relative%spp);
            raid_controller->Register_trace_initial_sector(stream,host);
            ++trace_initial_sectors;
        }
    }
    for(const auto& entry:initial) {
        auto* ftl=static_cast<SSD_Components::FTL*>(ssds[std::get<0>(entry.first)]->Firmware);
        static_cast<SSD_Components::Address_Mapping_Unit_Page_Level*>(ftl->Address_Mapping_Unit)->Initialize_trace_page(std::get<1>(entry.first),std::get<2>(entry.first),entry.second);
        ++trace_initial_pages;
    }
    std::cout<<"[TRACE_INITIALIZATION] RequestsScanned="<<trace_analyzed_requests
        <<" Pages="<<trace_initial_pages<<" Sectors="<<trace_initial_sectors
        <<" HostRequests=0 NANDPrograms=0 SimulatedTime=0"<<std::endl;
}

void RAID_Device::Initialize_io_streams(const std::vector<Host_Components::IO_Flow_Base*>& io_flows,
	Host_Components::SATA_HBA* sata_hba)
{
    raid_controller->Host_has_pending_io = [io_flows]() {
        for (auto* flow : io_flows) if (flow->Has_pending_io(Simulator->Time())) return true;
        return false;
    };
    gc_no_space_flows = io_flows;
	switch (Host_interface->GetType()) { // 호스트 인터페이스 타입에 따라 처리
		case HostInterface_Types::NVME:
			for (uint16_t flow_cntr = 0; flow_cntr < io_flows.size(); flow_cntr++) {
				((SSD_Components::Host_Interface_NVMe*) Host_interface)->Create_new_stream(
					io_flows[flow_cntr]->Priority_class(),
					io_flows[flow_cntr]->Get_start_lsa_on_device(), io_flows[flow_cntr]->Get_end_lsa_address_on_device(),
					io_flows[flow_cntr]->Get_nvme_queue_pair_info()->Submission_queue_memory_base_address,
					io_flows[flow_cntr]->Get_nvme_queue_pair_info()->Completion_queue_memory_base_address);
			}
			break;
		case HostInterface_Types::SATA:
			if (sata_hba != NULL) {
				((SSD_Components::Host_Interface_SATA*) Host_interface)->Set_ncq_address(
					sata_hba->Get_sata_ncq_info()->Submission_queue_memory_base_address,
					sata_hba->Get_sata_ncq_info()->Completion_queue_memory_base_address);
			}
			break;
		default:
			break;
	}

	for (auto &ssd : ssds) {
		switch (ssd->Host_interface->GetType()) {
			case HostInterface_Types::NVME:
				for (uint16_t flow_cntr = 0; flow_cntr < io_flows.size(); flow_cntr++) {
					LHA_type start_lha = Utils::Logical_Address_Partitioning_Unit::Start_lha_available_to_flow(flow_cntr);
					LHA_type end_lha = Utils::Logical_Address_Partitioning_Unit::End_lha_available_to_flow(flow_cntr);
					((SSD_Components::Host_Interface_NVMe*) ssd->Host_interface)->Create_new_stream(
						io_flows[flow_cntr]->Priority_class(),
						start_lha, end_lha,
						0, 0);
				}
				break;
			case HostInterface_Types::SATA:
				((SSD_Components::Host_Interface_SATA*) ssd->Host_interface)->Set_ncq_address(0, 0);
				break;
			default:
				break;
		}
	}
}

void RAID_Device::Start_simulation()
{
	{
		Simulator->Set_time_advance_observer([this](sim_time_type next_event) {
			// A boundary is sampled after all events at that time, before advancing.
			while (telemetry_enabled && telemetry_period > 0 && next_telemetry_time < next_event && !eol_captured) {
				Emit_snapshot("periodic", 0, Capture_snapshot(next_telemetry_time, false));
				if (next_telemetry_time > std::numeric_limits<sim_time_type>::max() - telemetry_period) break;
				next_telemetry_time += telemetry_period;
			}
			raid_controller->Advance_zone_popularity(next_event);
		});
	}
}

void RAID_Device::Validate_simulation_config()
{
}

void RAID_Device::Execute_simulator_event(MQSimEngine::Sim_Event* event)
{
    if (event->Type == 100) Submit_trace_prefill();
}

void RAID_Device::Report_results_in_XML(std::string name_prefix, Utils::XmlWriter& xmlwriter) // Host_interface와 각 SSD들의 결과를 XML로 저장
{
	std::string tmp = name_prefix.empty() ? ID() : name_prefix + ".RAIDDevice";
	xmlwriter.Write_open_tag(tmp);
	if (trace_prefill_enabled) Report_trace_prefill(tmp, xmlwriter);
	if (initial_state_loaded) Report_initial_state(tmp, xmlwriter);
	Snapshot final_snapshot = eol_captured ? eol_snapshot : Capture_snapshot(Simulator->Time(), true);
	if (telemetry_enabled) Emit_snapshot("final", 0, final_snapshot);
	telemetry.flush();
	xmlwriter.Write_attribute_string("Telemetry_CSV", telemetry_path);
	xmlwriter.Write_attribute_string("Telemetry_Sample_Count", std::to_string(telemetry_samples));
	xmlwriter.Write_attribute_string("Telemetry_Period_ns", std::to_string(telemetry_period));
	xmlwriter.Write_attribute_string("Termination_Reason", eol_captured ? "EOL" : "EVENT_QUEUE_EMPTY");
    xmlwriter.Write_attribute_string("EOL_Snapshot_Semantics",
        SSD_Components::Device_Lifecycle_Monitor::Get_status().Reason == "GC_NO_SPACE"
        ? "PROVEN_GC_NO_SPACE_NO_SUCCESSFUL_COMPLETION_SYNTHESIZED" : "FIRST_CONFIGURED_EOL_EVENT_IMMEDIATE_STOP_NO_DRAIN");
	Write_snapshot_XML(tmp + ".FinalSnapshot", final_snapshot, xmlwriter);
	if (eol_captured) Write_snapshot_XML(tmp + ".EOLSnapshot", eol_snapshot, xmlwriter);
	if (Host_interface != nullptr && RAID_REPORT_INCLUDE_HOST_INTERFACE) {
		Host_interface->Report_results_in_XML(tmp, xmlwriter);
	}
	if (raid_controller != nullptr) {
		raid_controller->Report_results_in_XML(tmp, xmlwriter);
	}
	{
		SSD_Components::Device_Lifecycle_Status eol_status = SSD_Components::Device_Lifecycle_Monitor::Get_status();
        xmlwriter.Write_attribute_string("Trace_Analyzed_Requests",std::to_string(trace_analyzed_requests));
        xmlwriter.Write_attribute_string("Trace_Initial_Pages",std::to_string(trace_initial_pages));
        xmlwriter.Write_attribute_string("Trace_Initial_Sectors",std::to_string(trace_initial_sectors));
        xmlwriter.Write_attribute_string("Trace_Initial_Bytes",std::to_string(trace_initial_sectors*SECTOR_SIZE_IN_BYTE));
        xmlwriter.Write_attribute_string("Trace_Initialization_Host_Requests","0");
        xmlwriter.Write_attribute_string("Trace_Initialization_NAND_Programs","0");
        xmlwriter.Write_attribute_string("Trace_Initialization_Time_ns","0");
		std::string eol_tag = tmp + ".EndOfLife";
		xmlwriter.Write_open_tag(eol_tag);
		xmlwriter.Write_attribute_string("EOL_Triggered", eol_status.Triggered ? "true" : "false");
        xmlwriter.Write_attribute_string("EOL_Category", SSD_Components::Device_Lifecycle_Monitor::Reason_name(eol_status.Reason));
        Report_gc_no_space_XML(xmlwriter);
		xmlwriter.Write_attribute_string("First_EOL_SSD_ID", eol_status.Device_id);
		xmlwriter.Write_attribute_string("EOL_Time", std::to_string(eol_status.Time));
		xmlwriter.Write_attribute_string("EOL_Bad_Block_Count", std::to_string(eol_status.Bad_block_count));
		xmlwriter.Write_attribute_string("EOL_Total_Block_Count", std::to_string(eol_status.Total_block_count));
		xmlwriter.Write_attribute_string("EOL_Remaining_Usable_Blocks", std::to_string(eol_status.Remaining_usable_blocks));
		xmlwriter.Write_attribute_string("EOL_Remaining_OP_Ratio", std::to_string(eol_status.Remaining_op_ratio));
		xmlwriter.Write_attribute_string("EOL_Replay_Round", std::to_string(eol_status.Replay_round));
        xmlwriter.Write_attribute_string("EOL_Reason", eol_status.Reason);
        xmlwriter.Write_attribute_string("EOL_Plane_Channel_Chip_Die_Plane", eol_status.Plane);
        xmlwriter.Write_attribute_string("EOL_Plane_Free_Blocks", std::to_string(eol_status.Plane_free_blocks));
        xmlwriter.Write_attribute_string("EOL_Plane_Free_Pages", std::to_string(eol_status.Plane_free_pages));
        xmlwriter.Write_attribute_string("EOL_Plane_Bad_Blocks", std::to_string(eol_status.Plane_bad_blocks));
        xmlwriter.Write_attribute_string("EOL_Required_Free_Blocks_Including_GC_Reserve", std::to_string(eol_status.Required_free_blocks));
        xmlwriter.Write_attribute_string("EOL_SSD_Free_Blocks", std::to_string(eol_status.Free_blocks));
        xmlwriter.Write_attribute_string("EOL_SSD_Erase_Count", std::to_string(eol_status.Erase_count));
        xmlwriter.Write_attribute_string("EOL_Plane_Erase_Count", std::to_string(eol_status.Plane_erase_count));
        xmlwriter.Write_attribute_string("EOL_RAID_Host_Write_Bytes_Submitted", std::to_string(eol_status.Triggered && raid_controller ? raid_controller->Get_total_host_write_sectors() * uint64_t(SECTOR_SIZE_IN_BYTE) : 0));
		xmlwriter.Write_close_tag();
	}
	{
		std::string wl_tag = tmp + ".WearLeveling";
		xmlwriter.Write_open_tag(wl_tag);
		xmlwriter.Write_attribute_string("Statistics_Domain", "PHYSICAL_NAND");
		unsigned long long total_flash_page_programs_all_ssds = 0;
		unsigned long long total_flash_page_erases_all_ssds = 0;
		unsigned long long total_host_write_bytes_dispatched_all_ssds = 0;
		unsigned long long total_host_write_bytes_attributed_all_ssds = 0;
		unsigned long long total_flash_programmed_bytes_all_ssds = 0;
		std::map<unsigned int, uint64_t> raid_erase_histogram;
		for (unsigned int ssd_idx = 0; ssd_idx < ssds.size(); ssd_idx++) {
			SSD_Device* ssd = ssds[ssd_idx];
			if (ssd == nullptr || ssd->Memory_Type != NVM::NVM_Type::FLASH || ssd->Firmware == nullptr) {
				continue;
			}
			SSD_Components::FTL* ftl = static_cast<SSD_Components::FTL*>(ssd->Firmware);
			if (ftl->BlockManager == nullptr) {
				continue;
			}

			Erase_Distribution_Summary ssd_summary;
			std::map<unsigned int, uint64_t> ssd_erase_histogram;
			unsigned int plane_count = 0;
			unsigned int worst_plane_spread = 0;
			double sum_plane_spread = 0.0;
			unsigned long long ssd_flash_page_programs = 0;
			unsigned long long ssd_flash_page_erases = 0;

			const Device_Parameter_Set& cfg = ssd_configs[ssd_idx];
			for (unsigned int ch = 0; ch < ssd->Channel_count; ch++) {
				SSD_Components::ONFI_Channel_Base* channel = static_cast<SSD_Components::ONFI_Channel_Base*>(ssd->Channels[ch]);
				for (unsigned int chip = 0; chip < ssd->Chip_no_per_channel; chip++) {
					NVM::FlashMemory::Flash_Chip* flash_chip = channel->Chips[chip];
					if (flash_chip != nullptr) {
						ssd_flash_page_programs += flash_chip->Get_total_plane_program_count();
						ssd_flash_page_erases += flash_chip->Get_total_plane_erase_count();
					}
					for (unsigned int die = 0; die < cfg.Flash_Parameters.Die_No_Per_Chip; die++) {
						for (unsigned int plane = 0; plane < cfg.Flash_Parameters.Plane_No_Per_Die; plane++) {
							NVM::FlashMemory::Physical_Page_Address plane_address(ch, chip, die, plane, 0, 0);
							SSD_Components::PlaneBookKeepingType* pbke = ftl->BlockManager->Get_plane_bookkeeping_entry(plane_address);
							if (pbke == nullptr || pbke->Blocks == nullptr) {
								continue;
							}

							Erase_Distribution_Summary plane_summary;
								for (unsigned int block = 0; block < cfg.Flash_Parameters.Block_No_Per_Plane; block++) {
									unsigned int erase_count = pbke->Blocks[block].Erase_count;
									update_erase_summary(plane_summary, erase_count);
									update_erase_summary(ssd_summary, erase_count);
									ssd_erase_histogram[erase_count]++;
									raid_erase_histogram[erase_count]++;
								}

							unsigned int plane_spread = plane_summary.Block_count == 0 ? 0 : (plane_summary.Max_erase_count - erase_min_or_zero(plane_summary));
							if (plane_spread > worst_plane_spread) {
								worst_plane_spread = plane_spread;
							}
							sum_plane_spread += plane_spread;
							plane_count++;

							if (RAID_REPORT_INCLUDE_PLANE_DETAILS) {
								std::string plane_tag = wl_tag + ".Plane";
								xmlwriter.Write_open_tag(plane_tag);
								xmlwriter.Write_attribute_string("SSD_ID", std::to_string(ssd_idx));
								xmlwriter.Write_attribute_string("Channel", std::to_string(ch));
								xmlwriter.Write_attribute_string("Chip", std::to_string(chip));
								xmlwriter.Write_attribute_string("Die", std::to_string(die));
								xmlwriter.Write_attribute_string("Plane", std::to_string(plane));
								xmlwriter.Write_attribute_string("Block_Count", std::to_string(plane_summary.Block_count));
								xmlwriter.Write_attribute_string("Min_Block_Erase_Count", std::to_string(erase_min_or_zero(plane_summary)));
								xmlwriter.Write_attribute_string("Max_Block_Erase_Count", std::to_string(plane_summary.Max_erase_count));
								xmlwriter.Write_attribute_string("Avg_Block_Erase_Count", std::to_string(erase_avg(plane_summary)));
								xmlwriter.Write_attribute_string("StdDev_Block_Erase_Count", std::to_string(erase_stddev(plane_summary)));
								xmlwriter.Write_attribute_string("Erase_Count_Spread", std::to_string(plane_spread));
								xmlwriter.Write_close_tag();
							}
						}
					}
				}
			}
            if (trace_prefill_enabled) {
                ssd_flash_page_programs -= trace_prefill_baseline.SSDs[ssd_idx].Programs;
                ssd_flash_page_erases -= trace_prefill_baseline.SSDs[ssd_idx].Erases;
            }
			unsigned long long host_write_bytes_to_ssd = raid_controller == nullptr ? 0 :
				(unsigned long long)raid_controller->Get_ssd_subrequest_write_sectors(ssd_idx) * (unsigned long long)SECTOR_SIZE_IN_BYTE;
			unsigned long long attributed_host_write_bytes_to_ssd = raid_controller == nullptr ? 0 :
				(unsigned long long)raid_controller->Get_ssd_attributed_host_write_sectors(ssd_idx) * (unsigned long long)SECTOR_SIZE_IN_BYTE;
			unsigned long long flash_programmed_bytes_to_ssd = ssd_flash_page_programs * (unsigned long long)cfg.Flash_Parameters.Page_Capacity;
			double approx_flash_wa = attributed_host_write_bytes_to_ssd == 0 ? 0.0 :
				(double)flash_programmed_bytes_to_ssd / (double)attributed_host_write_bytes_to_ssd;
			total_flash_page_programs_all_ssds += ssd_flash_page_programs;
			total_flash_page_erases_all_ssds += ssd_flash_page_erases;
			total_host_write_bytes_dispatched_all_ssds += host_write_bytes_to_ssd;
			total_host_write_bytes_attributed_all_ssds += attributed_host_write_bytes_to_ssd;
			total_flash_programmed_bytes_all_ssds += flash_programmed_bytes_to_ssd;

			std::string ssd_tag = wl_tag + ".SSD";
			xmlwriter.Write_open_tag(ssd_tag);
			xmlwriter.Write_attribute_string("SSD_ID", std::to_string(ssd_idx));
			xmlwriter.Write_attribute_string("Plane_Count", std::to_string(plane_count));
			xmlwriter.Write_attribute_string("Block_Count", std::to_string(ssd_summary.Block_count));
			xmlwriter.Write_attribute_string("Total_Block_Count", std::to_string(ftl->BlockManager->Get_total_block_count()));
			xmlwriter.Write_attribute_string("Bad_Block_Count", std::to_string(ftl->BlockManager->Get_bad_block_count()));
			xmlwriter.Write_attribute_string("Remaining_Usable_Blocks", std::to_string(ftl->BlockManager->Get_remaining_usable_block_count()));
			xmlwriter.Write_attribute_string("Current_OP_Ratio", std::to_string(ftl->BlockManager->Get_current_op_ratio()));
			xmlwriter.Write_attribute_string("Min_Block_Erase_Count", std::to_string(erase_min_or_zero(ssd_summary)));
			xmlwriter.Write_attribute_string("Max_Block_Erase_Count", std::to_string(ssd_summary.Max_erase_count));
			xmlwriter.Write_attribute_string("Avg_Block_Erase_Count", std::to_string(erase_avg(ssd_summary)));
			xmlwriter.Write_attribute_string("StdDev_Block_Erase_Count", std::to_string(erase_stddev(ssd_summary)));
			xmlwriter.Write_attribute_string("Erase_Count_Spread", std::to_string(ssd_summary.Block_count == 0 ? 0 : (ssd_summary.Max_erase_count - erase_min_or_zero(ssd_summary))));
			xmlwriter.Write_attribute_string("Worst_Plane_Erase_Spread", std::to_string(worst_plane_spread));
			xmlwriter.Write_attribute_string("Average_Plane_Erase_Spread", std::to_string(plane_count == 0 ? 0.0 : sum_plane_spread / (double)plane_count));
			xmlwriter.Write_attribute_string("Flash_Page_Program_Count", std::to_string(ssd_flash_page_programs));
			xmlwriter.Write_attribute_string("Flash_Page_Erase_Count", std::to_string(ssd_flash_page_erases));
			xmlwriter.Write_attribute_string("Host_Write_Bytes_Dispatched", std::to_string(host_write_bytes_to_ssd));
			xmlwriter.Write_attribute_string("Logical_Host_Write_Bytes_Attributed", std::to_string(attributed_host_write_bytes_to_ssd));
			xmlwriter.Write_attribute_string("Approx_Flash_Programmed_Bytes", std::to_string(flash_programmed_bytes_to_ssd));
			xmlwriter.Write_attribute_string("Approx_Flash_Write_Amplification", std::to_string(approx_flash_wa));
			for (const auto& retired : ftl->BlockManager->Get_bad_block_pool()) {
				xmlwriter.Write_open_tag(ssd_tag + ".RetiredBlock");
				xmlwriter.Write_attribute_string("Channel", std::to_string(retired.Address.ChannelID));
				xmlwriter.Write_attribute_string("Chip", std::to_string(retired.Address.ChipID));
				xmlwriter.Write_attribute_string("Die", std::to_string(retired.Address.DieID));
				xmlwriter.Write_attribute_string("Plane", std::to_string(retired.Address.PlaneID));
				xmlwriter.Write_attribute_string("Block", std::to_string(retired.Address.BlockID));
				xmlwriter.Write_attribute_string("Retirement_Time_ns", std::to_string(retired.Retirement_time));
				xmlwriter.Write_attribute_string("Erase_Count", std::to_string(retired.Erase_count));
				xmlwriter.Write_close_tag();
			}
			xmlwriter.Write_close_tag();

			std::string hist_tag = wl_tag + ".EraseHistogram.SSD";
			xmlwriter.Write_open_tag(hist_tag);
			xmlwriter.Write_attribute_string("SSD_ID", std::to_string(ssd_idx));
			xmlwriter.Write_attribute_string("Block_Count", std::to_string(ssd_summary.Block_count));
			if (RAID_REPORT_INCLUDE_HISTOGRAM_BINS) {
				for (const auto& bin : ssd_erase_histogram) {
					std::string bin_tag = hist_tag + ".Bin";
					xmlwriter.Write_open_tag(bin_tag);
					xmlwriter.Write_attribute_string("Erase_Count", std::to_string(bin.first));
					xmlwriter.Write_attribute_string("Block_Count", std::to_string(bin.second));
					xmlwriter.Write_attribute_string("Fraction", std::to_string(ssd_summary.Block_count == 0 ? 0.0 : (double)bin.second / (double)ssd_summary.Block_count));
					xmlwriter.Write_close_tag();
				}
			}
			xmlwriter.Write_close_tag();
		}
		std::string wa_tag = wl_tag + ".RAIDWriteAmplification";
		xmlwriter.Write_open_tag(wa_tag);
		uint64_t host_write_sectors_total = raid_controller == nullptr ? 0 : raid_controller->Get_total_host_write_sectors();
		uint64_t subreq_write_sectors_total = raid_controller == nullptr ? 0 : raid_controller->Get_total_subrequest_write_sectors();
		unsigned long long host_write_bytes_total = (unsigned long long)host_write_sectors_total * (unsigned long long)SECTOR_SIZE_IN_BYTE;
		double logical_raid_wa = host_write_sectors_total == 0 ? 0.0 : (double)subreq_write_sectors_total / (double)host_write_sectors_total;
		double approx_flash_wa_total = total_host_write_bytes_attributed_all_ssds == 0 ? 0.0 :
			(double)total_flash_programmed_bytes_all_ssds / (double)total_host_write_bytes_attributed_all_ssds;
		xmlwriter.Write_attribute_string("Host_Write_Sectors", std::to_string(host_write_sectors_total));
		xmlwriter.Write_attribute_string("SubRequest_Write_Sectors", std::to_string(subreq_write_sectors_total));
		xmlwriter.Write_attribute_string("Logical_RAID_Write_Amplification", std::to_string(logical_raid_wa));
		xmlwriter.Write_attribute_string("Host_Write_Bytes", std::to_string(host_write_bytes_total));
		xmlwriter.Write_attribute_string("Host_Write_Bytes_Dispatched_To_SSDs", std::to_string(total_host_write_bytes_dispatched_all_ssds));
		xmlwriter.Write_attribute_string("Logical_Host_Write_Bytes_Attributed_To_SSDs", std::to_string(total_host_write_bytes_attributed_all_ssds));
		xmlwriter.Write_attribute_string("Approx_Flash_Page_Programs_All_SSDs", std::to_string(total_flash_page_programs_all_ssds));
		xmlwriter.Write_attribute_string("Approx_Flash_Page_Erases_All_SSDs", std::to_string(total_flash_page_erases_all_ssds));
		xmlwriter.Write_attribute_string("Approx_Flash_Programmed_Bytes_All_SSDs", std::to_string(total_flash_programmed_bytes_all_ssds));
		xmlwriter.Write_attribute_string("Approx_Flash_Write_Amplification", std::to_string(approx_flash_wa_total));
		xmlwriter.Write_close_tag();

		std::string raid_hist_tag = wl_tag + ".EraseHistogram.RAID";
		xmlwriter.Write_open_tag(raid_hist_tag);
		if (RAID_REPORT_INCLUDE_HISTOGRAM_BINS) {
			for (const auto& bin : raid_erase_histogram) {
				std::string bin_tag = raid_hist_tag + ".Bin";
				xmlwriter.Write_open_tag(bin_tag);
				xmlwriter.Write_attribute_string("Erase_Count", std::to_string(bin.first));
				xmlwriter.Write_attribute_string("Block_Count", std::to_string(bin.second));
				xmlwriter.Write_close_tag();
			}
		}
		xmlwriter.Write_close_tag();
		xmlwriter.Write_close_tag();
	}
	if (RAID_REPORT_INCLUDE_BACKEND_SSD_DETAILS) {
		for (unsigned int i = 0; i < ssds.size(); i++) {
            if (trace_prefill_enabled) xmlwriter.Write_open_tag(tmp + ".Lifetime_Including_Initialization");
			ssds[i]->Report_results_in_XML(tmp + ".SSD_" + std::to_string(i), xmlwriter);
            if (trace_prefill_enabled) xmlwriter.Write_close_tag();
		}
	}
	xmlwriter.Write_close_tag();
}

unsigned int RAID_Device::Get_no_of_LHAs_in_an_NVM_write_unit()
{
	return Host_interface->Get_no_of_LHAs_in_an_NVM_write_unit();
}

LPA_type RAID_Device::Convert_host_logical_address_to_device_address(LHA_type lha)
{
	unsigned int disk_id = 0;
	LHA_type physical_lba = 0;
	if (ssd_count == 0 || stripe_unit_lba == 0) {
		disk_id = 0;
		physical_lba = lha;
	} else {
		LHA_type stripe_index = lha / stripe_unit_lba;
		disk_id = static_cast<unsigned int>(stripe_index % ssd_count);
		LHA_type stripe_row = stripe_index / ssd_count;
		LHA_type in_stripe_offset = lha % stripe_unit_lba;
		physical_lba = stripe_row * stripe_unit_lba + in_stripe_offset;
	}
	if (disk_id >= ssds.size()) {
		return 0;
	}
	return ssds[disk_id]->Convert_host_logical_address_to_device_address(physical_lba);
}

page_status_type RAID_Device::Find_NVM_subunit_access_bitmap(LHA_type lha)
{
	unsigned int disk_id = 0;
	LHA_type physical_lba = 0;
	if (ssd_count == 0 || stripe_unit_lba == 0) {
		disk_id = 0;
		physical_lba = lha;
	} else {
		LHA_type stripe_index = lha / stripe_unit_lba;
		disk_id = static_cast<unsigned int>(stripe_index % ssd_count);
		LHA_type stripe_row = stripe_index / ssd_count;
		LHA_type in_stripe_offset = lha % stripe_unit_lba;
		physical_lba = stripe_row * stripe_unit_lba + in_stripe_offset;
	}
	if (disk_id >= ssds.size()) {
		return 0;
	}
	return ssds[disk_id]->Find_NVM_subunit_access_bitmap(physical_lba);
}
