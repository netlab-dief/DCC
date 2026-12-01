// edca-set: change the EDCA parameters of an ath11k OCB vdev at runtime by
// sending WMI_VDEV_SET_WMM_PARAMS through the nl80211 testmode passthrough.
// See docs/edca-set.md for usage, limits and the test procedure.

#include "radio/edca_netlink.h"

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>

namespace {

const char* usage =
    "Usage:\n"
    "  edca-set <iface> --vdev <id> [--ac <be|bk|vi|vo> [--aifsn N] [--cwmin N] [--cwmax N] [--txop N]]...\n"
    "  edca-set <iface> --vdev <id> --reset\n"
    "  edca-set <iface> --show\n"
    "Options:\n"
    "  --vdev <id>        ath11k vdev id of the OCB interface (usually 0)\n"
    "  --ac <ac>          select the AC that the following --aifsn/--cwmin/--cwmax/--txop modify\n"
    "  --txop <n>         TXOP limit in units of 32 us (0 = one frame)\n"
    "  --reset            send the mac80211 OCB defaults (plus ath11k ocb_vo_* overrides)\n"
    "  --from-defaults    start from the defaults instead of the last state sent\n"
    "  --dry-run          print the WMI command, send nothing\n"
    "  --show             print the last state sent by edca-set for <iface>\n"
    "  --state-file <p>   state file (default /run/edca-set/<iface>.state)\n"
    "Unspecified ACs keep the values last sent by edca-set (or the defaults).\n";

[[noreturn]] void fail(const std::string& msg) {
    std::cerr << "edca-set: " << msg << std::endl;
    std::exit(1);
}

unsigned parse_uint(const std::string& opt, const char* text) {
    try {
        std::size_t used = 0;
        const unsigned long v = std::stoul(text, &used, 10);
        if (used != std::strlen(text) || v > 0xFFFFFFFFul) throw std::invalid_argument("range");
        return static_cast<unsigned>(v);
    } catch (const std::exception&) {
        fail(opt + ": invalid number '" + text + "'");
    }
}

std::string read_file(const std::string& path) {
    std::ifstream in(path);
    if (!in) return {};
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

void print_table(const edca::Table& t, std::ostream& out) {
    out << "  AC  AIFSN  CWmin  CWmax  TXOP\n";
    for (std::size_t i = 0; i < edca::ac_count; ++i)
        out << "  " << edca::ac_names[i] << std::setw(7) << t[i].aifsn << std::setw(7) << t[i].cwmin
            << std::setw(7) << t[i].cwmax << std::setw(6) << t[i].txop
            << (t[i].txop ? " (" + std::to_string(t[i].txop * 32) + " us)" : std::string()) << "\n";
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2 || std::string(argv[1]) == "-h" || std::string(argv[1]) == "--help") {
        std::cout << usage;
        return argc < 2 ? 1 : 0;
    }
    const std::string iface = argv[1];
    std::optional<std::uint32_t> vdev;
    bool reset = false, from_defaults = false, dry_run = false, show = false;
    std::string state_path = "/run/edca-set/" + iface + ".state";
    struct Change { edca::Ac ac; std::optional<unsigned> aifsn, cwmin, cwmax, txop; };
    std::vector<Change> changes;

    for (int i = 2; i < argc; ++i) {
        const std::string opt = argv[i];
        auto value = [&]() -> const char* {
            if (i + 1 >= argc) fail(opt + " needs a value");
            return argv[++i];
        };
        auto current = [&]() -> Change& {
            if (changes.empty()) fail(opt + " must follow --ac");
            return changes.back();
        };
        if (opt == "--vdev") vdev = parse_uint(opt, value());
        else if (opt == "--ac") {
            const std::string name = value();
            const auto ac = edca::parse_ac(name);
            if (!ac) fail("unknown AC '" + name + "' (be, bk, vi, vo)");
            changes.push_back({*ac, {}, {}, {}, {}});
        }
        else if (opt == "--aifsn") current().aifsn = parse_uint(opt, value());
        else if (opt == "--cwmin") current().cwmin = parse_uint(opt, value());
        else if (opt == "--cwmax") current().cwmax = parse_uint(opt, value());
        else if (opt == "--txop") current().txop = parse_uint(opt, value());
        else if (opt == "--reset") reset = true;
        else if (opt == "--from-defaults") from_defaults = true;
        else if (opt == "--dry-run") dry_run = true;
        else if (opt == "--show") show = true;
        else if (opt == "--state-file") state_path = value();
        else fail("unknown option " + opt + "\n" + usage);
    }

    const auto saved = edca::parse_state(read_file(state_path));
    if (show) {
        if (!saved) { std::cout << "No state recorded for " << iface << " (" << state_path << ")\n"; return 0; }
        std::cout << "Last values sent by edca-set to " << iface << ", vdev " << saved->vdev_id
                  << " (not a firmware readback; mac80211 restores its defaults on reconfiguration):\n";
        print_table(saved->table, std::cout);
        return 0;
    }
    if (!vdev) fail("--vdev is required (see docs/edca-set.md to find it)");
    if (reset && !changes.empty()) fail("--reset cannot be combined with --ac");
    if (!reset && changes.empty()) fail("nothing to do: give --ac ... or --reset");
    for (const auto& c : changes)
        if (!c.aifsn && !c.cwmin && !c.cwmax && !c.txop)
            fail(std::string("--ac ") + edca::ac_names[std::size_t(c.ac)] + " without any value");

    edca::Table table = edca::driver_defaults();
    if (!reset && !from_defaults && saved) {
        if (saved->vdev_id == *vdev) table = saved->table;
        else std::cerr << "edca-set: state file is for vdev " << saved->vdev_id << ", starting from defaults\n";
    }
    for (const auto& c : changes) {
        auto& p = table[std::size_t(c.ac)];
        if (c.aifsn) p.aifsn = *c.aifsn;
        if (c.cwmin) p.cwmin = *c.cwmin;
        if (c.cwmax) p.cwmax = *c.cwmax;
        if (c.txop) p.txop = *c.txop;
    }
    for (std::size_t i = 0; i < edca::ac_count; ++i) {
        const auto err = edca::validate(table[i]);
        if (!err.empty()) fail(std::string(edca::ac_names[i]) + ": " + err);
        if (table[i].aifsn < 2) std::cerr << "edca-set: warning: " << edca::ac_names[i] << " AIFSN < 2 is only allowed for APs in 802.11\n";
        if (table[i].cwmin > 1023 || table[i].cwmax > 1023)
            std::cerr << "edca-set: warning: " << edca::ac_names[i] << " CW above 1023: the ath11k firmware was measured to cap it at 1023\n";
    }

    const auto wmi = edca::build_wmm_cmd(*vdev, table);
    std::cout << (dry_run ? "Would send" : "Sending") << " WMI_VDEV_SET_WMM_PARAMS to " << iface << ", vdev " << *vdev << ":\n";
    print_table(table, std::cout);
    if (dry_run) {
        std::cout << "WMI payload (" << wmi.size() << " bytes):";
        for (std::size_t i = 0; i < wmi.size(); ++i)
            std::cout << (i % 16 ? " " : "\n  ") << std::hex << std::setw(2) << std::setfill('0') << unsigned(wmi[i]);
        std::cout << std::dec << std::endl;
        return 0;
    }

    try { edca::require_ath11k(iface); } catch (const std::exception& e) { fail(e.what()); }
    const int err = edca::send_wmm_params(iface, *vdev, table);
    if (err) fail("driver refused the command: " + edca::explain_error(err));

    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(state_path).parent_path(), ec);
    std::ofstream(state_path) << edca::serialize_state(*vdev, table);
    std::cout << "Accepted by the driver (queued to firmware; the firmware does not confirm the values).\n";
    return 0;
}
