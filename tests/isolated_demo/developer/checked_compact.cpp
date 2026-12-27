#include "compact_admission.hpp"

using namespace pal::native_v1::model::compact;

int main() {
    Admission normal({4096}, {3500}, {2000}, true, false);
    if (normal.resident_source({2000}, {1800}).action != Action::prepare_pending)
        return 1;
    if (normal.pending({1900}, {1800}).action != Action::count_pending)
        return 2;
    if (normal.pending_count({1799}).action != Action::describe)
        return 3;
    if (normal.described().action != Action::submit || normal.submission_target().target != 1800)
        return 4;
    if (normal.submitted().action != Action::verify_successor)
        return 5;
    if (normal.successor({1800}, {1800}, true).action != Action::complete)
        return 6;

    Admission limited({4096}, {3500}, {2000}, false, false);
    if (limited.resident_source({2001}, {1800}).action != Action::refused ||
        limited.failed(false) != FailureDisposition::ordinary)
        return 7;
    Admission changed({4096}, {3500}, {0}, false, false);
    if (changed.resident_source({2100}, {1800}).action != Action::describe ||
        changed.described().action != Action::submit)
        return 8;
    if (changed.submitted().action != Action::verify_successor ||
        changed.successor({900}, {1800}, false).action != Action::refused)
        return 9;
    return 0;
}
