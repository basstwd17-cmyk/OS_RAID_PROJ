#include "migration_executor.h"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace RAID_Policy {

namespace {
	std::vector<bool>& ensure_block_bitmap(std::map<stream_id_type, std::vector<bool>>& by_stream,
		stream_id_type stream_id, size_t block_count)
	{
		std::vector<bool>& blocks = by_stream[stream_id];
		if (blocks.size() < block_count) {
			blocks.resize(block_count, false);
		}
		return blocks;
	}
}

	MigrationExecutor::MigrationExecutor()
		: buffer_limit_per_task(64),
		  backpressure_events(0),
		  grabbed_blocks(0),
		  restored_blocks(0),
		  discarded_source_blocks(0),
		  discarded_source_sectors(0),
		  dirty_blocks(0),
		  max_queue_depth(0)
{
}

	MigrationExecutor::MigrationExecutor(unsigned int buffer_limit_per_task)
		: buffer_limit_per_task(buffer_limit_per_task == 0 ? 1 : buffer_limit_per_task),
		  backpressure_events(0),
		  grabbed_blocks(0),
		  restored_blocks(0),
		  discarded_source_blocks(0),
		  discarded_source_sectors(0),
		  dirty_blocks(0),
		  max_queue_depth(0)
{
}

void MigrationExecutor::Configure(unsigned int buffer_limit_per_task)
{
	this->buffer_limit_per_task = buffer_limit_per_task == 0 ? 1 : buffer_limit_per_task;
}

void MigrationExecutor::Configure_limits(const MigrationLimits& value)
{
	if (value.On_demand && !value.Period)
		throw std::invalid_argument("ON_DEMAND migration requires a positive fixed period");
	if ((value.Slice_time || value.Slice_sectors || value.Pause_on_read) && !value.Pause_duration)
		throw std::invalid_argument("Migration pause duration must be positive when a pause condition is enabled");
	limits = value;
}

sim_time_type MigrationExecutor::Next_wakeup(sim_time_type fallback) const
{
	if (limits.On_demand) {
		if (lazy.Active && lazy.Copy_id.empty() && lazy.Host_id.empty()
			&& (lazy.Cold || lazy.Force || lazy.Host_discard_ready
				|| lazy.Phase != LazyPhase::IDLE || !lazy.Requests.empty())) {
			return fallback;
		}
		return std::numeric_limits<sim_time_type>::max();
	}
	sim_time_type next = std::numeric_limits<sim_time_type>::max();
	for (const auto& task : inflight) {
		if (!task.Active_request_id.empty()) continue;
		next = std::min(next, task.Resume_at ? task.Resume_at : fallback);
	}
	return next;
}

bool MigrationExecutor::Pause_before_copy(InflightTask& task, sim_time_type now)
{
	if (task.Resume_at) {
		if (now < task.Resume_at) return true;
		task.Resume_at = 0;
		task.Slice_start = now;
		task.Slice_sectors = 0;
		task.Issued_in_slice = false;
		task.Read_pause_pending = false;
	}
	if (!task.Issued_in_slice) return false; // guarantee progress even under sustained reads
	bool time = limits.Slice_time && now - task.Slice_start >= limits.Slice_time;
	bool sectors = limits.Slice_sectors && task.Slice_sectors >= limits.Slice_sectors;
	bool read = limits.Pause_on_read && task.Read_pause_pending;
	if (!time && !sectors && !read) return false;
	time_pauses += time; sector_pauses += sectors; read_pauses += read;
	task.Resume_at = now > std::numeric_limits<sim_time_type>::max() - limits.Pause_duration
		? std::numeric_limits<sim_time_type>::max() : now + limits.Pause_duration;
	return true;
}

