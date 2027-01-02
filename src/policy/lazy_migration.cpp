#include "migration_executor.h"
#include <algorithm>
#include <stdexcept>

namespace RAID_Policy {

void MigrationExecutor::Lazy_start(const std::vector<MigrationTask>& tasks, ZoneDirectory& directory)
{
    if (Has_inflight() || tasks.empty()) return;
    if (tasks.size() != 1 || !limits.Period || directory.Stripe_unit_lba() != directory.Zone_size_lba())
        throw std::invalid_argument("ON_DEMAND requires one task and stripe = zone");
    lazy = LazyState();
    lazy.Active = true;
    ++lazy_generation;
    lazy.Task = tasks.front();
    lazy.Page_sectors = directory.Block_unit_lba();
    if (!lazy.Page_sectors || lazy.Page_sectors > 64 || directory.Zone_size_lba() % lazy.Page_sectors)
        throw std::invalid_argument("ON_DEMAND requires page-aligned zones with 1 to 64 sectors per page");
    lazy.Moved.assign(directory.Zone_size_lba() / lazy.Page_sectors, false);
    lazy.Cold = lazy.Task.Op.Reserve_zone != INVALID_ZONE_ID;
    lazy.Target_zone = lazy.Cold ? lazy.Task.Op.Reserve_zone : lazy.Task.Op.Cold_zone;
    if (lazy.Cold && (!directory.Is_reserve_zone(lazy.Target_zone) || !directory.Is_empty(lazy.Target_zone)))
        throw std::invalid_argument("ON_DEMAND exchange requires an empty source OP zone");
    directory.Resolve_zone_lba(lazy.Target_zone, 0, lazy.Target_disk, lazy.Target_lba);
    directory.Mark_migrating(lazy.Task.Op.Hot_zone, true);
    directory.Mark_migrating(lazy.Task.Op.Cold_zone, true);
    if (lazy.Cold) directory.Mark_migrating(lazy.Task.Op.Reserve_zone, true);
    zone_bytes = directory.Zone_size_lba() * SECTOR_SIZE_IN_BYTE;
    block_bytes = lazy.Page_sectors * SECTOR_SIZE_IN_BYTE;
}

bool MigrationExecutor::Replay_ready(const SSD_Components::User_Request* request) const
{
    if (!limits.On_demand || !request) return false;
    if (!lazy.Active) return true;
    if (lazy.Host_id == request->ID) return true;
    return request->Type == SSD_Components::UserRequestType::READ && !lazy.Cold && !lazy.Force
        && lazy.Phase == LazyPhase::IDLE && lazy.Host_id.empty() && lazy.Preparing_id.empty();
}

void MigrationExecutor::Resolve_on_demand(ZoneResolveResult& resolved) const
{
    if (!limits.On_demand || !lazy.Active || lazy.Cold || resolved.Zone_id != lazy.Task.Op.Hot_zone) return;
    const auto page = resolved.Zone_lba_offset / lazy.Page_sectors;
    if (page < lazy.Moved.size() && lazy.Moved[page]) {
        resolved.Disk_id = lazy.Target_disk;
        resolved.Local_lba = lazy.Target_lba + resolved.Zone_lba_offset;
    }
}

page_status_type MigrationExecutor::Resolve_host_page_write(const io_request_id_type& id, ZoneResolveResult& resolved) const
{
    if (!lazy.Active || id.empty() || id != lazy.Host_id || resolved.Zone_id != lazy.Task.Op.Hot_zone) return 0;
    const unsigned int page = resolved.Zone_lba_offset / lazy.Page_sectors;
    const auto it = lazy.Host_page_masks.find(page);
    if (it == lazy.Host_page_masks.end()) return 0;
    resolved.Disk_id = lazy.Target_disk;
    // Masked backend requests use the page base, even for a host write starting mid-page.
    resolved.Local_lba = lazy.Target_lba + static_cast<uint64_t>(page) * lazy.Page_sectors;
    return it->second;
}

void MigrationExecutor::Notify_host_page_completed(const io_request_id_type& id, LHA_type destination_lba)
{
    if (!lazy.Active || lazy.Cold || destination_lba < lazy.Target_lba) return;
    const unsigned int page = (destination_lba - lazy.Target_lba) / lazy.Page_sectors;
    const auto it = lazy.Host_inflight_pages.find(page);
    if (it != lazy.Host_inflight_pages.end() && it->second == id) {
        lazy.Host_inflight_pages.erase(it);
        lazy.Pending_host_discards.push_back(page);
        lazy.Host_discard_ready = true;
        ++lazy_offloaded_pages;
    }
}

void MigrationExecutor::Notify_host_dispatched(const io_request_id_type& id)
{
    if (!lazy.Active || id.empty() || lazy.Host_id != id) return;
    for (const auto& p : lazy.Host_page_masks) {
        lazy.Moved[p.first] = true;
        lazy.Host_inflight_pages.emplace(p.first, id);
    }
    lazy.Host_page_masks.clear();
    lazy.Host_id.clear();
    lazy.Preserved_sectors = 0;
}

void MigrationExecutor::Notify_host_completed(const io_request_id_type& id)
{
    if (limits.On_demand && lazy.Active && !id.empty() && lazy.Host_id == id) {
        lazy.Host_id.clear();
        lazy.Preserved_sectors = 0;
        lazy.Host_discard_ready = true;
    }
}

void MigrationExecutor::Force_finish(const std::string& reason)
{
    if (lazy.Active && !lazy.Force) {
        if (reason == "TARGET_CHANGED") ++lazy_handoff_drains;
        lazy.Force = true;
        if (Lazy_forced) Lazy_forced(lazy.Task.Op.Hot_zone, reason);
    }
}

uint64_t MigrationExecutor::Lazy_remaining_pages() const
{
    if (!lazy.Active || lazy.Cold) return 0;
    return std::count(lazy.Moved.begin(), lazy.Moved.end(), false) + lazy.Pending_host_discards.size()
        + lazy.Host_inflight_pages.size();
}

bool MigrationExecutor::Lazy_hits_only_moved_pages(const SSD_Components::User_Request& request, const ZoneDirectory& directory) const
{
    if (!lazy.Active || lazy.Cold) return false;
    LHA_type lba = request.Start_LBA;
    unsigned int remaining = request.SizeInSectors;
    while (remaining) {
        ZoneResolveResult r;
        directory.Resolve(lba, r);
        if (r.Zone_id != lazy.Task.Op.Hot_zone || !lazy.Moved[r.Zone_lba_offset / lazy.Page_sectors]) return false;
        const unsigned int count = std::min<unsigned int>(remaining, lazy.Page_sectors - r.Zone_lba_offset % lazy.Page_sectors);
        lba += count;
        remaining -= count;
    }
    return true;
}

MigrationExecutor::InterceptResult MigrationExecutor::Lazy_intercept(SSD_Components::User_Request* request,
    const std::vector<uint64_t>& zones, ZoneDirectory& directory, sim_time_type now)
{
    if (!request || !lazy.Active || !Intersects_inflight_zones(zones)) return InterceptResult::SUBMITTED;
    const bool cold = Hits_zone(lazy.Task.Op.Cold_zone, zones);
    const bool hot = Hits_zone(lazy.Task.Op.Hot_zone, zones);
    if (cold && request->Type == SSD_Components::UserRequestType::WRITE) {
        if (!lazy.Force) ++lazy_cold_write_drains;
        Force_finish("COLD_WRITE");
    }
    if (request->Type == SSD_Components::UserRequestType::READ && lazy.Started && !lazy.Cold
        && (!cold || lazy.Task.Op.Reserve_zone != INVALID_ZONE_ID)
        && (!hot || (!lazy.Force && lazy.Phase == LazyPhase::IDLE
            && lazy.Host_id.empty() && lazy.Preparing_id.empty() && lazy.Requests.empty()))) return InterceptResult::SUBMITTED;
    if (request->Type == SSD_Components::UserRequestType::WRITE && Lazy_hits_only_moved_pages(*request, directory))
        return InterceptResult::SUBMITTED;
    if (lazy.Requests.size() >= buffer_limit_per_task) {
        ++backpressure_events;
        return InterceptResult::BACKPRESSURE;
    }
    DeferredRequest item;
    item.Request = request;
    item.Enqueue_time = now;
    lazy.Requests.push_back(item);
    max_queue_depth = std::max<uint64_t>(max_queue_depth, lazy.Requests.size());
    Update_peaks();
    return InterceptResult::BUFFERED;
}

void MigrationExecutor::Plan_host_write(const SSD_Components::User_Request& request, const ZoneDirectory& directory)
{
    lazy.Runs.clear();
    lazy.Run_index = 0;
    LHA_type lba = request.Start_LBA;
    unsigned int remaining = request.SizeInSectors;
    while (remaining) {
        ZoneResolveResult r;
        directory.Resolve(lba, r);
        const unsigned int page_offset = r.Zone_lba_offset % lazy.Page_sectors;
        const unsigned int count = std::min(remaining, lazy.Page_sectors - page_offset);
        const unsigned int page = r.Zone_lba_offset / lazy.Page_sectors;
        if (r.Zone_id == lazy.Task.Op.Hot_zone && !lazy.Moved[page]) {
            const auto written = sector_range_bitmap(page_offset, count);
            page_status_type keep = 0;
            if (count != lazy.Page_sectors) {
                for (const auto& run : directory.Valid_sector_runs(request.Stream_id, r.Zone_id,
                        r.Zone_lba_offset - page_offset, lazy.Page_sectors))
                    keep |= sector_range_bitmap(run.first, run.second);
                keep &= ~written;
            }
            lazy.Host_page_masks.emplace(page, written | keep);
            if (keep) {
                auto read = Lazy_page_plan(directory, page);
                read.Page_sector_mask = keep;
                read.Lba_count = count_sector_no_from_status_bitmap(keep);
                lazy.Runs.push_back(read);
            }
        }
        remaining -= count;
        lba += count;
    }
    if (!lazy.Runs.empty()) lazy.Phase = LazyPhase::PRESERVE_READ;
}

bool MigrationExecutor::Lazy_touches_cold(const SSD_Components::User_Request* request, const ZoneDirectory& directory) const
{
    LHA_type lba = request->Start_LBA;
    unsigned int remaining = request->SizeInSectors;
    while (remaining) {
        ZoneResolveResult r; directory.Resolve(lba, r);
        const auto chunk = static_cast<unsigned int>(std::min<uint64_t>(remaining, directory.Zone_size_lba() - r.Zone_lba_offset));
        if (r.Zone_id == lazy.Task.Op.Cold_zone && (!limits.Ignore_unmapped_reads
            || !directory.Is_empty(r.Zone_id))) return true;
        lba += chunk; remaining -= chunk;
    }
    return false;
}

StripeCopyPlan MigrationExecutor::Lazy_page_plan(const ZoneDirectory& directory, unsigned int page) const
{
    StripeCopyPlan plan;
    plan.Stream_id = 0; // validated: one host address domain
    plan.Stripe_offset = page;
    plan.Lba_count = lazy.Page_sectors;
    const uint64_t source = lazy.Cold ? lazy.Task.Op.Cold_zone : lazy.Task.Op.Hot_zone;
    const uint64_t offset = static_cast<uint64_t>(page) * lazy.Page_sectors;
    directory.Resolve_zone_lba(source, offset, plan.Source_disk_id, plan.Source_lba);
    directory.Resolve_zone_lba(lazy.Target_zone, offset, plan.Destination_disk_id, plan.Destination_lba);
    return plan;
}

bool MigrationExecutor::Lazy_prepare_page(ZoneDirectory& directory, unsigned int page)
{
    lazy.Page = page;
    lazy.Runs.clear();
    lazy.Run_index = 0;
    const auto plan = Lazy_page_plan(directory, page);
    const auto zone = lazy.Cold ? lazy.Task.Op.Cold_zone : lazy.Task.Op.Hot_zone;
    for (auto run : directory.Valid_sector_runs(0, zone, static_cast<uint64_t>(page) * lazy.Page_sectors, lazy.Page_sectors)) {
        auto copy = plan;
        copy.Source_lba += run.first;
        copy.Destination_lba += run.first;
        copy.Lba_count = run.second;
        lazy.Runs.push_back(copy);
    }
    if (lazy.Runs.empty()) { lazy.Moved[page] = true; return false; }
    lazy.Phase = LazyPhase::READ;
    return true;
}

bool MigrationExecutor::Lazy_copy_completed(const io_request_id_type& id)
{
    if (!lazy.Active || id.empty() || lazy.Copy_id != id) return false;
    lazy.Copy_id.clear();
    if (lazy.Phase == LazyPhase::PRESERVE_READ) {
        const auto count = lazy.Runs[lazy.Run_index++].Lba_count;
        if (Task_progress) Task_progress(lazy.Task.Op.Hot_zone, "PRESERVE_READ", count, 0, 0);
        lazy.Preserved_sectors += count;
        lazy_preserved_sectors += count;
        if (lazy.Run_index == lazy.Runs.size()) lazy.Phase = LazyPhase::IDLE;
    } else if (lazy.Phase == LazyPhase::READ) {
        if (Task_progress) Task_progress(lazy.Task.Op.Hot_zone, lazy.Cold ? "COLD_READ" : "HOT_READ", lazy.Runs.at(lazy.Run_index).Lba_count, 0, 0);
        lazy.Phase = LazyPhase::WRITE;
    }
    else if (lazy.Phase == LazyPhase::WRITE) {
        if (Task_progress) Task_progress(lazy.Task.Op.Hot_zone, lazy.Cold ? "COLD_WRITE" : "HOT_WRITE", 0, lazy.Runs.at(lazy.Run_index).Lba_count, 0);
        ++lazy.Run_index;
        lazy.Phase = lazy.Run_index < lazy.Runs.size() ? LazyPhase::READ : LazyPhase::DISCARD;
    } else throw std::logic_error("Unexpected lazy copy completion");
    Update_peaks();
    return true;
}

void MigrationExecutor::Lazy_poll(ZoneDirectory& directory, const SubmitCopyFunction& submit,
    const DiscardFunction& discard)
{
    if (!lazy.Active) return;
    lazy.Started = true;
    if (!lazy.Copy_id.empty() || !lazy.Host_id.empty()) return;
    if (lazy.Host_discard_ready) {
        while (!lazy.Pending_host_discards.empty()) {
            auto plan = Lazy_page_plan(directory, lazy.Pending_host_discards.front());
            if (!discard || !discard(plan, 0)) return;
            ++discarded_source_blocks;
            discarded_source_sectors += plan.Lba_count;
            if (Task_progress) Task_progress(lazy.Task.Op.Hot_zone, "HOST_OVERWRITE_DISCARD", 0, 0, plan.Lba_count);
            lazy.Pending_host_discards.pop_front();
        }
        lazy.Host_discard_ready = false;
    }
    if (lazy.Phase == LazyPhase::READ || lazy.Phase == LazyPhase::WRITE || lazy.Phase == LazyPhase::PRESERVE_READ) {
        lazy.Copy_id = submit(lazy.Runs.at(lazy.Run_index), lazy.Phase == LazyPhase::WRITE, 0);
        return;
    }
    if (lazy.Phase == LazyPhase::DISCARD) {
        auto plan = Lazy_page_plan(directory, lazy.Page);
        if (!discard || !discard(plan, 0)) return;
        lazy.Moved[lazy.Page] = true;
        ++grabbed_blocks; ++restored_blocks; ++discarded_source_blocks;
        discarded_source_sectors += plan.Lba_count;
        if (Task_progress) Task_progress(lazy.Task.Op.Hot_zone, lazy.Cold ? "COLD_DISCARD" : "HOT_DISCARD", 0, 0, plan.Lba_count);
        if (!lazy.Cold) ++lazy_copied_pages;
        lazy.Phase = LazyPhase::IDLE;
    }

    if (lazy.Cold) {
        for (unsigned int page = 0; page < lazy.Moved.size(); ++page)
            if (!lazy.Moved[page] && Lazy_prepare_page(directory, page)) {
                lazy.Copy_id = submit(lazy.Runs.front(), false, 0);
                return;
            }
        // Cold bytes and source invalidations have completed. Only now may the
        // freed cold physical zone become the hot destination.
        directory.Swap_placement(lazy.Task.Op.Cold_zone, lazy.Task.Op.Reserve_zone);
        directory.Complete_migration(lazy.Task.Op.Cold_zone, lazy.Task.Op.Reserve_zone, {});
        directory.Mark_migrating(lazy.Task.Op.Cold_zone, true);
        directory.Mark_migrating(lazy.Task.Op.Reserve_zone, true);
        lazy.Cold = false;
        ++cold_stages_completed;
        lazy.Moved.assign(lazy.Moved.size(), false);
        directory.Resolve_zone_lba(lazy.Target_zone, 0, lazy.Target_disk, lazy.Target_lba);
    }

    // An ordinary destination read needs the final mapping before it can
    // initialize data. Finishing here also lets a read-only tail make progress.
    if (lazy.Preparing_id.empty() && !lazy.Requests.empty()
        && lazy.Requests.front().Request->Type == SSD_Components::UserRequestType::READ
        && lazy.Task.Op.Reserve_zone == INVALID_ZONE_ID
        && Lazy_touches_cold(lazy.Requests.front().Request, directory)) {
        Force_finish("DESTINATION_READ");
    }

    // Complete an already-prepared host write before a forced drain: its
    // overwrite pages have no copied destination data until the real I/O ends.
    if ((!lazy.Force && !lazy.Requests.empty()) || !lazy.Preparing_id.empty()) {
        const auto& next = lazy.Requests.front();
        if (next.Request->Type == SSD_Components::UserRequestType::READ) {
            replay_queue.push_back(next);
            lazy.Requests.pop_front();
            return;
        }
        if (lazy.Preparing_id.empty()) {
            lazy.Preparing_id = next.Request->ID;
            Plan_host_write(*next.Request, directory);
            if (lazy.Phase == LazyPhase::PRESERVE_READ) {
                lazy.Copy_id = submit(lazy.Runs.front(), false, 0);
                return;
            }
        }
        lazy.Host_id = next.Request->ID;
        lazy.Preparing_id.clear();
        replay_queue.push_back(next);
        lazy.Requests.pop_front();
        return;
    }

    if (lazy.Force) {
        for (unsigned int page = 0; page < lazy.Moved.size(); ++page)
            if (!lazy.Moved[page] && Lazy_prepare_page(directory, page)) {
                lazy.Copy_id = submit(lazy.Runs.front(), false, 0);
                return;
            }
    } else {
        // Untouched logical pages have no source data to copy.
        for (const auto& stream : directory.Written_block_offsets_by_stream(lazy.Task.Op.Hot_zone)) {
            for (auto page : stream.second) {
                if (!lazy.Moved[page]) return;
            }
        }
    }
    if (!lazy.Host_inflight_pages.empty()) return;
    // All pages are authoritative at the destination; no in-flight user I/O
    // remains (the controller drains it before polling). Rotate zone roles.
    directory.Swap_placement(lazy.Task.Op.Hot_zone, lazy.Target_zone);
    directory.Complete_migration(lazy.Task.Op.Hot_zone, lazy.Target_zone, {});
    directory.Mark_migrating(lazy.Task.Op.Cold_zone, false);
    directory.Mark_migrating(lazy.Task.Op.Hot_zone, false);
    if (lazy.Task.Op.Reserve_zone != INVALID_ZONE_ID) directory.Mark_migrating(lazy.Task.Op.Reserve_zone, false);
    while (!lazy.Requests.empty()) {
        replay_queue.push_back(lazy.Requests.front());
        lazy.Requests.pop_front();
    }
    directory.On_migration_completed();
    const auto hot = lazy.Task.Op.Hot_zone;
    lazy.Active = false;
    if (Task_finished) Task_finished(hot, false);
}

} // namespace RAID_Policy
