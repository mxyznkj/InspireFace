#include "detection_tiling.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include "middleware/thread/task_thread_pool.h"
#include "middleware/utils.h"
#include "log.h"

namespace inspire {
namespace {

struct WindowAxis {
    int32_t size = 0;
    int32_t overlap = 0;
};

WindowAxis SolveWindow(int32_t total, int32_t count, int32_t overlap_pct) {
    if (count <= 1) {
        WindowAxis axis;
        axis.size = total;
        return axis;
    }
    overlap_pct = std::max(0, std::min(90, overlap_pct));
    const int64_t denominator = static_cast<int64_t>(count) * 100 - static_cast<int64_t>(overlap_pct) * (count - 1);
    const int64_t safe_denominator = std::max<int64_t>(denominator, 100);
    WindowAxis axis;
    axis.size = static_cast<int32_t>((static_cast<int64_t>(total) * 100 + safe_denominator - 1) / safe_denominator);
    axis.size = std::max(1, axis.size);
    axis.overlap = axis.size * overlap_pct / 100;
    return axis;
}

int32_t CeilDiv(int32_t value, int32_t divisor) {
    if (value <= 0 || divisor <= 0) {
        return 1;
    }
    return (value + divisor - 1) / divisor;
}

float AspectDistance(int32_t width, int32_t height) {
    if (height <= 0) {
        return 1.0e9f;
    }
    float ratio = static_cast<float>(width) / height;
    if (ratio < 1.0f) {
        ratio = 1.0f / ratio;
    }
    return ratio - 1.0f;
}

bool IsValidWindow(int32_t width, int32_t height, int32_t nx, int32_t ny, const DetectionTileConfig& config) {
    if (width <= 0 || height <= 0) {
        return false;
    }
    if (config.max_detect_width > 0 && width > config.max_detect_width) {
        return false;
    }
    if (config.max_detect_height > 0 && height > config.max_detect_height) {
        return false;
    }
    if (config.max_aspect > 0 && !(nx == 1 && ny == 1)) {
        float ratio = static_cast<float>(width) / height;
        if (ratio < 1.0f) {
            ratio = 1.0f / ratio;
        }
        if (ratio > config.max_aspect) {
            return false;
        }
    }
    return true;
}

void AppendGridTasks(std::vector<DetectionTileTask>& tasks, int32_t width, int32_t height, int32_t nx, int32_t ny,
                     const WindowAxis& x_axis, const WindowAxis& y_axis) {
    for (int32_t row = 0; row < ny; ++row) {
        const int32_t y = row * (y_axis.size - y_axis.overlap);
        if (y >= height) {
            continue;
        }
        for (int32_t col = 0; col < nx; ++col) {
            const int32_t x = col * (x_axis.size - x_axis.overlap);
            if (x >= width) {
                continue;
            }
            DetectionTileTask task;
            task.source_rect = inspirecv::Rect2i::Create(x, y, std::min(x_axis.size, width - x), std::min(y_axis.size, height - y));
            task.region_id = static_cast<int32_t>(tasks.size());
            tasks.push_back(task);
        }
    }
}

void MaskTrackingRegions(inspirecv::Image& image, const inspirecv::Rect2i& source_rect,
                         const std::vector<inspirecv::Rect2f>& mask_rects) {
    for (const auto& mask : mask_rects) {
        inspirecv::Rect2f local = inspirecv::Rect2f::Create(mask.GetX() - source_rect.GetX(), mask.GetY() - source_rect.GetY(),
                                                            mask.GetWidth(), mask.GetHeight());
        auto expanded = local.Square(1.5f);
        auto safe = expanded.SafeRect(image.Width(), image.Height()).As<int>();
        if (safe.GetWidth() > 0 && safe.GetHeight() > 0) {
            image.Fill(safe, {0, 0, 0});
        }
    }
}

bool HasArea(const inspirecv::Rect2i& rect) {
    return rect.GetWidth() > 0 && rect.GetHeight() > 0;
}

inspirecv::Rect2i Intersection(const inspirecv::Rect2i& a, const inspirecv::Rect2i& b) {
    const int32_t x1 = std::max(a.GetX(), b.GetX());
    const int32_t y1 = std::max(a.GetY(), b.GetY());
    const int32_t x2 = std::min(a.GetX() + a.GetWidth(), b.GetX() + b.GetWidth());
    const int32_t y2 = std::min(a.GetY() + a.GetHeight(), b.GetY() + b.GetHeight());
    return inspirecv::Rect2i::Create(x1, y1, std::max(0, x2 - x1), std::max(0, y2 - y1));
}

bool Intersects(const inspirecv::Rect2i& a, const inspirecv::Rect2i& b) {
    return HasArea(Intersection(a, b));
}

bool Intersects(const inspirecv::Rect2i& a, const inspirecv::Rect2f& b) {
    const float x1 = std::max<float>(a.GetX(), b.GetX());
    const float y1 = std::max<float>(a.GetY(), b.GetY());
    const float x2 = std::min<float>(a.GetX() + a.GetWidth(), b.GetX() + b.GetWidth());
    const float y2 = std::min<float>(a.GetY() + a.GetHeight(), b.GetY() + b.GetHeight());
    return x2 > x1 && y2 > y1;
}

bool Contains(const inspirecv::Rect2i& outer, const inspirecv::Rect2i& inner) {
    return inner.GetX() >= outer.GetX() && inner.GetY() >= outer.GetY() &&
           inner.GetX() + inner.GetWidth() <= outer.GetX() + outer.GetWidth() &&
           inner.GetY() + inner.GetHeight() <= outer.GetY() + outer.GetHeight();
}

bool Contains(const inspirecv::Rect2i& outer, const inspirecv::Rect2f& inner) {
    return inner.GetX() >= outer.GetX() && inner.GetY() >= outer.GetY() &&
           inner.GetX() + inner.GetWidth() <= outer.GetX() + outer.GetWidth() &&
           inner.GetY() + inner.GetHeight() <= outer.GetY() + outer.GetHeight();
}

inspirecv::Rect2i BoundingRect(const inspirecv::Rect2i& a, const inspirecv::Rect2i& b) {
    const int32_t x1 = std::min(a.GetX(), b.GetX());
    const int32_t y1 = std::min(a.GetY(), b.GetY());
    const int32_t x2 = std::max(a.GetX() + a.GetWidth(), b.GetX() + b.GetWidth());
    const int32_t y2 = std::max(a.GetY() + a.GetHeight(), b.GetY() + b.GetHeight());
    return inspirecv::Rect2i::Create(x1, y1, x2 - x1, y2 - y1);
}

void MergeNms(FaceLocList& faces, float threshold) {
    std::stable_sort(faces.begin(), faces.end(), [](const FaceLoc& a, const FaceLoc& b) {
        if (a.score != b.score) {
            return a.score > b.score;
        }
        const float area_a = (a.x2 - a.x1) * (a.y2 - a.y1);
        const float area_b = (b.x2 - b.x1) * (b.y2 - b.y1);
        if (area_a != area_b) {
            return area_a > area_b;
        }
        if (a.x1 != b.x1) {
            return a.x1 < b.x1;
        }
        return a.y1 < b.y1;
    });
    FaceLocList kept;
    kept.reserve(faces.size());
    for (const auto& candidate : faces) {
        bool suppressed = false;
        for (const auto& other : kept) {
            const float xx1 = std::max(candidate.x1, other.x1);
            const float yy1 = std::max(candidate.y1, other.y1);
            const float xx2 = std::min(candidate.x2, other.x2);
            const float yy2 = std::min(candidate.y2, other.y2);
            const float intersection = std::max(0.0f, xx2 - xx1 + 1.0f) * std::max(0.0f, yy2 - yy1 + 1.0f);
            const float candidate_area = std::max(0.0f, candidate.x2 - candidate.x1 + 1.0f) *
                                         std::max(0.0f, candidate.y2 - candidate.y1 + 1.0f);
            const float other_area = std::max(0.0f, other.x2 - other.x1 + 1.0f) * std::max(0.0f, other.y2 - other.y1 + 1.0f);
            const float union_area = candidate_area + other_area - intersection;
            if (union_area > 0 && intersection / union_area >= threshold) {
                suppressed = true;
                break;
            }
        }
        if (!suppressed) {
            kept.push_back(candidate);
        }
    }
    faces.swap(kept);
}

}  // namespace

std::vector<DetectionTileTask> ScheduleDetectionTasks(const std::vector<DetectionTileTask>& tasks,
                                                      const std::vector<inspirecv::Rect2i>& changed_rects,
                                                      const std::vector<inspirecv::Rect2f>& activity_rects,
                                                      bool include_all) {
    if (include_all) {
        return tasks;
    }
    std::vector<bool> selected(tasks.size(), false);
    std::vector<bool> consumed(tasks.size(), false);
    for (size_t index = 0; index < tasks.size(); ++index) {
        const auto& task = tasks[index];
        if (task.coarse) {
            selected[index] = !changed_rects.empty();
            for (const auto& active : activity_rects) {
                if (std::max(active.GetWidth(), active.GetHeight()) >= task.coarse_min_face) {
                    selected[index] = true;
                    break;
                }
            }
            continue;
        }
        for (const auto& changed : changed_rects) {
            if (Intersects(task.source_rect, changed)) {
                selected[index] = true;
                break;
            }
        }
        if (!selected[index]) {
            for (const auto& active : activity_rects) {
                if (Intersects(task.source_rect, active)) {
                    selected[index] = true;
                    break;
                }
            }
        }
    }

    std::vector<DetectionTileTask> temporary;
    for (size_t first = 0; first < tasks.size(); ++first) {
        if (tasks[first].coarse || consumed[first] || !selected[first]) {
            continue;
        }
        for (size_t second = first + 1; second < tasks.size(); ++second) {
            if (tasks[second].coarse || consumed[second] || !selected[second]) {
                continue;
            }
            const auto overlap = Intersection(tasks[first].source_rect, tasks[second].source_rect);
            if (!HasArea(overlap)) {
                continue;
            }
            std::vector<inspirecv::Rect2i> shared_changes;
            bool shared_only = true;
            for (const auto& changed : changed_rects) {
                const bool in_overlap = Contains(overlap, changed);
                if (in_overlap) {
                    shared_changes.push_back(changed);
                }
                if ((Intersects(tasks[first].source_rect, changed) || Intersects(tasks[second].source_rect, changed)) && !in_overlap) {
                    shared_only = false;
                    break;
                }
            }
            if (!shared_only || shared_changes.empty()) {
                continue;
            }
            for (const auto& active : activity_rects) {
                if ((Intersects(tasks[first].source_rect, active) || Intersects(tasks[second].source_rect, active)) &&
                    !Contains(overlap, active)) {
                    shared_only = false;
                    break;
                }
            }
            if (!shared_only) {
                continue;
            }

            auto motion = shared_changes.front();
            for (const auto& changed : shared_changes) {
                motion = BoundingRect(motion, changed);
            }
            const int32_t margin_x = std::max(32, motion.GetWidth() / 2);
            const int32_t margin_y = std::max(32, motion.GetHeight() / 2);
            int32_t x1 = ((motion.GetX() - margin_x) / 32) * 32;
            int32_t y1 = ((motion.GetY() - margin_y) / 32) * 32;
            int32_t x2 = ((motion.GetX() + motion.GetWidth() + margin_x + 31) / 32) * 32;
            int32_t y2 = ((motion.GetY() + motion.GetHeight() + margin_y + 31) / 32) * 32;
            const auto bounds = BoundingRect(tasks[first].source_rect, tasks[second].source_rect);
            x1 = std::max(x1, bounds.GetX());
            y1 = std::max(y1, bounds.GetY());
            x2 = std::min(x2, bounds.GetX() + bounds.GetWidth());
            y2 = std::min(y2, bounds.GetY() + bounds.GetHeight());
            DetectionTileTask task;
            task.source_rect = inspirecv::Rect2i::Create(x1, y1, std::max(0, x2 - x1), std::max(0, y2 - y1));
            task.region_id = tasks[first].region_id;
            task.coarse_min_face = std::min(tasks[first].coarse_min_face, tasks[second].coarse_min_face);
            const int32_t original_size = std::min(std::max(tasks[first].source_rect.GetWidth(), tasks[first].source_rect.GetHeight()),
                                                   std::max(tasks[second].source_rect.GetWidth(), tasks[second].source_rect.GetHeight()));
            if (!HasArea(task.source_rect) || std::max(task.source_rect.GetWidth(), task.source_rect.GetHeight()) > original_size) {
                continue;
            }
            consumed[first] = true;
            consumed[second] = true;
            temporary.push_back(task);
            break;
        }
    }

    std::vector<DetectionTileTask> scheduled;
    for (size_t index = 0; index < tasks.size(); ++index) {
        if (selected[index] && !consumed[index]) {
            scheduled.push_back(tasks[index]);
        }
    }
    scheduled.insert(scheduled.end(), temporary.begin(), temporary.end());
    return scheduled;
}

DetectionTilingModule::DetectionTilingModule(const DetectionTileConfig& config) : config_(config) {
    static std::atomic<size_t> next_affinity_offset{0};
    parallel_affinity_offset_ = next_affinity_offset.fetch_add(1);
}

const DetectionTileConfig& DetectionTilingModule::GetConfig() const {
    return config_;
}

void DetectionTilingModule::Reset() {
    frame_index_ = 0;
    diff_reference_.clear();
    diff_reference_width_ = 0;
    diff_reference_height_ = 0;
    has_full_detection_ = false;
    last_full_detection_ = std::chrono::steady_clock::time_point();
    cached_activity_rects_.clear();
    activity_updated_at_ = std::chrono::steady_clock::time_point();
    region_scale_states_.clear();
}

std::vector<DetectionTileTask> DetectionTilingModule::BuildTasks(int32_t width, int32_t height) const {
    std::vector<DetectionTileTask> tasks;
    if (width <= 0 || height <= 0) {
        return tasks;
    }

    int32_t nx = 1;
    int32_t ny = 1;
    WindowAxis x_axis;
    WindowAxis y_axis;
    const bool manual = config_.tile_width > 0 && config_.tile_height > 0;
    if (manual) {
        x_axis.size = std::min(config_.tile_width, width);
        y_axis.size = std::min(config_.tile_height, height);
        x_axis.overlap = x_axis.size * config_.tile_overlap_x_pct / 100;
        y_axis.overlap = y_axis.size * config_.tile_overlap_y_pct / 100;
        const int32_t step_x = std::max(1, x_axis.size - x_axis.overlap);
        const int32_t step_y = std::max(1, y_axis.size - y_axis.overlap);
        nx = CeilDiv(std::max(1, width - x_axis.overlap), step_x);
        ny = CeilDiv(std::max(1, height - y_axis.overlap), step_y);
    } else {
        bool found = false;
        int32_t best_count = 0;
        float best_distance = 0.0f;
        for (int32_t candidate_x = 1; candidate_x <= 12; ++candidate_x) {
            for (int32_t candidate_y = 1; candidate_y <= 12; ++candidate_y) {
                const auto candidate_x_axis = SolveWindow(width, candidate_x, config_.tile_overlap_x_pct);
                const auto candidate_y_axis = SolveWindow(height, candidate_y, config_.tile_overlap_y_pct);
                if (!IsValidWindow(candidate_x_axis.size, candidate_y_axis.size, candidate_x, candidate_y, config_)) {
                    continue;
                }
                const int32_t count = candidate_x * candidate_y;
                const float distance = AspectDistance(candidate_x_axis.size, candidate_y_axis.size);
                if (!found || count < best_count || (count == best_count && distance < best_distance)) {
                    found = true;
                    best_count = count;
                    best_distance = distance;
                    nx = candidate_x;
                    ny = candidate_y;
                    x_axis = candidate_x_axis;
                    y_axis = candidate_y_axis;
                }
            }
        }
        if (!found) {
            nx = CeilDiv(width, config_.max_detect_width);
            ny = CeilDiv(height, config_.max_detect_height);
            x_axis = SolveWindow(width, nx, config_.tile_overlap_x_pct);
            y_axis = SolveWindow(height, ny, config_.tile_overlap_y_pct);
        }
    }

    const int32_t budget = std::max(1, config_.max_tiles_per_frame);
    const bool over_budget = nx * ny > budget;
    while (nx * ny > budget && (nx > 1 || ny > 1)) {
        if (nx >= ny && nx > 1) {
            --nx;
        } else if (ny > 1) {
            --ny;
        }
    }
    if (!manual || over_budget) {
        x_axis = SolveWindow(width, nx, config_.tile_overlap_x_pct);
        y_axis = SolveWindow(height, ny, config_.tile_overlap_y_pct);
    }

    AppendGridTasks(tasks, width, height, nx, ny, x_axis, y_axis);
    const int32_t grid_count = static_cast<int32_t>(tasks.size());
    const int32_t coarse_min_face = std::min(x_axis.size, y_axis.size) * config_.coarse_min_face_pct / 100;
    if (config_.enable_coarse_lane && grid_count > 2) {
        for (auto& task : tasks) {
            task.coarse_min_face = coarse_min_face;
        }
        DetectionTileTask coarse;
        coarse.source_rect = inspirecv::Rect2i::Create(0, 0, width, height);
        coarse.region_id = grid_count;
        coarse.coarse = true;
        coarse.coarse_min_face = coarse_min_face;
        tasks.push_back(coarse);
    }
    return tasks;
}

std::vector<DetectionTileTask> DetectionTilingModule::BuildDynamicTasks(
  const std::vector<inspirecv::Rect2i>& changed_rects, const std::vector<inspirecv::Rect2f>& activity_rects,
  const std::vector<DetectionTileTask>& fixed_tasks, int32_t rotated_width, int32_t rotated_height, int32_t detector_input_size) {
    std::vector<inspirecv::Rect2i> rois;
    const auto clamp_to_frame = [&](inspirecv::Rect2i rect) {
        const int32_t x1 = std::max(0, rect.GetX());
        const int32_t y1 = std::max(0, rect.GetY());
        const int32_t x2 = std::min(rotated_width, rect.GetX() + rect.GetWidth());
        const int32_t y2 = std::min(rotated_height, rect.GetY() + rect.GetHeight());
        return inspirecv::Rect2i::Create(x1, y1, std::max(0, x2 - x1), std::max(0, y2 - y1));
    };
    for (const auto& changed : changed_rects) {
        const int32_t margin_x = std::max(32, changed.GetWidth() / 2);
        const int32_t margin_y = std::max(32, changed.GetHeight() / 2);
        int32_t x1 = ((changed.GetX() - margin_x) / 32) * 32;
        int32_t y1 = ((changed.GetY() - margin_y) / 32) * 32;
        int32_t x2 = ((changed.GetX() + changed.GetWidth() + margin_x + 31) / 32) * 32;
        int32_t y2 = ((changed.GetY() + changed.GetHeight() + margin_y + 31) / 32) * 32;
        auto roi = clamp_to_frame(inspirecv::Rect2i::Create(x1, y1, x2 - x1, y2 - y1));
        if (HasArea(roi)) {
            rois.push_back(roi);
        }
    }
    for (const auto& active : activity_rects) {
        const int32_t margin_x = std::max(32, static_cast<int32_t>(active.GetWidth() * 0.5f));
        const int32_t margin_y = std::max(32, static_cast<int32_t>(active.GetHeight() * 0.5f));
        auto roi = clamp_to_frame(inspirecv::Rect2i::Create(static_cast<int32_t>(std::floor(active.GetX())) - margin_x,
                                                            static_cast<int32_t>(std::floor(active.GetY())) - margin_y,
                                                            static_cast<int32_t>(std::ceil(active.GetWidth())) + 2 * margin_x,
                                                            static_cast<int32_t>(std::ceil(active.GetHeight())) + 2 * margin_y));
        if (HasArea(roi)) {
            rois.push_back(roi);
        }
    }
    bool merged = true;
    while (merged) {
        merged = false;
        for (size_t first = 0; first < rois.size() && !merged; ++first) {
            for (size_t second = first + 1; second < rois.size(); ++second) {
                if (Intersects(rois[first], rois[second])) {
                    rois[first] = BoundingRect(rois[first], rois[second]);
                    rois.erase(rois.begin() + second);
                    merged = true;
                    break;
                }
            }
        }
    }
    if (rois.size() > static_cast<size_t>(config_.max_dynamic_rois)) {
        return {};
    }

    std::vector<DetectionTileTask> tasks;
    const auto now = std::chrono::steady_clock::now();
    for (auto roi : rois) {
        DetectionTileTask task;
        task.source_rect = roi;
        task.region_id = static_cast<int32_t>(tasks.size());
        const int32_t center_x = roi.GetX() + roi.GetWidth() / 2;
        const int32_t center_y = roi.GetY() + roi.GetHeight() / 2;
        for (const auto& fixed : fixed_tasks) {
            if (!fixed.coarse && center_x >= fixed.source_rect.GetX() && center_y >= fixed.source_rect.GetY() &&
                center_x < fixed.source_rect.GetX() + fixed.source_rect.GetWidth() &&
                center_y < fixed.source_rect.GetY() + fixed.source_rect.GetHeight()) {
                task.region_id = fixed.region_id;
                task.coarse_min_face = fixed.coarse_min_face;
                break;
            }
        }
        if (config_.enable_adaptive_scale) {
            const auto state_it = region_scale_states_.find(task.region_id);
            if (state_it != region_scale_states_.end() && state_it->second.samples >= 5 &&
                now - state_it->second.last_adjustment >= std::chrono::milliseconds(config_.scale_cooldown_ms)) {
                const int32_t current_size = std::max(roi.GetWidth(), roi.GetHeight());
                int32_t target_size = static_cast<int32_t>(detector_input_size * state_it->second.minimum_face / 24.0f);
                target_size = target_size / 256 * 256;
                target_size = std::max(config_.adaptive_min_tile_size, std::min(config_.adaptive_max_tile_size, target_size));
                if (target_size > 0 && target_size < current_size) {
                    const float ratio = static_cast<float>(target_size) / current_size;
                    const int32_t new_width = std::max(32, static_cast<int32_t>(roi.GetWidth() * ratio));
                    const int32_t new_height = std::max(32, static_cast<int32_t>(roi.GetHeight() * ratio));
                    const int32_t new_x = center_x - new_width / 2;
                    const int32_t new_y = center_y - new_height / 2;
                    task.source_rect = clamp_to_frame(inspirecv::Rect2i::Create(new_x, new_y, new_width, new_height));
                    state_it->second.last_adjustment = now;
                }
            }
        }
        if (HasArea(task.source_rect)) {
            tasks.push_back(task);
        }
    }
    return tasks;
}

std::vector<DetectionTileTask> DetectionTilingModule::BuildMosaicTasks(std::vector<DetectionTileTask> tasks,
                                                                       int32_t detector_input_size, bool& fits) {
    fits = true;
    if (detector_input_size <= 2 * config_.mosaic_gutter_px) {
        fits = false;
        return {};
    }
    std::stable_sort(tasks.begin(), tasks.end(), [](const DetectionTileTask& a, const DetectionTileTask& b) {
        const int32_t a_size = std::max(a.source_rect.GetWidth(), a.source_rect.GetHeight());
        const int32_t b_size = std::max(b.source_rect.GetWidth(), b.source_rect.GetHeight());
        if (a_size != b_size) {
            return a_size > b_size;
        }
        if (a.source_rect.GetX() != b.source_rect.GetX()) {
            return a.source_rect.GetX() < b.source_rect.GetX();
        }
        return a.source_rect.GetY() < b.source_rect.GetY();
    });
    const int32_t gutter = config_.mosaic_gutter_px;
    const float max_upscale = config_.max_roi_upscale_x100 / 100.0f;
    int32_t canvas_index = -1;
    int32_t x = gutter;
    int32_t y = gutter;
    int32_t row_height = 0;
    for (auto& task : tasks) {
        const int32_t source_width = task.source_rect.GetWidth();
        const int32_t source_height = task.source_rect.GetHeight();
        const int32_t source_size = std::max(source_width, source_height);
        if (source_size <= 0) {
            continue;
        }
        float scale = std::min(max_upscale, static_cast<float>(detector_input_size - 2 * gutter) / source_size);
        int32_t target_width = std::max(1, static_cast<int32_t>(std::ceil(source_width * scale)));
        int32_t target_height = std::max(1, static_cast<int32_t>(std::ceil(source_height * scale)));
        if (target_width > detector_input_size - 2 * gutter || target_height > detector_input_size - 2 * gutter) {
            scale = static_cast<float>(detector_input_size - 2 * gutter) / source_size;
            target_width = std::max(1, static_cast<int32_t>(source_width * scale));
            target_height = std::max(1, static_cast<int32_t>(source_height * scale));
        }
        if (canvas_index < 0) {
            canvas_index = 0;
        }
        if (x + target_width + gutter > detector_input_size) {
            x = gutter;
            y += row_height + gutter;
            row_height = 0;
        }
        if (y + target_height + gutter > detector_input_size) {
            ++canvas_index;
            if (canvas_index >= config_.max_mosaic_canvases) {
                fits = false;
                return {};
            }
            x = gutter;
            y = gutter;
            row_height = 0;
        }
        task.canvas_index = canvas_index;
        task.canvas_rect = inspirecv::Rect2i::Create(x, y, target_width, target_height);
        task.scale_x = static_cast<float>(target_width) / source_width;
        task.scale_y = static_cast<float>(target_height) / source_height;
        x += target_width + gutter;
        row_height = std::max(row_height, target_height);
    }
    return tasks;
}

void DetectionTilingModule::UpdateScaleStates(const FaceLocList& faces, const std::vector<DetectionTileTask>& fixed_tasks) {
    for (const auto& face : faces) {
        if (face.score < 0.8f) {
            continue;
        }
        const float center_x = (face.x1 + face.x2) * 0.5f;
        const float center_y = (face.y1 + face.y2) * 0.5f;
        for (const auto& task : fixed_tasks) {
            if (task.coarse) {
                continue;
            }
            if (center_x >= task.source_rect.GetX() && center_y >= task.source_rect.GetY() &&
                center_x < task.source_rect.GetX() + task.source_rect.GetWidth() &&
                center_y < task.source_rect.GetY() + task.source_rect.GetHeight()) {
                auto& state = region_scale_states_[task.region_id];
                const float face_size = std::min(face.x2 - face.x1, face.y2 - face.y1);
                state.minimum_face = state.samples == 0 ? face_size : std::min(state.minimum_face, face_size);
                ++state.samples;
                break;
            }
        }
    }
}

FaceLocList DetectionTilingModule::Detect(inspirecv::FrameProcess& process, FaceDetectAdapt& detector,
                                          const std::vector<inspirecv::Rect2f>& mask_rects,
                                          const std::vector<inspirecv::Rect2f>& activity_rects,
                                          const ThreadLocalDetectorSpec* parallel_spec) {
    const int32_t source_width = process.GetWidth();
    const int32_t source_height = process.GetHeight();
    const bool swap_dimensions = process.getRotationMode() == inspirecv::ROTATION_90 || process.getRotationMode() == inspirecv::ROTATION_270;
    const int32_t rotated_width = swap_dimensions ? source_height : source_width;
    const int32_t rotated_height = swap_dimensions ? source_width : source_height;
    auto tasks = BuildTasks(rotated_width, rotated_height);
    const auto fixed_tasks = tasks;
    bool full_coverage = false;
    if (config_.enable_frame_diff) {
        const auto now = std::chrono::steady_clock::now();
        full_coverage = !has_full_detection_ ||
                        now - last_full_detection_ >= std::chrono::milliseconds(config_.full_detect_interval_ms);
        process.SetPreviewSize(config_.diff_width);
        auto diff_image = process.ExecutePreviewImageProcessing(true);
        std::vector<uint8_t> current(static_cast<size_t>(diff_image.Width()) * diff_image.Height());
        for (int32_t y = 0; y < diff_image.Height(); ++y) {
            for (int32_t x = 0; x < diff_image.Width(); ++x) {
                const size_t source_index = (static_cast<size_t>(y) * diff_image.Width() + x) * diff_image.Channels();
                const auto* data = diff_image.Data() + source_index;
                current[static_cast<size_t>(y) * diff_image.Width() + x] =
                  static_cast<uint8_t>((data[0] + 2 * data[1] + data[2] + 2) / 4);
            }
        }
        std::vector<inspirecv::Rect2i> changed_rects;
        if (diff_reference_width_ != diff_image.Width() || diff_reference_height_ != diff_image.Height() ||
            diff_reference_.size() != current.size()) {
            full_coverage = true;
            region_scale_states_.clear();
        } else {
            const int32_t block_size = config_.diff_block_size;
            int32_t changed_blocks = 0;
            int32_t total_blocks = 0;
            for (int32_t block_y = 0; block_y < diff_image.Height(); block_y += block_size) {
                for (int32_t block_x = 0; block_x < diff_image.Width(); block_x += block_size) {
                    const int32_t end_x = std::min(diff_image.Width(), block_x + block_size);
                    const int32_t end_y = std::min(diff_image.Height(), block_y + block_size);
                    int32_t changed_pixels = 0;
                    int32_t block_pixels = 0;
                    for (int32_t y = block_y; y < end_y; ++y) {
                        for (int32_t x = block_x; x < end_x; ++x) {
                            const size_t index = static_cast<size_t>(y) * diff_image.Width() + x;
                            if (std::abs(static_cast<int>(current[index]) - static_cast<int>(diff_reference_[index])) > 20) {
                                ++changed_pixels;
                            }
                            ++block_pixels;
                        }
                    }
                    ++total_blocks;
                    if (block_pixels > 0 && changed_pixels * 5 >= block_pixels) {
                        ++changed_blocks;
                        const int32_t source_x1 = block_x * rotated_width / diff_image.Width();
                        const int32_t source_y1 = block_y * rotated_height / diff_image.Height();
                        const int32_t source_x2 = end_x * rotated_width / diff_image.Width();
                        const int32_t source_y2 = end_y * rotated_height / diff_image.Height();
                        changed_rects.emplace_back(inspirecv::Rect2i::Create(source_x1, source_y1, std::max(1, source_x2 - source_x1),
                                                                             std::max(1, source_y2 - source_y1)));
                    }
                }
            }
            const int32_t changed_pct = total_blocks > 0 ? changed_blocks * 100 / total_blocks : 100;
            if (changed_pct >= config_.scene_change_ratio_pct || changed_pct >= config_.max_motion_area_pct) {
                full_coverage = true;
                changed_rects.clear();
                if (changed_pct >= config_.scene_change_ratio_pct) {
                    region_scale_states_.clear();
                }
            }
        }
        if (!activity_rects.empty()) {
            cached_activity_rects_ = activity_rects;
            activity_updated_at_ = now;
        } else if (now - activity_updated_at_ > std::chrono::milliseconds(config_.active_roi_ttl_ms)) {
            cached_activity_rects_.clear();
        }
        tasks = ScheduleDetectionTasks(tasks, changed_rects, cached_activity_rects_, full_coverage);
        if (!full_coverage && config_.mode != DetectionTileMode::FIXED_GRID) {
            auto dynamic_tasks = BuildDynamicTasks(changed_rects, cached_activity_rects_, fixed_tasks, rotated_width, rotated_height,
                                                   detector.GetInputSize());
            if (!dynamic_tasks.empty() || (changed_rects.empty() && cached_activity_rects_.empty())) {
                if (config_.mode == DetectionTileMode::DYNAMIC_MOSAIC) {
                    bool fits = true;
                    auto mosaic_tasks = BuildMosaicTasks(dynamic_tasks, detector.GetInputSize(), fits);
                    if (fits) {
                        tasks = std::move(mosaic_tasks);
                    }
                } else {
                    tasks = std::move(dynamic_tasks);
                }
            }
        }
        diff_reference_.swap(current);
        diff_reference_width_ = diff_image.Width();
        diff_reference_height_ = diff_image.Height();
    }
    const int32_t coarse_interval = std::max(1, config_.coarse_detect_interval_frames);
    const bool coarse_due = full_coverage || frame_index_ % coarse_interval == 0;
    ++frame_index_;
    const bool coarse_active = config_.enable_coarse_lane && coarse_due &&
                               std::any_of(tasks.begin(), tasks.end(), [](const DetectionTileTask& task) { return task.coarse; });

    process.SetPreviewScale(1.0f);
    const auto rotation_to_output = process.GetRotationModeAffineMatrix();
    FaceLocList merged;
    const auto extract_image = [&](const inspirecv::Rect2i& rect, int32_t output_width, int32_t output_height) {
        const auto source_points = rect.As<float>().ToFourVertices();
        const auto camera_points = ApplyTransformToPoints(source_points, rotation_to_output);
        const std::vector<inspirecv::Point2f> destination_points = {
          {0.0f, 0.0f},
          {static_cast<float>(output_width), 0.0f},
          {static_cast<float>(output_width), static_cast<float>(output_height)},
          {0.0f, static_cast<float>(output_height)},
        };
        auto affine = inspirecv::SimilarityTransformEstimate(camera_points, destination_points);
        return process.ExecuteImageAffineProcessing(affine, output_width, output_height);
    };
    const auto append_face = [&](FaceLoc face, const DetectionTileTask& task, bool from_mosaic) {
        const auto& rect = task.source_rect;
        if (from_mosaic) {
            const auto& canvas = task.canvas_rect;
            const float center_x = (face.x1 + face.x2) * 0.5f;
            const float center_y = (face.y1 + face.y2) * 0.5f;
            if (center_x < canvas.GetX() || center_y < canvas.GetY() || center_x >= canvas.GetX() + canvas.GetWidth() ||
                center_y >= canvas.GetY() + canvas.GetHeight()) {
                return;
            }
            face.x1 = rect.GetX() + (face.x1 - canvas.GetX()) / task.scale_x;
            face.x2 = rect.GetX() + (face.x2 - canvas.GetX()) / task.scale_x;
            face.y1 = rect.GetY() + (face.y1 - canvas.GetY()) / task.scale_y;
            face.y2 = rect.GetY() + (face.y2 - canvas.GetY()) / task.scale_y;
            for (int32_t index = 0; index < 5; ++index) {
                face.lmk[index * 2] = rect.GetX() + (face.lmk[index * 2] - canvas.GetX()) / task.scale_x;
                face.lmk[index * 2 + 1] = rect.GetY() + (face.lmk[index * 2 + 1] - canvas.GetY()) / task.scale_y;
            }
        } else {
            const float center_x = (face.x1 + face.x2) * 0.5f;
            const float center_y = (face.y1 + face.y2) * 0.5f;
            if (center_x < 0 || center_y < 0 || center_x >= rect.GetWidth() || center_y >= rect.GetHeight()) {
                return;
            }
            face.x1 += rect.GetX();
            face.x2 += rect.GetX();
            face.y1 += rect.GetY();
            face.y2 += rect.GetY();
            for (int32_t index = 0; index < 5; ++index) {
                face.lmk[index * 2] += rect.GetX();
                face.lmk[index * 2 + 1] += rect.GetY();
            }
        }
        const float max_side = std::max(face.x2 - face.x1, face.y2 - face.y1);
        if (task.coarse && max_side < task.coarse_min_face) {
            return;
        }
        if (!task.coarse && coarse_active && task.coarse_min_face > 0 && max_side >= task.coarse_min_face) {
            return;
        }
        const float x1 = std::max<float>(rect.GetX(), face.x1);
        const float y1 = std::max<float>(rect.GetY(), face.y1);
        const float x2 = std::min<float>(rect.GetX() + rect.GetWidth(), face.x2);
        const float y2 = std::min<float>(rect.GetY() + rect.GetHeight(), face.y2);
        if (x2 <= x1 || y2 <= y1) {
            return;
        }
        face.x1 = x1;
        face.y1 = y1;
        face.x2 = x2;
        face.y2 = y2;
        merged.push_back(face);
    };

    std::set<int32_t> canvas_indices;
    for (const auto& task : tasks) {
        if (task.canvas_index >= 0) {
            canvas_indices.insert(task.canvas_index);
        }
    }

    const auto run_serial_detection = [&]() {
        for (const int32_t canvas_index : canvas_indices) {
            auto canvas = inspirecv::Image::Create(detector.GetInputSize(), detector.GetInputSize(), 3);
            canvas.Fill(inspirecv::Rect2i::Create(0, 0, canvas.Width(), canvas.Height()), {0, 0, 0});
            for (const auto& task : tasks) {
                if (task.canvas_index != canvas_index) {
                    continue;
                }
                auto tile = extract_image(task.source_rect, task.canvas_rect.GetWidth(), task.canvas_rect.GetHeight());
                if (!mask_rects.empty()) {
                    MaskTrackingRegions(tile, task.source_rect, mask_rects);
                }
                for (int32_t row = 0; row < task.canvas_rect.GetHeight(); ++row) {
                    auto* destination = (uint8_t*)canvas.Data() +
                                        (static_cast<size_t>(task.canvas_rect.GetY() + row) * canvas.Width() + task.canvas_rect.GetX()) *
                                          canvas.Channels();
                    const auto* source = tile.Data() + static_cast<size_t>(row) * tile.Width() * tile.Channels();
                    std::memcpy(destination, source, static_cast<size_t>(tile.Width()) * tile.Channels());
                }
            }
            const auto detections = detector(canvas);
            for (const auto& face : detections) {
                for (const auto& task : tasks) {
                    if (task.canvas_index == canvas_index) {
                        append_face(face, task, true);
                    }
                }
            }
        }

        for (const auto& task : tasks) {
            if (task.canvas_index >= 0 || (task.coarse && !coarse_due)) {
                continue;
            }
            auto tile = extract_image(task.source_rect, task.source_rect.GetWidth(), task.source_rect.GetHeight());
            if (!mask_rects.empty()) {
                MaskTrackingRegions(tile, task.source_rect, mask_rects);
            }
            const auto detections = detector(tile);
            for (const auto& face : detections) {
                append_face(face, task, false);
            }
        }
    };

    const int32_t requested_workers =
      config_.detect_workers == 0 ? std::min(TaskThreadPool::GetConfiguredThreadCount(), 4) : config_.detect_workers;
    size_t effective_workers = static_cast<size_t>(std::max(1, requested_workers));
    effective_workers = std::min(effective_workers, tasks.size());
    const bool use_parallel = parallel_spec != nullptr && effective_workers > 1;

    if (!use_parallel) {
        run_serial_detection();
    } else {
        try {
            std::vector<int32_t> canvas_order(canvas_indices.begin(), canvas_indices.end());
            std::map<int32_t, inspirecv::Image> canvas_images;
            for (const int32_t canvas_index : canvas_order) {
                auto canvas = inspirecv::Image::Create(detector.GetInputSize(), detector.GetInputSize(), 3);
                canvas.Fill(inspirecv::Rect2i::Create(0, 0, canvas.Width(), canvas.Height()), {0, 0, 0});
                for (const auto& task : tasks) {
                    if (task.canvas_index != canvas_index) {
                        continue;
                    }
                    auto tile = extract_image(task.source_rect, task.canvas_rect.GetWidth(), task.canvas_rect.GetHeight());
                    if (!mask_rects.empty()) {
                        MaskTrackingRegions(tile, task.source_rect, mask_rects);
                    }
                    for (int32_t row = 0; row < task.canvas_rect.GetHeight(); ++row) {
                        auto* destination = (uint8_t*)canvas.Data() +
                                            (static_cast<size_t>(task.canvas_rect.GetY() + row) * canvas.Width() + task.canvas_rect.GetX()) *
                                              canvas.Channels();
                        const auto* source = tile.Data() + static_cast<size_t>(row) * tile.Width() * tile.Channels();
                        std::memcpy(destination, source, static_cast<size_t>(tile.Width()) * tile.Channels());
                    }
                }
                canvas_images.emplace(canvas_index, std::move(canvas));
            }

            std::vector<size_t> tile_task_indices;
            tile_task_indices.reserve(tasks.size());
            for (size_t index = 0; index < tasks.size(); ++index) {
                const auto& task = tasks[index];
                if (task.canvas_index < 0 && (!task.coarse || coarse_due)) {
                    tile_task_indices.push_back(index);
                }
            }

            const size_t canvas_job_count = canvas_order.size();
            const size_t job_count = canvas_job_count + tile_task_indices.size();
            std::vector<FaceLocList> job_faces(job_count);
            TaskThreadPool::Instance()->ParallelFor(job_count, effective_workers, [&](size_t job_index) {
                if (job_index < canvas_job_count) {
                    const int32_t canvas_index = canvas_order[job_index];
                    auto& worker_detector = ThreadLocalDetectorCache::Acquire(*parallel_spec);
                    job_faces[job_index] = worker_detector(canvas_images.at(canvas_index));
                    return;
                }
                const size_t tile_job_index = job_index - canvas_job_count;
                const size_t task_index = tile_task_indices[tile_job_index];
                const auto& task = tasks[task_index];
                auto tile = extract_image(task.source_rect, task.source_rect.GetWidth(), task.source_rect.GetHeight());
                if (!mask_rects.empty()) {
                    MaskTrackingRegions(tile, task.source_rect, mask_rects);
                }
                auto& worker_detector = ThreadLocalDetectorCache::Acquire(*parallel_spec);
                job_faces[job_index] = worker_detector(tile);
            }, parallel_affinity_offset_);

            for (size_t job_index = 0; job_index < canvas_job_count; ++job_index) {
                const int32_t canvas_index = canvas_order[job_index];
                for (const auto& face : job_faces[job_index]) {
                    for (const auto& task : tasks) {
                        if (task.canvas_index == canvas_index) {
                            append_face(face, task, true);
                        }
                    }
                }
            }
            for (size_t tile_job_index = 0; tile_job_index < tile_task_indices.size(); ++tile_job_index) {
                const size_t job_index = canvas_job_count + tile_job_index;
                const auto& task = tasks[tile_task_indices[tile_job_index]];
                for (const auto& face : job_faces[job_index]) {
                    append_face(face, task, false);
                }
            }
        } catch (...) {
            INSPIRE_LOGE("Parallel tiled detection failed; falling back to the primary detector");
            run_serial_detection();
        }
    }
    MergeNms(merged, 0.4f);
    UpdateScaleStates(merged, fixed_tasks);
    if (config_.enable_frame_diff && full_coverage) {
        has_full_detection_ = true;
        last_full_detection_ = std::chrono::steady_clock::now();
    }
    return merged;
}

}  // namespace inspire
