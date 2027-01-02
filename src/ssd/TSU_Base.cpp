#include <string>
#include "TSU_Base.h"

#define TRTOSTR(TR) (TR->Type == Transaction_Type::READ ? "Read, " : (TR->Type == Transaction_Type::WRITE ? "Write, " : "Erase, ") )

namespace SSD_Components
{
	TSU_Base::TSU_Base(const sim_object_id_type& id, FTL* ftl, NVM_PHY_ONFI_NVDDR2* NVMController, Flash_Scheduling_Type Type,
		unsigned int ChannelCount, unsigned int chip_no_per_channel, unsigned int DieNoPerChip, unsigned int PlaneNoPerDie,
		bool EraseSuspensionEnabled, bool ProgramSuspensionEnabled,
		sim_time_type WriteReasonableSuspensionTimeForRead,
		sim_time_type EraseReasonableSuspensionTimeForRead,
		sim_time_type EraseReasonableSuspensionTimeForWrite)
		: Sim_Object(id), ftl(ftl), _NVMController(NVMController), type(Type),
		channel_count(ChannelCount), chip_no_per_channel(chip_no_per_channel), die_no_per_chip(DieNoPerChip), plane_no_per_die(PlaneNoPerDie),
		eraseSuspensionEnabled(EraseSuspensionEnabled), programSuspensionEnabled(ProgramSuspensionEnabled),
		writeReasonableSuspensionTimeForRead(WriteReasonableSuspensionTimeForRead), eraseReasonableSuspensionTimeForRead(EraseReasonableSuspensionTimeForRead),
		eraseReasonableSuspensionTimeForWrite(EraseReasonableSuspensionTimeForWrite), opened_scheduling_reqs(0)
	{
		Round_robin_turn_of_channel = new flash_chip_ID_type[channel_count];
		for (unsigned int channelID = 0; channelID < channel_count; channelID++) {
			Round_robin_turn_of_channel[channelID] = 0;
		}
	}

	TSU_Base::~TSU_Base()
	{
		delete[] Round_robin_turn_of_channel;
	}

	void TSU_Base::Setup_triggers()
	{
		Sim_Object::Setup_triggers();
		_NVMController->ConnectToTransactionServicedSignal([this](NVM_Transaction_Flash* transaction) {
			this->handle_transaction_serviced_signal_from_PHY(transaction);
		});
		_NVMController->ConnectToChannelIdleSignal([this](flash_channel_ID_type channel_id) {
			this->handle_channel_idle_signal(channel_id);
		});
		_NVMController->ConnectToChipIdleSignal([this](NVM::FlashMemory::Flash_Chip* chip) {
			this->handle_chip_idle_signal(chip);
		});
	}

	void TSU_Base::handle_transaction_serviced_signal_from_PHY(NVM_Transaction_Flash* transaction)
	{
		//The generator of the transaction handles it, except for one case. The write that waits for an update read can be
		//in another channel, because the plane shift moves rewritten pages. The idle signal covers only the read's channel,
		//so the write must be started here. Otherwise it waits until an unrelated transaction wakes up its channel.
		if (transaction->Type != Transaction_Type::READ || transaction->Source == Transaction_Source_Type::GC_WL) {
			return;
		}
		NVM_Transaction_Flash_WR* write = static_cast<NVM_Transaction_Flash_RD*>(transaction)->RelatedWrite;
		if (write == NULL || write->Address.ChannelID == transaction->Address.ChannelID) {
			return;
		}
		write->RelatedRead = NULL;
		if (_NVMController->Get_channel_status(write->Address.ChannelID) == BusChannelStatus::IDLE) {
			process_chip_requests(_NVMController->Get_chip(write->Address.ChannelID, write->Address.ChipID));
		}
	}

