#ifndef ADDRESS_MAPPING_UNIT_PAGE_LEVEL
#define ADDRESS_MAPPING_UNIT_PAGE_LEVEL

#include <unordered_map>
#include <map>
#include <queue>
#include <set>
#include <list>
#include <vector>
#include "Address_Mapping_Unit_Base.h"
#include "Flash_Block_Manager_Base.h"
#include "SSD_Defs.h"
#include "NVM_Transaction_Flash_RD.h"
#include "NVM_Transaction_Flash_WR.h"

namespace Utils { class State_Archive; }

namespace SSD_Components
{
#define MAKE_TABLE_INDEX(LPN,STREAM)

	enum class CMTEntryStatus {FREE, WAITING, VALID};

	struct GTDEntryType //Entry type for the Global Translation Directory
	{
		MPPN_type MPPN;
		data_timestamp_type TimeStamp;
	};

	struct CMTSlotType
	{
		PPA_type PPA;
		unsigned long long WrittenStateBitmap;
		bool Dirty;
		CMTEntryStatus Status;
		std::list<std::pair<LPA_type, CMTSlotType*>>::iterator listPtr;//used for fast implementation of LRU
		stream_id_type Stream_id;
	};

	struct GMTEntryType//Entry type for the Global Mapping Table
	{
		PPA_type PPA;
		uint64_t WrittenStateBitmap;
		data_timestamp_type TimeStamp;
	};

    struct Mapping_Writeback {
        NVM_Transaction_Flash_WR* Transaction = nullptr;
        uint64_t Generation = 0;
        std::vector<uint64_t> Versions;
        std::vector<GMTEntryType> Metadata;
    };

	struct Barrier_Owner
	{
		flash_channel_ID_type Channel_id;
		flash_chip_ID_type Chip_id;
		flash_die_ID_type Die_id;
		flash_plane_ID_type Plane_id;
		flash_block_ID_type Block_id;
		sim_time_type Lock_time;

		Barrier_Owner(const NVM::FlashMemory::Physical_Page_Address& block_address, sim_time_type lock_time)
			: Channel_id(block_address.ChannelID), Chip_id(block_address.ChipID), Die_id(block_address.DieID),
			  Plane_id(block_address.PlaneID), Block_id(block_address.BlockID), Lock_time(lock_time) {}

		bool Matches(const NVM::FlashMemory::Physical_Page_Address& block_address) const
		{
			return Channel_id == block_address.ChannelID && Chip_id == block_address.ChipID
				&& Die_id == block_address.DieID && Plane_id == block_address.PlaneID
				&& Block_id == block_address.BlockID;
		}
	};
	
	class Cached_Mapping_Table
	{
	public:
		Cached_Mapping_Table(unsigned int capacity);
		~Cached_Mapping_Table();
		bool Exists(const stream_id_type streamID, const LPA_type lpa);
		PPA_type Retrieve_ppa(const stream_id_type streamID, const LPA_type lpa);
		void Update_mapping_info(const stream_id_type streamID, const LPA_type lpa, const PPA_type ppa, const page_status_type pageWriteState);
		void Insert_new_mapping_info(const stream_id_type streamID, const LPA_type lpa, const PPA_type ppa, const unsigned long long pageWriteState);
		page_status_type Get_bitmap_vector_of_written_sectors(const stream_id_type streamID, const LPA_type lpa);

		bool Is_slot_reserved_for_lpn_and_waiting(const stream_id_type streamID, const LPA_type lpa);
		bool Check_free_slot_availability();
		void Reserve_slot_for_lpn(const stream_id_type streamID, const LPA_type lpa);
		CMTSlotType Evict_one_slot(LPA_type& lpa);
		
		bool Is_dirty(const stream_id_type streamID, const LPA_type lpa);
		void Make_clean(const stream_id_type streamID, const LPA_type lpa);
		void Archive_state(Utils::State_Archive& archive); // Device_State.cpp
	private:
		friend class Address_Mapping_Unit_Page_Level;
		std::unordered_map<LPA_type, CMTSlotType*> addressMap;
		std::list<std::pair<LPA_type, CMTSlotType*>> lruList;
		unsigned int capacity;
	};