void MigrationExecutor::Start(const std::vector<MigrationTask>& tasks, ZoneDirectory& directory, sim_time_type now)
{
	if (limits.On_demand) { Lazy_start(tasks, directory); return; }
	zone_bytes = directory.Zone_size_lba() * SECTOR_SIZE_IN_BYTE;
	block_bytes = static_cast<uint64_t>(directory.Block_unit_lba()) * SECTOR_SIZE_IN_BYTE;
	if (!inflight.empty()) {
		return;
	}
	for (size_t i = 0; i < tasks.size(); i++) {
		InflightTask item;
		item.Task = tasks[i];
		item.Original_op = tasks[i].Op;
		item.Locked_zones = {tasks[i].Op.Hot_zone, tasks[i].Op.Cold_zone};
		item.Slice_start = now;
		if (tasks[i].Op.Reserve_zone != INVALID_ZONE_ID) {
			if (tasks[i].Cold_copies.empty() || !directory.Is_reserve_zone(tasks[i].Op.Reserve_zone)
				|| !directory.Is_empty(tasks[i].Op.Reserve_zone))
				throw std::invalid_argument("Exchange requires cold copies and an empty hidden reserve");
			item.Cold_stage = true;
			item.Hot_copies = tasks[i].Copies;
			item.Locked_zones.push_back(tasks[i].Op.Reserve_zone);
			item.Task.Op.Hot_zone = tasks[i].Op.Cold_zone;
			item.Task.Op.Cold_zone = tasks[i].Op.Reserve_zone;
			item.Task.Op.Hot_ssd = tasks[i].Op.Cold_ssd;
			item.Task.Op.Cold_ssd = tasks[i].Op.Hot_ssd;
			item.Task.Copies = tasks[i].Cold_copies;
		}
		Initialize_stage(item, directory);
		for (auto zone : item.Locked_zones) directory.Mark_migrating(zone, true);
		inflight.push_back(std::move(item));
	}
}

void MigrationExecutor::Initialize_stage(InflightTask& item, ZoneDirectory& directory)
{
    item.Discarded_runs.clear();
		item.Buffer = MigrationBuffer();
		item.Restore_copies.clear();
		item.Restore_block_states.clear();
		item.Restore_after_active_write.clear();
		item.Discarded_source_blocks.clear();
		item.Pending_source_discards.clear();
		item.Next_grab = 0;
		item.Next_restore = 0;
		item.State = TaskState::GRABBING;
		item.Active_request_id.clear();
		item.Active_block_offset = 0;
		item.Active_stream_id = 0;
		item.Buffer.Logical_zone = item.Task.Op.Hot_zone;
		item.Buffer.Source_ssd = item.Task.Op.Hot_ssd;
		item.Buffer.Target_ssd = item.Task.Op.Cold_ssd;
		const uint64_t zone_size_lba = directory.Zone_size_lba();
		const unsigned int block_unit_lba = directory.Block_unit_lba();
		const uint64_t block_count = block_unit_lba == 0 ? 0 : (zone_size_lba + block_unit_lba - 1) / block_unit_lba;
		for (size_t copy_index = 0; copy_index < item.Task.Copies.size(); copy_index++) {
			const stream_id_type stream_id = item.Task.Copies[copy_index].Stream_id;
			ensure_block_bitmap(item.Buffer.Grabbed_blocks, stream_id, static_cast<size_t>(block_count));
			ensure_block_bitmap(item.Buffer.Dirty_blocks, stream_id, static_cast<size_t>(block_count));
			ensure_block_bitmap(item.Discarded_source_blocks, stream_id, static_cast<size_t>(block_count));
			item.Restore_block_states[stream_id].assign(static_cast<size_t>(block_count), RestoreBlockState::NOT_SCHEDULED);
			item.Restore_after_active_write[stream_id].assign(static_cast<size_t>(block_count), false);
		}
		item.Buffer.Valid = true;
}

bool MigrationExecutor::Has_active_copy() const
{
	if (limits.On_demand) return !lazy.Copy_id.empty();
	for (size_t i = 0; i < inflight.size(); i++) {
		if (!inflight[i].Active_request_id.empty()) {
			return true;
		}
	}
	return false;
}

bool MigrationExecutor::Intersects_inflight_zones(const std::vector<uint64_t>& request_zone_ids) const
{
	if (limits.On_demand) return lazy.Active && (Hits_zone(lazy.Task.Op.Hot_zone, request_zone_ids)
		|| Hits_zone(lazy.Task.Op.Cold_zone, request_zone_ids)
		|| Hits_zone(lazy.Task.Op.Reserve_zone, request_zone_ids));
	for (size_t i = 0; i < inflight.size(); i++) {
		if (Is_intercept_target(inflight[i], request_zone_ids)) {
			return true;
		}
	}
	return false;
}

