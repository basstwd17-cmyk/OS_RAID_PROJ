#ifndef BLOCK_POOL_MANAGER_BASE_H
#define BLOCK_POOL_MANAGER_BASE_H

#include <list>
#include "TEC_Wear.h"
#include "Device_Lifecycle_Monitor.h"
#include <cstdint>
#include <queue>
#include <set>
#include <string>
#include "../nvm_chip/flash_memory/FlashTypes.h"
#include "../nvm_chip/flash_memory/Physical_Page_Address.h"
#include "GC_and_WL_Unit_Base.h"
#include "../nvm_chip/flash_memory/FlashTypes.h"

namespace Utils { class State_Archive; }

namespace SSD_Components
{
#define All_VALID_PAGE 0x0000000000000000ULL
	class GC_and_WL_Unit_Base;
	/*
	* Block_Service_Status is used to impelement a state machine for each physical block in order to
	* eliminate race conditions between GC page movements and normal user I/O requests.
	* Allowed transitions:
	* 1: IDLE -> GC, IDLE -> USER
	* 2: GC -> IDLE, GC -> GC_UWAIT
	* 3: USER -> IDLE, USER -> GC_USER
	* 4: GC_UWAIT -> GC, GC_UWAIT -> GC_UWAIT
	* 5: GC_USER -> GC
	*/
	enum class Block_Service_Status {IDLE, GC_WL, USER, GC_USER, GC_UWAIT, GC_USER_UWAIT};
	
	class Block_Pool_Slot_Type
	{
	public:
		flash_block_ID_type BlockID;
		flash_page_ID_type Current_page_write_index;
		Block_Service_Status Current_status;
		unsigned int Invalid_page_count;
		unsigned int Erase_count;
		static unsigned int Page_vector_size;
		uint64_t* Invalid_page_bitmap;//A bit sequence that keeps track of valid/invalid status of pages in the block. A "0" means valid, and a "1" means invalid.
		stream_id_type Stream_id = NO_STREAM;
		bool Holds_mapping_data = false;
		bool Has_ongoing_gc_wl = false;
		NVM_Transaction_Flash_ER* Erase_transaction;
		bool Hot_block = false;//Used for hot/cold separation mentioned in the "On the necessity of hot and cold data identification to reduce the write amplification in flash-based SSDs", Perf. Eval., 2014.
		bool Is_bad = false;//Permanently retired after reaching the configured PE-cycle limit
		int Ongoing_user_read_count;
		int Ongoing_user_program_count;
		void Erase();
	};

	class PlaneBookKeepingType
	{
	public:
		unsigned int Total_pages_count;
		unsigned int Free_pages_count;
		unsigned int Valid_pages_count;
		unsigned int Invalid_pages_count;
		unsigned int GC_threshold;
		unsigned int GC_hard_threshold;
		Block_Pool_Slot_Type* Blocks;
		std::multimap<unsigned int, Block_Pool_Slot_Type*> Free_block_pool;
		Block_Pool_Slot_Type** Data_wf, ** GC_wf; //The write frontier blocks for data and GC pages. MQSim adopts Double Write Frontier approach for user and GC writes which is shown very advantages in: B. Van Houdt, "On the necessity of hot and cold data identification to reduce the write amplification in flash - based SSDs", Perf. Eval., 2014
		Block_Pool_Slot_Type** Translation_wf; //The write frontier blocks for translation GC pages
		std::queue<flash_block_ID_type> Block_usage_history;//A fifo queue that keeps track of flash blocks based on their usage history
		std::set<flash_block_ID_type> Ongoing_erase_operations;
		// GREEDY history belongs to this plane and this SSD's block manager.
		// The flag distinguishes the first scan from a real victim at Block 0.
		flash_block_ID_type Last_greedy_victim_block = 0;
		bool Has_last_greedy_victim = false;
		Block_Pool_Slot_Type* Get_a_free_block(stream_id_type stream_id, bool for_mapping_data);
		unsigned int Get_free_block_pool_size();
		void Check_bookkeeping_correctness(const NVM::FlashMemory::Physical_Page_Address& plane_address);
		void Add_to_free_block_pool(Block_Pool_Slot_Type* block, bool consider_dynamic_wl);
	};

