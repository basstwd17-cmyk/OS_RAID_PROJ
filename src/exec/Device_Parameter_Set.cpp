#include "Device_Parameter_Set.h"
#include "SWANS_Parameter_Set.h"
#include "../ssd/Device_Lifecycle_Monitor.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <sstream>
#include <set>
Device_Parameter_Set::Device_Parameter_Set()
	: Seed(123),
	  Enabled_Preconditioning(true),
	  Memory_Type(NVM::NVM_Type::FLASH),
	  HostInterface_Type(HostInterface_Types::NVME),
	  IO_Queue_Depth(1024),
	  Queue_Fetch_Size(512),
	  Caching_Mechanism(SSD_Components::Caching_Mechanism::ADVANCED),
	  Data_Cache_Sharing_Mode(SSD_Components::Cache_Sharing_Mode::SHARED),
	  Data_Cache_Capacity(1024 * 1024 * 512),
	  Data_Cache_DRAM_Row_Size(8192),
	  Data_Cache_DRAM_Data_Rate(800),
	  Data_Cache_DRAM_Data_Busrt_Size(4),
	  Data_Cache_DRAM_tRCD(13),
	  Data_Cache_DRAM_tCL(13),
	  Data_Cache_DRAM_tRP(13),
	  Address_Mapping(SSD_Components::Flash_Address_Mapping_Type::PAGE_LEVEL),
	  Ideal_Mapping_Table(false),
	  CMT_Capacity(2 * 1024 * 1024),
	  CMT_Sharing_Mode(SSD_Components::CMT_Sharing_Mode::SHARED),
	  Plane_Allocation_Scheme(SSD_Components::Flash_Plane_Allocation_Scheme_Type::CWDP),
	  Transaction_Scheduling_Policy(SSD_Components::Flash_Scheduling_Type::OUT_OF_ORDER),
	  Overprovisioning_Ratio(0.07),
	  Bad_Block_Retirement_Enabled(true),
	  End_of_Life_Threshold(0.05),
	  GC_Exec_Threshold(0.05),
	  GC_Block_Selection_Policy(SSD_Components::GC_Block_Selection_Policy_Type::RGA),
	  Use_Copyback_for_GC(false),
	  Preemptible_GC_Enabled(true),
	  GC_Hard_Threshold(0.005),
	  Dynamic_Wearleveling_Enabled(true),
	  Static_Wearleveling_Enabled(true),
	  Static_Wearleveling_Threshold(100),
	  Preferred_suspend_erase_time_for_read(700000),
	  Preferred_suspend_erase_time_for_write(700000),
	  Preferred_suspend_write_time_for_read(100000),
	  Flash_Channel_Count(8),
	  Flash_Channel_Width(1),
	  Channel_Transfer_Rate(300),
	  Chip_No_Per_Channel(4),
	  Flash_Comm_Protocol(SSD_Components::ONFI_Protocol::NVDDR2),
	  SSD_Count(1),
	  Stripe_Unit_LBA(8),
	  SWANS_Enabled(false),
	  SWANS_Zone_Size_LBA(0),
	  Zone_Stripe_Multiplier(128),
	  SWANS_Epoch_Length(40000000000ULL),
	  SWANS_Epoch_Default(40000000000ULL),
	  SWANS_Epoch_Placement(40000000000ULL),
	  SWANS_Epoch_Migration(40000000000ULL),
	  SWANS_Wear_Metric("WRITE_BYTES"),
	  SWANS_TH_Precautionary(5.0),
	  SWANS_TH_Critical(15.0),
	  SWANS_Balance_Unit_Bytes(1024ULL * 1024ULL),
	  SWANS_Max_Concurrent_Migrations(1),
	  SWANS_Migration_Buffer_Limit(64),
	  SWANS_Migration_Working_Queue_Limit(64),
	  SWANS_Buffered_Write_Completion_Mode("DEFERRED")
{
}
// static -> 파라미터 멤버화

