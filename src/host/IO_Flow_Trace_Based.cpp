#include <cstdlib>
#include <stdexcept>
#include "IO_Flow_Trace_Based.h"
#include "../utils/StringTools.h"
#include "ASCII_Trace_Definition.h"
#include "../utils/DistributionTypes.h"
#include "../ssd/Device_Lifecycle_Monitor.h"
#include <stdexcept>

namespace Host_Components
{
IO_Flow_Trace_Based::IO_Flow_Trace_Based(const sim_object_id_type &name, uint16_t flow_id, LHA_type start_lsa_on_device, LHA_type end_lsa_on_device, uint16_t io_queue_id,
										 uint16_t nvme_submission_queue_size, uint16_t nvme_completion_queue_size, IO_Flow_Priority_Class::Priority priority_class, double initial_occupancy_ratio,
										 std::string trace_file_path, Trace_Time_Unit time_unit, unsigned int total_replay_count, unsigned int percentage_to_be_simulated,
										 HostInterface_Types SSD_device_type, PCIe_Root_Complex *pcie_root_complex, SATA_HBA *sata_hba,
										 bool enabled_logging, sim_time_type logging_period, std::string logging_file_path, const std::string& trace_directory, const std::string& extension, unsigned int seed, uint64_t gap_ns, Out_Of_Range_Policy_Type out_of_range_policy) : IO_Flow_Base(name, flow_id, start_lsa_on_device, end_lsa_on_device, io_queue_id, nvme_submission_queue_size, nvme_completion_queue_size, priority_class, 0, initial_occupancy_ratio, 0, SSD_device_type, pcie_root_complex, sata_hba, enabled_logging, logging_period, logging_file_path),
																									  trace_file_path(trace_file_path), time_unit(time_unit), total_replay_no(total_replay_count), percentage_to_be_simulated(percentage_to_be_simulated),
																									  replay_counter(1), repeat_until_eol(total_replay_count == 0), total_requests_in_file(0), time_offset(0), out_of_range_policy(out_of_range_policy)
{
	if (!trace_directory.empty() && out_of_range_policy == Out_Of_Range_Policy_Type::SKIP)
		throw std::invalid_argument("Out_Of_Range_Policy=SKIP supports File_Path only, not Trace_Directory");
	pool_enabled = !trace_directory.empty();
	pool_seed = seed;
	pool_gap_ns = gap_ns;
	if (pool_enabled) {
		if (!repeat_until_eol || percentage_to_be_simulated != 100 || !trace_file_path.empty())
			throw std::invalid_argument("Trace_Directory requires Relay_Count=0, Percentage_To_Be_Executed=100 and an empty File_Path");
		pool.Initialize(trace_directory, extension, seed, time_unit, gap_ns);
		this->trace_file_path = pool.Files().front();
	}
	if (this->percentage_to_be_simulated > 100)
	{
		this->percentage_to_be_simulated = 100;
		PRINT_MESSAGE("Bad value for percentage of trace file! It is set to 100 % ");
	}
	if (repeat_until_eol && this->percentage_to_be_simulated != 100) {
		this->percentage_to_be_simulated = 100;
	}
}

IO_Flow_Trace_Based::~IO_Flow_Trace_Based()
{
}

void IO_Flow_Trace_Based::Report_results_in_XML(std::string prefix, Utils::XmlWriter& xmlwriter)
{
	IO_Flow_Base::Report_results_in_XML(prefix, xmlwriter);
	if (out_of_range_policy == Out_Of_Range_Policy_Type::SKIP) {
		xmlwriter.Write_open_tag(prefix + ".TraceAddressFilter");
		xmlwriter.Write_attribute_string("Flow_ID", ID());
		xmlwriter.Write_attribute_string("Out_Of_Range_Policy", "SKIP");
		xmlwriter.Write_attribute_string("File_Requests", std::to_string(uint64_t(total_requests_in_file) + skipped_requests_in_file));
		xmlwriter.Write_attribute_string("Kept_Requests", std::to_string(total_requests_in_file));
		xmlwriter.Write_attribute_string("Skipped_Requests", std::to_string(skipped_requests_in_file));
		xmlwriter.Write_close_tag();
	}
	if (!pool_enabled) return;
	auto escaped = [](const std::string& value) {
		std::string result;
		for (char ch : value) {
			if (ch == '&') result += "&amp;";
			else if (ch == '<') result += "&lt;";
			else if (ch == '>') result += "&gt;";
			else result += ch;
		}
		return result;
	};
	xmlwriter.Write_open_tag(prefix + ".TracePool");
	xmlwriter.Write_attribute_string("Flow_ID", ID());
	xmlwriter.Write_attribute_string("Seed", std::to_string(pool_seed));
	xmlwriter.Write_attribute_string("Inter_File_Gap_NS", std::to_string(pool_gap_ns));
	xmlwriter.Write_attribute_string("Sampling", "UNIFORM_WITH_REPLACEMENT_SORTED_FILES_MT19937");
	xmlwriter.Write_attribute_string("Replay_Round", std::to_string(pool.Round()));
	xmlwriter.Write_attribute_string("Current_File", escaped(pool.Current_file()));
	for (const auto& path : pool.Files()) xmlwriter.Write_attribute_string("Trace_File", escaped(path));
	xmlwriter.Write_close_tag();
}

TraceAnalysis IO_Flow_Trace_Based::Analyze_input(unsigned int spp, bool initialize) const
{
    if (pool_enabled) {
        if (initialize) throw std::invalid_argument("Trace read initialization requires a finite single-file flow; Trace_Directory is unsupported with this option");
        return TraceAnalysis();
    }
    return Analyze_trace(trace_file_path,start_lsa_on_device,end_lsa_on_device,spp,initialize,percentage_to_be_simulated,out_of_range_policy);
}

bool IO_Flow_Trace_Based::Skips_trace_line(const std::string& line) const
{
	return out_of_range_policy == Out_Of_Range_Policy_Type::SKIP
		&& !Trace_address_in_range(Parse_trace_record(line, trace_file_path, 0), start_lsa_on_device, end_lsa_on_device);
}

bool IO_Flow_Trace_Based::Read_trace_line()
{
	std::string trace_line;
	while (std::getline(trace_file, trace_line)) {
		Utils::Helper_Functions::Remove_cr(trace_line);
		if (Skips_trace_line(trace_line)) continue;
		current_trace_line.clear();
		Utils::Helper_Functions::Tokenize(trace_line, ASCIILineDelimiter, current_trace_line);
		return true;
	}
	return false;
}

Host_IO_Request *IO_Flow_Trace_Based::Generate_next_request()
{
    if (current_trace_line.empty() || (!repeat_until_eol && STAT_generated_request_count>=total_requests_to_be_generated)) return nullptr;
    std::string text;
    for(const auto& field:current_trace_line){if(!text.empty())text+=' ';text+=field;}
    const uint64_t line=total_requests_in_file ? STAT_generated_request_count%total_requests_in_file+1 : STAT_generated_request_count+1;
    const std::string file=pool_enabled?pool.Current_file()+" (pool request sequence)":trace_file_path;
    auto record=Parse_trace_record(text,file,line);
    const auto address=Validate_trace_address(record,start_lsa_on_device,end_lsa_on_device,file,line);
    auto* request=new Host_IO_Request;
    request->Type=record.Write?Host_IO_Request_Type::WRITE:Host_IO_Request_Type::READ;
    if(record.Write)++STAT_generated_write_request_count;else ++STAT_generated_read_request_count;
    request->LBA_count=record.Sectors;request->Start_LBA=address;request->Arrival_time=Simulator->Time();
    ++STAT_generated_request_count;return request;
}

void IO_Flow_Trace_Based::NVMe_consume_io_request(Completion_Queue_Entry *io_request)
{
	IO_Flow_Base::NVMe_consume_io_request(io_request);
	IO_Flow_Base::NVMe_update_and_submit_completion_queue_tail();
}

void IO_Flow_Trace_Based::SATA_consume_io_request(Host_IO_Request *io_request)
{
	IO_Flow_Base::SATA_consume_io_request(io_request);
}

void IO_Flow_Trace_Based::Prepare_pool_request()
{
	const auto r = pool.Next();
	replay_counter = static_cast<unsigned int>(pool.Round());
	current_trace_line = {std::to_string(r.Time), std::to_string(r.Device),
		std::to_string(r.Lba), std::to_string(r.Sectors), r.Write ? "0" : "1"};
	Simulator->Register_sim_event(r.Time, this, nullptr, 0, false);
}

void IO_Flow_Trace_Based::Start_simulation()
{
	IO_Flow_Base::Start_simulation();
	if (repeat_until_eol) {
		SSD_Components::Device_Lifecycle_Monitor::Register_end_of_life_handler([this]() {
			SSD_Components::Device_Lifecycle_Monitor::Record_eol_replay_round(replay_counter);
		});
	}
	if (pool_enabled) {
		total_requests_to_be_generated = 0;
		progress_repeat_size = pool.Requests();
		Prepare_pool_request();
		return;
	}
    const auto checked=Analyze_input(1,false);
	std::string trace_line;
	char *pEnd;

	trace_file.open(trace_file_path, std::ios::in);
	if (!trace_file.is_open())
	{
		PRINT_ERROR("Error while opening input trace file: " << trace_file_path)
	}
	PRINT_MESSAGE("Investigating input trace file: " << trace_file_path);

	sim_time_type last_request_arrival_time = 0;
	while (std::getline(trace_file, trace_line))
	{
		Utils::Helper_Functions::Remove_cr(trace_line);
		current_trace_line.clear();
		Utils::Helper_Functions::Tokenize(trace_line, ASCIILineDelimiter, current_trace_line);
		if (current_trace_line.size() != ASCIIItemsPerLine)
		{
			break;
		}
		if (Skips_trace_line(trace_line)) {
			skipped_requests_in_file++;
			continue;
		}
		total_requests_in_file++;
        if (Initialization_scan_record) {
            LHA_type address = std::strtoull(current_trace_line[ASCIITraceAddressColumn].c_str(), &pEnd, 0);
            if (address > end_lsa_on_device - start_lsa_on_device)
                throw std::out_of_range("Trace initialization outside host stream; no address folding");
            address += start_lsa_on_device;
            unsigned int sectors = std::strtoul(current_trace_line[ASCIITraceSizeColumn].c_str(), &pEnd, 0);
            Initialization_scan_record(total_requests_in_file, address, sectors,
                current_trace_line[ASCIITraceTypeColumn].compare(ASCIITraceWriteCode) == 0);
        }
		sim_time_type prev_time = last_request_arrival_time;
		last_request_arrival_time = std::strtoll(current_trace_line[ASCIITraceTimeColumn].c_str(), &pEnd, 10);
		if (last_request_arrival_time < prev_time)
		{
			PRINT_ERROR("Unexpected request arrival time: " << last_request_arrival_time << "\nMQSim expects request arrival times to be monotonically increasing in the input trace!")
		}
	}

	trace_file.close();
	if (total_requests_in_file == 0) {
		PRINT_ERROR("Input trace file contains no valid requests: " << trace_file_path)
	}
	PRINT_MESSAGE("Trace file: " << trace_file_path << " seems healthy");
	if (out_of_range_policy == Out_Of_Range_Policy_Type::SKIP) {
		PRINT_MESSAGE("[TRACE_RANGE] No address folding. Kept " << total_requests_in_file << " requests, skipped " << skipped_requests_in_file << " out-of-range requests");
	}

	if (repeat_until_eol)
	{
		total_requests_to_be_generated = 0;
		progress_repeat_size = total_requests_in_file;
	}
	else if (total_replay_no == 1)
	{
		total_requests_to_be_generated = (int)(((double)percentage_to_be_simulated / 100) * total_requests_in_file);
	}
	else
	{
		total_requests_to_be_generated = total_requests_in_file * total_replay_no;
	}

    if (Initialization_scan_finished) {
        const uint64_t executed_first_pass = repeat_until_eol || total_replay_no != 1
            ? total_requests_in_file : total_requests_to_be_generated;
        Initialization_scan_finished(total_requests_in_file, executed_first_pass);
    }
	trace_file.open(trace_file_path);
	current_trace_line.clear();
	Read_trace_line();
	Simulator->Register_sim_event(std::strtoll(current_trace_line[ASCIITraceTimeColumn].c_str(), &pEnd, 10), this, nullptr, 0, false);
}

void IO_Flow_Trace_Based::Rebase_trace_start(sim_time_type offset)
{
    time_offset = offset;
    next_logging_milestone += offset;
}

void IO_Flow_Trace_Based::Validate_simulation_config()
{
}

void IO_Flow_Trace_Based::Execute_simulator_event(MQSimEngine::Sim_Event *)
{
	if (SSD_Components::Device_Lifecycle_Monitor::Has_reached_end_of_life()) {
		if (repeat_until_eol) SSD_Components::Device_Lifecycle_Monitor::Record_eol_replay_round(replay_counter);
		return;
	}

	Host_IO_Request *request = Generate_next_request();
	if (request != NULL)
	{
		Submit_io_request(request);
	}

	if (pool_enabled) {
		if (!SSD_Components::Device_Lifecycle_Monitor::Has_reached_end_of_life()) Prepare_pool_request();
		return;
	}
	if (repeat_until_eol || STAT_generated_request_count < total_requests_to_be_generated)
	{
		if (!Read_trace_line())
		{
			trace_file.close();
			trace_file.open(trace_file_path);
			replay_counter++;
			time_offset = Simulator->Time();
			current_trace_line.clear();
			Read_trace_line();
			if (!repeat_until_eol) {
				PRINT_MESSAGE("* Replay round " << replay_counter << " of " << total_replay_no << " started for " << ID())
			}
		}
		if (current_trace_line.size() != ASCIIItemsPerLine) {
			PRINT_ERROR("Malformed or empty trace record while replaying: " << trace_file_path)
		}
		char *pEnd;
		Simulator->Register_sim_event(time_offset + std::strtoll(current_trace_line[ASCIITraceTimeColumn].c_str(), &pEnd, 10), this, nullptr, 0, false);
	}
}

