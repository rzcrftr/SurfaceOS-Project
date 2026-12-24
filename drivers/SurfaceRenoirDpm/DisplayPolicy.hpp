#pragma once
// Order reflects the native table layout, not a sorting of memory clocks.
// A table population alone cannot qualify an active display transaction.
namespace RenoirDisplay {
using U=unsigned;
enum Stage : U { Tables, Firmware, DcfFloor, FabricFloor, DeepDcf, DalWatermarks, Count };
struct Result { U calls, failures, request, status, sequence; };
struct State {
    U version=1, routes=0, sequence=0, lost=0;
    Result result[Count]{};
    U ranges[22]{}; // 2 groups of count + four ten-byte native records
    U paired=0, accepted=0;
    bool confirmed() const {
        const auto &table=result[Tables], &upload=result[Firmware], &dal=result[DalWatermarks];
        return routes==1 && !lost && paired==1 && table.status==1 && upload.status==1 && dal.status==1 &&
            table.sequence<upload.sequence && upload.sequence<dal.sequence &&
            ranges[0] && ranges[0]<=4 && ranges[11] && ranges[11]<=4;
    }
};
static_assert(sizeof(State)==232);
}