MigrationExecutor::AbortSummary MigrationExecutor::Abort_all(ZoneDirectory& directory)
{
	AbortSummary summary;
	if (limits.On_demand) {
		if (lazy.Active) {
			summary.Task_count = 1; summary.Deferred_request_count = lazy.Requests.size();
			if (Task_finished) Task_finished(lazy.Task.Op.Hot_zone, true);
			// Terminal EOL: keep partial locations locked, never roll them back as empty.
			lazy.Active = false;
			lazy.Requests.clear();
		}
		return summary;
	}
	for (size_t i = 0; i < inflight.size(); i++) {
		InflightTask& task = inflight[i];
		summary.Task_count++;
		summary.Deferred_request_count += task.Deferred_requests.size();
		// EOL is terminal, not a resumable rollback: partially copied locations
		// remain locked and must never be advertised as reusable empty zones.
		if (Task_finished) Task_finished(task.Original_op.Hot_zone, true);
	}
	inflight.clear();
	return summary;
}

bool MigrationExecutor::Is_intercept_target(const InflightTask& task, const std::vector<uint64_t>& request_zone_ids) const
{
	for (size_t i = 0; i < request_zone_ids.size(); i++) {
		if (Hits_zone(request_zone_ids[i], task.Locked_zones)) {
			return true;
		}
	}
	return false;
}

bool MigrationExecutor::Hits_zone(uint64_t zone_id, const std::vector<uint64_t>& request_zone_ids) const
{
	return std::find(request_zone_ids.begin(), request_zone_ids.end(), zone_id) != request_zone_ids.end();
}

bool MigrationExecutor::Hits_only_zone(uint64_t zone_id, const std::vector<uint64_t>& request_zone_ids) const
{
	if (request_zone_ids.empty()) {
		return false;
	}
	for (size_t i = 0; i < request_zone_ids.size(); i++) {
		if (request_zone_ids[i] != zone_id) {
			return false;
		}
	}
	return true;
}

void MigrationExecutor::Mark_dirty_blocks(InflightTask& task,
	const SSD_Components::User_Request* request,
	ZoneDirectory& directory)
{
	if (request == nullptr || request->SizeInSectors == 0 || !task.Buffer.Valid) {
		return;
	}
	const uint64_t zone_size_lba = directory.Zone_size_lba();
	const unsigned int block_unit_lba = directory.Block_unit_lba();
	if (zone_size_lba == 0 || block_unit_lba == 0) {
		return;
	}

	const size_t block_count = static_cast<size_t>((zone_size_lba + block_unit_lba - 1) / block_unit_lba);
	std::vector<bool>& dirty_bitmap = ensure_block_bitmap(task.Buffer.Dirty_blocks, request->Stream_id, block_count);
	if (task.Restore_block_states[request->Stream_id].size() < block_count) {
		task.Restore_block_states[request->Stream_id].resize(block_count, RestoreBlockState::NOT_SCHEDULED);
	}
	if (task.Restore_after_active_write[request->Stream_id].size() < block_count) {
		task.Restore_after_active_write[request->Stream_id].resize(block_count, false);
	}

	LHA_type current_lba = request->Start_LBA;
	unsigned int remaining = request->SizeInSectors;
	while (remaining > 0) {
		ZoneResolveResult resolved;
		directory.Resolve(current_lba, resolved);
		const uint64_t stripe_remaining = directory.Stripe_unit_lba() > resolved.In_stripe_offset
			? directory.Stripe_unit_lba() - resolved.In_stripe_offset : 1;
		const uint64_t zone_remaining = zone_size_lba > resolved.Zone_lba_offset
			? zone_size_lba - resolved.Zone_lba_offset : 1;
		const unsigned int chunk = static_cast<unsigned int>(std::min<uint64_t>(remaining,
			std::min<uint64_t>(stripe_remaining, zone_remaining)));

		if (resolved.Zone_id == task.Task.Op.Hot_zone && chunk > 0) {
			const uint64_t start_block = resolved.Zone_lba_offset / block_unit_lba;
			const uint64_t end_block = (resolved.Zone_lba_offset + chunk - 1) / block_unit_lba;
			for (uint64_t block = start_block; block <= end_block && block < dirty_bitmap.size(); block++) {
				if (!dirty_bitmap[static_cast<size_t>(block)]) {
					dirty_bitmap[static_cast<size_t>(block)] = true;
					dirty_blocks++;
				}
				if (task.State == TaskState::RESTORING) {
					Request_restore_after_dirty(task, request->Stream_id, static_cast<unsigned int>(block), directory);
				}
			}
		}

		const unsigned int advance = chunk == 0 ? 1 : chunk;
		current_lba += advance;
		remaining -= std::min(remaining, advance);
	}
}