void Device_Parameter_Set::XML_serialize(Utils::XmlWriter& xmlwriter)
{
	std::string tmp;
	tmp = "Device_Parameter_Set";
	xmlwriter.Write_open_tag(tmp);

	std::string attr = "Seed";
	std::string val = std::to_string(Seed);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Enabled_Preconditioning";
	val = (Enabled_Preconditioning ? "true" : "false");
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Memory_Type";
	val;
	switch (Memory_Type) {
		case NVM::NVM_Type::FLASH:
			val = "FLASH";
			break;
		default:
			break;
	}
	xmlwriter.Write_attribute_string(attr, val);

	attr = "HostInterface_Type";
	val;
	switch (HostInterface_Type) {
		case HostInterface_Types::NVME:
			val = "NVME";
			break;
		case HostInterface_Types::SATA:
			val = "SATA";
			break;
		default:
			break;
	}
	xmlwriter.Write_attribute_string(attr, val);

	attr = "IO_Queue_Depth";
	val = std::to_string(IO_Queue_Depth);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Queue_Fetch_Size";
	val = std::to_string(Queue_Fetch_Size);
	xmlwriter.Write_attribute_string(attr, val);


	attr = "Caching_Mechanism";
	switch (Caching_Mechanism) {
		case SSD_Components::Caching_Mechanism::SIMPLE:
			val = "SIMPLE";
			break;
		case SSD_Components::Caching_Mechanism::ADVANCED:
			val = "ADVANCED";
			break;
		default:
			break;
	}
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Data_Cache_Sharing_Mode";
	switch (Data_Cache_Sharing_Mode) {
		case SSD_Components::Cache_Sharing_Mode::SHARED:
			val = "SHARED";
			break;
		case SSD_Components::Cache_Sharing_Mode::EQUAL_PARTITIONING:
			val = "EQUAL_PARTITIONING";
			break;
		default:
			break;
	}
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Data_Cache_Capacity";
	val = std::to_string(Data_Cache_Capacity);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Data_Cache_DRAM_Row_Size";
	val = std::to_string(Data_Cache_DRAM_Row_Size);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Data_Cache_DRAM_Data_Rate";
	val = std::to_string(Data_Cache_DRAM_Data_Rate);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Data_Cache_DRAM_Data_Busrt_Size";
	val = std::to_string(Data_Cache_DRAM_Data_Busrt_Size);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Data_Cache_DRAM_tRCD";
	val = std::to_string(Data_Cache_DRAM_tRCD);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Data_Cache_DRAM_tCL";
	val = std::to_string(Data_Cache_DRAM_tCL);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Data_Cache_DRAM_tRP";
	val = std::to_string(Data_Cache_DRAM_tRP);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Address_Mapping";
	switch (Address_Mapping) {
		case SSD_Components::Flash_Address_Mapping_Type::PAGE_LEVEL:
			val = "PAGE_LEVEL";
			break;
		case SSD_Components::Flash_Address_Mapping_Type::HYBRID:
			val = "HYBRID";
			break;
		default:
			break;
	}
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Ideal_Mapping_Table";
	val = (Ideal_Mapping_Table ? "true" : "false");
	xmlwriter.Write_attribute_string(attr, val);
	
	attr = "CMT_Capacity";
	val = std::to_string(CMT_Capacity);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "CMT_Sharing_Mode";
	switch (CMT_Sharing_Mode) {
		case SSD_Components::CMT_Sharing_Mode::SHARED:
			val = "SHARED";
			break;
		case SSD_Components::CMT_Sharing_Mode::EQUAL_SIZE_PARTITIONING:
			val = "EQUAL_SIZE_PARTITIONING";
			break;
		default:
			break;
	}
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Plane_Allocation_Scheme";
	switch (Plane_Allocation_Scheme) {
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::CDPW:
			val = "CDPW";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::CDWP:
			val = "CDWP";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::CPDW:
			val = "CPDW";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::CPWD:
			val = "CPWD";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::CWDP:
			val = "CWDP";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::CWPD:
			val = "CWPD";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::DCPW:
			val = "DCPW";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::DCWP:
			val = "DCWP";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::DPCW:
			val = "DPCW";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::DPWC:
			val = "DPWC";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::DWCP:
			val = "DWCP";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::DWPC:
			val = "DWPC";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::PCDW:
			val = "PCDW";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::PCWD:
			val = "PCWD";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::PDCW:
			val = "PDCW";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::PDWC:
			val = "PDWC";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::PWCD:
			val = "PWCD";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::PWDC:
			val = "PWDC";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::WCDP:
			val = "WCDP";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::WCPD:
			val = "WCPD";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::WDCP:
			val = "WDCP";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::WDPC:
			val = "WDPC";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::WPCD:
			val = "WPCD";
			break;
		case SSD_Components::Flash_Plane_Allocation_Scheme_Type::WPDC:
			val = "WPDC";
			break;
		default:
			break;
	}
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Transaction_Scheduling_Policy";
	switch (Transaction_Scheduling_Policy) {
		case SSD_Components::Flash_Scheduling_Type::OUT_OF_ORDER:
			val = "OUT_OF_ORDER";
			break;
		case SSD_Components::Flash_Scheduling_Type::PRIORITY_OUT_OF_ORDER:
			val = "PRIORITY_OUT_OF_ORDER";
			break;
		case SSD_Components::Flash_Scheduling_Type::FLIN:
			val = "FLIN";
			break;
		default:
			break;
	}
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Overprovisioning_Ratio";
	val = std::to_string(Overprovisioning_Ratio);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Bad_Block_Retirement_Enabled";
	val = (Bad_Block_Retirement_Enabled ? "true" : "false");
	xmlwriter.Write_attribute_string(attr, val);

	attr = "End_of_Life_Threshold";
    xmlwriter.Write_attribute_string("Trace_Read_Initialization_Enabled", Trace_Read_Initialization_Enabled ? "true" : "false");
    xmlwriter.Write_attribute_string("SWANS_TEC_Scope", SWANS_TEC_Scope);
	xmlwriter.Write_attribute_string("End_of_Life_Mode", End_of_Life_Mode);
	xmlwriter.Write_attribute_string("TEC_Reference_Mode", TEC_Reference_Mode);
	xmlwriter.Write_attribute_string("Unmapped_Read_Policy", Unmapped_Read_Policy);
	xmlwriter.Write_attribute_string("Initial_Device_State_File", Initial_Device_State_File);
	xmlwriter.Write_attribute_string("Final_Device_State_File", Final_Device_State_File);
	xmlwriter.Write_attribute_string("End_of_Life_TEC_Threshold_Percent", std::to_string(End_of_Life_TEC_Threshold_Percent));
	val = std::to_string(End_of_Life_Threshold);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "GC_Exec_Threshold";
	val = std::to_string(GC_Exec_Threshold);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "GC_Block_Selection_Policy";
	switch (GC_Block_Selection_Policy) {
		case SSD_Components::GC_Block_Selection_Policy_Type::GREEDY:
			val = "GREEDY";
			break;
		case SSD_Components::GC_Block_Selection_Policy_Type::RGA:
			val = "RGA";
			break;
		case SSD_Components::GC_Block_Selection_Policy_Type::RANDOM:
			val = "RANDOM";
			break;
		case SSD_Components::GC_Block_Selection_Policy_Type::RANDOM_P:
			val = "RANDOM_P";
			break;
		case SSD_Components::GC_Block_Selection_Policy_Type::RANDOM_PP:
			val = "RANDOM_PP";
			break;
		case SSD_Components::GC_Block_Selection_Policy_Type::FIFO:
			val = "FIFO";
			break;
		default:
			break;
	}
	xmlwriter.Write_attribute_string(attr, val);
	
	attr = "Use_Copyback_for_GC";
	val = (Use_Copyback_for_GC ? "true" : "false");
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Preemptible_GC_Enabled";
	val = (Preemptible_GC_Enabled ? "true" : "false");
	xmlwriter.Write_attribute_string(attr, val);

	attr = "GC_Hard_Threshold";
	val = std::to_string(GC_Hard_Threshold);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Dynamic_Wearleveling_Enabled";
	val = (Dynamic_Wearleveling_Enabled ? "true" : "false");
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Static_Wearleveling_Enabled";
	val = (Static_Wearleveling_Enabled ? "true" : "false");
	xmlwriter.Write_attribute_string(attr, val);
	
	attr = "Static_Wearleveling_Threshold";
	val = std::to_string(Static_Wearleveling_Threshold);
	xmlwriter.Write_attribute_string(attr, val);
	
	attr = "Preferred_suspend_erase_time_for_read";
	val = std::to_string(Preferred_suspend_erase_time_for_read);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Preferred_suspend_erase_time_for_write";
	val = std::to_string(Preferred_suspend_erase_time_for_write);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Preferred_suspend_write_time_for_read";
	val = std::to_string(Preferred_suspend_write_time_for_read);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Flash_Channel_Count";
	val = std::to_string(Flash_Channel_Count);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Flash_Channel_Width";
	val = std::to_string(Flash_Channel_Width);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Channel_Transfer_Rate";
	val = std::to_string(Channel_Transfer_Rate);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Chip_No_Per_Channel";
	val = std::to_string(Chip_No_Per_Channel);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Flash_Comm_Protocol";
	switch (Flash_Comm_Protocol) {
		case SSD_Components::ONFI_Protocol::NVDDR2:
			val = "NVDDR2";
			break;
		default:
			break;
	}
	xmlwriter.Write_attribute_string(attr, val);

	// RAID 파라미터 추가
	attr = "SSD_Count";
	val = std::to_string(SSD_Count);
	xmlwriter.Write_attribute_string(attr, val);     // SSD 개수
	if (!Per_SSD_Overprovisioning_Ratio.empty())
		xmlwriter.Write_attribute_string("Per_SSD_Overprovisioning_Ratio", Per_SSD_Overprovisioning_Ratio);

	attr = "Stripe_Unit_LBA";
	val = std::to_string(Stripe_Unit_LBA);
	xmlwriter.Write_attribute_string(attr, val);     // 스트라이프 유닛 크기

	attr = "SWANS_Enabled";
	val = (SWANS_Enabled ? "true" : "false");
	xmlwriter.Write_attribute_string(attr, val);

	attr = "SWANS_Zone_Size_LBA";
	val = std::to_string(SWANS_Zone_Size_LBA);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "Zone_Stripe_Multiplier";
	val = std::to_string(Zone_Stripe_Multiplier);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "SWANS_Epoch_Length";
	val = std::to_string(SWANS_Epoch_Length);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "SWANS_Epoch_Default";
	val = std::to_string(SWANS_Epoch_Default);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "SWANS_Epoch_Placement";
	val = std::to_string(SWANS_Epoch_Placement);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "SWANS_Epoch_Migration";
	val = std::to_string(SWANS_Epoch_Migration);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "SWANS_TH_Precautionary";
	xmlwriter.Write_attribute_string("SWANS_Wear_Metric", SWANS_Wear_Metric);
	xmlwriter.Write_attribute_string("SWANS_State_Evaluation", SWANS_State_Evaluation);
	xmlwriter.Write_attribute_string("SWANS_Migration_Trigger", SWANS_Migration_Trigger);
	xmlwriter.Write_attribute_string("SWANS_Zone_Selection", SWANS_Zone_Selection);
	xmlwriter.Write_attribute_string("SWANS_TEC_TH_Precautionary_PctPoint", std::to_string(SWANS_TEC_TH_Precautionary_PctPoint));
	xmlwriter.Write_attribute_string("SWANS_TEC_TH_Critical_PctPoint", std::to_string(SWANS_TEC_TH_Critical_PctPoint));
	xmlwriter.Write_attribute_double("SWANS_PWL_Alpha", SWANS_PWL_Alpha);

	xmlwriter.Write_attribute_string("SWANS_Zone_Popularity_Mode", SWANS_Zone_Popularity_Mode);
	xmlwriter.Write_attribute_string("SWANS_Zone_Popularity_Period", std::to_string(SWANS_Zone_Popularity_Period));
	xmlwriter.Write_attribute_string("op_zone_migration", SWANS_Reserve_Zone_Enabled ? "true" : "false");
	xmlwriter.Write_attribute_string("SWANS_Migration_Slice_Time", std::to_string(SWANS_Migration_Slice_Time));
	xmlwriter.Write_attribute_string("SWANS_Migration_Slice_Sectors", std::to_string(SWANS_Migration_Slice_Sectors));
	xmlwriter.Write_attribute_string("SWANS_Migration_Pause_Duration", std::to_string(SWANS_Migration_Pause_Duration));
	xmlwriter.Write_attribute_string("SWANS_Migration_Pause_On_Read", SWANS_Migration_Pause_On_Read ? "true" : "false");
	val = std::to_string(SWANS_TH_Precautionary);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "SWANS_TH_Critical";
	val = std::to_string(SWANS_TH_Critical);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "SWANS_Balance_Unit_Bytes";
	val = std::to_string(SWANS_Balance_Unit_Bytes);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "SWANS_Max_Concurrent_Migrations";
	val = std::to_string(SWANS_Max_Concurrent_Migrations);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "SWANS_Migration_Buffer_Limit";
	val = std::to_string(SWANS_Migration_Working_Queue_Limit); // legacy alias, request count
	xmlwriter.Write_attribute_string(attr, val);

	attr = "SWANS_Migration_Working_Queue_Limit";
	val = std::to_string(SWANS_Migration_Working_Queue_Limit);
	xmlwriter.Write_attribute_string(attr, val);

	attr = "SWANS_Buffered_Write_Completion_Mode";
	val = SWANS_Buffered_Write_Completion_Mode;
	xmlwriter.Write_attribute_string(attr, val);

	Flash_Parameters.XML_serialize(xmlwriter);
	xmlwriter.Write_attribute_string("SWANS_Migration_Mode", SWANS_Migration_Mode);
	xmlwriter.Write_attribute_string("RAID_Telemetry_Enabled", RAID_Telemetry_Enabled ? "true" : "false");
	xmlwriter.Write_attribute_string("RAID_Telemetry_Period", std::to_string(RAID_Telemetry_Period));

	xmlwriter.Write_close_tag();
}

