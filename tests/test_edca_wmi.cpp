#include "radio/edca_wmi.h"
#include "radio/cam_edca.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::cerr << "FAIL: " << what << std::endl; ++failures; }
}
std::uint32_t le32(const std::vector<std::uint8_t>& b, std::size_t off) {
    return b[off] | (b[off + 1] << 8) | (b[off + 2] << 16) | (std::uint32_t(b[off + 3]) << 24);
}
} // namespace

int main() {
    using namespace edca;

    // Layout of WMI_VDEV_SET_WMM_PARAMS as built by ath11k_wmi_send_wmm_update_cmd_tlv.
    auto t = ocb_defaults();
    t[std::size_t(Ac::vo)].txop = 47;
    const auto cmd = build_wmm_cmd(5, t);
    check(cmd.size() == wmi_cmd_bytes, "command is 124 bytes");
    check(le32(cmd, 0) == 0x00C70078, "command TLV header");
    check(le32(cmd, 4) == 5, "vdev id");
    const std::array<Params, 4> order{Params{6, 15, 1023, 0}, Params{9, 15, 1023, 0}, Params{3, 7, 15, 0}, Params{2, 3, 7, 47}};
    for (std::size_t i = 0; i < 4; ++i) {
        const std::size_t base = 8 + i * 28;
        check(le32(cmd, base) == 0x00C70018, "param TLV header");
        check(le32(cmd, base + 4) == order[i].cwmin, "cwmin field");
        check(le32(cmd, base + 8) == order[i].cwmax, "cwmax field");
        check(le32(cmd, base + 12) == order[i].aifsn, "aifs field");
        check(le32(cmd, base + 16) == order[i].txop, "txop field");
        check(le32(cmd, base + 20) == 0 && le32(cmd, base + 24) == 0, "acm/no_ack zero");
    }
    check(le32(cmd, 120) == 0, "wmm_param_type");

    // Testmode attributes: CMD=1 (u32 1), WMI_CMDID=3 (u32 0x500D), DATA=2 (124 bytes).
    const auto td = build_testdata(cmd);
    check(td.size() == 8 + 8 + 4 + 124, "testdata size");
    check(td[0] == 8 && td[2] == tm_attr_cmd && le32(td, 4) == tm_cmd_wmi, "CMD attribute");
    check(td[8] == 8 && td[10] == tm_attr_wmi_cmdid && le32(td, 12) == 0x500D, "WMI_CMDID attribute");
    check(td[16] == 128 && td[17] == 0 && td[18] == tm_attr_data, "DATA attribute header");
    check(std::equal(cmd.begin(), cmd.end(), td.begin() + 20), "DATA attribute payload");
    check((td[2] | (td[3] << 8)) < 0x8000, "no NLA_F_NESTED on inner attributes");

    // Validation.
    check(validate({6, 15, 1023, 0}).empty(), "default BE valid");
    check(!validate({0, 15, 1023, 0}).empty(), "AIFSN 0 rejected");
    check(!validate({16, 15, 1023, 0}).empty(), "AIFSN 16 rejected");
    check(!validate({6, 16, 1023, 0}).empty(), "CWmin not 2^n-1 rejected");
    check(!validate({6, 63, 31, 0}).empty(), "CWmin > CWmax rejected");
    check(!validate({6, 15, 65535, 0}).empty(), "CWmax above 32767 rejected");
    check(validate({2, 0, 32767, 65535}).empty(), "limits accepted");
    bool threw = false;
    auto bad = ocb_defaults();
    bad[0].cwmin = 10;
    try { build_wmm_cmd(0, bad); } catch (const std::invalid_argument&) { threw = true; }
    check(threw, "build refuses invalid params");

    // AC names.
    check(parse_ac("vi") == Ac::vi && !parse_ac("VI") && !parse_ac("x"), "AC parsing");

    // --cam-edca values: AC names and 802.1D priorities (IEEE 802.11 UP -> AC).
    check(parse_ac_or_priority("vo") == Ac::vo && parse_ac_or_priority("bk") == Ac::bk, "--cam-edca names");
    const std::array<Ac, 8> up{Ac::be, Ac::bk, Ac::bk, Ac::be, Ac::vi, Ac::vi, Ac::vo, Ac::vo};
    for (char c = '0'; c <= '7'; ++c)
        check(parse_ac_or_priority(std::string(1, c)) == up[std::size_t(c - '0')], "--cam-edca priority mapping");
    check(!parse_ac_or_priority("8") && !parse_ac_or_priority("") && !parse_ac_or_priority("33") &&
          !parse_ac_or_priority("VO"), "--cam-edca rejects invalid values");

    // CamEdca: only BE changes, it takes the standard row of the chosen class;
    // the other queues keep the driver defaults (including ocb_vo_* overrides).
    auto defaults = ocb_defaults();
    defaults[std::size_t(Ac::vo)] = {4, 7, 15, 0};
    const auto vo_table = CamEdca::table_for(Ac::vo, defaults);
    check(vo_table[std::size_t(Ac::be)] == (Params{2, 3, 7, 0}), "--cam-edca vo sets BE to 2/3/7");
    check(vo_table[std::size_t(Ac::vo)] == defaults[std::size_t(Ac::vo)] &&
          vo_table[std::size_t(Ac::vi)] == defaults[std::size_t(Ac::vi)] &&
          vo_table[std::size_t(Ac::bk)] == defaults[std::size_t(Ac::bk)], "--cam-edca leaves other queues");
    check(CamEdca::table_for(Ac::bk, ocb_defaults())[std::size_t(Ac::be)] == (Params{9, 15, 1023, 0}), "--cam-edca bk");
    check(CamEdca::table_for(Ac::vi, ocb_defaults())[std::size_t(Ac::be)] == (Params{3, 7, 15, 0}), "--cam-edca vi");
    check(CamEdca::table_for(Ac::be, ocb_defaults()) == ocb_defaults(), "--cam-edca be equals defaults");

    // State round trip and rejection of incomplete files.
    const auto text = serialize_state(3, t);
    const auto st = parse_state(text);
    check(st && st->vdev_id == 3 && st->table == t, "state round trip");
    check(!parse_state("vdev 0\nbe 6 15 1023 0\n"), "incomplete state rejected");
    check(!parse_state(""), "empty state rejected");
    check(!parse_state("be 6 15 1023 0\nbk 9 15 1023 0\nvi 3 7 15 0\nvo 2 3 7 0\n"), "state without vdev rejected");

    if (failures) return EXIT_FAILURE;
    std::cout << "test_edca_wmi: OK" << std::endl;
    return EXIT_SUCCESS;
}
