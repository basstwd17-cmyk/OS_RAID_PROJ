#include <stdexcept>
#include <vector>
#include <limits>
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
        progress_failure_checker = std::function<bool()>(); executing_event = nullptr;
        measurement_start = 0; initializing = false;
        initialization_begin = std::function<void()>();
        initialization_finish = std::function<void()>();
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
		
        if (initialization_begin) {
            std::vector<Sim_Event*> held;
            while (_EventList->Count) {
                auto node = _EventList->Get_min_node();
                for (auto event = node->FirstSimEvent; event;) {
                    auto next = event->Next_event; event->Next_event = nullptr;
                    if (!event->Ignore && event->Counts_as_progress) {
                        if (!pending_progress_events) throw std::logic_error("Held progress event underflow");
                        --pending_progress_events;
                    }
                    held.push_back(event); event = next;
                }
                _EventList->Remove(node);
            }
            auto observer = time_observer;
            time_observer = std::function<void(sim_time_type)>();
            initializing = true;
            initialization_begin();
            Run_events();
            if (stop || SSD_Components::Device_Lifecycle_Monitor::Has_reached_end_of_life())
                throw std::runtime_error("Trace initialization did not finish before EOL");
            measurement_start = _sim_time;
            initialization_finish();
            initializing = false;
            time_observer = observer;
            for (auto event : held) {
                if (event->Fire_time > std::numeric_limits<sim_time_type>::max() - measurement_start)
                    throw std::overflow_error("Trace initialization time overflow");
                event->Fire_time += measurement_start;
                if (!event->Ignore && event->Counts_as_progress) ++pending_progress_events;
                _EventList->Insert_sim_event(event);
            }
        }
        Run_events();
    }

    void Engine::Run_events()
    {
		Sim_Event* ev = NULL;
		while (true) {
			if (_EventList->Count == 0 || stop) {
                if (!stop && !initializing && progress_failure_checker) progress_failure_checker();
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
                executing_event = ev;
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
                executing_event = nullptr;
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

    bool Engine::Only_events_for(Sim_Object* target, int type) const
    {
        if (_EventList->Count == 0) return true;
        // Conservatively veto multiple timestamps. They will drain normally.
        if (_EventList->Count != 1) return false;
        // FirstSimEvent can refer to an already consumed sibling while an
        // event callback runs; use the live current event instead.
        auto event = executing_event ? executing_event : _EventList->Get_min_node()->FirstSimEvent;
        for (; event; event = event->Next_event)
            if (!event->Ignore && (event->Target_sim_object != target || event->Type != type)) return false;
        return true;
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