	class Flash_Block_Manager_Base
	{
		friend class Address_Mapping_Unit_Page_Level;
		friend class GC_and_WL_Unit_Page_Level;
		friend class GC_and_WL_Unit_Base;
	public:
		struct Retired_Block_Record {
			NVM::FlashMemory::Physical_Page_Address Address;
			sim_time_type Retirement_time;
			unsigned int Erase_count;
		};
		const std::vector<Retired_Block_Record>& Get_bad_block_pool() const { return bad_block_pool; }
		Flash_Block_Manager_Base(const std::string& device_id, GC_and_WL_Unit_Base* gc_and_wl_unit, unsigned int max_allowed_block_erase_count, unsigned int total_concurrent_streams_no,
			unsigned int channel_count, unsigned int chip_no_per_channel, unsigned int die_no_per_chip, unsigned int plane_no_per_die,
			unsigned int block_no_per_plane, unsigned int page_no_per_block, double overprovisioning_ratio,
			bool bad_block_retirement_enabled, double end_of_life_threshold);
		virtual ~Flash_Block_Manager_Base();
        void Initialize_trace_page(stream_id_type stream, NVM::FlashMemory::Physical_Page_Address& address);
        void Initialize_translation_page(stream_id_type stream_id, NVM::FlashMemory::Physical_Page_Address& address);
		virtual void Allocate_block_and_page_in_plane_for_user_write(const stream_id_type streamID, NVM::FlashMemory::Physical_Page_Address& address) = 0;
		// Allocates initial read data without issuing a fictitious NAND program.
		// Registers the pending read. Caller must publish mapping/metadata and
		// check GC after closing a block (PageID == pages_no_per_block - 1).
		virtual void Allocate_block_and_page_in_plane_for_read_initialization(const stream_id_type streamID, NVM::FlashMemory::Physical_Page_Address& address) = 0;
		virtual void Allocate_block_and_page_in_plane_for_gc_write(const stream_id_type streamID, NVM::FlashMemory::Physical_Page_Address& address) = 0;
		virtual void Allocate_block_and_page_in_plane_for_translation_write(const stream_id_type streamID, NVM::FlashMemory::Physical_Page_Address& address, bool is_for_gc) = 0;
		virtual void Allocate_Pages_in_block_and_invalidate_remaining_for_preconditioning(const stream_id_type stream_id, const NVM::FlashMemory::Physical_Page_Address& plane_address, std::vector<NVM::FlashMemory::Physical_Page_Address>& page_addresses) = 0;
		virtual void Invalidate_page_in_block(const stream_id_type streamID, const NVM::FlashMemory::Physical_Page_Address& address) = 0;
		virtual void Invalidate_page_in_block_for_preconditioning(const stream_id_type streamID, const NVM::FlashMemory::Physical_Page_Address& address) = 0;
		virtual void Add_erased_block_to_pool(const NVM::FlashMemory::Physical_Page_Address& address) = 0;
		virtual unsigned int Get_pool_size(const NVM::FlashMemory::Physical_Page_Address& plane_address) = 0;
		// The smallest free-block pool among this SSD's planes. It is retained
		// as a diagnostic; allocation control is performed per target plane.
		unsigned int Get_minimum_free_block_pool_size() const;
		flash_block_ID_type Get_coldest_block_id(const NVM::FlashMemory::Physical_Page_Address& plane_address);
		unsigned int Get_min_max_erase_difference(const NVM::FlashMemory::Physical_Page_Address& plane_address);
		void Set_GC_and_WL_Unit(GC_and_WL_Unit_Base* );
		PlaneBookKeepingType* Get_plane_bookkeeping_entry(const NVM::FlashMemory::Physical_Page_Address& plane_address);
		bool Block_has_ongoing_gc_wl(const NVM::FlashMemory::Physical_Page_Address& block_address);//Checks if there is an ongoing gc for block_address
		bool Can_execute_gc_wl(const NVM::FlashMemory::Physical_Page_Address& block_address);//Checks if the gc request can be executed on block_address (there shouldn't be any ongoing user read/program requests targeting block_address)
		void GC_WL_started(const NVM::FlashMemory::Physical_Page_Address& block_address);//Updates the block bookkeeping record
		void GC_WL_finished(const NVM::FlashMemory::Physical_Page_Address& block_address);//Updates the block bookkeeping record
		void Read_transaction_issued(const NVM::FlashMemory::Physical_Page_Address& page_address);//Updates the block bookkeeping record
		void Read_transaction_serviced(const NVM::FlashMemory::Physical_Page_Address& page_address);//Updates the block bookkeeping record
		void Program_transaction_serviced(const NVM::FlashMemory::Physical_Page_Address& page_address);//Updates the block bookkeeping record
		bool Is_having_ongoing_program(const NVM::FlashMemory::Physical_Page_Address& block_address);//Cheks if block has any ongoing program request
		bool Is_page_valid(Block_Pool_Slot_Type* block, flash_page_ID_type page_id);//Make the page invalid in the block bookkeeping record
		uint64_t Get_total_block_count() const { return total_block_count; }
		// Mean erase count per block (integer). Moves the plane allocation by one position per mean erase.
		uint64_t Get_plane_shift() const { return total_erase_count / total_block_count; }
		const TECWearSnapshot& Get_wear_snapshot() const;
		// Also call after any future initial-wear injection.
		void Invalidate_wear_snapshot() { tec_dirty = true; }
        bool Uses_gc_space_eol() const { return Uses_gc_exhaustion_check(end_of_life_mode); }
        bool Has_pending_flash_operations() const;
		void Archive_state(Utils::State_Archive& archive); // Device_State.cpp
		bool Meets_end_of_life_condition() const;
        void Report_gc_space_exhaustion(const NVM::FlashMemory::Physical_Page_Address&,
            uint64_t required_free_blocks, uint64_t pending_writes);
		void Configure_end_of_life(const std::string& mode, double tec_threshold_percent,
			const std::string& tec_reference_mode = "INITIAL_OP");
		uint64_t Get_bad_block_count() const { return bad_block_count; }
		uint64_t Get_initial_op_block_budget() const { return original_op_block_budget; }
		double Get_end_of_life_threshold() const { return end_of_life_threshold; }
		bool Is_bad_block_retirement_enabled() const { return bad_block_retirement_enabled; }
		uint64_t Get_remaining_usable_block_count() const;
		double Get_current_op_ratio() const;
	protected:
		mutable bool tec_dirty = true;
		mutable TECWearSnapshot tec_snapshot;
		uint64_t tec_eol_reserve = 0;
		PlaneBookKeepingType ****plane_manager;//Keeps track of plane block usage information
		GC_and_WL_Unit_Base *gc_and_wl_unit;
		unsigned int max_allowed_block_erase_count;
		unsigned int total_concurrent_streams_no;
		unsigned int channel_count;
		unsigned int chip_no_per_channel;
		unsigned int die_no_per_chip;
		unsigned int plane_no_per_die;
		unsigned int block_no_per_plane;
		unsigned int pages_no_per_block;
		std::string device_id;
		double overprovisioning_ratio;
		double end_of_life_threshold;
		std::string end_of_life_mode = "OP_RATIO";
		double end_of_life_tec_threshold_percent = 100.0;
		bool bad_block_retirement_enabled;
		bool eol_reached;
		uint64_t total_block_count;
		uint64_t total_erase_count = 0;
		uint64_t original_op_block_budget;
		uint64_t bad_block_count;
		std::vector<Retired_Block_Record> bad_block_pool;
		bool Retire_block_if_worn_out(Block_Pool_Slot_Type* block, const NVM::FlashMemory::Physical_Page_Address& address);
		void Check_end_of_life();
		void program_transaction_issued(const NVM::FlashMemory::Physical_Page_Address& page_address);//Updates the block bookkeeping record
	};
}

#endif//!BLOCK_POOL_MANAGER_BASE_H