MigrationExecutor::InterceptResult MigrationExecutor::Maybe_intercept(SSD_Components::User_Request* request,
	const std::vector<uint64_t>& request_zone_ids,
	ZoneDirectory& directory,
	const BufferedWriteObserveFunction& observe_buffered_write,
	sim_time_type enqueue_time)
{
	if (limits.On_demand) return Lazy_intercept(request, request_zone_ids, directory, enqueue_time);
	if (request == nullptr) {
		return InterceptResult::SUBMITTED;
	}
	if (limits.Pause_on_read && request->Type == SSD_Components::UserRequestType::READ
		&& !Intersects_inflight_zones(request_zone_ids)) {
		for (auto& task : inflight) if (!task.Resume_at) task.Read_pause_pending = true;
	}

	for (size_t i = 0; i < inflight.size(); i++) {
		InflightTask& task = inflight[i];
		if (!Is_intercept_target(task, request_zone_ids)) {
			continue;
		}
		if (task.Deferred_requests.size() >= buffer_limit_per_task) {
			backpressure_events++;
			return InterceptResult::BACKPRESSURE;
		}
		DeferredRequest deferred;
		deferred.Request = request;
		deferred.Complete_without_dispatch = false;
		deferred.Enqueue_time = enqueue_time;
		if (task.Original_op.Reserve_zone == INVALID_ZONE_ID
			&& request->Type == SSD_Components::UserRequestType::WRITE && Hits_zone(task.Task.Op.Hot_zone, request_zone_ids)) {
			Mark_dirty_blocks(task, request, directory);
			deferred.Complete_without_dispatch = Hits_only_zone(task.Task.Op.Hot_zone, request_zone_ids);
			if (deferred.Complete_without_dispatch && observe_buffered_write) {
				observe_buffered_write(task.Task, request);
			}
		}
		task.Deferred_requests.push_back(deferred);
		max_queue_depth = std::max<uint64_t>(max_queue_depth, task.Deferred_requests.size());
		Update_peaks();
		return InterceptResult::BUFFERED;
	}
	return InterceptResult::SUBMITTED;
}