	void TSU_Base::handle_channel_idle_signal(flash_channel_ID_type channelID)
	{
		for (unsigned int i = 0; i < chip_no_per_channel; i++) {
			//The TSU does not check if the chip is idle or not since it is possible to suspend a busy chip and issue a new command
			process_chip_requests(_NVMController->Get_chip(channelID, Round_robin_turn_of_channel[channelID]));
			Round_robin_turn_of_channel[channelID] = (flash_chip_ID_type)(Round_robin_turn_of_channel[channelID] + 1) % chip_no_per_channel;

			//A transaction has been started, so TSU should stop searching for another chip
			if (_NVMController->Get_channel_status(channelID) == BusChannelStatus::BUSY) {
				break;
			}
		}
	}
	
	void TSU_Base::handle_chip_idle_signal(NVM::FlashMemory::Flash_Chip* chip)
	{
		if (_NVMController->Get_channel_status(chip->ChannelID) == BusChannelStatus::IDLE) {
			process_chip_requests(chip);
		}
	}

	void TSU_Base::Report_results_in_XML(std::string name_prefix, Utils::XmlWriter& xmlwriter)
	{
	}

	bool TSU_Base::issue_command_to_chip(Flash_Transaction_Queue *sourceQueue1, Flash_Transaction_Queue *sourceQueue2, Transaction_Type transactionType, bool suspensionRequired)
	{
		flash_die_ID_type dieID = sourceQueue1->front()->Address.DieID;
		flash_page_ID_type pageID = sourceQueue1->front()->Address.PageID;
		unsigned int planeVector = 0;
		// Once every plane has a transaction, nothing further in the queue can match.
		const unsigned int all_planes = plane_no_per_die >= 32 ? ~0U : (1U << plane_no_per_die) - 1;
		static int issueCntr = 0;
		
		for (unsigned int i = 0; i < die_no_per_chip; i++)
		{
			transaction_dispatch_slots.clear();
			planeVector = 0;

			auto dispatch = [&](Flash_Transaction_Queue* queue, Flash_Transaction_Queue::iterator it) {
				(*it)->SuspendRequired = suspensionRequired;
				planeVector |= 1 << (*it)->Address.PlaneID;
				transaction_dispatch_slots.push_back(*it);
				DEBUG(issueCntr++ << ": " << Simulator->Time() <<" Issueing Transaction - Type:" << TRTOSTR((*it)) << ", PPA:" << (*it)->PPA << ", LPA:" << (*it)->LPA << ", Channel: " << (*it)->Address.ChannelID << ", Chip: " << (*it)->Address.ChipID);
				queue->remove(it);
			};
			auto select_from = [&](Flash_Transaction_Queue* queue) {
				Flash_Transaction_Queue::iterator it = queue->begin();
				while (it != queue->end() && planeVector != all_planes) {
					// The first transaction may have any page number; the others must match pageID.
					if (planeVector != 0 && queue->Is_indexed()) {
						auto bucket = queue->Find_bucket(dieID, pageID);
						for (size_t i = 0; bucket != nullptr && i < bucket->size() && planeVector != all_planes;) {
							NVM_Transaction_Flash* candidate = (*bucket)[i].Transaction;
							if (!(planeVector & 1 << candidate->Address.PlaneID) && transaction_is_ready(candidate)) {
								dispatch(queue, (*bucket)[i].Position); // removes entry i
							} else {
								i++;
							}
						}
						return;
					}
					Flash_Transaction_Queue::iterator current = it++;
					if ((*current)->Address.DieID == dieID && !(planeVector & 1 << (*current)->Address.PlaneID)
						&& (planeVector == 0 || (*current)->Address.PageID == pageID) && transaction_is_ready(*current)) {
						dispatch(queue, current);
					}
				}
			};

			select_from(sourceQueue1);
			if (sourceQueue2 != NULL && transaction_dispatch_slots.size() < plane_no_per_die) {
				select_from(sourceQueue2);
			}

			if (transaction_dispatch_slots.size() > 0)
			{
				_NVMController->Send_command_to_chip(transaction_dispatch_slots);
				transaction_dispatch_slots.clear();
				dieID = (dieID + 1) % die_no_per_chip;
				return true;
			}
			else
			{
				transaction_dispatch_slots.clear();
				dieID = (dieID + 1) % die_no_per_chip;
				return false;
			}			
		}

		return false;
	}
}