void Device_Parameter_Set::XML_deserialize(rapidxml::xml_node<> *node)
{
	try
	{
		std::set<std::string> reserve_option_names;
		bool pwl_alpha_seen = false;
		bool tec_reference_seen = false;
		for (auto param = node->first_node(); param; param = param->next_sibling()) {
			if (strcmp(param->name(), "Seed") == 0) {
				std::string val = param->value();
				Seed = std::stoi(val);
			} else if (strcmp(param->name(), "Enabled_Preconditioning") == 0) {
				std::string val = param->value();
				std::transform(val.begin(), val.end(), val.begin(), ::toupper);
				Enabled_Preconditioning = (val.compare("FALSE") == 0 ? false : true);
			} else if (strcmp(param->name(), "Memory_Type") == 0) {
				std::string val = param->value();
				std::transform(val.begin(), val.end(), val.begin(), ::toupper);
				if (strcmp(val.c_str(), "FLASH") == 0)
					Memory_Type = NVM::NVM_Type::FLASH;
				else PRINT_ERROR("Unknown NVM type specified in the SSD configuration file")
			} else if (strcmp(param->name(), "HostInterface_Type") == 0) {
				std::string val = param->value();
				std::transform(val.begin(), val.end(), val.begin(), ::toupper);
				if (strcmp(val.c_str(), "NVME") == 0) {
					HostInterface_Type = HostInterface_Types::NVME;
				} else if (strcmp(val.c_str(), "SATA") == 0) {
					HostInterface_Type = HostInterface_Types::SATA;
				} else {
					PRINT_ERROR("Unknown host interface type specified in the SSD configuration file")
				}
			} else if (strcmp(param->name(), "IO_Queue_Depth") == 0) {
				std::string val = param->value();
				IO_Queue_Depth = (uint16_t) std::stoull(val);
			} else if (strcmp(param->name(), "Queue_Fetch_Size") == 0) {
				std::string val = param->value();
				Queue_Fetch_Size = (uint16_t) std::stoull(val);
			} else if (strcmp(param->name(), "Caching_Mechanism") == 0) {
				std::string val = param->value();
				std::transform(val.begin(), val.end(), val.begin(), ::toupper);
				if (strcmp(val.c_str(), "SIMPLE") == 0) {
					Caching_Mechanism = SSD_Components::Caching_Mechanism::SIMPLE;
				} else if (strcmp(val.c_str(), "ADVANCED") == 0) {
					Caching_Mechanism = SSD_Components::Caching_Mechanism::ADVANCED;
				} else {
					PRINT_ERROR("Unknown data caching mechanism specified in the SSD configuration file")
				}
			} else if (strcmp(param->name(), "Data_Cache_Sharing_Mode") == 0) {
				std::string val = param->value();
				std::transform(val.begin(), val.end(), val.begin(), ::toupper);
				if (strcmp(val.c_str(), "SHARED") == 0) {
					Data_Cache_Sharing_Mode = SSD_Components::Cache_Sharing_Mode::SHARED;
				} else if (strcmp(val.c_str(), "EQUAL_PARTITIONING") == 0) {
					Data_Cache_Sharing_Mode = SSD_Components::Cache_Sharing_Mode::EQUAL_PARTITIONING;
				} else {
					PRINT_ERROR("Unknown data cache sharing mode specified in the SSD configuration file")
				}
			} else if (strcmp(param->name(), "Data_Cache_Capacity") == 0) {
				std::string val = param->value();
				Data_Cache_Capacity = std::stoul(val);
			} else if (strcmp(param->name(), "Data_Cache_DRAM_Row_Size") == 0) {
				std::string val = param->value();
				Data_Cache_DRAM_Row_Size = std::stoul(val);
			} else if (strcmp(param->name(), "Data_Cache_DRAM_Data_Rate") == 0) {
				std::string val = param->value();
				Data_Cache_DRAM_Data_Rate = std::stoul(val);
			} else if (strcmp(param->name(), "Data_Cache_DRAM_Data_Busrt_Size") == 0) {
				std::string val = param->value();
				Data_Cache_DRAM_Data_Busrt_Size = std::stoul(val);
			} else if (strcmp(param->name(), "Data_Cache_DRAM_tRCD") == 0) {
				std::string val = param->value();
				Data_Cache_DRAM_tRCD = std::stoul(val);
			} else if (strcmp(param->name(), "Data_Cache_DRAM_tCL") == 0) {
				std::string val = param->value();
				Data_Cache_DRAM_tCL = std::stoul(val);
			} else if (strcmp(param->name(), "Data_Cache_DRAM_tRP") == 0) {
				std::string val = param->value();
				Data_Cache_DRAM_tRP = std::stoul(val);
			} else if (strcmp(param->name(), "Address_Mapping") == 0) {
				std::string val = param->value();
				std::transform(val.begin(), val.end(), val.begin(), ::toupper);
				if (strcmp(val.c_str(), "PAGE_LEVEL") == 0) {
					Address_Mapping = SSD_Components::Flash_Address_Mapping_Type::PAGE_LEVEL;
				} else if (strcmp(val.c_str(), "HYBRID") == 0) {
					Address_Mapping = SSD_Components::Flash_Address_Mapping_Type::HYBRID;
				} else {
					PRINT_ERROR("Unknown address mapping type specified in the SSD configuration file")
				}
			}
			else if (strcmp(param->name(), "Ideal_Mapping_Table") == 0) {
				std::string val = param->value();
				std::transform(val.begin(), val.end(), val.begin(), ::toupper);
				Ideal_Mapping_Table = (val.compare("FALSE") == 0 ? false : true);
			} else if (strcmp(param->name(), "CMT_Capacity") == 0) {
				std::string val = param->value();
				CMT_Capacity = std::stoul(val);
			} else if (strcmp(param->name(), "CMT_Sharing_Mode") == 0) {
				std::string val = param->value();
				std::transform(val.begin(), val.end(), val.begin(), ::toupper);
				if (strcmp(val.c_str(), "SHARED") == 0) {
					CMT_Sharing_Mode = SSD_Components::CMT_Sharing_Mode::SHARED;
				} else if (strcmp(val.c_str(), "EQUAL_PARTITIONING") == 0) {
					CMT_Sharing_Mode = SSD_Components::CMT_Sharing_Mode::EQUAL_SIZE_PARTITIONING;
				} else {
					PRINT_ERROR("Unknown CMT sharing mode specified in the SSD configuration file")
				}
			} else if (strcmp(param->name(), "Plane_Allocation_Scheme") == 0) {
				std::string val = param->value();
				std::transform(val.begin(), val.end(), val.begin(), ::toupper);
				if (strcmp(val.c_str(), "CDPW") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::CDPW;
				} else if (strcmp(val.c_str(), "CDWP") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::CDWP;
				} else if (strcmp(val.c_str(), "CPDW") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::CPDW;
				} else if (strcmp(val.c_str(), "CPWD") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::CPWD;
				} else if (strcmp(val.c_str(), "CWDP") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::CWDP;
				} else if (strcmp(val.c_str(), "CWPD") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::CWPD;
				} else if (strcmp(val.c_str(), "DCPW") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::DCPW;
				} else if (strcmp(val.c_str(), "DCWP") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::DCWP;
				} else if (strcmp(val.c_str(), "DPCW") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::DPCW;
				} else if (strcmp(val.c_str(), "DPWC") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::DPWC;
				} else if (strcmp(val.c_str(), "DWCP") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::DWCP;
				} else if (strcmp(val.c_str(), "DWPC") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::DWPC;
				} else if (strcmp(val.c_str(), "PCDW") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::PCDW;
				} else if (strcmp(val.c_str(), "PCWD") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::PCWD;
				} else if (strcmp(val.c_str(), "PDCW") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::PDCW;
				} else if (strcmp(val.c_str(), "PDWC") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::PDWC;
				} else if (strcmp(val.c_str(), "PWCD") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::PWCD;
				} else if (strcmp(val.c_str(), "PWDC") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::PWDC;
				} else if (strcmp(val.c_str(), "WCDP") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::WCDP;
				} else if (strcmp(val.c_str(), "WCPD") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::WCPD;
				} else if (strcmp(val.c_str(), "WDCP") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::WDCP;
				} else if (strcmp(val.c_str(), "WDPC") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::WDPC;
				} else if (strcmp(val.c_str(), "WPCD") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::WPCD;
				} else if (strcmp(val.c_str(), "WPDC") == 0) {
					Plane_Allocation_Scheme = SSD_Components::Flash_Plane_Allocation_Scheme_Type::WPDC;
				} else {
					PRINT_ERROR("Unknown plane allocation scheme type specified in the SSD configuration file")
				}
			} else if (strcmp(param->name(), "Transaction_Scheduling_Policy") == 0) {
				std::string val = param->value();
				std::transform(val.begin(), val.end(), val.begin(), ::toupper);
				if (strcmp(val.c_str(), "OUT_OF_ORDER") == 0) {
					Transaction_Scheduling_Policy = SSD_Components::Flash_Scheduling_Type::OUT_OF_ORDER;
				}
				else if (strcmp(val.c_str(), "PRIORITY_OUT_OF_ORDER") == 0)
				{
					Transaction_Scheduling_Policy = SSD_Components::Flash_Scheduling_Type::PRIORITY_OUT_OF_ORDER;
				}
				else if (strcmp(val.c_str(), "FLIN") == 0)
				{
					Transaction_Scheduling_Policy = SSD_Components::Flash_Scheduling_Type::FLIN;
				} else {
					PRINT_ERROR("Unknown transaction scheduling type specified in the SSD configuration file")
				}
			} else if (strcmp(param->name(), "Overprovisioning_Ratio") == 0) {
				std::string val = param->value();
				Overprovisioning_Ratio = std::stod(val);
				if(Overprovisioning_Ratio < 0.05) {
					PRINT_MESSAGE("The specified overprovisioning ratio is too small. The simluation may not run correctly.")
				}
			} else if (strcmp(param->name(), "Bad_Block_Retirement_Enabled") == 0) {
				std::string val = param->value();
				std::transform(val.begin(), val.end(), val.begin(), ::toupper);
				if (val == "TRUE") {
					Bad_Block_Retirement_Enabled = true;
				} else if (val == "FALSE") {
					Bad_Block_Retirement_Enabled = false;
				} else {
					PRINT_ERROR("Bad_Block_Retirement_Enabled must be true or false")
				}
            } else if (strcmp(param->name(), "Trace_Read_Initialization_Enabled") == 0) {
                const std::string value=param->value();
                if(value!="true" && value!="false")throw std::invalid_argument("Invalid Trace_Read_Initialization_Enabled");
                Trace_Read_Initialization_Enabled=value=="true";
			} else if (strcmp(param->name(), "Initial_Device_State_File") == 0
				|| strcmp(param->name(), "Final_Device_State_File") == 0) {
				std::string path = param->value();
				const char* blank = " \t\r\n";
				path.erase(0, path.find_first_not_of(blank));
				path.erase(path.find_last_not_of(blank) + 1);
				(param->name()[0] == 'I' ? Initial_Device_State_File : Final_Device_State_File) = path;
			} else if (strcmp(param->name(), "End_of_Life_Mode") == 0) {
				End_of_Life_Mode = param->value();
			} else if (strcmp(param->name(), "TEC_Reference_Mode") == 0) {
				if (tec_reference_seen) throw std::invalid_argument("Specify TEC_Reference_Mode only once");
				tec_reference_seen = true;
				TEC_Reference_Mode = param->value();
				if (TEC_Reference_Mode != "INITIAL_OP" && TEC_Reference_Mode != "EOL_ADJUSTED")
					throw std::invalid_argument("TEC_Reference_Mode must be INITIAL_OP or EOL_ADJUSTED");
			} else if (strcmp(param->name(), "Unmapped_Read_Policy") == 0) {
				Unmapped_Read_Policy = param->value();
				std::transform(Unmapped_Read_Policy.begin(), Unmapped_Read_Policy.end(), Unmapped_Read_Policy.begin(), ::toupper);
				if (Unmapped_Read_Policy != "INITIALIZE" && Unmapped_Read_Policy != "IGNORE") {
					PRINT_ERROR("Unmapped_Read_Policy must be INITIALIZE or IGNORE")
				}
			} else if (strcmp(param->name(), "End_of_Life_TEC_Threshold_Percent") == 0) {
				const std::string value = param->value();
				size_t end = 0;
				const double threshold = std::stod(value, &end);
				if (value.find_first_not_of(" \t\r\n\f\v", end) != std::string::npos)
					throw std::invalid_argument("Invalid End_of_Life_TEC_Threshold_Percent");
				if (!std::isfinite(threshold) || threshold <= 0 || threshold > 100) {
					PRINT_ERROR("End_of_Life_TEC_Threshold_Percent must be in (0, 100]")
				}
				End_of_Life_TEC_Threshold_Percent = threshold;
			} else if (strcmp(param->name(), "End_of_Life_Threshold") == 0) {
				std::string val = param->value();
				End_of_Life_Threshold = std::stod(val);
			} else if (strcmp(param->name(), "GC_Exec_Threshold") == 0) {
				std::string val = param->value();
				GC_Exec_Threshold = std::stod(val);
			} else if (strcmp(param->name(), "GC_Block_Selection_Policy") == 0) {
				std::string val = param->value();
				std::transform(val.begin(), val.end(), val.begin(), ::toupper);
				if (strcmp(val.c_str(), "GREEDY") == 0) {
					GC_Block_Selection_Policy = SSD_Components::GC_Block_Selection_Policy_Type::GREEDY;
				} else if (strcmp(val.c_str(), "RGA") == 0) {
					GC_Block_Selection_Policy = SSD_Components::GC_Block_Selection_Policy_Type::RGA;
				} else if (strcmp(val.c_str(), "RANDOM") == 0) {
					GC_Block_Selection_Policy = SSD_Components::GC_Block_Selection_Policy_Type::RANDOM;
				} else if (strcmp(val.c_str(), "RANDOM_P") == 0) {
					GC_Block_Selection_Policy = SSD_Components::GC_Block_Selection_Policy_Type::RANDOM_P;
				} else if (strcmp(val.c_str(), "RANDOM_PP") == 0) {
					GC_Block_Selection_Policy = SSD_Components::GC_Block_Selection_Policy_Type::RANDOM_PP;
				} else if (strcmp(val.c_str(), "FIFO") == 0) {
					GC_Block_Selection_Policy = SSD_Components::GC_Block_Selection_Policy_Type::FIFO;
				} else {
					PRINT_ERROR("Unknown GC block selection policy specified in the SSD configuration file")
				}
			} else if (strcmp(param->name(), "Use_Copyback_for_GC") == 0) {
					std::string val = param->value();
					std::transform(val.begin(), val.end(), val.begin(), ::toupper);
					Use_Copyback_for_GC = (val.compare("FALSE") == 0 ? false : true);
			} else if (strcmp(param->name(), "Preemptible_GC_Enabled") == 0) {
				std::string val = param->value();
				std::transform(val.begin(), val.end(), val.begin(), ::toupper);
				Preemptible_GC_Enabled = (val.compare("FALSE") == 0? false : true);
			} else if (strcmp(param->name(), "GC_Hard_Threshold") == 0) {
				std::string val = param->value();
				GC_Hard_Threshold = std::stod(val);
			} else if (strcmp(param->name(), "Dynamic_Wearleveling_Enabled") == 0) {
				std::string val = param->value();
				std::transform(val.begin(), val.end(), val.begin(), ::toupper);
				Dynamic_Wearleveling_Enabled = (val.compare("FALSE") == 0 ? false : true);
			} else if (strcmp(param->name(), "Static_Wearleveling_Enabled") == 0) {
				std::string val = param->value();
				std::transform(val.begin(), val.end(), val.begin(), ::toupper);
				Static_Wearleveling_Enabled = (val.compare("FALSE") == 0 ? false : true);
			} else if (strcmp(param->name(), "Static_Wearleveling_Threshold") == 0) {
				std::string val = param->value();
				Static_Wearleveling_Threshold = std::stoul(val);
			} else if (strcmp(param->name(), "Prefered_suspend_erase_time_for_read") == 0) {
				std::string val = param->value();
				Preferred_suspend_erase_time_for_read = std::stoull(val);
			} else if (strcmp(param->name(), "Preferred_suspend_erase_time_for_write") == 0) {
				std::string val = param->value();
				Preferred_suspend_erase_time_for_write = std::stoull(val);
			} else if (strcmp(param->name(), "Preferred_suspend_write_time_for_read") == 0) {
				std::string val = param->value();
				Preferred_suspend_write_time_for_read = std::stoull(val);
			} else if (strcmp(param->name(), "Flash_Channel_Count") == 0) {
				std::string val = param->value();
				Flash_Channel_Count = std::stoul(val);
			} else if (strcmp(param->name(), "Flash_Channel_Width") == 0) {
				std::string val = param->value();
				Flash_Channel_Width = std::stoul(val);
			} else if (strcmp(param->name(), "Channel_Transfer_Rate") == 0) {
				std::string val = param->value();
				Channel_Transfer_Rate = std::stoul(val);
			} else if (strcmp(param->name(), "Chip_No_Per_Channel") == 0) {
				std::string val = param->value();
				Chip_No_Per_Channel = std::stoul(val);
			} else if (strcmp(param->name(), "Flash_Comm_Protocol") == 0) {
				std::string val = param->value();
				std::transform(val.begin(), val.end(), val.begin(), ::toupper);
				if (strcmp(val.c_str(), "NVDDR2") == 0) {
					Flash_Comm_Protocol = SSD_Components::ONFI_Protocol::NVDDR2;
				} else {
					PRINT_ERROR("Unknown flash communication protocol type specified in the SSD configuration file")
				}
			// RAID 파라미터 변수 반영 추가
			} else if (strcmp(param->name(), "SSD_Count") == 0) {
				std::string val = param->value();
				SSD_Count = std::stoul(val);
			} else if (strcmp(param->name(), "Per_SSD_Overprovisioning_Ratio") == 0) {
				Per_SSD_Overprovisioning_Ratio = param->value();
			} else if (strcmp(param->name(), "Stripe_Unit_LBA") == 0) {
				std::string val = param->value();
				Stripe_Unit_LBA = std::stoul(val);
			} else if (std::string(param->name()) == "op_zone_migration"
				|| std::string(param->name()) == "SWANS_Reserve_Zone_Enabled") {
				if (!reserve_option_names.insert(param->name()).second)
					throw std::invalid_argument("Duplicate OP zone migration option");
				const bool previous = SWANS_Reserve_Zone_Enabled;
				Set_swans_parameter(param->name(), param->value(), *this);
				// Older serialized settings contain both aliases with the same value.
				if (reserve_option_names.size() > 1 && previous != SWANS_Reserve_Zone_Enabled)
					throw std::invalid_argument("Conflicting OP zone migration aliases");
			} else if (std::string(param->name()) == "SWANS_Migration_Slice_Time"
				|| std::string(param->name()) == "SWANS_Migration_Slice_Sectors"
				|| std::string(param->name()) == "SWANS_Migration_Pause_Duration"
				|| std::string(param->name()) == "SWANS_Migration_Pause_On_Read") {
				Set_swans_parameter(param->name(), param->value(), *this);
			} else if (strcmp(param->name(), "SWANS_Enabled") == 0) {
				std::string val = param->value();
				std::transform(val.begin(), val.end(), val.begin(), ::toupper);
				SWANS_Enabled = (val.compare("FALSE") == 0 ? false : true);
			} else if (strcmp(param->name(), "SWANS_Zone_Size_LBA") == 0) {
				std::string val = param->value();
				SWANS_Zone_Size_LBA = std::stoul(val);
			} else if (strcmp(param->name(), "Zone_Stripe_Multiplier") == 0) {
				std::string val = param->value();
				Zone_Stripe_Multiplier = std::stoul(val);
			} else if (strcmp(param->name(), "SWANS_Epoch_Length") == 0) {
				std::string val = param->value();
				SWANS_Epoch_Length = std::stoull(val);
				SWANS_Epoch_Default = SWANS_Epoch_Length;
				SWANS_Epoch_Placement = SWANS_Epoch_Length;
				SWANS_Epoch_Migration = SWANS_Epoch_Length;
			} else if (strcmp(param->name(), "SWANS_Epoch_Default") == 0) {
				std::string val = param->value();
				SWANS_Epoch_Default = std::stoull(val);
				SWANS_Epoch_Length = SWANS_Epoch_Default;
			} else if (strcmp(param->name(), "SWANS_Epoch_Placement") == 0) {
				std::string val = param->value();
				SWANS_Epoch_Placement = std::stoull(val);
			} else if (strcmp(param->name(), "SWANS_Epoch_Migration") == 0) {
				std::string val = param->value();
				SWANS_Epoch_Migration = std::stoull(val);
			} else if (Is_pwl_alpha_option(param->name())) {
				if (pwl_alpha_seen)
					throw std::invalid_argument("Specify SWANS_PWL_Alpha or SWANS_PWL_Initial_Threshold_Percent only once");
				Set_swans_parameter(param->name(), param->value(), *this);
				pwl_alpha_seen = true;
			} else if (strcmp(param->name(), "SWANS_Migration_Mode") == 0
				|| strcmp(param->name(), "SWANS_State_Evaluation") == 0
                || strcmp(param->name(), "SWANS_TEC_Scope") == 0) {
				if (!Set_swans_parameter(param->name(), param->value(), *this)) throw std::invalid_argument("Invalid migration mode");
			} else if (strcmp(param->name(), "SWANS_Migration_Trigger") == 0) {
				SWANS_Migration_Trigger = param->value();
			} else if (strcmp(param->name(), "SWANS_Zone_Selection") == 0) {
				SWANS_Zone_Selection = param->value();
			} else if (strcmp(param->name(), "SWANS_TEC_TH_Precautionary_PctPoint") == 0) {
				SWANS_TEC_TH_Precautionary_PctPoint = std::stod(param->value());
			} else if (strcmp(param->name(), "SWANS_TEC_TH_Critical_PctPoint") == 0) {
				SWANS_TEC_TH_Critical_PctPoint = std::stod(param->value());
			} else if (strcmp(param->name(), "SWANS_Wear_Metric") == 0) {
				SWANS_Wear_Metric = param->value();
			} else if (strcmp(param->name(), "SWANS_Zone_Popularity_Mode") == 0) {
				SWANS_Zone_Popularity_Mode = param->value();
			} else if (strcmp(param->name(), "SWANS_Zone_Popularity_Period") == 0) {
				SWANS_Zone_Popularity_Period = std::stoull(param->value());
			} else if (strcmp(param->name(), "SWANS_TH_Precautionary") == 0) {
				std::string val = param->value();
				SWANS_TH_Precautionary = std::stod(val);
			} else if (strcmp(param->name(), "SWANS_TH_Critical") == 0) {
				std::string val = param->value();
				SWANS_TH_Critical = std::stod(val);
			} else if (strcmp(param->name(), "SWANS_Balance_Unit_Bytes") == 0) {
				std::string val = param->value();
				SWANS_Balance_Unit_Bytes = std::stoull(val);
			} else if (strcmp(param->name(), "SWANS_Max_Concurrent_Migrations") == 0) {
				std::string val = param->value();
				SWANS_Max_Concurrent_Migrations = std::stoul(val);
			} else if (strcmp(param->name(), "SWANS_Migration_Buffer_Limit") == 0) {
				std::string val = param->value();
				SWANS_Migration_Buffer_Limit = std::stoul(val);
				// Explicit canonical option wins, regardless of XML element order.
				if (node->first_node("SWANS_Migration_Working_Queue_Limit") == nullptr)
					SWANS_Migration_Working_Queue_Limit = SWANS_Migration_Buffer_Limit;
			} else if (strcmp(param->name(), "SWANS_Migration_Working_Queue_Limit") == 0) {
				std::string val = param->value();
				SWANS_Migration_Working_Queue_Limit = std::stoul(val);
			} else if (strcmp(param->name(), "SWANS_Buffered_Write_Completion_Mode") == 0) {
				std::string val = param->value();
				std::transform(val.begin(), val.end(), val.begin(), ::toupper);
				SWANS_Buffered_Write_Completion_Mode = val;
			}
			else if (strcmp(param->name(), "RAID_Telemetry_Period") == 0) {
				RAID_Telemetry_Period = std::stoull(param->value());
			} else if (strcmp(param->name(), "RAID_Telemetry_Enabled") == 0) {
				const std::string value = param->value();
				if (value != "true" && value != "false") throw std::invalid_argument("Invalid RAID_Telemetry_Enabled");
				RAID_Telemetry_Enabled = value == "true";
			} else if (strcmp(param->name(), "Flash_Parameter_Set") == 0)
			{
				Flash_Parameters.XML_deserialize(param);
			}
		}
		SWANS_Migration_Buffer_Limit = SWANS_Migration_Working_Queue_Limit;
		if (SWANS_Migration_Working_Queue_Limit == 0 || SWANS_Buffered_Write_Completion_Mode != "DEFERRED") {
			throw std::invalid_argument("Working queue limit must be positive; only DEFERRED completion is supported");
		}
        if (!SSD_Components::Uses_op_ratio_threshold(End_of_Life_Mode) && End_of_Life_Mode != "TEC" && End_of_Life_Mode != "GC_NO_SPACE")
            throw std::invalid_argument("End_of_Life_Mode must be OP_RATIO, TEC, GC_NO_SPACE or OP_RATIO_OR_GC_NO_SPACE");
		if (TEC_Reference_Mode == "EOL_ADJUSTED" && !SSD_Components::Uses_op_ratio_threshold(End_of_Life_Mode))
			throw std::invalid_argument("EOL_ADJUSTED requires OP_RATIO or OP_RATIO_OR_GC_NO_SPACE");
		if (SSD_Components::Uses_op_ratio_threshold(End_of_Life_Mode) && (!std::isfinite(End_of_Life_Threshold) || End_of_Life_Threshold < 0.0 || End_of_Life_Threshold >= Overprovisioning_Ratio)) {
			PRINT_ERROR("End_of_Life_Threshold must be non-negative and smaller than Overprovisioning_Ratio")
		}
        if (Trace_Read_Initialization_Enabled && Enabled_Preconditioning)
            throw std::invalid_argument("Trace read initialization is separate from preconditioning; enable only one");
		if (Bad_Block_Retirement_Enabled && Flash_Parameters.Block_PE_Cycles_Limit == 0) {
			PRINT_ERROR("Block_PE_Cycles_Limit must be positive when bad-block retirement is enabled")
		}
	}
	catch (const std::exception& e)
	{
		throw std::invalid_argument(std::string("Device_Parameter_Set: ") + e.what());
	}
}

