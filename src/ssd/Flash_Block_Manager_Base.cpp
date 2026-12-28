#include <limits>
#include "Flash_Block_Manager.h"
#include "Device_Lifecycle_Monitor.h"
#include <cmath>
#include <stdexcept>


namespace SSD_Components
{
	unsigned int Block_Pool_Slot_Type::Page_vector_size = 0;
	const TECWearSnapshot& Flash_Block_Manager_Base::Get_wear_snapshot() const
	{
		if (!tec_dirty) return tec_snapshot;
		std::vector<unsigned int> counts;
		counts.reserve(static_cast<size_t>(total_block_count));
		for (unsigned int c = 0; c < channel_count; ++c)
			for (unsigned int h = 0; h < chip_no_per_channel; ++h)
				for (unsigned int d = 0; d < die_no_per_chip; ++d)
					for (unsigned int p = 0; p < plane_no_per_die; ++p)
						for (unsigned int b = 0; b < block_no_per_plane; ++b)
							counts.push_back(plane_manager[c][h][d][p].Blocks[b].Erase_count);
		tec_snapshot = Calculate_TEC(std::move(counts), original_op_block_budget, max_allowed_block_erase_count, tec_eol_reserve);
		tec_dirty = false;
		return tec_snapshot;
	}
	Flash_Block_Manager_Base::Flash_Block_Manager_Base(const std::string& device_id, GC_and_WL_Unit_Base* gc_and_wl_unit, unsigned int max_allowed_block_erase_count, unsigned int total_concurrent_streams_no,
		unsigned int channel_count, unsigned int chip_no_per_channel, unsigned int die_no_per_chip, unsigned int plane_no_per_die,
		unsigned int block_no_per_plane, unsigned int page_no_per_block, double overprovisioning_ratio,
		bool bad_block_retirement_enabled, double end_of_life_threshold)
		: gc_and_wl_unit(gc_and_wl_unit), max_allowed_block_erase_count(max_allowed_block_erase_count), total_concurrent_streams_no(total_concurrent_streams_no),
		channel_count(channel_count), chip_no_per_channel(chip_no_per_channel), die_no_per_chip(die_no_per_chip), plane_no_per_die(plane_no_per_die),
		block_no_per_plane(block_no_per_plane), pages_no_per_block(page_no_per_block), device_id(device_id),
		overprovisioning_ratio(overprovisioning_ratio), end_of_life_threshold(end_of_life_threshold),
		bad_block_retirement_enabled(bad_block_retirement_enabled), eol_reached(false), bad_block_count(0)
	{
		total_block_count = (uint64_t)channel_count * chip_no_per_channel * die_no_per_chip * plane_no_per_die * block_no_per_plane;
		original_op_block_budget = (uint64_t)((double)total_block_count * overprovisioning_ratio);
		plane_manager = new PlaneBookKeepingType***[channel_count];
		for (unsigned int channelID = 0; channelID < channel_count; channelID++) {
			plane_manager[channelID] = new PlaneBookKeepingType**[chip_no_per_channel];
			for (unsigned int chipID = 0; chipID < chip_no_per_channel; chipID++) {
				plane_manager[channelID][chipID] = new PlaneBookKeepingType*[die_no_per_chip];
				for (unsigned int dieID = 0; dieID < die_no_per_chip; dieID++) {
					plane_manager[channelID][chipID][dieID] = new PlaneBookKeepingType[plane_no_per_die];

					//Initialize plane book keeping data structure
					for (unsigned int planeID = 0; planeID < plane_no_per_die; planeID++) {
						plane_manager[channelID][chipID][dieID][planeID].Total_pages_count = block_no_per_plane * pages_no_per_block;
						plane_manager[channelID][chipID][dieID][planeID].Free_pages_count = block_no_per_plane * pages_no_per_block;
						plane_manager[channelID][chipID][dieID][planeID].Valid_pages_count = 0;
						plane_manager[channelID][chipID][dieID][planeID].Invalid_pages_count = 0;
						plane_manager[channelID][chipID][dieID][planeID].Ongoing_erase_operations.clear();
						plane_manager[channelID][chipID][dieID][planeID].Blocks = new Block_Pool_Slot_Type[block_no_per_plane];
						
						//Initialize block pool for plane
						for (unsigned int blockID = 0; blockID < block_no_per_plane; blockID++) {
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].BlockID = blockID;
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Current_page_write_index = 0;
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Current_status = Block_Service_Status::IDLE;
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Invalid_page_count = 0;
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Erase_count = 0;
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Is_bad = false;
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Holds_mapping_data = false;
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Has_ongoing_gc_wl = false;
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Erase_transaction = NULL;
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Ongoing_user_program_count = 0;
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Ongoing_user_read_count = 0;
							Block_Pool_Slot_Type::Page_vector_size = pages_no_per_block / (sizeof(uint64_t) * 8) + (pages_no_per_block % (sizeof(uint64_t) * 8) == 0 ? 0 : 1);
							plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Invalid_page_bitmap = new uint64_t[Block_Pool_Slot_Type::Page_vector_size];
							for (unsigned int i = 0; i < Block_Pool_Slot_Type::Page_vector_size; i++) {
								plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID].Invalid_page_bitmap[i] = All_VALID_PAGE;
							}
							plane_manager[channelID][chipID][dieID][planeID].Add_to_free_block_pool(&plane_manager[channelID][chipID][dieID][planeID].Blocks[blockID], false);
						}
						plane_manager[channelID][chipID][dieID][planeID].Data_wf = new Block_Pool_Slot_Type*[total_concurrent_streams_no];
						plane_manager[channelID][chipID][dieID][planeID].Translation_wf = new Block_Pool_Slot_Type*[total_concurrent_streams_no];
						plane_manager[channelID][chipID][dieID][planeID].GC_wf = new Block_Pool_Slot_Type*[total_concurrent_streams_no];
						for (unsigned int stream_cntr = 0; stream_cntr < total_concurrent_streams_no; stream_cntr++) {
							plane_manager[channelID][chipID][dieID][planeID].Data_wf[stream_cntr] = plane_manager[channelID][chipID][dieID][planeID].Get_a_free_block(stream_cntr, false);
							plane_manager[channelID][chipID][dieID][planeID].Translation_wf[stream_cntr] = plane_manager[channelID][chipID][dieID][planeID].Get_a_free_block(stream_cntr, true);
							plane_manager[channelID][chipID][dieID][planeID].GC_wf[stream_cntr] = plane_manager[channelID][chipID][dieID][planeID].Get_a_free_block(stream_cntr, false);
						}
					}
				}
			}
		}
	}

	Flash_Block_Manager_Base::~Flash_Block_Manager_Base() 
	{
		for (unsigned int channel_id = 0; channel_id < channel_count; channel_id++) {
			for (unsigned int chip_id = 0; chip_id < chip_no_per_channel; chip_id++) {
				for (unsigned int die_id = 0; die_id < die_no_per_chip; die_id++) {
					for (unsigned int plane_id = 0; plane_id < plane_no_per_die; plane_id++) {
						for (unsigned int blockID = 0; blockID < block_no_per_plane; blockID++) {
							delete[] plane_manager[channel_id][chip_id][die_id][plane_id].Blocks[blockID].Invalid_page_bitmap;
						}
						delete[] plane_manager[channel_id][chip_id][die_id][plane_id].Blocks;
						delete[] plane_manager[channel_id][chip_id][die_id][plane_id].GC_wf;
						delete[] plane_manager[channel_id][chip_id][die_id][plane_id].Data_wf;
						delete[] plane_manager[channel_id][chip_id][die_id][plane_id].Translation_wf;
					}
					delete[] plane_manager[channel_id][chip_id][die_id];
				}
				delete[] plane_manager[channel_id][chip_id];
			}
			delete[] plane_manager[channel_id];
		}
		delete[] plane_manager;
	}

	void Flash_Block_Manager_Base::Set_GC_and_WL_Unit(GC_and_WL_Unit_Base* gcwl)
	{
		this->gc_and_wl_unit = gcwl;
	}

	unsigned int Flash_Block_Manager_Base::Get_minimum_free_block_pool_size() const
	{
		unsigned int minimum = block_no_per_plane;
		for (unsigned int channel_id = 0; channel_id < channel_count; channel_id++) {
			for (unsigned int chip_id = 0; chip_id < chip_no_per_channel; chip_id++) {
				for (unsigned int die_id = 0; die_id < die_no_per_chip; die_id++) {
					for (unsigned int plane_id = 0; plane_id < plane_no_per_die; plane_id++) {
						const unsigned int pool_size = static_cast<unsigned int>(plane_manager[channel_id][chip_id][die_id][plane_id].Free_block_pool.size());
						if (pool_size < minimum) {
							minimum = pool_size;
						}
					}
				}
			}
		}
		return minimum;
	}

	void Block_Pool_Slot_Type::Erase()
	{
		Current_page_write_index = 0;
		Invalid_page_count = 0;
		Erase_count++;
		for (unsigned int i = 0; i < Block_Pool_Slot_Type::Page_vector_size; i++) {
			Invalid_page_bitmap[i] = All_VALID_PAGE;
		}
		Stream_id = NO_STREAM;
		Holds_mapping_data = false;
		Erase_transaction = NULL;
	}

    void Flash_Block_Manager_Base::Initialize_trace_page(stream_id_type stream, NVM::FlashMemory::Physical_Page_Address& address)
    {
        if (Simulator->Has_started()) throw std::logic_error("Trace initialization after simulator start");
        auto* plane=Get_plane_bookkeeping_entry(address);
        auto*& frontier=plane->Data_wf[stream];
        const uint64_t need=frontier->Current_page_write_index==pages_no_per_block;
        if(plane->Free_block_pool.size()<need+1)
            throw std::runtime_error("Trace initialization cannot preserve GC reserve: SSD="+device_id
                +" plane="+std::to_string(address.ChannelID)+":"+std::to_string(address.ChipID)+":"
                +std::to_string(address.DieID)+":"+std::to_string(address.PlaneID));
        if(need)frontier=plane->Get_a_free_block(stream,false);
        address.BlockID=frontier->BlockID;address.PageID=frontier->Current_page_write_index++;
        ++plane->Valid_pages_count;--plane->Free_pages_count;
        plane->Check_bookkeeping_correctness(address);
    }

    void Flash_Block_Manager_Base::Initialize_translation_page(stream_id_type stream_id, NVM::FlashMemory::Physical_Page_Address& address)
    {
        // Initial mapping pages are simulator metadata, not submitted Programs.
        // Allocate their real capacity/OOB location without creating in-flight I/O.
        auto plane = Get_plane_bookkeeping_entry(address);
        address.BlockID = plane->Translation_wf[stream_id]->BlockID;
        address.PageID = plane->Translation_wf[stream_id]->Current_page_write_index++;
        ++plane->Valid_pages_count;
        --plane->Free_pages_count;
        if (plane->Translation_wf[stream_id]->Current_page_write_index == pages_no_per_block)
            plane->Translation_wf[stream_id] = plane->Get_a_free_block(stream_id, true);
        plane->Check_bookkeeping_correctness(address);
    }

	Block_Pool_Slot_Type* PlaneBookKeepingType::Get_a_free_block(stream_id_type stream_id, bool for_mapping_data)
	{
		Block_Pool_Slot_Type* new_block = NULL;
		if (Free_block_pool.size() == 0) {
			PRINT_ERROR("Requesting a free block from an empty pool!")
		}
		new_block = (*Free_block_pool.begin()).second;//Assign a new write frontier block
		Free_block_pool.erase(Free_block_pool.begin());
		new_block->Stream_id = stream_id;
		new_block->Holds_mapping_data = for_mapping_data;
		Block_usage_history.push(new_block->BlockID);

		return new_block;
	}
	
	void PlaneBookKeepingType::Check_bookkeeping_correctness(const NVM::FlashMemory::Physical_Page_Address& plane_address)
	{
		if (Total_pages_count != Free_pages_count + Valid_pages_count + Invalid_pages_count) {
			PRINT_ERROR("Inconsistent status in the plane bookkeeping record!")
		}
		if (Free_pages_count == 0) {
			PRINT_ERROR("Plane " << "@" << plane_address.ChannelID << "@" << plane_address.ChipID << "@" << plane_address.DieID << "@" << plane_address.PlaneID << " pool size: " << Get_free_block_pool_size() << " ran out of free pages! Bad resource management! It is not safe to continue simulation!");
		}
	}

	unsigned int PlaneBookKeepingType::Get_free_block_pool_size()
	{
		return (unsigned int)Free_block_pool.size();
	}

	void PlaneBookKeepingType::Add_to_free_block_pool(Block_Pool_Slot_Type* block, bool consider_dynamic_wl)
	{
		if (block == NULL || block->Is_bad) {
			return;
		}
		if (consider_dynamic_wl) {
			std::pair<unsigned int, Block_Pool_Slot_Type*> entry(block->Erase_count, block);
			Free_block_pool.insert(entry);
		} else {
			std::pair<unsigned int, Block_Pool_Slot_Type*> entry(0, block);
			Free_block_pool.insert(entry);
		}
	}

	unsigned int Flash_Block_Manager_Base::Get_min_max_erase_difference(const NVM::FlashMemory::Physical_Page_Address& plane_address)
	{
		unsigned int min_erased_block = 0;
		unsigned int max_erased_block = 0;
		PlaneBookKeepingType *plane_record = &plane_manager[plane_address.ChannelID][plane_address.ChipID][plane_address.DieID][plane_address.PlaneID];

		for (unsigned int i = 1; i < block_no_per_plane; i++) {
			if (plane_record->Blocks[i].Erase_count > plane_record->Blocks[max_erased_block].Erase_count) {
				max_erased_block = i;
			}
			if (plane_record->Blocks[i].Erase_count < plane_record->Blocks[min_erased_block].Erase_count) {
				min_erased_block = i;
			}
		}

		return plane_record->Blocks[max_erased_block].Erase_count - plane_record->Blocks[min_erased_block].Erase_count;
	}

    flash_block_ID_type Flash_Block_Manager_Base::Get_coldest_block_id(const NVM::FlashMemory::Physical_Page_Address& plane_address)
    {
        auto plane = Get_plane_bookkeeping_entry(plane_address);
        flash_block_ID_type candidate = block_no_per_plane;
        unsigned int minimum_erase = std::numeric_limits<unsigned int>::max();
        for (flash_block_ID_type id = 0; id < block_no_per_plane; ++id)
            minimum_erase = std::min(minimum_erase, plane->Blocks[id].Erase_count);
        for (flash_block_ID_type id = 0; id < block_no_per_plane; ++id) {
            const auto &block = plane->Blocks[id];
            // Static WL moves allocated live data. An unowned/free block is not
            // a cold-data victim and must never remain in both GC and Free pools.
            if (block.Erase_count != minimum_erase || block.Is_bad || block.Stream_id >= total_concurrent_streams_no || block.Has_ongoing_gc_wl
                || block.Ongoing_user_program_count || block.Current_page_write_index <= block.Invalid_page_count)
                continue;
            bool frontier = false;
            for (unsigned sid = 0; sid < total_concurrent_streams_no; ++sid)
                frontier |= &block == plane->Data_wf[sid] || &block == plane->GC_wf[sid] || &block == plane->Translation_wf[sid];
            if (frontier || plane->Ongoing_erase_operations.count(id)) continue;
            if (candidate == block_no_per_plane || block.Erase_count < plane->Blocks[candidate].Erase_count) candidate = id;
        }
        return candidate;
    }

	PlaneBookKeepingType* Flash_Block_Manager_Base::Get_plane_bookkeeping_entry(const NVM::FlashMemory::Physical_Page_Address& plane_address)
	{
		return &(plane_manager[plane_address.ChannelID][plane_address.ChipID][plane_address.DieID][plane_address.PlaneID]);
	}

	bool Flash_Block_Manager_Base::Block_has_ongoing_gc_wl(const NVM::FlashMemory::Physical_Page_Address& block_address)
	{
		PlaneBookKeepingType *plane_record = &plane_manager[block_address.ChannelID][block_address.ChipID][block_address.DieID][block_address.PlaneID];
		return plane_record->Blocks[block_address.BlockID].Has_ongoing_gc_wl;
	}
	
	bool Flash_Block_Manager_Base::Can_execute_gc_wl(const NVM::FlashMemory::Physical_Page_Address& block_address)
	{
		PlaneBookKeepingType *plane_record = &plane_manager[block_address.ChannelID][block_address.ChipID][block_address.DieID][block_address.PlaneID];
		return (plane_record->Blocks[block_address.BlockID].Ongoing_user_program_count + plane_record->Blocks[block_address.BlockID].Ongoing_user_read_count == 0);
	}
	
	void Flash_Block_Manager_Base::GC_WL_started(const NVM::FlashMemory::Physical_Page_Address& block_address)
	{
		PlaneBookKeepingType *plane_record = &plane_manager[block_address.ChannelID][block_address.ChipID][block_address.DieID][block_address.PlaneID];
		plane_record->Blocks[block_address.BlockID].Has_ongoing_gc_wl = true;
	}
	
	void Flash_Block_Manager_Base::program_transaction_issued(const NVM::FlashMemory::Physical_Page_Address& page_address)
	{
		PlaneBookKeepingType *plane_record = &plane_manager[page_address.ChannelID][page_address.ChipID][page_address.DieID][page_address.PlaneID];
		plane_record->Blocks[page_address.BlockID].Ongoing_user_program_count++;
	}
	
	void Flash_Block_Manager_Base::Read_transaction_issued(const NVM::FlashMemory::Physical_Page_Address& page_address)
	{
		PlaneBookKeepingType *plane_record = &plane_manager[page_address.ChannelID][page_address.ChipID][page_address.DieID][page_address.PlaneID];
		plane_record->Blocks[page_address.BlockID].Ongoing_user_read_count++;
	}

	void Flash_Block_Manager_Base::Program_transaction_serviced(const NVM::FlashMemory::Physical_Page_Address& page_address)
	{
		PlaneBookKeepingType *plane_record = &plane_manager[page_address.ChannelID][page_address.ChipID][page_address.DieID][page_address.PlaneID];
		plane_record->Blocks[page_address.BlockID].Ongoing_user_program_count--;
	}

	void Flash_Block_Manager_Base::Read_transaction_serviced(const NVM::FlashMemory::Physical_Page_Address& page_address)
	{
		PlaneBookKeepingType *plane_record = &plane_manager[page_address.ChannelID][page_address.ChipID][page_address.DieID][page_address.PlaneID];
		plane_record->Blocks[page_address.BlockID].Ongoing_user_read_count--;
	}
	
	bool Flash_Block_Manager_Base::Is_having_ongoing_program(const NVM::FlashMemory::Physical_Page_Address& block_address)
	{
		PlaneBookKeepingType *plane_record = &plane_manager[block_address.ChannelID][block_address.ChipID][block_address.DieID][block_address.PlaneID];
		return plane_record->Blocks[block_address.BlockID].Ongoing_user_program_count > 0;
	}

	void Flash_Block_Manager_Base::GC_WL_finished(const NVM::FlashMemory::Physical_Page_Address& block_address)
	{
		PlaneBookKeepingType *plane_record = &plane_manager[block_address.ChannelID][block_address.ChipID][block_address.DieID][block_address.PlaneID];
		plane_record->Blocks[block_address.BlockID].Has_ongoing_gc_wl = false;
	}
	
	bool Flash_Block_Manager_Base::Is_page_valid(Block_Pool_Slot_Type* block, flash_page_ID_type page_id)
	{
		if ((block->Invalid_page_bitmap[page_id / 64] & (((uint64_t)1) << (page_id % 64))) == 0) {
			return true;
		}
		return false;
	}

	uint64_t Flash_Block_Manager_Base::Get_remaining_usable_block_count() const
	{
		return total_block_count > bad_block_count ? total_block_count - bad_block_count : 0;
	}

	double Flash_Block_Manager_Base::Get_current_op_ratio() const
	{
		if (total_block_count == 0) {
			return 0.0;
		}
		uint64_t remaining_op_blocks = original_op_block_budget > bad_block_count
			? original_op_block_budget - bad_block_count : 0;
		return (double)remaining_op_blocks / (double)total_block_count;
	}

	bool Flash_Block_Manager_Base::Retire_block_if_worn_out(Block_Pool_Slot_Type* block, const NVM::FlashMemory::Physical_Page_Address& address)
	{
		if (!bad_block_retirement_enabled || block == NULL || block->Is_bad || max_allowed_block_erase_count == 0
			|| block->Erase_count < max_allowed_block_erase_count) {
			return false;
		}

		block->Is_bad = true;
		bad_block_count++;
		Retired_Block_Record record;
		record.Address = address;
		record.Address.PageID = 0;
		record.Retirement_time = Simulator->Time();
		record.Erase_count = block->Erase_count;
		bad_block_pool.push_back(record);
		return true;
	}

    bool Flash_Block_Manager_Base::Has_pending_flash_operations() const
    {
        // A completion in another plane can publish/invalidate mapping here.
        // Do not mistake any outstanding NAND operation for terminal exhaustion.
        for (unsigned c=0;c<channel_count;++c) for (unsigned w=0;w<chip_no_per_channel;++w)
            for (unsigned d=0;d<die_no_per_chip;++d) for (unsigned p=0;p<plane_no_per_die;++p) {
                const auto& plane = plane_manager[c][w][d][p];
                if (!plane.Ongoing_erase_operations.empty()) return true;
                for (unsigned b=0;b<block_no_per_plane;++b) {
                    const auto& block = plane.Blocks[b];
                    if (block.Has_ongoing_gc_wl || block.Ongoing_user_read_count || block.Ongoing_user_program_count) return true;
                }
            }
        return false;
    }

    void Flash_Block_Manager_Base::Report_gc_space_exhaustion(const NVM::FlashMemory::Physical_Page_Address& address,
        uint64_t required, uint64_t pending_writes)
    {
        if (!Uses_gc_space_eol() || eol_reached) return;
        Device_Lifecycle_Status evidence;
        evidence.Device_id = device_id; evidence.Time = Simulator->Time();
        evidence.Reason = "GC_NO_SPACE";
        evidence.Pending_ssd_writes = pending_writes;
        evidence.Bad_block_count = bad_block_count; evidence.Total_block_count = total_block_count;
        evidence.Remaining_usable_blocks = Get_remaining_usable_block_count(); evidence.Remaining_op_ratio = Get_current_op_ratio();
        evidence.Plane = std::to_string(address.ChannelID)+":"+std::to_string(address.ChipID)+":"+std::to_string(address.DieID)+":"+std::to_string(address.PlaneID);
        const auto* target = Get_plane_bookkeeping_entry(address);
        evidence.Plane_free_blocks = target->Free_block_pool.size(); evidence.Plane_free_pages = target->Free_pages_count;
        evidence.Required_free_blocks = required;
        for (unsigned c=0;c<channel_count;++c) for (unsigned w=0;w<chip_no_per_channel;++w)
            for (unsigned d=0;d<die_no_per_chip;++d) for (unsigned p=0;p<plane_no_per_die;++p) {
                const auto& plane = plane_manager[c][w][d][p];
                evidence.Free_blocks += plane.Free_block_pool.size();
                for (unsigned b=0;b<block_no_per_plane;++b) {
                    const auto& block = plane.Blocks[b]; evidence.Erase_count += block.Erase_count;
                    if (&plane == target) { evidence.Plane_erase_count += block.Erase_count; evidence.Plane_bad_blocks += block.Is_bad; }
                }
            }
        eol_reached = true;
        Device_Lifecycle_Monitor::Report_end_of_life(evidence);
    }

	void Flash_Block_Manager_Base::Configure_end_of_life(const std::string& mode, double tec_threshold_percent,
		const std::string& tec_reference_mode)
	{
		if (!Uses_op_ratio_threshold(mode) && mode != "TEC" && mode != "GC_NO_SPACE")
			throw std::invalid_argument("End_of_Life_Mode must be OP_RATIO, TEC, GC_NO_SPACE or OP_RATIO_OR_GC_NO_SPACE");
		if (Uses_op_ratio_threshold(mode) && (!std::isfinite(end_of_life_threshold)
			|| end_of_life_threshold < 0 || end_of_life_threshold >= overprovisioning_ratio))
			throw std::invalid_argument("Invalid OP EOL threshold");
		uint64_t reserve = 0;
		if (tec_reference_mode == "EOL_ADJUSTED") {
			if (!Uses_op_ratio_threshold(mode))
				throw std::invalid_argument("EOL_ADJUSTED requires an OP-based end-of-life mode");
			reserve = TEC_eol_reserve(total_block_count, end_of_life_threshold);
			if (reserve >= original_op_block_budget)
				throw std::invalid_argument("EOL_ADJUSTED requires a positive wear budget after block rounding");
		} else if (tec_reference_mode != "INITIAL_OP") {
			throw std::invalid_argument("Unknown TEC_Reference_Mode");
		}
		tec_eol_reserve = reserve;
		Invalidate_wear_snapshot();
		if (mode == "TEC") {
			if (!std::isfinite(tec_threshold_percent) || tec_threshold_percent <= 0 || tec_threshold_percent > 100)
				throw std::invalid_argument("End_of_Life_TEC_Threshold_Percent must be in (0, 100]");
			if (!Get_wear_snapshot().Valid) throw std::invalid_argument(Get_wear_snapshot().Error);
		}
		end_of_life_mode = mode;
		end_of_life_tec_threshold_percent = tec_threshold_percent;
	}

	bool Flash_Block_Manager_Base::Meets_end_of_life_condition() const
	{
		if (end_of_life_mode == "TEC") {
			const auto& wear = Get_wear_snapshot();
			if (!wear.Valid) throw std::runtime_error(wear.Error);
			return wear.Wear_percent >= end_of_life_tec_threshold_percent;
		}
		return Uses_op_ratio_threshold(end_of_life_mode) && Get_current_op_ratio() <= end_of_life_threshold;
	}

	void Flash_Block_Manager_Base::Check_end_of_life()
	{
		const double remaining_op_ratio = Get_current_op_ratio();
		if (!eol_reached && Meets_end_of_life_condition()) {
			eol_reached = true;
			Device_Lifecycle_Monitor::Report_end_of_life(device_id, Simulator->Time(), bad_block_count,
				total_block_count, Get_remaining_usable_block_count(), remaining_op_ratio,
				end_of_life_mode == "TEC" ? "TEC" : "OP_RATIO");
		}
	}
}
