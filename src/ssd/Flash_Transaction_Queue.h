#ifndef FLASH_TRANSACTION_QUEUE_H
#define FLASH_TRANSACTION_QUEUE_H

#include <list>
#include <unordered_map>
#include <vector>
#include <string>
#include "NVM_Transaction_Flash.h"
#include "Queue_Probe.h"
#include "../sim/Sim_Reporter.h"

namespace SSD_Components
{
	class Flash_Transaction_Queue : public std::list<NVM_Transaction_Flash*>, public MQSimEngine::Sim_Reporter
	{
	public:
		Flash_Transaction_Queue();
		Flash_Transaction_Queue(std::string id);
		void Set_id(std::string id);
		void push_back(NVM_Transaction_Flash* const&);
		void push_front(NVM_Transaction_Flash* const&);
		std::list<NVM_Transaction_Flash*>::iterator insert(list<NVM_Transaction_Flash*>::iterator position, NVM_Transaction_Flash* const& transaction);
		void remove(NVM_Transaction_Flash* const& transaction);
		void remove(std::list<NVM_Transaction_Flash*>::iterator const& itr_pos);
		void pop_front();
		void Report_results_in_XML(std::string name_prefix, Utils::XmlWriter& xmlwriter);
		// Queue entries on one die with one page number, in queue order.
		// Is_indexed() is false once insert() has placed an entry mid-queue; callers then scan the queue.
		struct Index_entry { NVM_Transaction_Flash* Transaction; std::list<NVM_Transaction_Flash*>::iterator Position; };
		bool Is_indexed() const { return indexed; }
		std::vector<Index_entry>* Find_bucket(flash_die_ID_type die, flash_page_ID_type page);
	private:
		static uint64_t bucket_key(flash_die_ID_type die, flash_page_ID_type page) { return ((uint64_t)die << 32) | page; }
		void remove_from_index(NVM_Transaction_Flash* transaction);
		bool indexed = true;
		std::unordered_map<uint64_t, std::vector<Index_entry>> buckets;
		std::string id;
		Queue_Probe RequestQueueProbe;
	};
}

#endif // !FLASH_TRANSACTION_QUEUE_H