// Same logical capacity, different number of physical blocks: blocks = logical / (1 - OP), rounded to whole blocks.
void Device_Parameter_Set::Apply_per_ssd_overprovisioning(std::vector<Device_Parameter_Set>& configs) const
{
	if (Per_SSD_Overprovisioning_Ratio.empty()) return;
	if (!Initial_Device_State_File.empty() || !Final_Device_State_File.empty())
		throw std::invalid_argument("Per_SSD_Overprovisioning_Ratio does not support saved device states");
	std::vector<double> ratios;
	std::stringstream list(Per_SSD_Overprovisioning_Ratio);
	for (std::string item; std::getline(list, item, ',');) ratios.push_back(std::stod(item));
	if (ratios.size() != configs.size())
		throw std::invalid_argument("Per_SSD_Overprovisioning_Ratio needs one value per SSD");
	const double logical_blocks = Flash_Parameters.Block_No_Per_Plane * (1.0 - Overprovisioning_Ratio);
	for (size_t i = 0; i < configs.size(); ++i) {
		if (!(ratios[i] > End_of_Life_Threshold && ratios[i] < 1.0))
			throw std::invalid_argument("Per_SSD_Overprovisioning_Ratio values must be above End_of_Life_Threshold and below 1");
		if (ratios[i] != Overprovisioning_Ratio) {
			const unsigned int blocks = static_cast<unsigned int>(std::lround(logical_blocks / (1.0 - ratios[i])));
			configs[i].Flash_Parameters.Block_No_Per_Plane = blocks;
			configs[i].Overprovisioning_Ratio = 1.0 - logical_blocks / blocks;
		}
		std::cout << "[SSD_OP] SSD=" << i << " BlocksPerPlane=" << configs[i].Flash_Parameters.Block_No_Per_Plane
			<< " OP=" << configs[i].Overprovisioning_Ratio << " LogicalBlocksPerPlane=" << logical_blocks << std::endl;
	}
}
