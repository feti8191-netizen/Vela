// Translation unit: static contract check (`vela check` warnings).
// The module body keeps internal linkage; only checkContracts is
// exported (declared in vela.hpp), so the body's entry point is
// renamed on the way in and forwarded to below.
#include "vela.hpp"
#define checkContracts checkContractsImpl
#include "contracts.hpp"
#undef checkContracts
namespace vela_contracts {
std::vector<std::pair<int, std::string>>
checkContracts(const std::vector<StmtPtr>& program) {
    return checkContractsImpl(program);
}
} // namespace vela_contracts