	/* Each stream has its own address mapping domain. It helps isolation of GC interference
	* (e.g., multi-streamed SSD HotStorage 2014, and OPS isolation in FAST 2015)
	* However, CMT is shared among concurrent streams in two ways: 1) each address mapping domain
	* shares the whole CMT space with other domains, and 2) each address mapping domain has
	* its own share of CMT (equal partitioning of CMT space among concurrent streams).*/
	class AddressMappingDomain
	{
	public:
		AddressMappingDomain(unsigned int cmt_capacity, unsigned int cmt_entry_size, unsigned int no_of_translation_entries_per_page,
			Cached_Mapping_Table* CMT,
			Flash_Plane_Allocation_Scheme_Type PlaneAllocationScheme,
			flash_channel_ID_type* channel_ids, unsigned int channel_no, flash_chip_ID_type* chip_ids, unsigned int chip_no,
			flash_die_ID_type* die_ids, unsigned int die_no, flash_plane_ID_type* plane_ids, unsigned int plane_no,
			PPA_type total_physical_sectors_no, LHA_type total_logical_sectors_no, unsigned int sectors_no_per_page);
		~AddressMappingDomain();

		/*Stores the mapping of Virtual Translation Page Number (MVPN) to Physical Translation Page Number (MPPN).
		* It is always kept in volatile memory.*/
		GTDEntryType* GlobalTranslationDirectory;

		/*The cached mapping table that is implemented based on the DFLT (Gupta et al., ASPLOS 2009) proposal.
		* It is always stored in volatile memory.*/
		unsigned int CMT_entry_size;
		unsigned int Translation_entries_per_page;
		Cached_Mapping_Table* CMT;
        bool Owns_CMT;
		unsigned int No_of_inserted_entries_in_preconditioning;

		/*The logical to physical address mapping of all data pages that is implemented based on the DFTL (Gupta et al., ASPLOS 2009(
		* proposal. It is always stored in non-volatile flash memory.*/
		GMTEntryType* GlobalMappingTable;
		void Update_mapping_info(const bool ideal_mapping, const stream_id_type stream_id, const LPA_type lpa, const PPA_type ppa, const page_status_type page_status_bitmap);
		page_status_type Get_page_status(const bool ideal_mapping, const stream_id_type stream_id, const LPA_type lpa);
		PPA_type Get_ppa(const bool ideal_mapping, const stream_id_type stream_id, const LPA_type lpa);
		PPA_type Get_ppa_for_preconditioning(const stream_id_type stream_id, const LPA_type lpa);
		bool Mapping_entry_accessible(const bool ideal_mapping, const stream_id_type stream_id, const LPA_type lpa);
	
		std::multimap<LPA_type, NVM_Transaction_Flash*> Waiting_unmapped_read_transactions;
		std::multimap<LPA_type, NVM_Transaction_Flash*> Waiting_unmapped_program_transactions;
		std::multimap<MVPN_type, LPA_type> ArrivingMappingEntries;
		std::set<MVPN_type> DepartingMappingEntries;
        std::map<MVPN_type, Mapping_Writeback> Active_mapping_writebacks;
        std::set<MVPN_type> Pending_mapping_writebacks;
        std::map<MVPN_type, uint64_t> Mapping_writeback_generation;
        std::vector<uint64_t> Mapping_versions, Committed_versions;
        std::vector<data_timestamp_type> Mapping_update_times;
		std::map<LPA_type, std::vector<Barrier_Owner>> Locked_LPAs;//Each entry keeps the GC/WL block(s) that own the LPA barrier
		std::map<MVPN_type, std::vector<Barrier_Owner>> Locked_MVPNs;//Each entry keeps the GC/WL block(s) that own the MVPN barrier
			std::map<LPA_type, page_status_type> Pending_discard_masks;
			std::multimap<LPA_type, NVM_Transaction_Flash*> Read_transactions_behind_LPA_barrier;
		std::multimap<LPA_type, NVM_Transaction_Flash*> Write_transactions_behind_LPA_barrier;
		std::map<NVM_Transaction_Flash*, sim_time_type> User_transaction_barrier_wait_start_times;
		std::set<MVPN_type> MVPN_read_transactions_waiting_behind_barrier;
		std::set<MVPN_type> MVPN_write_transaction_waiting_behind_barrier;

		Flash_Plane_Allocation_Scheme_Type PlaneAllocationScheme;
		flash_channel_ID_type* Channel_ids;
		unsigned int Channel_no;
		flash_chip_ID_type* Chip_ids;
		unsigned int Chip_no;
		flash_die_ID_type* Die_ids;
		unsigned int Die_no;
		flash_plane_ID_type* Plane_ids;
		unsigned int Plane_no;

		LHA_type max_logical_sector_address;
		LPA_type Total_logical_pages_no;
		PPA_type Total_physical_pages_no;
		MVPN_type Total_translation_pages_no;
	};

