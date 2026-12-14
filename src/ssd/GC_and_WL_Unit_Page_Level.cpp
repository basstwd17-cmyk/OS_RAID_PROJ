#include <math.h>
#include <vector>
#include <set>
#include "GC_and_WL_Unit_Page_Level.h"
#include "Flash_Block_Manager.h"
#include "FTL.h"

namespace SSD_Components
{

	GC_and_WL_Unit_Page_Level::GC_and_WL_Unit_Page_Level(const sim_object_id_type& id,
		Address_Mapping_Unit_Base* address_mapping_unit, Flash_Block_Manager_Base* block_manager, TSU_Base* tsu, NVM_PHY_ONFI* flash_controller, 
		GC_Block_Selection_Policy_Type block_selection_policy, double gc_threshold, bool preemptible_gc_enabled, double gc_hard_threshold,
		unsigned int ChannelCount, unsigned int chip_no_per_channel, unsigned int die_no_per_chip, unsigned int plane_no_per_die,
		unsigned int block_no_per_plane, unsigned int Page_no_per_block, unsigned int sectors_per_page, 
		bool use_copyback, double rho, unsigned int max_ongoing_gc_reqs_per_plane, bool dynamic_wearleveling_enabled, bool static_wearleveling_enabled, unsigned int static_wearleveling_threshold, int seed)
		: GC_and_WL_Unit_Base(id, address_mapping_unit, block_manager, tsu, flash_controller, block_selection_policy, gc_threshold, preemptible_gc_enabled, gc_hard_threshold,
		ChannelCount, chip_no_per_channel, die_no_per_chip, plane_no_per_die, block_no_per_plane, Page_no_per_block, sectors_per_page, use_copyback, rho, max_ongoing_gc_reqs_per_plane, 
			dynamic_wearleveling_enabled, static_wearleveling_enabled, static_wearleveling_threshold, seed)
	{
		rga_set_size = (unsigned int)log2(block_no_per_plane);
	}
	
	bool GC_and_WL_Unit_Page_Level::GC_is_in_urgent_mode(const NVM::FlashMemory::Flash_Chip* chip)
	{
		if (!preemptible_gc_enabled) {
			return true;
		}

		NVM::FlashMemory::Physical_Page_Address addr;
		addr.ChannelID = chip->ChannelID; addr.ChipID = chip->ChipID;
		for (unsigned int die_id = 0; die_id < die_no_per_chip; die_id++) {
			for (unsigned int plane_id = 0; plane_id < plane_no_per_die; plane_id++) {
				addr.DieID = die_id; addr.PlaneID = plane_id;
				if (block_manager->Get_pool_size(addr) < Get_gc_hard_threshold_for_plane(addr))
					return true;
			}
		}

		return false;
	}

