#include "mmsim/l3_synth.hpp"

namespace mmsim {

const char* to_string(CancelModel m) noexcept {
    switch (m) {
        case CancelModel::Uniform: return "uniform";
        case CancelModel::Back: return "back";
        case CancelModel::Front: return "front";
    }
    return "?";
}

bool parse_cancel_model(std::string_view s, CancelModel& out) noexcept {
    if (s == "uniform") out = CancelModel::Uniform;
    else if (s == "back") out = CancelModel::Back;
    else if (s == "front") out = CancelModel::Front;
    else return false;
    return true;
}

}  // namespace mmsim
