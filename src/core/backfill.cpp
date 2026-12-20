#include "qlume/core/backfill.hpp"

namespace qlume {

bool GroupBackfillTracker::try_begin(std::int64_t group_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (done_.count(group_id) != 0 || running_.count(group_id) != 0) return false;
    running_.insert(group_id);
    return true;
}

void GroupBackfillTracker::finish(std::int64_t group_id, bool success) {
    std::lock_guard<std::mutex> lock(mutex_);
    running_.erase(group_id);
    if (success) done_.insert(group_id);
}

bool GroupBackfillTracker::is_done(std::int64_t group_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return done_.count(group_id) != 0;
}

bool GroupBackfillTracker::is_running(std::int64_t group_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return running_.count(group_id) != 0;
}

}  // namespace qlume