bool MigrationExecutor::Notify_request_completed(io_request_id_type request_id, ZoneDirectory& directory)
{
	if (limits.On_demand) return Lazy_copy_completed(request_id);
	for (size_t i = 0; i < inflight.size(); i++) {
		InflightTask& task = inflight[i];
		if (task.Active_request_id != request_id) {
			continue;
		}

		task.Active_request_id.clear();
		if (task.State == TaskState::GRABBING) {
			std::vector<bool>& grabbed_blocks_for_stream = task.Buffer.Grabbed_blocks[task.Active_stream_id];
			if (task.Active_block_offset < grabbed_blocks_for_stream.size()
				&& !grabbed_blocks_for_stream[task.Active_block_offset]) {
				grabbed_blocks_for_stream[task.Active_block_offset] = true;
				grabbed_blocks++;
			}
            if (Task_progress) Task_progress(task.Original_op.Hot_zone, task.Cold_stage ? "COLD_READ" : "HOT_READ", task.Active_sectors, 0, 0);
            task.Next_grab++;
		} else if (task.State == TaskState::RESTORING) {
            if (Task_progress) Task_progress(task.Original_op.Hot_zone, task.Cold_stage ? "COLD_WRITE" : "HOT_WRITE", 0, task.Active_sectors, 0);
            task.Slice_sectors += task.Active_sectors;
			std::vector<RestoreBlockState>& restore_states = task.Restore_block_states[task.Active_stream_id];
			std::vector<bool>& restore_after_active_write = task.Restore_after_active_write[task.Active_stream_id];
            const bool last_run = task.Next_restore + 1 >= task.Restore_copies.size()
                || task.Restore_copies[task.Next_restore + 1].Stream_id != task.Active_stream_id
                || task.Restore_copies[task.Next_restore + 1].Stripe_offset != task.Active_block_offset;
            if (last_run && task.Active_block_offset < restore_states.size()) {
				if (task.Active_block_offset < restore_after_active_write.size()
					&& restore_after_active_write[task.Active_block_offset]) {
					restore_after_active_write[task.Active_block_offset] = false;
					Append_restore_copy(task, task.Active_stream_id, task.Active_block_offset, directory);
				} else {
					restore_states[task.Active_block_offset] = RestoreBlockState::COMPLETED;
					task.Pending_source_discards.push_back(std::make_pair(task.Active_stream_id, task.Active_block_offset));
				}
			}
			task.Next_restore++;
			restored_blocks++;
		}
		Update_peaks();
		return true;
	}
	return false;
}

void MigrationExecutor::Append_restore_copy(InflightTask& task, stream_id_type stream_id, unsigned int block_offset, const ZoneDirectory& directory)
{
	const uint64_t zone_size_lba = directory.Zone_size_lba();
	const unsigned int block_unit_lba = directory.Block_unit_lba();
	if (zone_size_lba == 0 || block_unit_lba == 0) {
		return;
	}
	const size_t block_count = static_cast<size_t>((zone_size_lba + block_unit_lba - 1) / block_unit_lba);
	if (block_offset >= block_count) {
		return;
	}
	if (task.Restore_block_states[stream_id].size() < block_count) {
		task.Restore_block_states[stream_id].resize(block_count, RestoreBlockState::NOT_SCHEDULED);
	}
	const uint64_t zone_lba_offset = static_cast<uint64_t>(block_offset) * block_unit_lba;
	if (zone_lba_offset >= zone_size_lba) {
		return;
	}
	const uint64_t copy_lba_count_64 = std::min<uint64_t>(block_unit_lba, zone_size_lba - zone_lba_offset);
	if (copy_lba_count_64 == 0 || copy_lba_count_64 > std::numeric_limits<unsigned int>::max()) {
		return;
	}

    for (auto run : directory.Valid_sector_runs(stream_id, task.Task.Op.Hot_zone, zone_lba_offset, static_cast<unsigned int>(copy_lba_count_64))) {
        StripeCopyPlan copy;
        copy.Stream_id = stream_id; copy.Stripe_offset = block_offset; copy.Lba_count = run.second;
        directory.Resolve_zone_lba(task.Task.Op.Hot_zone, zone_lba_offset + run.first, copy.Destination_disk_id, copy.Destination_lba);
        task.Restore_copies.push_back(copy);
    }
	task.Restore_block_states[stream_id][block_offset] = RestoreBlockState::SCHEDULED;
}

void MigrationExecutor::Request_restore_after_dirty(InflightTask& task, stream_id_type stream_id, unsigned int block_offset, const ZoneDirectory& directory)
{
	const uint64_t zone_size_lba = directory.Zone_size_lba();
	const unsigned int block_unit_lba = directory.Block_unit_lba();
	const size_t block_count = block_unit_lba == 0 ? 0 : static_cast<size_t>((zone_size_lba + block_unit_lba - 1) / block_unit_lba);
	if (block_offset >= block_count) {
		return;
	}
	if (task.Restore_block_states[stream_id].size() < block_count) {
		task.Restore_block_states[stream_id].resize(block_count, RestoreBlockState::NOT_SCHEDULED);
	}
	if (task.Restore_after_active_write[stream_id].size() < block_count) {
		task.Restore_after_active_write[stream_id].resize(block_count, false);
	}
	switch (task.Restore_block_states[stream_id][block_offset]) {
		case RestoreBlockState::NOT_SCHEDULED:
		case RestoreBlockState::COMPLETED:
			Append_restore_copy(task, stream_id, block_offset, directory);
			break;
		case RestoreBlockState::SCHEDULED:
			task.Restore_after_active_write[stream_id][block_offset] = true;
			break;
		case RestoreBlockState::IN_FLIGHT:
			task.Restore_after_active_write[stream_id][block_offset] = true;
			break;
	}
}

