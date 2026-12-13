#include <stdexcept>
#include "Engine.h"
#include "../utils/Logical_Address_Partitioning_Unit.h"
#include "../ssd/Device_Lifecycle_Monitor.h"

namespace MQSimEngine
{
	Engine* Engine::_instance = NULL;

	Engine* Engine::Instance() {
		if (_instance == 0) {
			_instance = new Engine;
		}
		return _instance;
	}

	void Engine::Reset()
	{
		_EventList->Clear();
		_ObjectList.clear();
		_sim_time = 0;
		stop = false;
		started = false;
		pending_progress_events = 0;
        quiescence_handlers.clear();
		time_observer = std::function<void(sim_time_type)>();
		Utils::Logical_Address_Partitioning_Unit::Reset();
		SSD_Components::Device_Lifecycle_Monitor::Reset();
	}


	//Add an object to the simulator object list
	void Engine::AddObject(Sim_Object* obj)
	{
		if (_ObjectList.find(obj->ID()) != _ObjectList.end()) {
			throw std::invalid_argument("Duplicate object key: " + obj->ID());
		}
		_ObjectList.insert(std::pair<sim_object_id_type, Sim_Object*>(obj->ID(), obj));
	}
	
	Sim_Object* Engine::GetObject(sim_object_id_type object_id)
	{
		auto itr = _ObjectList.find(object_id);
		if (itr == _ObjectList.end()) {
			return NULL;
		}

		return (*itr).second;
	}

	void Engine::RemoveObject(Sim_Object* obj)
	{
		std::unordered_map<sim_object_id_type, Sim_Object*>::iterator it = _ObjectList.find(obj->ID());
		if (it == _ObjectList.end()) {
			throw std::invalid_argument("Removing an unregistered object.");
		}
		_ObjectList.erase(it);
	}

	/// This is the main method of simulator which starts simulation process.
	void Engine::Start_simulation()
	{
		started = true;

		for(std::unordered_map<sim_object_id_type, Sim_Object*>::iterator obj = _ObjectList.begin();
			obj != _ObjectList.end();
			++obj) {
			if (!obj->second->IsTriggersSetUp()) {
				obj->second->Setup_triggers();
			}
		}

		for (std::unordered_map<sim_object_id_type, Sim_Object*>::iterator obj = _ObjectList.begin();
			obj != _ObjectList.end();
			++obj) {
			obj->second->Validate_simulation_config();
		}
		
		for (std::unordered_map<sim_object_id_type, Sim_Object*>::iterator obj = _ObjectList.begin();
			obj != _ObjectList.end();
			++obj) {
			obj->second->Start_simulation();
		}
		
		Sim_Event* ev = NULL;
		while (true) {
			if (_EventList->Count == 0 || stop) {
				break;
			}

			EventTreeNode* minNode = _EventList->Get_min_node();
			ev = minNode->FirstSimEvent;

			if (time_observer && ev->Fire_time > _sim_time) {
				time_observer(ev->Fire_time);
			}
			_sim_time = ev->Fire_time;

			while (ev != NULL) {
                const bool had_progress = pending_progress_events != 0;
                if (!ev->Ignore && ev->Counts_as_progress) {
                    if (!pending_progress_events) throw std::logic_error("Progress event bookkeeping underflow");
                    --pending_progress_events;
                    ev->Counts_as_progress = false;
                }
				if(!ev->Ignore) {
					ev->Target_sim_object->Execute_simulator_event(ev);
				}
                if (!stop && had_progress && pending_progress_events == 0) {
                    // Final NAND/PCIe/migration completion has drained globally.
                    // Observers may schedule one allocation retry, never a busy poll.
                    for (const auto& handler : quiescence_handlers) handler.second();
                }
				Sim_Event* consumed_event = ev;
				ev = ev->Next_event;
				delete consumed_event;
				if (stop) {
					// Do not execute other events that share the EOL timestamp.
					while (ev != NULL) {
						Sim_Event* skipped_event = ev;
						ev = ev->Next_event;
						delete skipped_event;
					}
					break;
				}
			}
			_EventList->Remove(minNode);
		}
	}

	void Engine::Stop_simulation()
	{
		stop = true;
	}

	bool Engine::Has_started()
	{
		return started;
	}

	sim_time_type Engine::Time()
	{
		return _sim_time;
	}

	Sim_Event* Engine::Register_sim_event(sim_time_type fireTime, Sim_Object* targetObject, void* parameters, int type, bool progress)
	{
		Sim_Event* ev = new Sim_Event(fireTime, targetObject, parameters, type);
        ev->Counts_as_progress = progress;
        if (progress) ++pending_progress_events;
		DEBUG("RegisterEvent " << fireTime << " " << targetObject)
		_EventList->Insert_sim_event(ev);
		return ev;
	}

	void Engine::Ignore_sim_event(Sim_Event* ev)
	{
        if (!ev->Ignore && ev->Counts_as_progress) {
            if (!pending_progress_events) throw std::logic_error("Canceled progress event bookkeeping underflow");
            --pending_progress_events; ev->Counts_as_progress = false;
        }
		ev->Ignore = true;
	}

    void Engine::Promote_to_progress_event(Sim_Event* event)
    {
        if (event && !event->Ignore && !event->Counts_as_progress) {
            event->Counts_as_progress = true;
            ++pending_progress_events;
        }
    }

	bool Engine::Is_integrated_execution_mode()
	{
		return false;
	}
}
