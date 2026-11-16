#pragma once
#include "kalmanFilter.h"

using namespace std;

enum TrackState { New = 0, Tracked, Lost, Removed };

class STrack {
public:
    STrack(vector<float> tlwh_, float score);
    ~STrack();

    vector<float> static tlbr_to_tlwh(vector<float> &tlbr);
    void static multi_predict(vector<STrack *> &stracks, byte_kalman::KalmanFilter &kalman_filter);
    void static_tlwh();
    void static_tlbr();
    vector<float> tlwh_to_xyah(vector<float> tlwh_tmp);
    vector<float> to_xyah();
    void mark_lost();
    void mark_removed();
    int next_id();
    int end_frame();

    void activate(byte_kalman::KalmanFilter &kalman_filter, int frame_id);
    void re_activate(STrack &new_track, int frame_id, bool new_id = false);
    void update(STrack &new_track, int frame_id);

    /**
     * @brief Carries the 5 detector key points to this track.
     *
     * The points are given in the coordinate system of `src_box_tlwh` (the box of the detection they
     * were delivered with) and are re-mapped into the current box, so they stay glued to the track box
     * whatever Kalman filtering did to the box.
     */
    void set_lmk(const float *src_lmk, const float *src_box_tlwh);

public:
    bool is_activated;
    int track_id;
    int state;

    vector<float> _tlwh;
    vector<float> tlwh;
    vector<float> tlbr;
    int frame_id;
    int tracklet_len;
    int start_frame;

    KAL_MEAN mean;
    KAL_COVA covariance;
    float score;

    /// Whether lmk holds 5 valid key points.
    bool has_lmk = false;
    /// 5 key points (x0, y0, ..., x4, y4), expressed in the current tlwh box.
    float lmk[10] = {0};

private:
    byte_kalman::KalmanFilter kalman_filter;
};