	class Address_Mapping_Unit_Page_Level : public Address_Mapping_Unit_Base
	{
		friend class GC_and_WL_Unit_Page_Level;
	public:
		Address_Mapping_Unit_Page_Level(const sim_object_id_type& id, FTL* ftl, NVM_PHY_ONFI* flash_controller, Flash_Block_Manager_Base* block_manager,
			bool ideal_mapping_table, unsigned int cmt_capacity_in_byte, Flash_Plane_Allocation_Scheme_Type PlaneAllocationScheme,
			unsigned int ConcurrentStreamNo,
			unsigned int ChannelCount, unsigned int chip_no_per_channel, unsigned int DieNoPerChip, unsigned int PlaneNoPerDie,
			std::vector<std::vector<flash_channel_ID_type>> stream_channel_ids, std::vector<std::vector<flash_chip_ID_type>> stream_chip_ids,
			std::vector<std::vector<flash_die_ID_type>> stream_die_ids, std::vector<std::vector<flash_plane_ID_type>> stream_plane_ids,
			unsigned int Block_no_per_plane, unsigned int Page_no_per_block, unsigned int SectorsPerPage, unsigned int PageSizeInBytes,
			double Overprovisioning_ratio, CMT_Sharing_Mode sharing_mode = CMT_Sharing_Mode::SHARED, bool fold_large_addresses = true);
		~Address_Mapping_Unit_Page_Level();
        void Initialize_trace_page(stream_id_type stream, LPA_type lpa, page_status_type mask);
		void Archive_state(Utils::State_Archive& archive); // Device_State.cpp
		void Check_state_consistency() const; // every mapped page matches its physical page, and no valid page is unmapped
		void Setup_triggers();
		void Start_simulation();
		void Validate_simulation_config();
		void Execute_simulator_event(MQSimEngine::Sim_Event*);

		void Allocate_address_for_preconditioning(const stream_id_type stream_id, std::map<LPA_type, page_status_type>& lpa_list, std::vector<double>& steady_state_distribution);
		int Bring_to_CMT_for_preconditioning(stream_id_type stream_id, LPA_type lpa);
		unsigned int Get_cmt_capacity();
		unsigned int Get_current_cmt_occupancy_for_stream(stream_id_type stream_id);
		void Translate_lpa_to_ppa_and_dispatch(const std::list<NVM_Transaction*>& transactionList);
			void Get_data_mapping_info_for_gc(const stream_id_type stream_id, const LPA_type lpa, PPA_type& ppa, page_status_type& page_state);
			void Get_translation_mapping_info_for_gc(const stream_id_type stream_id, const MVPN_type mvpn, MPPN_type& mppa, sim_time_type& timestamp);
			void Allocate_new_page_for_gc(NVM_Transaction_Flash_WR* transaction, bool is_translation_page);
			void Discard_logical_range(stream_id_type stream_id, LHA_type start_lha, unsigned int lha_count);
			bool Is_discard_complete(stream_id_type stream_id, LHA_type start_lha, unsigned int lha_count) override;

			void Store_mapping_table_on_flash_at_start();
		LPA_type Get_logical_pages_count(stream_id_type stream_id);
		NVM::FlashMemory::Physical_Page_Address Convert_ppa_to_address(const PPA_type ppa);
		void Convert_ppa_to_address(const PPA_type ppn, NVM::FlashMemory::Physical_Page_Address& address);
		PPA_type Convert_address_to_ppa(const NVM::FlashMemory::Physical_Page_Address& pageAddress);
        uint64_t Pending_initialization_work() const override {
            uint64_t n = Mapping_allocations_waiting.size() + retry_scheduled;
            for (unsigned s = 0; s < no_of_input_streams; ++s) {
                auto d = domains[s];
                n += d->Waiting_unmapped_read_transactions.size() + d->Waiting_unmapped_program_transactions.size()
                    + d->ArrivingMappingEntries.size() + d->DepartingMappingEntries.size()
                    + d->Active_mapping_writebacks.size() + d->Pending_mapping_writebacks.size()
                    + d->Locked_LPAs.size() + d->Locked_MVPNs.size()
                    + d->Read_transactions_behind_LPA_barrier.size() + d->Write_transactions_behind_LPA_barrier.size()
                    + d->MVPN_read_transactions_waiting_behind_barrier.size() + d->MVPN_write_transaction_waiting_behind_barrier.size();
            }
            return n;
        }
        bool Collect_gc_no_space(std::vector<GC_No_Space_Diagnostic>&) const override;
		Barrier_Statistics Get_barrier_statistics() const override;
		Free_Block_Pool_Statistics Get_free_block_pool_statistics() const override;