void MigrationExecutor::Build_restore_copies(InflightTask& task, ZoneDirectory& directory)
{
	task.Restore_copies.clear();
	const uint64_t zone_size_lba = directory.Zone_size_lba();
	const unsigned int block_unit_lba = directory.Block_unit_lba();
	if (zone_size_lba == 0 || block_unit_lba == 0) {
		return;
	}
	const size_t zone_block_count = static_cast<size_t>((zone_size_lba + block_unit_lba - 1) / block_unit_lba);
	task.Restore_copies.reserve(task.Task.Copies.size());
	task.Restore_block_states.clear();
	task.Restore_after_active_write.clear();
	std::map<stream_id_type, std::vector<bool>> merged_by_stream = task.Buffer.Grabbed_blocks;
	for (std::map<stream_id_type, std::vector<bool>>::const_iterator dirty_it = task.Buffer.Dirty_blocks.begin();
		dirty_it != task.Buffer.Dirty_blocks.end(); ++dirty_it) {
		std::vector<bool>& merged = merged_by_stream[dirty_it->first];
		if (merged.size() < dirty_it->second.size()) {
			merged.resize(dirty_it->second.size(), false);
		}
		for (size_t block = 0; block < dirty_it->second.size(); block++) {
			merged[block] = merged[block] || dirty_it->second[block];
		}
	}
	for (std::map<stream_id_type, std::vector<bool>>::const_iterator stream_it = merged_by_stream.begin();
		stream_it != merged_by_stream.end(); ++stream_it) {
		const stream_id_type stream_id = stream_it->first;
		task.Restore_block_states[stream_id].assign(zone_block_count, RestoreBlockState::NOT_SCHEDULED);
		task.Restore_after_active_write[stream_id].assign(zone_block_count, false);
		for (size_t block = 0; block < stream_it->second.size(); block++) {
			if (!stream_it->second[block]) {
				continue;
			}
			const uint64_t zone_lba_offset = static_cast<uint64_t>(block) * block_unit_lba;
			if (zone_lba_offset >= zone_size_lba) {
				continue;
			}
			Append_restore_copy(task, stream_id, static_cast<unsigned int>(block), directory);
		}
	}
}

bool MigrationExecutor::Drain_task(InflightTask& task, ZoneDirectory& directory)
{
	directory.Complete_migration(task.Task.Op.Hot_zone, task.Task.Op.Cold_zone, task.Buffer.Dirty_blocks);
	if (task.Cold_stage) {
		cold_stages_completed++;
		task.Cold_stage = false;
		task.Task.Op = task.Original_op;
		task.Task.Op.Cold_zone = task.Original_op.Reserve_zone;
		task.Task.Copies = std::move(task.Hot_copies);
		Initialize_stage(task, directory);
		for (auto zone : task.Locked_zones) directory.Mark_migrating(zone, true);
		return false;
	}
	for (auto zone : task.Locked_zones) directory.Mark_migrating(zone, false);

	while (!task.Deferred_requests.empty()) {
		replay_queue.push_back(task.Deferred_requests.front());
		task.Deferred_requests.pop_front();
	}
	return true;
}