	void IO_Flow_Trace_Based::Get_statistics(Utils::Workload_Statistics &stats,
										 const std::function<LPA_type(LHA_type lha)>& Convert_host_logical_address_to_device_address,
										 const std::function<page_status_type(LHA_type lha)>& Find_NVM_subunit_access_bitmap)
{
	stats.Type = Utils::Workload_Type::TRACE_BASED;
	stats.Address_distribution_type = Utils::Address_Distribution_Type::RANDOM_UNIFORM;
	stats.Stream_id = io_queue_id - 1; //In MQSim, there is a simple relation between stream id and the io_queue_id of NVMe
	stats.Min_LHA = start_lsa_on_device;
	stats.Max_LHA = end_lsa_on_device;
	for (int i = 0; i < MAX_ARRIVAL_TIME_HISTOGRAM + 1; i++)
	{
		stats.Write_arrival_time.push_back(0);
		stats.Read_arrival_time.push_back(0);
	}
	for (int i = 0; i < MAX_REQSIZE_HISTOGRAM_ITEMS + 1; i++)
	{
		stats.Write_size_histogram.push_back(0);
		stats.Read_size_histogram.push_back(0);
	}
	stats.Total_generated_requests = 0;
	stats.Total_accessed_lbas = 0;

	std::ifstream trace_file_temp;
	trace_file_temp.open(trace_file_path, std::ios::in);
	if (!trace_file_temp.is_open())
	{
		PRINT_ERROR("Error while opening the input trace file!")
	}

	std::string trace_line;
	char *pEnd;
	sim_time_type last_request_arrival_time = 0;
	sim_time_type sum_inter_arrival = 0;
	uint64_t sum_request_size = 0;
	std::vector<std::string> line_splitted;
    uint64_t statistics_line=0;
	while (std::getline(trace_file_temp, trace_line))
	{
		Utils::Helper_Functions::Remove_cr(trace_line);
		line_splitted.clear();
		Utils::Helper_Functions::Tokenize(trace_line, ASCIILineDelimiter, line_splitted);
		if (line_splitted.size() != ASCIIItemsPerLine)
		{
			break;
		}
		if (Skips_trace_line(trace_line)) {
			++statistics_line;
			continue;
		}
		sim_time_type prev_time = last_request_arrival_time;
		last_request_arrival_time = std::strtoull(line_splitted[ASCIITraceTimeColumn].c_str(), &pEnd, 10);
		if (last_request_arrival_time < prev_time)
		{
			PRINT_ERROR("Unexpected request arrival time: " << last_request_arrival_time << "\nMQSim expects request arrival times to be monotonic increasing in the input trace!")
		}
		sim_time_type diff = (last_request_arrival_time - prev_time) / 1000; //The arrival rate histogram is stored in the microsecond unit
		sum_inter_arrival += last_request_arrival_time - prev_time;

        const auto record=Parse_trace_record(trace_line,trace_file_path,++statistics_line);
        unsigned int LBA_count=record.Sectors;
        sum_request_size+=LBA_count;
        LHA_type start_LBA=Validate_trace_address(record,start_lsa_on_device,end_lsa_on_device,trace_file_path,statistics_line);
		LHA_type end_LBA = start_LBA + LBA_count - 1;
		if (end_LBA > end_lsa_on_device)
		{
			end_LBA = start_lsa_on_device + (end_LBA - end_lsa_on_device) - 1;
		}

		// If the loop reaches the device end, it wraps before it can exceed end_LBA.
		if (start_LBA <= end_LBA && end_LBA >= end_lsa_on_device)
		{
			std::cerr << "ERROR: Trace statistics would loop indefinitely after LBA wrap"
				<< " in " << trace_file_path
				<< " (start LBA=" << start_LBA << ", adjusted end LBA=" << end_LBA
				<< ", device LBA range=[" << start_lsa_on_device << ", " << end_lsa_on_device
				<< "], request size=" << LBA_count << " sectors)" << std::endl;
			std::exit(EXIT_FAILURE);
		}

		//Address access pattern statistics
		while (start_LBA <= end_LBA)
		{
			LPA_type device_address = Convert_host_logical_address_to_device_address(start_LBA);
			page_status_type access_status_bitmap = Find_NVM_subunit_access_bitmap(start_LBA);
			if (line_splitted[ASCIITraceTypeColumn].compare(ASCIITraceWriteCode) == 0)
			{
				if (stats.Write_address_access_pattern.find(device_address) == stats.Write_address_access_pattern.end())
				{
					Utils::Address_Histogram_Unit hist;
					hist.Access_count = 1;
					hist.Accessed_sub_units = access_status_bitmap;
					stats.Write_address_access_pattern[device_address] = hist;
				}
				else
				{
					stats.Write_address_access_pattern[device_address].Access_count = stats.Write_address_access_pattern[device_address].Access_count + 1;
					stats.Write_address_access_pattern[device_address].Accessed_sub_units = stats.Write_address_access_pattern[device_address].Accessed_sub_units | access_status_bitmap;
				}

				if (stats.Read_address_access_pattern.find(device_address) != stats.Read_address_access_pattern.end())
				{
					stats.Write_read_shared_addresses.insert(device_address);
				}
			}
			else
			{
				if (stats.Read_address_access_pattern.find(device_address) == stats.Read_address_access_pattern.end())
				{
					Utils::Address_Histogram_Unit hist;
					hist.Access_count = 1;
					hist.Accessed_sub_units = access_status_bitmap;
					stats.Read_address_access_pattern[device_address] = hist;
				}
				else
				{
					stats.Read_address_access_pattern[device_address].Access_count = stats.Read_address_access_pattern[device_address].Access_count + 1;
					stats.Read_address_access_pattern[device_address].Accessed_sub_units = stats.Read_address_access_pattern[device_address].Accessed_sub_units | access_status_bitmap;
				}

				if (stats.Write_address_access_pattern.find(device_address) != stats.Write_address_access_pattern.end())
				{
					stats.Write_read_shared_addresses.insert(device_address);
				}
			}
			stats.Total_accessed_lbas++;
			start_LBA++;
			if (start_LBA > end_lsa_on_device)
			{
				start_LBA = start_lsa_on_device;
			}
		}

		//Request size statistics
		if (line_splitted[ASCIITraceTypeColumn].compare(ASCIITraceWriteCode) == 0)
		{
			if (diff < MAX_ARRIVAL_TIME_HISTOGRAM)
			{
				stats.Write_arrival_time[diff]++;
			}
			else
			{
				stats.Write_arrival_time[MAX_ARRIVAL_TIME_HISTOGRAM]++;
			}

			if (LBA_count < MAX_REQSIZE_HISTOGRAM_ITEMS)
			{
				stats.Write_size_histogram[LBA_count]++;
			}
			else
			{
				stats.Write_size_histogram[MAX_REQSIZE_HISTOGRAM_ITEMS]++;
			}
		}
		else
		{
			if (diff < MAX_ARRIVAL_TIME_HISTOGRAM)
			{
				stats.Read_arrival_time[diff]++;
			}
			else
			{
				stats.Read_arrival_time[MAX_ARRIVAL_TIME_HISTOGRAM]++;
			}

			if (LBA_count < MAX_REQSIZE_HISTOGRAM_ITEMS)
			{
				stats.Read_size_histogram[LBA_count]++;
			}
			else
			{
				stats.Read_size_histogram[(unsigned int)MAX_REQSIZE_HISTOGRAM_ITEMS]++;
			}
		}
		stats.Total_generated_requests++;
	}
	trace_file_temp.close();
	stats.Average_request_size_sector = (unsigned int)(sum_request_size / stats.Total_generated_requests);
	stats.Average_inter_arrival_time_nano_sec = sum_inter_arrival / stats.Total_generated_requests;

	stats.Initial_occupancy_ratio = initial_occupancy_ratio;
	stats.Replay_no = total_replay_no;
}
} // namespace Host_Components