		void Set_barrier_for_accessing_physical_block(const NVM::FlashMemory::Physical_Page_Address& block_address);
		void Set_barrier_for_accessing_lpa(stream_id_type stream_id, LPA_type lpa, const NVM::FlashMemory::Physical_Page_Address& owner_block_address);
		void Set_barrier_for_accessing_mvpn(stream_id_type stream_id, MVPN_type mvpn, const NVM::FlashMemory::Physical_Page_Address& owner_block_address);
		void Remove_barrier_for_accessing_lpa(stream_id_type stream_id, LPA_type lpa, const NVM::FlashMemory::Physical_Page_Address& owner_block_address);
		void Remove_barrier_for_accessing_mvpn(stream_id_type stream_id, MVPN_type mvpn, const NVM::FlashMemory::Physical_Page_Address& owner_block_address);
		void Set_barrier_for_accessing_mvpn(stream_id_type stream_id, MVPN_type mpvn);
	void Remove_barrier_for_accessing_lpa(stream_id_type stream_id, LPA_type lpa);
	void Remove_barrier_for_accessing_mvpn(stream_id_type stream_id, MVPN_type mpvn);
	void Start_servicing_writes_for_overfull_plane(const NVM::FlashMemory::Physical_Page_Address plane_address);
	private:
        std::map<std::pair<uint64_t, stream_id_type>, GC_No_Space_Diagnostic> allocation_failures;
		unsigned int cmt_capacity;
		AddressMappingDomain** domains;
        Cached_Mapping_Table* shared_cmt = nullptr;
		unsigned int CMT_entry_size, GTD_entry_size;//In CMT MQSim stores (lpn, ppn, page status bits) but in GTD it only stores (ppn, page status bits)
		void allocate_plane_for_user_write(NVM_Transaction_Flash_WR* transaction);
		void allocate_page_in_plane_for_user_write(NVM_Transaction_Flash_WR* transaction, bool is_for_gc);
			void allocate_plane_for_translation_write(NVM_Transaction_Flash* transaction);
			void allocate_page_in_plane_for_translation_write(NVM_Transaction_Flash* transaction, MVPN_type mvpn, bool is_for_gc);
			void discard_lpa_sector_mask(stream_id_type stream_id, LPA_type lpa, page_status_type discard_mask);
			void allocate_plane_for_preconditioning(stream_id_type stream_id, LPA_type lpn, NVM::FlashMemory::Physical_Page_Address& targetAddress);
		bool request_mapping_entry(const stream_id_type streamID, const LPA_type lpn);
		void handle_transaction_serviced_signal_from_PHY(NVM_Transaction_Flash* transaction);
		bool translate_lpa_to_ppa(stream_id_type streamID, NVM_Transaction_Flash* transaction);
		bool ignore_unmapped_read(NVM_Transaction_Flash* transaction);
		// FIFO order must not depend on heap addresses or telemetry allocations.
		std::list<NVM_Transaction_Flash*>**** Write_transactions_for_overfull_planes;

		void generate_flash_read_request_for_mapping_data(const stream_id_type streamID, const LPA_type lpn);
		void generate_flash_writeback_request_for_mapping_data(const stream_id_type streamID, const LPA_type lpn);

		unsigned int no_of_translation_entries_per_page;
		Barrier_Statistics barrier_statistics;
		Free_Block_Pool_Statistics free_block_pool_statistics;
		MVPN_type get_MVPN(const LPA_type lpn, stream_id_type stream_id);
		LPA_type get_start_LPN_in_MVP(const MVPN_type);
		LPA_type get_end_LPN_in_MVP(const MVPN_type, stream_id_type);
        void ensure_cmt_slot(stream_id_type, LPA_type);
        void publish_dirty_mvpn(stream_id_type, MVPN_type);

		bool query_cmt(NVM_Transaction_Flash* transaction);
		PPA_type online_create_entry_for_reads(LPA_type lpa, const stream_id_type stream_id, NVM::FlashMemory::Physical_Page_Address& read_address, uint64_t read_sectors_bitmap);
		void mange_unsuccessful_translation(NVM_Transaction_Flash* transaction);
        bool can_allocate_foreground(const NVM::FlashMemory::Physical_Page_Address&, stream_id_type, bool mapping);
        bool try_submit_mapping_write(stream_id_type, MVPN_type);
        uint64_t foreground_free_block_requirement(const NVM::FlashMemory::Physical_Page_Address&, stream_id_type, bool) const;
        void audit_gc_space_exhaustion();
        void schedule_mapping_retry();
        bool has_mapping_retry_work() const;
        bool retry_scheduled = false;
        bool running_retry = false;
        std::set<std::pair<stream_id_type, MVPN_type>> Mapping_allocations_waiting;

		void manage_user_transaction_facing_barrier(NVM_Transaction_Flash* transaction);
		void manage_mapping_transaction_facing_barrier(stream_id_type stream_id, MVPN_type mvpn, bool read);
		bool is_lpa_locked_for_gc(stream_id_type stream_id, LPA_type lpa);
		bool is_mvpn_locked_for_gc(stream_id_type stream_id, MVPN_type mvpn);
	};

}

#endif // !ADDRESS_MAPPING_UNIT_PAGE_LEVEL