void MigrationExecutor::Discard_source_block(InflightTask& task, stream_id_type stream_id, unsigned int block_offset,
    const DiscardFunction& discard_source, uint64_t task_index)
{
    if (!discard_source) return;
    auto& bits = task.Discarded_source_blocks[stream_id];
    if (bits.size() <= block_offset) bits.resize(size_t(block_offset) + 1, false);
    if (bits[block_offset]) return;
    task.Discarded_runs.resize(task.Task.Copies.size(), false);
    bool complete = true, found = false;
    for (size_t i = 0; i < task.Task.Copies.size(); ++i) {
        const auto& copy = task.Task.Copies[i];
        if (copy.Stream_id != stream_id || copy.Stripe_offset != block_offset || !copy.Lba_count) continue;
        found = true;
        if (!task.Discarded_runs[i] && discard_source(copy, task_index)) {
            task.Discarded_runs[i] = true;
            discarded_source_sectors += copy.Lba_count;
            if (Task_progress) Task_progress(task.Original_op.Hot_zone, task.Cold_stage ? "COLD_DISCARD" : "HOT_DISCARD", 0, 0, copy.Lba_count);
        }
        complete = complete && task.Discarded_runs[i];
    }
    if (found && complete) { bits[block_offset] = true; ++discarded_source_blocks; }
}

void MigrationExecutor::Drain_pending_source_discards(InflightTask& task, const DiscardFunction& discard_source, uint64_t task_index)
{
	while (!task.Pending_source_discards.empty()) {
		const std::pair<stream_id_type, unsigned int> item = task.Pending_source_discards.front();
		task.Pending_source_discards.pop_front();
		Discard_source_block(task, item.first, item.second, discard_source, task_index);
	}
}

void MigrationExecutor::Discard_source_copies(InflightTask& task, const DiscardFunction& discard_source, uint64_t task_index)
{
	if (!discard_source) {
		return;
	}
	for (size_t i = 0; i < task.Task.Copies.size(); i++) {
		const StripeCopyPlan& copy = task.Task.Copies[i];
		Discard_source_block(task, copy.Stream_id, copy.Stripe_offset, discard_source, task_index);
	}
}

void MigrationExecutor::Poll(ZoneDirectory& directory,
	const SubmitCopyFunction& submit_copy,
	const DiscardFunction& discard_source, sim_time_type now)
{
	if (limits.On_demand) { Lazy_poll(directory, submit_copy, discard_source); Update_peaks(); return; }
	for (size_t i = 0; i < inflight.size(); i++) {
		InflightTask& task = inflight[i];
		Drain_pending_source_discards(task, discard_source, i);
		bool advance_without_io = true;
		while (advance_without_io) {
			advance_without_io = false;
			switch (task.State) {
				case TaskState::IDLE:
					task.State = TaskState::GRABBING;
					advance_without_io = true;
					break;
				case TaskState::GRABBING:
					if (task.Next_grab >= task.Task.Copies.size()) {
						task.State = TaskState::SWAPPING;
						advance_without_io = true;
						break;
					}
					if (task.Active_request_id.empty()) {
						if (Pause_before_copy(task, now)) break;
						const StripeCopyPlan& copy = task.Task.Copies[task.Next_grab];
						task.Active_request_id = submit_copy(copy, false, i);
						if (!task.Active_request_id.empty()) {
							task.Issued_in_slice = true;
							task.Active_sectors = copy.Lba_count;
							task.Active_block_offset = copy.Stripe_offset;
							task.Active_stream_id = copy.Stream_id;
						}
					}
					break;
				case TaskState::SWAPPING:
					directory.Swap_placement(task.Task.Op.Hot_zone, task.Task.Op.Cold_zone);
					Build_restore_copies(task, directory);
					task.Next_restore = 0;
					task.State = TaskState::RESTORING;
					advance_without_io = true;
					break;
				case TaskState::RESTORING:
					if (task.Next_restore >= task.Restore_copies.size()) {
						task.State = TaskState::DRAINING_QUEUE;
						advance_without_io = true;
						break;
					}
					if (task.Active_request_id.empty()) {
						if (Pause_before_copy(task, now)) break;
						const StripeCopyPlan& copy = task.Restore_copies[task.Next_restore];
						task.Active_request_id = submit_copy(copy, true, i);
						if (!task.Active_request_id.empty()) {
							task.Issued_in_slice = true;
							task.Active_sectors = copy.Lba_count;
							task.Active_block_offset = copy.Stripe_offset;
							task.Active_stream_id = copy.Stream_id;
							std::vector<RestoreBlockState>& restore_states = task.Restore_block_states[copy.Stream_id];
							if (task.Active_block_offset < restore_states.size()) {
								restore_states[task.Active_block_offset] = RestoreBlockState::IN_FLIGHT;
							}
						}
					}
					break;
				case TaskState::DRAINING_QUEUE:
				{
					Discard_source_copies(task, discard_source, i);
					bool discarded = true;
					for (const auto& copy : task.Task.Copies) {
						const auto& bits = task.Discarded_source_blocks[copy.Stream_id];
						if (copy.Stripe_offset >= bits.size() || !bits[copy.Stripe_offset]) discarded = false;
					}
					if (!discarded) break; // retry invalidation; never recycle a still-live source
					if (!Drain_task(task, directory)) { advance_without_io = true; break; }
					task.State = TaskState::DONE;
					// Once per whole task, after both reserve-exchange stages and
					// successful source invalidation. Pauses/aborts never age heat.
					directory.On_migration_completed();
					if (Task_finished) Task_finished(task.Original_op.Hot_zone, false);
					break;
				}
				case TaskState::DONE:
					break;
			}
		}
	}

	inflight.erase(std::remove_if(inflight.begin(), inflight.end(),
		[](const InflightTask& task) { return task.State == TaskState::DONE; }),
		inflight.end());
}

