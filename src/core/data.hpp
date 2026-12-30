// Where Everlit keeps its shaders and weights, and what is there.
#pragma once
#include <cstdlib>
#include <filesystem>
#include <string>

namespace nrv {

// Under its first name where its installer hasn't moved them yet
inline std::string everlit_data() {
    const char* home = std::getenv("HOME");
    const std::string share = std::string(home ? home : "") + "/.local/share/";
    std::error_code ec;
    return share + (!std::filesystem::exists(share + "everlit", ec) && std::filesystem::exists(share + "amdnr", ec) ? "amdnr" : "everlit");
}

// Whether the Full network is installed; the same files as Everlit's own app asks for
inline bool full_here() {
    std::error_code ec;
    const std::string d = everlit_data(), n = "CC_SILVER_AARDWOLD_OPTIMIZED";
    for (const auto& p : {d + "/weights/310.9.16/" + n + ".bin", d + "/weights/310.9.16/" + n + "_INT4.bin", d + "/root/dlssnr-amd/" + n, d + "/root/dlssnr-amd/" + n + "-ultra"})
        if (!std::filesystem::exists(p, ec)) return false;
    return true;
}

}  // namespace nrv
