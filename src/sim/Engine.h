#ifndef ENGINE_H
#define ENGINE_H

#include <iostream>
#include <unordered_map>
#include <functional>
#include "Sim_Defs.h"
#include "EventTree.h"
#include "Sim_Object.h"

namespace MQSimEngine {
	class Engine
	{
		friend class EventTree;
	public:
		Engine()
		{
			this->_EventList = new EventTree;
			started = false;
		}

		~Engine() {
			delete _EventList;
		}
		
		static Engine* Instance();
		sim_time_type Time();
        sim_time_type Measurement_time() const { return _sim_time - measurement_start; }
        bool Is_initializing() const { return initializing; }
        void Set_initialization(const std::function<void()>& begin, const std::function<void()>& finish) {
            initialization_begin = begin; initialization_finish = finish;
        }
		Sim_Event* Register_sim_event(sim_time_type fireTime, Sim_Object* targetObject, void* parameters = NULL, int type = 0, bool progress = true);
        bool Has_pending_progress_events() const { return pending_progress_events != 0; }
        void Promote_to_progress_event(Sim_Event* event);
        void Connect_progress_quiescence(const void* owner, const std::function<void()>& handler) { quiescence_handlers[owner] = handler; }
        void Disconnect_progress_quiescence(const void* owner) { quiescence_handlers.erase(owner); }
		void Ignore_sim_event(Sim_Event*);
		void Reset();
		void AddObject(Sim_Object* obj);
		Sim_Object* GetObject(sim_object_id_type object_id);
		void RemoveObject(Sim_Object* obj);
		void Start_simulation();
		void Stop_simulation();
        void Set_progress_failure_checker(const std::function<bool()>& checker) { progress_failure_checker = checker; }
        bool Only_events_for(Sim_Object* target, int type) const;
		bool Has_started();
		bool Is_integrated_execution_mode();
		// Read-only instrumentation; never inserts events or extends simulation time.
		void Set_time_advance_observer(const std::function<void(sim_time_type)>& observer) { time_observer = observer; }
	private:
		sim_time_type _sim_time;
		EventTree* _EventList;
		std::unordered_map<sim_object_id_type, Sim_Object*> _ObjectList;
		bool stop;
		bool started;
        std::function<bool()> progress_failure_checker;
        Sim_Event* executing_event = nullptr;
		std::function<void(sim_time_type)> time_observer;
        uint64_t pending_progress_events = 0;
        std::unordered_map<const void*, std::function<void()>> quiescence_handlers;
        sim_time_type measurement_start = 0;
        bool initializing = false;
        std::function<void()> initialization_begin, initialization_finish;
        void Run_events();
		static Engine* _instance;
	};
}

#define Simulator MQSimEngine::Engine::Instance()
#endif // !ENGINE_H