std::vector<MigrationExecutor::DeferredRequest> MigrationExecutor::Drain_replay_requests()
{
	std::vector<DeferredRequest> out;
	out.swap(replay_queue);
	return out;
}

uint64_t MigrationExecutor::Buffered_count() const
{
	uint64_t count = lazy.Requests.size();
	for (size_t i = 0; i < inflight.size(); i++) {
		count += inflight[i].Deferred_requests.size();
	}
	return count;
}

uint64_t MigrationExecutor::Queued_request_bytes() const
{
	uint64_t bytes = 0;
	for (const auto& request : lazy.Requests)
		if (request.Request) bytes += static_cast<uint64_t>(request.Request->SizeInSectors) * SECTOR_SIZE_IN_BYTE;
	for (const auto& task : inflight)
		for (const auto& queued : task.Deferred_requests)
			if (queued.Request) bytes += static_cast<uint64_t>(queued.Request->SizeInSectors) * SECTOR_SIZE_IN_BYTE;
	return bytes;
}

uint64_t MigrationExecutor::Copy_buffer_bytes() const
{
	if (limits.On_demand) {
		if (!lazy.Active) return 0;
		uint64_t sectors = lazy.Preserved_sectors;
		if (lazy.Phase == LazyPhase::WRITE && lazy.Run_index < lazy.Runs.size())
			sectors += lazy.Runs[lazy.Run_index].Lba_count;
		return sectors * SECTOR_SIZE_IN_BYTE;
	}
	// Logical payload represented by bitmaps, not C++ allocation size.
	uint64_t bytes = 0;
	for (const auto& task : inflight) {
		if (task.State == TaskState::DONE) continue;
		std::map<stream_id_type, std::vector<bool>> occupied = task.Buffer.Grabbed_blocks;
		for (const auto& stream : task.Buffer.Dirty_blocks) {
			auto& bits = occupied[stream.first];
			bits.resize(std::max(bits.size(), stream.second.size()), false);
			for (size_t i = 0; i < stream.second.size(); ++i) bits[i] = bits[i] || stream.second[i];
		}
		for (const auto& stream : occupied)
			for (size_t i = 0; i < stream.second.size(); ++i)
				if (stream.second[i] && i * block_bytes < zone_bytes)
					bytes += std::min(block_bytes, zone_bytes - i * block_bytes);
	}
	return bytes;
}

void MigrationExecutor::Update_peaks()
{
	peak_queued_request_bytes = std::max(peak_queued_request_bytes, Queued_request_bytes());
	peak_copy_buffer_bytes = std::max(peak_copy_buffer_bytes, Copy_buffer_bytes());
	peak_total_queue_depth = std::max(peak_total_queue_depth, Buffered_count());
}

} // namespace RAID_Policy
