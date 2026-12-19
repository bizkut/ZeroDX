#pragma once
#include "core/types.hpp"
#include <algorithm>

namespace zdx::multi_detail {
inline double deadline_load(double work, double budget) {
    // A very short partial first interval still has fixed setup cost.
    return work/std::max(budget,0.05);
}
inline bool covers_channel(int rate,int center,int dial) {
    // USB 100..3100 Hz with 300 Hz margins. Double both sides for odd rates.
    return 2LL*center-rate<=2LL*dial-400 && 2LL*center+rate>=2LL*dial+6800;
}
inline bool slot_aligned(int64_t start,Mode mode) {
    const int length=slot_samples(mode);
    return length>0 && start>=0 && start%length==0;
}
inline bool slot_contiguous(int64_t previous,int64_t next,Mode mode) {
    return next-previous==slot_samples(mode);
}
inline bool sample_count_ok(int64_t iq,int rate,int64_t pcm) {
    // Only round a fractional output sample. Exact durations must stay exact.
    const auto error=__int128(iq)*sample_rate-__int128(pcm)*rate;
    return -rate<error && error<rate;
}
}