	void GC_and_WL_Unit_Page_Level::Check_gc_required(const unsigned int free_block_pool_size, const NVM::FlashMemory::Physical_Page_Address& plane_address)
	{
		if (free_block_pool_size < Get_gc_threshold_for_plane(plane_address)) {
			flash_block_ID_type gc_candidate_block_id = block_no_per_plane;
			PlaneBookKeepingType* pbke = block_manager->Get_plane_bookkeeping_entry(plane_address);
			flash_block_ID_type greedy_scan_start = 0;
			auto eligible = [&](flash_block_ID_type id, bool full, unsigned int invalid_min) {
				return id < block_no_per_plane && is_safe_gc_wl_candidate(pbke, id)
					&& pbke->Ongoing_erase_operations.count(id) == 0
					&& pbke->Blocks[id].Invalid_page_count >= std::max(1U, invalid_min)
					&& (!full || pbke->Blocks[id].Current_page_write_index == pages_no_per_block);
			};

			if (pbke->Ongoing_erase_operations.size() >= max_ongoing_gc_reqs_per_plane) {
				return;
			}

			switch (block_selection_policy) {
				case SSD_Components::GC_Block_Selection_Policy_Type::GREEDY://Find the set of blocks with maximum number of invalid pages and no free pages
				{
					gc_candidate_block_id = block_no_per_plane;
					if (pbke->Has_last_greedy_victim) {
						greedy_scan_start = pbke->Last_greedy_victim_block + 1;
						if (greedy_scan_start == block_no_per_plane) greedy_scan_start = 0;
					}
					// Walk each block once without overflowing start + offset.
					flash_block_ID_type block_id = greedy_scan_start;
					for (unsigned int scanned = 0; scanned < block_no_per_plane; ++scanned,
						block_id = block_id + 1 == block_no_per_plane ? 0 : block_id + 1) {
						if (!eligible(block_id, true, 1)) {
							continue;
						}
						if (gc_candidate_block_id == block_no_per_plane
							|| pbke->Blocks[block_id].Invalid_page_count > pbke->Blocks[gc_candidate_block_id].Invalid_page_count) {
							gc_candidate_block_id = block_id;
						}
					}
					if (gc_candidate_block_id == block_no_per_plane) {
						return;
					}
					break;
				}
				case SSD_Components::GC_Block_Selection_Policy_Type::RGA:
				{
					std::set<flash_block_ID_type> random_set;
					unsigned int repeat = 0;
					while (random_set.size() < rga_set_size && repeat++ < block_no_per_plane * 2) {
						flash_block_ID_type block_id = random_generator.Uniform_uint(0, block_no_per_plane - 1);
						if (eligible(block_id, true, 1)) {
							random_set.insert(block_id);
							}
					}
					// Near EOL, random sampling may not find the few remaining safe blocks.
					// Fall back to a bounded scan rather than spinning or reporting a false shortage.
					for (flash_block_ID_type block_id = 0;
						random_set.size() < rga_set_size && block_id < block_no_per_plane; block_id++) {
						if (eligible(block_id, true, 1)) {
							random_set.insert(block_id);
						}
					}
					if (random_set.empty()) {
						return;
					}
					gc_candidate_block_id = *random_set.begin();
					for(auto &block_id : random_set) {
						if (pbke->Blocks[block_id].Invalid_page_count > pbke->Blocks[gc_candidate_block_id].Invalid_page_count
							&& pbke->Blocks[block_id].Current_page_write_index == pages_no_per_block) {
							gc_candidate_block_id = block_id;
						}
					}
					break;
				}
				case SSD_Components::GC_Block_Selection_Policy_Type::RANDOM:
				{
					gc_candidate_block_id = random_generator.Uniform_uint(0, block_no_per_plane - 1);
					unsigned int repeat = 0;

					//A write frontier block should not be selected for garbage collection
					while (!is_safe_gc_wl_candidate(pbke, gc_candidate_block_id) && repeat++ < block_no_per_plane) {
						gc_candidate_block_id = random_generator.Uniform_uint(0, block_no_per_plane - 1);
					}
					break;
				}
				case SSD_Components::GC_Block_Selection_Policy_Type::RANDOM_P:
				{
					gc_candidate_block_id = random_generator.Uniform_uint(0, block_no_per_plane - 1);
					unsigned int repeat = 0;

					//A write frontier block or a block with free pages should not be selected for garbage collection
					while ((pbke->Blocks[gc_candidate_block_id].Current_page_write_index < pages_no_per_block || !is_safe_gc_wl_candidate(pbke, gc_candidate_block_id))
						&& repeat++ < block_no_per_plane) {
						gc_candidate_block_id = random_generator.Uniform_uint(0, block_no_per_plane - 1);
					}
					break;
				}
				case SSD_Components::GC_Block_Selection_Policy_Type::RANDOM_PP:
				{
					gc_candidate_block_id = random_generator.Uniform_uint(0, block_no_per_plane - 1);
					unsigned int repeat = 0;

					//The selected gc block should have a minimum number of invalid pages
					while ((pbke->Blocks[gc_candidate_block_id].Current_page_write_index < pages_no_per_block 
						|| pbke->Blocks[gc_candidate_block_id].Invalid_page_count < random_pp_threshold
						|| !is_safe_gc_wl_candidate(pbke, gc_candidate_block_id))
						&& repeat++ < block_no_per_plane) {
						gc_candidate_block_id = random_generator.Uniform_uint(0, block_no_per_plane - 1);
					}
					break;
				}
				case SSD_Components::GC_Block_Selection_Policy_Type::FIFO: {
					size_t remaining = pbke->Block_usage_history.size();
					while (remaining-- && !pbke->Block_usage_history.empty()) {
						auto id = pbke->Block_usage_history.front();
						pbke->Block_usage_history.pop();
						if (eligible(id, true, 1)) { gc_candidate_block_id = id; break; }
						if (!pbke->Blocks[id].Is_bad) pbke->Block_usage_history.push(id);
					}
					break;
				}
				default:
					break;
			}

			// Bounded random retries must not relax a policy's eligibility rule.
			if (block_selection_policy == GC_Block_Selection_Policy_Type::RANDOM
				|| block_selection_policy == GC_Block_Selection_Policy_Type::RANDOM_P
				|| block_selection_policy == GC_Block_Selection_Policy_Type::RANDOM_PP) {
				bool full = block_selection_policy != GC_Block_Selection_Policy_Type::RANDOM;
				unsigned int min_invalid = block_selection_policy == GC_Block_Selection_Policy_Type::RANDOM_PP ? random_pp_threshold : 1;
				if (!eligible(gc_candidate_block_id, full, min_invalid)) {
					gc_candidate_block_id = block_no_per_plane;
					for (flash_block_ID_type id = 0; id < block_no_per_plane; ++id)
						if (eligible(id, full, min_invalid)) { gc_candidate_block_id = id; break; }
				}
			}

			//This should never happen, but we check it here for safety
			if (gc_candidate_block_id >= block_no_per_plane
				|| pbke->Ongoing_erase_operations.find(gc_candidate_block_id) != pbke->Ongoing_erase_operations.end()
				|| !is_safe_gc_wl_candidate(pbke, gc_candidate_block_id)) {
				return;
			}
			
			NVM::FlashMemory::Physical_Page_Address gc_candidate_address(plane_address);
			gc_candidate_address.BlockID = gc_candidate_block_id;
			Block_Pool_Slot_Type* block = &pbke->Blocks[gc_candidate_block_id];

			//No invalid page to erase
			if (block->Current_page_write_index == 0 || block->Invalid_page_count == 0) {
				return;
			}
			if (!has_gc_copy_capacity(pbke, gc_candidate_block_id)) {
				// Keep FIFO history when admission waits for existing copies to drain.
				if (block_selection_policy == GC_Block_Selection_Policy_Type::FIFO) pbke->Block_usage_history.push(gc_candidate_block_id);
				return;
			}
			
			//Run the state machine to protect against race condition
			block_manager->GC_WL_started(gc_candidate_address);
			pbke->Ongoing_erase_operations.insert(gc_candidate_block_id);
			address_mapping_unit->Set_barrier_for_accessing_physical_block(gc_candidate_address);//Lock the block, so no user request can intervene while the GC is progressing
			if (block_selection_policy == GC_Block_Selection_Policy_Type::GREEDY) {
				// Admission commits the victim even when NAND waits for a user read.
				// All rejection paths above leave this plane's history unchanged.
#ifdef MQSIM_GREEDY_GC_TRACE
				std::cout << "[GREEDY_GC] SSD_ID=" << block_manager->device_id
					<< " Channel=" << plane_address.ChannelID << " Chip=" << plane_address.ChipID
					<< " Die=" << plane_address.DieID << " Plane=" << plane_address.PlaneID
					<< " Previous=" << (pbke->Has_last_greedy_victim ? std::to_string(pbke->Last_greedy_victim_block) : "none")
					<< " Start=" << greedy_scan_start << " Selected=" << gc_candidate_block_id
					<< " Invalid=" << block->Invalid_page_count << std::endl;
#endif
				pbke->Last_greedy_victim_block = gc_candidate_block_id;
				pbke->Has_last_greedy_victim = true;
			}
			
			//If there are ongoing requests targeting the candidate block, the gc execution should be postponed
			if (block_manager->Can_execute_gc_wl(gc_candidate_address)) {
				Stats::Total_gc_executions++;
				tsu->Prepare_for_transaction_submit();

				NVM_Transaction_Flash_ER* gc_erase_tr = new NVM_Transaction_Flash_ER(Transaction_Source_Type::GC_WL, pbke->Blocks[gc_candidate_block_id].Stream_id, gc_candidate_address);
				//If there are some valid pages in block, then prepare flash transactions for page movement
				if (block->Current_page_write_index - block->Invalid_page_count > 0) {
					NVM_Transaction_Flash_RD* gc_read = NULL;
					NVM_Transaction_Flash_WR* gc_write = NULL;
					for (flash_page_ID_type pageID = 0; pageID < block->Current_page_write_index; pageID++) {
						if (block_manager->Is_page_valid(block, pageID)) {
							Stats::Total_page_movements_for_gc++;
							gc_candidate_address.PageID = pageID;
							if (use_copyback) {
								gc_write = new NVM_Transaction_Flash_WR(Transaction_Source_Type::GC_WL, block->Stream_id, sector_no_per_page * SECTOR_SIZE_IN_BYTE,
									NO_LPA, address_mapping_unit->Convert_address_to_ppa(gc_candidate_address), NULL, 0, NULL, 0, INVALID_TIME_STAMP);
								gc_write->ExecutionMode = WriteExecutionModeType::COPYBACK;
								tsu->Submit_transaction(gc_write);
							} else {
								gc_read = new NVM_Transaction_Flash_RD(Transaction_Source_Type::GC_WL, block->Stream_id, sector_no_per_page * SECTOR_SIZE_IN_BYTE,
									NO_LPA, address_mapping_unit->Convert_address_to_ppa(gc_candidate_address), gc_candidate_address, NULL, 0, NULL, 0, INVALID_TIME_STAMP);
								gc_write = new NVM_Transaction_Flash_WR(Transaction_Source_Type::GC_WL, block->Stream_id, sector_no_per_page * SECTOR_SIZE_IN_BYTE,
									NO_LPA, NO_PPA, gc_candidate_address, NULL, 0, gc_read, 0, INVALID_TIME_STAMP);
								gc_write->ExecutionMode = WriteExecutionModeType::SIMPLE;
								gc_write->RelatedErase = gc_erase_tr;
								gc_read->RelatedWrite = gc_write;
								tsu->Submit_transaction(gc_read);//Only the read transaction would be submitted. The Write transaction is submitted when the read transaction is finished and the LPA of the target page is determined
							}
							gc_erase_tr->Page_movement_activities.push_back(gc_write);
						}
					}
				}
				block->Erase_transaction = gc_erase_tr;
				tsu->Submit_transaction(gc_erase_tr);

				tsu->Schedule();
			}
		}
	}
}
