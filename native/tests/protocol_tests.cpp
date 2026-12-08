#include "test_runner.h"

#include "protocols/controller_provider.h"
#include "protocols/devices_embedded.h"
#include "protocols/flydigi_provider.h"
#include "protocols/hid_transport.h"
#include "protocols/protocol_registry.h"
#include "storage/json_mini.h"

#include <algorithm>
#include <array>
#include <deque>
#include <numeric>
#include <stdexcept>

namespace {
using namespace pr;

const Catalog catalog = Catalog::load();

HidDescriptor descriptor(uint16_t vid, uint16_t pid, uint16_t page = 0xff02, uint16_t usage = 2) {
    return {L"test", "test-device", "test-group", "Test Peripheral",
            vid, pid, page, usage, 65, 65, 91, PR_TRANSPORT_USB_24G};
}

const CatalogRule& rule(const HidDescriptor& d, std::string_view protocol) {
    if (const auto* matched = catalog.find(d, protocol)) return *matched;
    throw std::runtime_error("Missing catalog rule: " + std::string(protocol));
}

Report bytes(std::initializer_list<uint8_t> data) { return data; }

Report realtek_status(uint16_t vendor, uint16_t model, uint8_t flags, uint8_t level, uint8_t charge,
                       uint8_t id = 0x11) {
    Report r{id, 0xf9, static_cast<uint8_t>(vendor), static_cast<uint8_t>(vendor >> 8),
             static_cast<uint8_t>(model), static_cast<uint8_t>(model >> 8), 0, 0, 0, 0, flags, level, charge};
    for (auto i = r.begin() + 2; i != r.end(); ++i) *i ^= 0xff;
    return r;
}

Report compx_power(uint8_t level, uint8_t charge) {
    Report r{8, 4, 0, 0, 0, 2, level, charge, 0x0f, 0xad, 0, 0, 0, 0, 0, 0, 0};
    r.back() = static_cast<uint8_t>(0x55 - std::accumulate(r.begin(), r.end(), 0));
    return r;
}

Report razer_status(uint8_t command, uint8_t value, uint8_t state = 2) {
    auto r = wire::razer_request(0x1f, command);
    r[1] = state;
    r[10] = value;
    r[89] ^= value;
    return r;
}

HidDescriptor v9_receiver() {
    auto d = descriptor(0x3837, 0x600a, 0xff00, 1);
    d.path = L"test&mi_00&col02";
    d.input_length = d.output_length = 64;
    return d;
}

HidDescriptor sonix_receiver() {
    auto d = descriptor(0x05ac, 0x024f, 0xff60, 0x61);
    d.path = L"test&mi_03";
    d.name = "VK 75 Wireless Receiver";
    d.input_length = d.output_length = 33;
    return d;
}

HidDescriptor g87_receiver() {
    auto d = descriptor(0x41e4, 0x2001, 0xff04, 2);
    d.input_length = d.output_length = 0;
    d.feature_length = 8;
    return d;
}

void legacy_oem_parsing(Tests& t) {
    const auto wired = descriptor(0x5253, 0x00a1, 0xff01, 1);
    const auto receiver = descriptor(0x5253, 0x1020, 0xff01, 2);
    CatalogHidAdapter mouse(catalog, realtek_mouse);
    t.check(mouse.matches(wired) && mouse.matches(receiver), "Realtek wired and receiver collections");
    auto bad = wired;
    bad.usage = 2;
    t.check(!mouse.matches(bad), "Realtek rejects incorrect direct usage");
    bad = wired; bad.usage_page = 0xff0b;
    t.check(!mouse.matches(bad), "Realtek rejects unrelated collection");
    t.check(!mouse.matches(descriptor(0x3837, 0x418c, 0xff01, 1)), "Unknown Realtek products stay unprobed");
    const auto& direct = rule(wired, "realtek");
    const auto& wireless = rule(receiver, "realtek");
    auto r = wire::realtek(realtek_status(0x5253, 0xa1, 0, 82, 1), wired, direct);
    t.check(r && r->battery == 82 && r->vendor_display == 80 && r->charging && r->transport == PR_TRANSPORT_USB_WIRED,
            "MCHOSE exact and vendor-binned wired reading");
    t.check(!wire::realtek(realtek_status(0x5253, 0xa1, 0, 82, 1), receiver, wireless), "Realtek receiver requires link");
    r = wire::realtek(realtek_status(0x5253, 0xa1, 8, 82, 0), receiver, wireless);
    t.check(r && r->battery == 82 && !r->charging && r->transport == PR_TRANSPORT_USB_24G, "Realtek live receiver");
    t.check(!wire::realtek(realtek_status(0x5253, 0x31, 0, 82, 1), wired, direct), "Realtek checks USB model");
    t.check(!wire::realtek(realtek_status(0x9999, 0xa1, 0, 82, 1), wired, direct), "Realtek checks decoded vendor");
    t.check(!wire::realtek(realtek_status(0x5253, 0, 8, 82, 0), receiver, wireless), "Realtek rejects uninitialized model");
    auto long_reply = realtek_status(0x5253, 0xa1, 0, 82, 1, 0x12);
    t.check(wire::realtek(long_reply, wired, direct, 0x12).has_value(), "MCHOSE long feature response");
    t.check(!wire::realtek(long_reply, wired, direct), "Realtek rejects a different report ID");
    for (const auto& [vid, pid] : {std::pair{0x5253, 0x31}, {0x5253, 0xb0}, {0x3837, 0x4018}, {0x3837, 0x4021}}) {
        const auto d = descriptor(vid, pid, 0xff01, 1);
        t.check(mouse.matches(d), "MCHOSE legacy wired identity matches");
        r = wire::realtek(realtek_status(vid, pid, 0, 91, 1), d, rule(d, "realtek"));
        t.check(r && r->battery == 91 && r->charging && r->transport == PR_TRANSPORT_USB_WIRED,
                "MCHOSE cable accepts its own decoded model");
    }
    for (unsigned level = 0; level <= 255; ++level) {
        r = wire::realtek(realtek_status(0x5253, 0xa1, 0, static_cast<uint8_t>(level), 0), wired, direct);
        if (level <= 100) {
            int expected_bin = 10;
            for (unsigned threshold = 15; threshold <= level; threshold += 10) expected_bin += 10;
            t.check(r && r->battery == static_cast<int>(level) && r->vendor_display == expected_bin,
                    "M HUB display-bin boundary for each valid raw percentage");
        } else t.check(!r, "Realtek rejects an out-of-domain level byte");
    }

    const auto compx_d = descriptor(0x3554, 0xf58a);
    const auto& c = rule(compx_d, "compx");
    auto report = compx_power(80, 0);
    r = wire::compx(report, compx_d, c);
    t.check(r && r->battery == 80 && report.back() == 0x3b, "CompX recorded 80% frame");
    for (size_t i = 0; i < report.size(); ++i) {
        auto broken = report;
        broken[i] ^= 1;
        t.check(!wire::compx(broken, compx_d, c), "CompX checks every byte in the 17-byte checksum");
    }
    t.check(!wire::compx(compx_power(101, 0), compx_d, c), "CompX rejects invalid percentage with a valid checksum");
    const auto pulsar = descriptor(0x3710, 0x3414);
    const auto pulsar_frame = bytes({8, 4, 0, 0, 0, 2, 25, 1, 0x0e, 0x52, 0, 0, 0, 0, 0, 0, 0xcd});
    r = wire::compx(pulsar_frame, pulsar, rule(pulsar, "compx"));
    t.check(CatalogHidAdapter(catalog, compx_mouse).matches(pulsar) && r && r->transport == PR_TRANSPORT_USB_WIRED &&
            r->battery == 25 && r->charging, "Pulsar recorded CompX cable report");
    const auto vxe_cable = descriptor(0x3554, 0xf58c);
    const auto cable = wire::compx(pulsar_frame, vxe_cable, rule(vxe_cable, "compx"));
    const auto radio = wire::compx(pulsar_frame, compx_d, c);
    t.check(cable && radio && cable->transport == PR_TRANSPORT_USB_WIRED &&
            radio->transport == PR_TRANSPORT_USB_24G, "VXE cable and receiver transport differ");

    const auto sino = descriptor(0x373e, 0x001e, 0xff00, 1);
    const auto& s = rule(sino, "sinowealth");
    auto sino_frame = bytes({0, 0xa1, 0, 2, 2, 0, 0x83, 1, 75});
    r = wire::sinowealth(sino_frame, sino, s);
    t.check(r && r->battery == 75 && r->charging, "Sinowealth 0xA1/0x83 marker sequence");
    sino_frame[1] = 0;
    t.check(!wire::sinowealth(sino_frame, sino, s), "Sinowealth rejects sleeping marker");
    sino_frame[1] = 0xa1; sino_frame.back() = 101;
    t.check(!wire::sinowealth(sino_frame, sino, s), "Sinowealth rejects invalid percent");

    auto nordic_d = descriptor(0x373b, 0x1216, 0xff05, 1);
    const auto& nk = rule(nordic_d, "nordic");
    const CatalogHidAdapter nordic_adapter(catalog, nordic_mouse);
    t.check(nordic_adapter.matches(nordic_d), "ATK Nordic matches only the command collection");
    bad = nordic_d; bad.product = 0x1217;
    t.check(!nordic_adapter.matches(bad), "ATK Nordic rejects adjacent PID");
    bad = nordic_d; bad.usage_page = 0xffb3;
    t.check(!nordic_adapter.matches(bad), "ATK Nordic rejects a neighboring HID page");
    bad = nordic_d; bad.output_length = 63;
    t.check(!nordic_adapter.matches(bad), "ATK Nordic requires 64 byte output");
    r = wire::nordic(bytes({8, 0x72, 0, 5, 0, 7, 1, 52, 0x51, 0x0f}), nordic_d, nk);
    t.check(r && r->battery == 52 && r->transport == PR_TRANSPORT_USB_24G, "ATK Nordic battery and voltage response");
    for (const auto& invalid : {bytes({8, 0x72, 0, 5, 0, 7, 1, 0, 0, 0}),
                                bytes({8, 0x73, 0, 5, 0, 7, 1, 52, 1, 0}),
                                bytes({8, 0x72, 0, 5, 0, 8, 1, 52, 1, 0}),
                                bytes({8, 0x72, 0, 5, 0, 7, 1, 101, 1, 0}), bytes({8, 0x72, 0, 5})})
        t.check(!wire::nordic(invalid, nordic_d, nk), "ATK Nordic rejects malformed or offline response");

    auto nzxt_d = descriptor(0x1e71, 0x2129, 0xffca, 1);
    const auto nzxt_cable = nzxt_d;
    nzxt_d.product = 0x2101;
    CatalogHidAdapter nzxt(catalog, nzxt_mouse);
    t.check(nzxt.matches(nzxt_cable) && nzxt.matches(nzxt_d), "NZXT cable and receiver interfaces");
    t.check(!nzxt.matches(descriptor(0x1e71, 0x2131, 0xffca, 1)), "NZXT excludes adjacent product");
    Report frame(64);
    frame[0] = 0x4e; frame[1] = 2; frame[2] = 0x97; frame[17] = 84; frame[22] = 1;
    r = wire::nzxt(frame, nzxt_cable, rule(nzxt_cable, "nzxt"));
    t.check(r && r->battery == 84 && r->charging && r->transport == PR_TRANSPORT_USB_WIRED, "NZXT cable telemetry");
    frame[17] = 77; frame[22] = 0;
    r = wire::nzxt(frame, nzxt_d, rule(nzxt_d, "nzxt"));
    t.check(r && r->battery == 77 && !r->charging && r->transport == PR_TRANSPORT_USB_24G, "NZXT radio telemetry");
    frame[18] = 1;
    t.check(!wire::nzxt(frame, nzxt_d, rule(nzxt_d, "nzxt")), "NZXT bounds the entire 16-bit field");
    t.check(!wire::nzxt(bytes({0x4e, 0xe5, 0}), nzxt_d, rule(nzxt_d, "nzxt")), "NZXT rejects another telemetry frame");

    auto telink = descriptor(0x248a, 0xff30, 0x008c, 1);
    telink.path = L"test&mi_01";
    const auto& tk = rule(telink, "telink");
    auto identity = bytes({0x51, 6, 1, 0, 0x8a, 0x24, 0x12, 0xff, 0, 0, 0, 52});
    r = wire::telink(identity, telink, tk);
    t.check(r && r->battery == 52 && r->transport == PR_TRANSPORT_USB_24G, "Telink identity battery parser");
    for (const auto i : {0, 1, 2, 4, 5, 6, 7}) {
        auto invalid = identity; invalid[i] ^= 1;
        t.check(!wire::telink(invalid, telink, tk), "Telink requires the correct report, opcode, link and identity");
    }
    identity.back() = 101;
    t.check(!wire::telink(identity, telink, tk), "Telink bounds packet percentage");
}


void keyboard_and_headset_frames(Tests& t) {
    const auto v9 = v9_receiver();
    const auto& v = rule(v9, "mchose-headset");
    CatalogHidAdapter adapter(catalog, mchose_headset);
    t.check(adapter.matches(v9), "V9 receiver matches");
    auto bad = v9; bad.path = L"test&MI_00"; bad.name = "USB Gaming Headset";
    t.check(adapter.matches(bad), "V9 accepts uppercase interface token and generic product text");
    for (uint16_t pid : {0x4018, 0x6008, 0x6009, 0x600d}) {
        bad = v9; bad.product = pid;
        t.check(!adapter.matches(bad), "V9 excludes adjacent product or RGB controller");
    }
    bad = v9; bad.vendor = 0x1234;
    t.check(!adapter.matches(bad), "V9 requires the registered vendor");
    for (const auto path : {L"test&mi_01", L"test"}) {
        bad = v9; bad.path = path;
        t.check(!adapter.matches(bad), "V9 excludes any path without interface zero");
    }
    bad = v9; bad.usage_page = 1;
    t.check(!adapter.matches(bad), "V9 excludes generic input collection");
    const auto valid = bytes({0x55, 0x65, 76, 2});
    auto reading = wire::mchose_v9(valid, v9, v);
    t.check(reading && reading->battery == 76 && reading->connected && !reading->charging &&
            reading->transport == PR_TRANSPORT_USB_24G, "V9 live discharging report");
    t.check(reading && reading->id == v9.id && reading->vendor_display == -1, "V9 identity and exact percentage");
    reading = wire::mchose_v9(bytes({0x55, 0x65, 76, 3}), v9, v);
    t.check(reading && reading->charging, "V9 charging report");
    reading = wire::mchose_v9(bytes({0x55, 0x65, 99, 4}), v9, v);
    t.check(reading && reading->battery == 99 && !reading->charging, "V9 full status preserves reported level");
    for (uint8_t level : {0, 1, 99, 100}) {
        reading = wire::mchose_v9(bytes({0x55, 0x65, level, 2}), v9, v);
        t.check(reading && reading->battery == level, "V9 percentage boundaries");
    }
    for (uint8_t state : {0, 1, 5, 0x1a, 255})
        t.check(!wire::mchose_v9(bytes({0x55, 0x65, 76, state}), v9, v), "V9 rejects offline and unknown states");
    for (const auto& r : {Report(64), Report(65), Report{}, bytes({0x55, 0x11, 76, 2}),
                          bytes({0xaa, 0x65, 76, 2}), bytes({0x55, 0x65, 76}), bytes({0x55, 0x65, 101, 2})})
        t.check(!wire::mchose_v9(r, v9, v), "V9 rejects unrelated, truncated, oversized or unavailable report");
    auto padded = valid;
    padded.resize(64);
    t.check(wire::mchose_v9(padded, v9, v).has_value(), "V9 accepts Windows report padding");
    bad = v9; bad.product = 0x6008;
    t.check(!wire::mchose_v9(padded, bad, v), "V9 parser rejects the paired RGB controller");
    for (const auto& [input, output] : {std::pair{3, 64}, {64, 65}}) {
        bad = v9; bad.input_length = input; bad.output_length = output;
        t.check(!wire::mchose_v9(valid, bad, v), "V9 rejects mismatched HID report sizes");
        const auto result = adapter.read(bad, std::span(&bad, 1), {}, nullptr);
        t.check(result.size() == 1 && result[0].device.battery == -1 && !result[0].device.connected &&
                std::string_view(result[0].device.note).find("Unsupported HID report format") != std::string_view::npos,
                "V9 explains unsupported layouts without opening a HID session");
    }

    const auto g87 = g87_receiver();
    CatalogHidAdapter g(catalog, mchose_keyboard);
    t.check(g.matches(g87), "G87 exact feature interface");
    bad = g87; bad.product = 0x2002;
    t.check(!g.matches(bad), "G87 requires the registered PID");
    bad = g87; bad.feature_length = 7;
    t.check(!g.matches(bad), "G87 requires eight-byte feature report");
    bad = g87; bad.input_length = 8;
    t.check(!g.matches(bad), "G87 must be a feature-only collection");
    bad = g87; bad.usage_page = 0xff02;
    t.check(!g.matches(bad), "G87 requires the designated vendor page");
    const auto& gr = rule(g87, "mchose-keyboard");
    reading = wire::mchose_g87(bytes({6, 0, 2, 100, 100, 100, 0x95, 0x58}), g87, gr);
    t.check(reading && reading->connected && reading->battery == 100 && !reading->charging &&
            reading->transport == PR_TRANSPORT_USB_24G, "G87 captured battery report");
    for (const auto& r : {bytes({6, 0, 0, 0}), bytes({6, 0, 2, 101}), bytes({7, 0, 2, 64}), bytes({6, 0, 2})})
        t.check(!wire::mchose_g87(r, g87, gr), "G87 rejects offline, invalid, unrelated or truncated report");

    const auto sonix = sonix_receiver();
    CatalogHidAdapter sn(catalog, sonix_keyboard);
    t.check(sn.matches(sonix), "VK75 exact wireless command interface");
    bad = sonix; bad.name = "Apple Keyboard";
    t.check(!sn.matches(bad), "Shared Apple VID/PID requires explicit Valkyrie product");
    bad = sonix; bad.path = L"test&mi_00";
    t.check(!sn.matches(bad), "SONiX skips primary keyboard input");
    bad = sonix; bad.path = L"test&mi_02"; bad.name = "Valkyrie 75"; bad.usage_page = 0xff13;
    const auto wired = sn.read(bad, std::span(&bad, 1), {}, nullptr);
    t.check(wired.size() == 1 && wired[0].device.connected && wired[0].device.battery == -1 &&
            wired[0].device.transport == PR_TRANSPORT_USB_WIRED, "Wired VK75 identification issues no command");
    Report sonix_frame(33);
    sonix_frame[1] = 0x20; sonix_frame[2] = 1; sonix_frame[4] = 78;
    t.check(wire::sonix(sonix_frame) == 78, "SONiX battery response");
    sonix_frame[4] = 0;
    t.check(!wire::sonix(sonix_frame), "SONiX zero means unavailable");
    sonix_frame[4] = 101;
    t.check(!wire::sonix(sonix_frame), "SONiX rejects invalid percentage");
    sonix_frame[4] = 78; sonix_frame[2] = 2;
    t.check(!wire::sonix(sonix_frame), "SONiX verifies command echo");
    t.check(!wire::sonix(bytes({0, 0x20, 1, 0, 78})), "SONiX rejects a truncated frame");

    auto atk = descriptor(0x320f, 0x5055, 0xff1c, 0x92); atk.name = "ATK V75X";
    const auto& a = rule(atk, "atk-keyboard");
    const CatalogHidAdapter at(catalog, atk_keyboard);
    t.check(at.matches(atk), "ATK V75X command collection matches");
    bad = atk; bad.name = "Other Evision keyboard";
    t.check(!at.matches(bad), "ATK excludes shared VID/PID with a different model");
    bad = atk; bad.product = 0x5088;
    t.check(!at.matches(bad), "ATK wired adapter excludes wireless PID");
    auto frame = bytes({4, 10, 1, 0x1a, 0, 0, 0, 0, 91, 1});
    reading = wire::atk(frame, atk, a, 0x010a);
    t.check(reading && reading->battery == 91 && reading->charging && reading->transport == PR_TRANSPORT_USB_WIRED,
            "ATK V75X charge and level");
    t.check(!wire::atk(frame, atk, a, 0x010b), "ATK rejects a stale sequence number");
    frame[9] = 3;
    t.check(!wire::atk(frame, atk, a, 0x010a), "ATK rejects unknown charge flags");

    const auto steel = descriptor(0x1038, 0x22a1, 0xffc0, 1);
    const auto& st = rule(steel, "steelseries");
    reading = wire::steelseries(bytes({0xb0, 3, 80, 3}), steel, st);
    t.check(reading && reading->battery == 80 && !reading->charging, "SteelSeries Nova 7 live response");
    t.check(!wire::steelseries(bytes({0xb0, 2, 80, 0}), steel, st), "SteelSeries rejects offline receiver cache");
    t.check(!wire::steelseries(bytes({1, 0, 99, 2}), steel, st), "SteelSeries ignores unrelated status reports");
    auto variant = st; variant.parameter = 1;
    reading = wire::steelseries(bytes({0, 0xb0, 3, 2, 2}), steel, variant);
    t.check(reading && reading->gauge == 50 && reading->battery == -1 && reading->charging, "SteelSeries discrete level tier");
    variant.parameter = 2;
    reading = wire::steelseries(bytes({0xb0, 3, 0, 75, 1}), steel, variant);
    t.check(reading && reading->battery == 75 && reading->charging, "SteelSeries Nova 5 layout");
    variant.parameter = 3;
    t.check(!wire::steelseries(bytes({0xb0, 1, 4, 0}), steel, variant), "SteelSeries Arctis 7+ offline layout");
    variant.parameter = 4;
    reading = wire::steelseries(bytes({0xb0, 0, 0, 3, 3, 66, 55}), steel, variant);
    t.check(reading && reading->battery == 55, "SteelSeries GameBuds picks the lower live earbud");
    t.check(!wire::steelseries(bytes({0xb0, 0, 0, 0, 0, 66, 55}), steel, variant), "GameBuds in their case are unavailable");

    t.check(wire::hyperx(bytes({0x66, 0x89, 0x0e, 0xd7, 48})) == 48, "HyperX captured battery frame");
    t.check(wire::hyperx(bytes({0x66, 0x0d, 0x0e, 0xd7, 48})) == 48, "HyperX alternate report command");
    t.check(!wire::hyperx(bytes({0x66, 0x89, 0, 0, 0})), "HyperX rejects uninitialized receiver");
    t.check(!wire::hyperx(bytes({0x66, 0x89, 0x0e, 0xd7, 101})), "HyperX rejects invalid level");
    t.check(wire::corsair(bytes({1, 2, 0, 0x26, 2})) == 550, "Corsair recorded Slipstream 55% frame");
    t.check(!wire::corsair(bytes({1, 2, 5, 0x26, 2})), "Corsair failed command is rejected");
}


void brand_frames(Tests& t) {
    const auto asus_d = descriptor(0x0b05, 0x1a72);
    const auto& a = rule(asus_d, "asus");
    auto asus_frame = bytes({0, 0x12, 7, 0, 0, 67, 0, 0, 0, 0, 1});
    auto r = wire::asus(asus_frame, asus_d, a);
    t.check(r && r->battery == 67 && r->charging, "ASUS normalizes Windows report ID");
    asus_frame[5] = 101;
    t.check(!wire::asus(asus_frame, asus_d, a), "ASUS rejects percentages above 100");
    auto coarse = a; coarse.scale = 25;
    asus_frame[5] = 3;
    r = wire::asus(asus_frame, asus_d, coarse);
    t.check(r && r->battery == -1 && r->gauge == 75, "ASUS coarse level stays separate from exact percentage");

    const auto razer_d = descriptor(0x1532, 0x00e5);
    const auto& rr = rule(razer_d, "razer");
    const auto request = wire::razer_request(0x1f, 0x80);
    t.check(request.size() == 91 && request[2] == 0x1f && request[89] == 0x85,
            "Razer request length, transaction and checksum");
    auto reply = razer_status(0x80, 128);
    t.check(wire::razer_reply(reply, 0x80) == 128, "Razer battery response");
    t.check(!wire::razer_reply(reply, 0x84), "Razer rejects a different command");
    reply[89] ^= 1;
    t.check(!wire::razer_reply(reply, 0x80), "Razer rejects checksum mismatch");
    t.check(rr.parameter == 0x1f && rr.transport == PR_TRANSPORT_USB_WIRED &&
            catalog.find(0x1532, 0x00e6, "razer") && !catalog.find(0x1532, 0x00ff, "razer"),
            "Razer catalog preserves direct Viper transaction and exact matching");

    const auto logi = descriptor(0x046d, 0xc52b, 0xff00, 2);
    const auto& lr = rule(logi, "logitech");
    r = wire::hidpp(0x1000, bytes({63, 0, 0}), logi, lr, 1);
    t.check(r && r->battery == 63, "HID++ Battery Status exact level");
    r = wire::hidpp(0x1004, bytes({0, 4, 1}), logi, lr, 1);
    t.check(r && r->battery == -1 && r->gauge == 50 && r->charging &&
            std::string_view(r->level_description) == "Medium", "HID++ Unified Battery tiers");
    t.check(!wire::hidpp(0x1001, bytes({255, 255, 0}), logi, lr, 1), "HID++ rejects filler voltage");
    t.check(!wire::hidpp(0x1f20, bytes({0x0f, 0, 0}), logi, lr, 1), "HID++ ADC rejects disconnected headset");
    r = wire::hidpp(0x1f20, bytes({0x0f, 0, 3}), logi, lr, 1);
    t.check(r && r->gauge >= 0 && r->battery == -1 && r->is_estimated && r->charging, "HID++ ADC estimate");
    auto gpw = descriptor(0x046d, 0xc088, 0xff43, 0x0202);
    auto& gp = rule(gpw, "logitech");
    t.check(CatalogHidAdapter(catalog, logitech).matches(gpw) && wire::logitech_slots(gpw, gp) == bytes({255}),
            "Gaming cable uses its direct HID++ slot");
    r = wire::hidpp(0x1001, bytes({0x0f, 0x13, 0x80}), gpw, gp, 255);
    t.check(r && r->battery == -1 && r->gauge >= 0 && r->is_estimated &&
            r->transport == PR_TRANSPORT_USB_WIRED && r->charging &&
            std::string_view(r->name) == "Logitech G PRO Wireless", "GPW wired voltage-to-battery estimate");
    for (auto pid : {0xc094, 0xc09b, 0xc0a0, 0xc08d, 0xc098, 0xc095}) {
        gpw.product = static_cast<uint16_t>(pid);
        r = wire::hidpp(0x1004, bytes({62, 4, 1}), gpw, rule(gpw, "logitech"), 255);
        t.check(r && r->battery == 62 && r->charging && r->transport == PR_TRANSPORT_USB_WIRED,
                "G-series direct cable catalog match");
    }
    for (auto pid : {0xc548, 0xc52b, 0xc52f, 0xc539, 0xc547, 0xc54d}) {
        auto d = logi; d.product = static_cast<uint16_t>(pid);
        t.check(CatalogHidAdapter(catalog, logitech).matches(d) &&
                wire::logitech_slots(d, rule(d, "logitech")) == bytes({1, 2, 3, 4, 5, 6}),
                "Bolt, Unifying, Lightspeed and Nano receivers enumerate paired slots");
    }
    t.check(wire::logitech_name("PRO X 2") == "Logitech G PRO X SUPERLIGHT 2" &&
            wire::logitech_name("G502 X LS") == "Logitech G502 X LIGHTSPEED" &&
            wire::logitech_name("MX Keys") == "MX Keys", "Logitech name aliases and other device names");

    const auto headset = descriptor(0x046d, 0x0a66, 0xff43, 0x0202);
    auto voltage = bytes({0x11, 0xff, 7, 1, 0x10, 0x68, 3});
    r = wire::logitech_headset(voltage, headset, rule(headset, "logitech-headset"), 7, 1);
    t.check(r && r->battery == -1 && r->gauge == 100 && r->is_estimated && r->charging, "Logitech G533 voltage parser");
    voltage[1] = 0;
    t.check(!wire::logitech_headset(voltage, headset, rule(headset, "logitech-headset"), 7, 1),
            "Logitech headset checks the addressed slot");
    voltage[1] = 0xff; voltage[4] = 0;
    t.check(!wire::logitech_headset(voltage, headset, rule(headset, "logitech-headset"), 7, 1),
            "Logitech headset rejects absent voltage");

    const auto corsair_d = descriptor(0x1b1c, 0x0a38, 0xffc5, 1);
    const auto& cr = rule(corsair_d, "corsair-headset");
    r = wire::corsair_void(bytes({0x64, 0, 0x80 | 56, 177, 5}), corsair_d, cr);
    t.check(r && r->battery == 56 && r->charging, "Corsair Void masks microphone status");
    for (uint8_t state : {49, 51, 52})
        t.check(!wire::corsair_void(bytes({0x64, 0, 90, state, 1}), corsair_d, cr), "Corsair discards offline battery cache");
    t.check(wire::corsair_bragi(bytes({0, 2, 1, 2, 0, 0x26, 2, 0, 0}), 9) == 550, "Corsair Bragi tenths of a percent");
    t.check(!wire::corsair_bragi(bytes({0, 2, 2, 2, 0, 0x26, 2, 0, 0}), 9), "Corsair Bragi ignores other endpoints");
    t.check(!wire::corsair_bragi(bytes({0, 2, 1, 2, 0, 0x26, 2, 0, 1}), 9), "Corsair Bragi validates the full value");

    auto head = bytes({2, 0x0e, 0x50, 0x49, 0, 0, 0, 0, 0, 0, 0, 0, 0x21, 1, 1, 72});
    t.check(wire::razer_headset(head, 0, 0x21) == 72, "Razer BlackShark battery reply");
    t.check(!wire::razer_headset(head, 0, 0x2a), "Razer headset rejects mismatched operation");
    head[1] = 0x0d;
    t.check(!wire::razer_headset(head, 0, 0x21), "Razer BlackShark status events cannot satisfy a query");
    head[1] = 0x0e; head.back() = 101;
    t.check(!wire::razer_headset(head, 0, 0x21), "Razer BlackShark rejects out-of-range battery");
    const auto pro = bytes({1, 0x80, 14, 0x50, 0x49, 8, 0, 0, 0, 0, 0, 0, 0, 0x21, 1, 1, 81});
    t.check(wire::razer_headset(pro, 1, 0x21) == 81, "Razer Barracuda Pro receiver report");

    const auto nearlink_device = descriptor(0x373b, 0x108c, 0xffb2, 1);
    const auto& nr = rule(nearlink_device, "nearlink");
    r = wire::nearlink(bytes({5, 0, 0, 0x1a, 0, 0, 0, 0, 58, 1}), nearlink_device, nr);
    t.check(r && r->battery == 58 && r->charging && r->transport == PR_TRANSPORT_NEARLINK, "NearLink battery is transport-tagged");
    for (const auto& f : {bytes({6, 0, 0, 0x1a, 0, 0, 0, 0, 58, 1}), bytes({4, 0, 0, 0x1b, 0, 0, 0, 0, 58, 1}),
                          bytes({4, 0, 0, 0x1a, 0, 0, 0, 0, 0, 0}), bytes({4, 0, 0, 0x1a, 0, 0, 0, 0, 101, 1}),
                          bytes({4, 0, 0, 0x1a})})
        t.check(!wire::nearlink(f, nearlink_device, nr), "NearLink rejects bad header, range and length");

    const auto ds = descriptor(0x054c, 0x0ce6, 1, 5);
    Report sony(64);
    sony[0] = 1; sony[53] = 0x15;
    r = parse_sony_report(sony, ds);
    t.check(r && r->battery == -1 && r->gauge == 50 && r->charging, "DualSense 10 percent battery tier");
    t.check(!parse_sony_report(Frame(sony).first(8), ds), "DualSense minimal input has no battery");

    auto wacom = descriptor(0x056a, 0x03c6, 0xff0d, 1);
    wacom.name = "Wacom Intuos PBS";
    wacom.input_length = 361;
    const CatalogRule wacom_rule{};
    Report wacom_frame(361);
    wacom_frame[0] = 0x81; wacom_frame[45] = 0x1b;
    r = wire::wacom_bt(wacom_frame, wacom, wacom_rule);
    t.check(r && r->battery == 27 && !r->charging && r->transport == PR_TRANSPORT_BLUETOOTH, "Wacom Intuos BT Gen 3 report 0x81");
    wacom_frame[45] = 0xd2;
    r = wire::wacom_bt(wacom_frame, wacom, wacom_rule);
    t.check(r && r->battery == 82 && r->charging, "Wacom Intuos BT charging flag");
    Report wacom_pro(361);
    wacom_pro[0] = 0x80; wacom_pro[284] = 0x64;
    r = wire::wacom_bt(wacom_pro, wacom, wacom_rule);
    t.check(r && r->battery == 100 && !r->charging, "Wacom Intuos Pro 2 BT report 0x80");
    t.check(!wire::wacom_bt(Frame(wacom_frame).first(20), wacom, wacom_rule), "Wacom rejects short report");
    wacom_frame[45] = 0x00;
    t.check(!wire::wacom_bt(wacom_frame, wacom, wacom_rule), "Wacom rejects empty battery byte");
    const auto ds4 = descriptor(0x054c, 0x0ba0, 1, 5);
    sony[30] = 7; sony[31] = 4;
    t.check(!parse_sony_report(sony, ds4), "DualShock receiver rejects absent controller");
    r = from_xinput(0, 2, 1);
    t.check(r && r->battery == -1 && r->gauge == 33, "XInput low stage is coarse");
    for (uint8_t type : {1, 255}) {
        r = from_xinput(0, type, 3);
        t.check(r && r->gauge == -1 && r->battery == -1, "XInput wired and unknown packs have no invented level");
    }
    t.check(!from_xinput(0, 0, 0), "Disconnected XInput slot is omitted");

    const auto flydigi = [](uint8_t online, uint8_t level) {
        return parse_flydigi_devices(bytes({8, 0x81, 0x20, 0x2a, 18, 0x0a, 16,
            0x0a, 5, 'V', 'a', 'd', 'e', 'r', 0x18, 2, 0x22, 1, '1', 0x40, online, 0x48, level}));
    };
    const auto fly = flydigi(1, 3);
    t.check(fly.size() == 1 && std::string_view(fly[0].device.name) == "Vader" &&
            fly[0].device.gauge == 60 && fly[0].device.battery == -1, "Flydigi service list and battery tier");
    const auto charging = flydigi(1, 6);
    t.check(charging.size() == 1 && charging[0].device.charging && charging[0].device.battery == -1,
            "Flydigi charge-only status has no invented percentage");
    t.check(flydigi(0, 3).empty(), "Flydigi omits disconnected controllers");
    t.check(parse_flydigi_devices(bytes({0x0a, 0x7f})).empty(), "Flydigi rejects truncated protobuf lengths");
    t.check(parse_flydigi_devices(bytes({0})).empty(), "Flydigi rejects zero protobuf tags");
    t.check(parse_flydigi_devices(Report(11, 255)).empty(), "Flydigi rejects overflowing protobuf varints");
}


struct Script {
    std::deque<std::optional<Report>> input;
    std::deque<std::optional<Report>> features;
    std::vector<Report> writes;
    std::vector<Report> feature_requests;
    std::vector<std::pair<uint8_t, size_t>> feature_reads;
    std::vector<DWORD> timeouts;
    std::function<bool(Frame)> on_write;
    std::function<std::optional<Report>(DWORD)> on_read;
    std::string opened;
    bool read_only{};
    int opens{};
    int closed{};
};

class Session final : public IHidSession {
public:
    Session(Script& script, const HidDescriptor& d, bool read_only) : s(script) {
        ++s.opens;
        s.read_only = read_only;
        s.opened = d.id;
    }
    ~Session() override { ++s.closed; }
    std::optional<Report> read(DWORD timeout) override {
        s.timeouts.push_back(timeout);
        return s.on_read ? s.on_read(timeout) : pop(s.input);
    }
    bool write(Frame report, DWORD) override {
        s.writes.emplace_back(report.begin(), report.end());
        return !s.on_write || s.on_write(report);
    }
    bool set_feature(Frame report) override {
        s.feature_requests.emplace_back(report.begin(), report.end());
        return true;
    }
    std::optional<Report> get_feature(uint8_t id, size_t length) override {
        s.feature_reads.emplace_back(id, length);
        return pop(s.features);
    }
private:
    static std::optional<Report> pop(std::deque<std::optional<Report>>& queue) {
        if (queue.empty()) return {};
        auto result = std::move(queue.front());
        queue.pop_front();
        return result;
    }
    Script& s;
};

HidSessionFactory opener(Script& s) {
    return [&s](const auto& d, bool read_only) { return std::make_unique<Session>(s, d, read_only); };
}

std::vector<RawDevice> run(const HidProtocol& protocol, const HidDescriptor& d, Script& s, HANDLE stop = nullptr,
                           std::span<const HidDescriptor> siblings = {}) {
    return CatalogHidAdapter(catalog, protocol, opener(s)).read(d, siblings, {}, stop);
}

const PrDevice& one(const std::vector<RawDevice>& r) {
    if (r.size() != 1) throw std::runtime_error("Expected one HID reading");
    return r.front().device;
}

void legacy_sessions(Tests& t) {
    const auto d = descriptor(0x3554, 0xf58a);
    Script s;
    s.input = {bytes({8, 10, 0, 0}), compx_power(80, 0)};
    auto data = run(compx_mouse, d, s);
    auto request = bytes({8, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x49});
    t.check(one(data).battery == 80 && s.writes == std::vector<Report>{request} && s.closed == 1,
            "CompX skips unsolicited frames and sends only the battery request");
    s = {};
    s.input = {std::nullopt, compx_power(80, 0)};
    t.check(run(compx_mouse, d, s).empty() && s.timeouts.size() == 1 && s.closed == 1,
            "CompX stops at the first timeout");

    auto sonix = sonix_receiver();
    s = {};
    Report zero(33);
    zero[1] = 0x20; zero[2] = 1;
    s.input = {Report(33), zero};
    zero[4] = 74;
    s.input.push_back(zero);
    data = run(sonix_keyboard, sonix, s);
    t.check(one(data).battery == 74 && std::string_view(one(data).name) == "Valkyrie 75" && s.closed == 1,
            "SONiX skips empty and unrelated replies before a valid report");
    request.assign(33, 0);
    request[1] = 0x20; request[2] = 1; request[32] = 0x21;
    t.check(s.writes == std::vector<Report>{request}, "SONiX query is read-only with byte-sum checksum");

    auto atk = descriptor(0x320f, 0x5055, 0xff1c, 0x92); atk.name = "ATK V75X";
    s = {};
    s.on_write = [&](Frame q) {
        s.input.push_back(bytes({4, static_cast<uint8_t>(q[1] + 1), q[2], 0x1a, 0, 0, 0, 0, 12, 0}));
        s.input.push_back(bytes({4, q[1], q[2], 0x1a, 0, 0, 0, 0, 88, 1}));
        return true;
    };
    data = run(atk_keyboard, atk, s);
    t.check(one(data).battery == 88 && one(data).charging && s.closed == 1, "ATK ignores stale request IDs");
    t.check(s.writes.size() == 1 && s.writes[0].size() == 32 && s.writes[0][0] == 4 && s.writes[0][3] == 0x1a &&
            std::all_of(s.writes[0].begin() + 4, s.writes[0].end(), [](uint8_t b) { return !b; }), "ATK sends only a battery command");

    const auto nzxt = descriptor(0x1e71, 0x2129, 0xffca, 1);
    s = {};
    Report nzxt_reply(64);
    nzxt_reply[0] = 0x4e; nzxt_reply[1] = 2; nzxt_reply[2] = 0x97; nzxt_reply[17] = 66; nzxt_reply[22] = 1;
    s.input = {bytes({0x4e, 0xe5, 0}), std::nullopt, bytes({0x4e, 0xe5, 0}), nzxt_reply};
    data = run(nzxt_mouse, nzxt, s);
    t.check(one(data).battery == 66 && one(data).charging && one(data).transport == PR_TRANSPORT_USB_WIRED &&
            s.closed == 1 && s.timeouts.size() == 4, "NZXT drains stale reports and then reads live telemetry");
    request.assign(64, 0);
    request[0] = 0x4e; request[1] = 2; request[2] = 0x81; request[4] = 0xb0;
    t.check(s.writes == std::vector<Report>{request}, "NZXT requests only battery telemetry");

    const auto rz = descriptor(0x1532, 0x00e5, 0xff00, 1);
    s = {};
    s.features = {razer_status(0x80, 128), razer_status(0x84, 1)};
    data = run(razer, rz, s);
    t.check(one(data).battery == 50 && one(data).charging && one(data).transport == PR_TRANSPORT_USB_WIRED &&
            s.feature_requests.size() == 2 && s.closed == 1, "Razer issues battery and charging requests");
    s = {};
    s.features = {razer_status(0x80, 0, 4)};
    t.check(run(razer, rz, s).empty() && s.feature_reads.size() == 1 && s.closed == 1,
            "Razer aborts on a terminal error report");

    const auto steel = descriptor(0x1038, 0x22a1, 0xffc0, 1);
    s = {};
    s.input = {bytes({1, 0, 99, 2}), bytes({0xb0, 3, 73, 1})};
    data = run(steelseries_headset, steel, s);
    t.check(one(data).battery == 73 && one(data).charging && s.closed == 1, "SteelSeries filters unrelated frames");

    auto asus = descriptor(0x0b05, 0x1a72, 0xff00, 1); asus.path = L"test&mi_00";
    s = {};
    s.input = {bytes({0, 0x12, 7, 0, 0, 61, 0, 0, 0, 0, 0})};
    data = run(asus_mouse, asus, s);
    t.check(one(data).battery == 61 && !one(data).charging && s.closed == 1, "ASUS session normalizes an input report ID");

    const auto corsair = descriptor(0x1b1c, 0x2b07, 0xff42, 1);
    s = {};
    s.input = {bytes({1, 2, 0, 0x26, 2}), bytes({1, 2, 0, 0x26, 2})};
    data = run(corsair_slipstream, corsair, s);
    t.check(one(data).battery == 55 && one(data).transport == PR_TRANSPORT_USB_24G && s.writes.size() == 2 &&
            s.closed == 1, "Corsair confirms two identical readings");

    const auto ax5 = descriptor(0x5253, 0x00a1, 0xff01, 1);
    s = {};
    s.features = {realtek_status(0x5253, 0xa1, 0, 82, 1)};
    data = run(realtek_mouse, ax5, s);
    t.check(one(data).battery == 82 && one(data).vendor_display == 80 && one(data).charging &&
            one(data).transport == PR_TRANSPORT_USB_WIRED && s.closed == 1, "MCHOSE realtek feature session");
    s = {};
    s.features.resize(8);
    s.features.push_back(realtek_status(0x5253, 0xa1, 0, 82, 1, 0x12));
    data = run(realtek_mouse, ax5, s);
    t.check(one(data).battery == 82 && s.feature_requests.size() == 3 && s.feature_requests[0].size() == 21 &&
            s.feature_requests[2][0] == 0x12 && s.closed == 1, "MCHOSE retries both 0x11 sizes before falling back to 0x12");

    s = {};
    s.features = {std::nullopt, bytes({6, 0, 2, 87, 87, 87, 0x95, 0x58})};
    data = run(mchose_keyboard, g87_receiver(), s);
    t.check(one(data).battery == 87 && s.writes.empty() && s.feature_requests.empty() && s.read_only &&
            s.feature_reads.size() == 2 && s.closed == 1, "G87 makes a bounded read-only feature retry");

    const auto nordic = descriptor(0x373b, 0x1216, 0xff05, 1);
    const auto fresh = bytes({8, 0x72, 0, 5, 0, 7, 1, 64, 0x50, 0x0f});
    s = {};
    s.input = {bytes({8, 0x72, 0, 5, 0, 7, 1, 12, 0x50, 0x0f})};
    s.on_write = [&](Frame) {
        s.input = {bytes({8, 0x73, 0, 5, 0, 7, 1, 40, 0x50, 0x0f}), fresh};
        return true;
    };
    data = run(nordic_mouse, nordic, s);
    t.check(one(data).battery == 64 && s.writes.size() == 1 && s.closed == 1,
            "Nordic drains a stale response and skips unrelated frames");
    request = bytes({8, 0x7d, 0x72, 2, 0, 1, 7, 1});
    request.resize(64);
    t.check(s.writes == std::vector<Report>{request}, "Nordic sends only the zero-padded battery read");
    s = {};
    t.check(run(nordic_mouse, nordic, s).empty() && s.writes.size() == 5 && s.closed == 1,
            "Nordic sleeping receiver retries remain bounded");
    s = {};
    s.on_write = [&](Frame) {
        if (s.writes.size() == 1) return false;
        s.input = {fresh};
        return true;
    };
    data = run(nordic_mouse, nordic, s);
    t.check(one(data).battery == 64 && s.writes.size() == 2 && s.closed == 1, "Nordic recovers from transient write failure");
}


void v9_sessions(Tests& t) {
    const auto good = v9_receiver();
    auto sibling = good;
    sibling.path = L"test&mi_00&col01"; sibling.id = "short-report"; sibling.input_length = 16;
    auto other = good; other.id = "wrong-receiver"; other.group = "other-group";
    Script s;
    s.input = {bytes({0x55, 0x65, 76, 2})};
    const auto same_receiver = std::array{sibling, good};
    auto data = run(mchose_headset, sibling, s, nullptr, same_receiver);
    t.check(one(data).battery == 76 && s.opened == good.id, "V9 selects the compatible collection in the same receiver");
    t.check(s.writes == std::vector<Report>{bytes({0x55, 0x65, 1})} && s.closed == 1, "V9 sends only the documented battery read");
    s = {}; s.input = {bytes({0x55, 0x65, 76, 2})};
    data = run(mchose_headset, good, s, nullptr, same_receiver);
    t.check(one(data).battery == 76 && s.opened == good.id, "V9 first collection can be compatible");
    s = {};
    const auto separate_receivers = std::array{sibling, other};
    data = run(mchose_headset, sibling, s, nullptr, separate_receivers);
    t.check(one(data).battery == -1 && s.opens == 0, "V9 cannot borrow another receiver's HID interface");
    auto generic = good; generic.usage_page = 1;
    t.check(run(mchose_headset, generic, s).empty() && s.opens == 0, "V9 skips an unmatched input interface");

    s = {};
    s.on_read = [](DWORD timeout) -> std::optional<Report> {
        if (timeout < 600) return {};
        Sleep(600);
        return bytes({0x55, 0x65, 64, 2});
    };
    data = run(mchose_headset, good, s);
    t.check(one(data).battery == 64 && s.writes.size() == 1, "V9 accepts a 600 ms response within its deadline");

    s = {};
    s.on_read = [&](DWORD timeout) -> std::optional<Report> {
        if (s.timeouts.size() == 1) {
            Sleep(30);
            return bytes({0x55, 0x11, 0, 0});
        }
        if (timeout < 600) return {};
        Sleep(600);
        return bytes({0x55, 0x65, 63, 3});
    };
    data = run(mchose_headset, good, s);
    t.check(one(data).battery == 63 && one(data).charging && s.writes.size() == 1 &&
            s.timeouts.size() == 2 && s.timeouts[1] < s.timeouts[0],
            "V9 keeps the remaining deadline when unrelated frames arrive");
    s = {};
    t.check(run(mchose_headset, good, s).empty() && s.writes.size() == 3 && s.closed == 1,
            "V9 is bounded to three no-response retries");
    Handle stop(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    s = {};
    s.on_read = [&](DWORD) -> std::optional<Report> { SetEvent(stop.get()); return {}; };
    t.check(run(mchose_headset, good, s, stop.get()).empty() && s.closed == 1 && s.writes.size() == 1,
            "V9 cancellation releases the session without retrying");
    s = {};
    t.check(run(mchose_headset, good, s, stop.get()).empty() && s.opens == 0,
            "V9 already-cancelled probe never opens the device");
    s = {}; s.input = {bytes({0x55, 0x65, 76, 0x1a})};
    t.check(run(mchose_headset, good, s).empty() && s.writes.size() == 1 && s.closed == 1,
            "V9 explicit sleep response stops retries");
}

void extended_sessions(Tests& t) {
    auto telink = descriptor(0x248a, 0xff30, 0x008c, 1); telink.path = L"test&mi_01";
    Script s;
    s.features = {bytes({0x51, 6, 1, 0, 0x8a, 0x24, 0x12, 0xff, 0, 0, 0, 12}),
                  bytes({0x51, 3, 0, 0x8a, 0x24, 0x12, 0xff, 1, 0, 0, 0, 0}),
                  bytes({0x51, 6, 1, 0, 0x8a, 0x24, 0x12, 0xff, 0, 0, 0, 72})};
    auto data = run(telink_mouse, telink, s);
    t.check(one(data).battery == 72 && s.feature_requests.size() == 2 && s.feature_requests[0][1] == 3 &&
            s.feature_requests[1][1] == 6 && s.feature_reads.size() == 3 && s.closed == 1,
            "Telink requires a fresh bond before accepting the battery identity");
    s = {}; s.input = {bytes({0x54, 0xe4, 2, 0})};
    t.check(run(telink_mouse, telink, s).empty() && s.feature_requests.size() == 1 && s.closed == 1,
            "Telink stops immediately when the receiver reports no link");

    auto n = descriptor(0x373b, 0x108c, 0xffb2, 1);
    s = {}; s.input = {bytes({4, 0, 0, 0x1a, 0, 0, 0, 0, 79, 1}), bytes({5, 0, 0, 0x1a, 0, 0, 0, 0, 72, 0})};
    data = run(nearlink, n, s);
    t.check(one(data).battery == 72 && one(data).transport == PR_TRANSPORT_NEARLINK && !one(data).charging &&
            s.writes == std::vector<Report>{bytes({5, 0, 0, 0x1a})} && s.feature_requests.empty(),
            "NearLink rejects replies for another report ID and issues only a battery query");
    n.usage_page = 1;
    s = {};
    t.check(run(nearlink, n, s).empty() && !s.opens, "NearLink rejects the ordinary mouse input interface");

    auto logi = descriptor(0x046d, 0xc548, 0xff00, 2);
    s = {};
    s.on_write = [&](Frame q) {
        if (q[1] != 1) return false;
        if (q[2] == 0 && q[4] == 0x10 && q[5] == 4) s.input.push_back(bytes({0x11, 1, 0, q[3], 0}));
        else if (q[2] == 0 && q[4] == 0x10 && q[5] == 0) s.input.push_back(bytes({0x11, 1, 0, q[3], 3}));
        else if (q[2] == 3) {
            s.input.push_back(bytes({0x11, 1, 3, static_cast<uint8_t>(q[3] + 1), 10, 0, 0}));
            s.input.push_back(bytes({0x11, 2, 3, q[3], 10, 0, 0}));
            s.input.push_back(bytes({0x11, 1, 3, q[3], 62, 0, 0}));
        } else if (q[2] == 0 && q[5] == 5) s.input.push_back(bytes({0x11, 1, 0, q[3], 7}));
        else if (q[2] == 7 && q[3] < 16) s.input.push_back(bytes({0x11, 1, 7, q[3], 7}));
        else if (q[2] == 7 && q[4] == 0) s.input.push_back(bytes({0x10, 1, 7, q[3], 'M', 'X', ' '}));
        else if (q[2] == 7 && q[4] == 3) s.input.push_back(bytes({0x11, 1, 7, q[3], 'K', 'e', 'y', 's'}));
        return true;
    };
    data = run(logitech, logi, s);
    t.check(one(data).battery == 62 && std::string_view(one(data).name) == "MX Keys" &&
            std::string_view(one(data).id).ends_with(":1"), "Logitech filters stale and wrong-slot replies and assembles device name");

    auto short_d = logi; short_d.usage = 1; short_d.id = "short-hidpp";
    const auto interfaces = std::array{logi, short_d};
    Script legacy;
    s = {};
    s.on_write = [&](Frame q) {
        if (q[1] != 1) return false;
        if (q[5] == 4) s.input.push_back(bytes({0x10, 1, 0x8f, 0, q[3], 1}));
        return true;
    };
    legacy.on_write = [&](Frame q) {
        if (q[3] == 0x0d) legacy.input.push_back(bytes({0x10, 1, 0x81, 0x0d, 0xff, 0, 0}));
        else legacy.input.push_back(bytes({0x10, 1, 0x81, 0x07, 5, 0x21, 0}));
        return true;
    };
    const auto factory = [&](const HidDescriptor& d, bool read_only) -> std::unique_ptr<IHidSession> {
        return std::make_unique<Session>(d.usage == 1 ? legacy : s, d, read_only);
    };
    const CatalogHidAdapter hidpp_adapter(catalog, logitech, factory);
    data = hidpp_adapter.read(logi, interfaces, {}, nullptr);
    t.check(one(data).gauge == 50 && one(data).battery == -1 && one(data).charging &&
            legacy.writes.size() == 2 && legacy.closed == 1, "Logitech HID++ 1.0 falls back from 0x0D to coarse 0x07");
    legacy.on_write = [&](Frame q) {
        legacy.input.push_back(bytes({0x10, 1, 0x81, q[3], 89, 0, 0x50}));
        return true;
    };
    legacy.writes.clear();
    data = hidpp_adapter.read(logi, interfaces, {}, nullptr);
    t.check(one(data).battery == 89 && one(data).charging && legacy.writes.size() == 1, "Logitech HID++ 1.0 exact 0x0D level");

    auto blackshark = descriptor(0x1532, 0x0555, 0xff00, 1);
    blackshark.input_length = blackshark.output_length = 64;
    s = {};
    s.on_write = [&](Frame q) {
        if (q.size() == 64 && (q[10] == 0x21 || q[10] == 0x2a)) {
            s.input.push_back(bytes({2, 0x0e, 0x50, 0x49, 0, 0, 0, 0, 0, 0, 0, 0, q[10], 1, 1,
                                     static_cast<uint8_t>(q[10] == 0x21 ? 82 : 1)}));
        }
        return true;
    };
    data = run(razer_headset, blackshark, s);
    t.check(one(data).battery == 82 && one(data).charging && s.writes.back()[10] == 0xe1 &&
            s.writes.back()[11] == 0 && s.closed == 1, "Razer headset reads battery and closes its radio relay");
}

struct TestDirectory {
    Path path = std::filesystem::temp_directory_path() / (L"periring-catalog-" + unique_token());
    TestDirectory() { std::filesystem::create_directories(path / L"data"); }
    ~TestDirectory() { std::error_code error; std::filesystem::remove_all(path, error); }
};

void catalog_checks(Tests& t) {
    const auto base = catalog.stats();
    t.check(base.brand_count >= 80 && base.device_entry_count >= 400 && base.oem_platform_count == 5 &&
            base.custom_entry_count == 0, "Standalone catalog thresholds and custom count");
    t.check(get_all_hid_protocols().size() >= 17, "All legacy HID adapters are registered");
    const auto path = std::wstring(L"\\\\?\\hid#vid_046d&pid_c548&mi_02&col01#7&1234abcd&0&0000#{guid}");
    const auto same = std::wstring(L"\\\\?\\hid#vid_046d&pid_c548&mi_02&col02#7&1234abcd&0&0001#{guid}");
    const auto other = std::wstring(L"\\\\?\\hid#vid_046d&pid_c548&mi_02&col01#7&abcdef12&0&0000#{guid}");
    t.check(physical_hid_group(path) == physical_hid_group(same) &&
            physical_hid_group(path) != physical_hid_group(other), "HID collections group by receiver, not VID/PID alone");
    for (const auto* protocol : get_all_hid_protocols()) {
        const CatalogHidAdapter candidate(catalog, *protocol);
        t.check(!candidate.matches(descriptor(0x05ac, 0x024f)), "Unidentified keyboard never receives vendor commands");
    }

    TestDirectory directory;
    const auto data_dir = directory.path / L"data";
    t.check(atomic_write(directory.path / L"portable.txt", ""), "Portable catalog test fixture");
    const auto app = narrow(directory.path.native());
    std::unique_ptr<PrCore, decltype(&pr_core_destroy)> core(pr_core_create(app.c_str(), true), pr_core_destroy);
    t.check(core != nullptr, "Standalone preview core starts without data/devices.json");
    PrCatalogStats reported{};
    pr_core_get_catalog_stats(core.get(), &reported);
    t.check(reported.brand_count == base.brand_count && reported.device_entry_count == base.device_entry_count &&
            reported.oem_platform_count == 5 && !reported.custom_entry_count, "C ABI exposes embedded catalog totals");
    t.check(atomic_write(data_dir / L"devices.json", "{broken"), "Malformed optional shipped catalog fixture");
    const auto sample = R"json({"devices":[
      {"vendor":"0x3554","product":"0xF58A","protocol":"compx","name":"My R1"},
      {"vendor":4625,"product":"0x0100","brand":"Custom Labs","name":"Experimental receiver","protocol":"compx","type":"mouse"},
      {"vendor":"0x046D","product":"0xC094","brand":"Logitech","protocol":"identify","replaces":"logitech"},
      {"vendor":"0x3554","product":"0xF58A","protocol":"compx","offset":-1},
      {"vendor":"0x3554","product":"0xF58A","protocol":"unknown","brand":"Ignored"},
      {"vendor":"0xFFFFF","product":"0x0000","protocol":"compx","brand":"Ignored"}
    ]})json";
    t.check(atomic_write(data_dir / L"custom-devices.json", sample), "Custom devices fixture");
    auto merged = Catalog::load(directory.path, data_dir);
    const auto* override = merged.find(0x3554, 0xf58a, "compx");
    t.check(override && override->name == "My R1" && override->brand == "VXE" && override->custom,
            "Valid overrides inherit omitted fields and invalid duplicates leave the valid rule in place");
    const auto* added = merged.find(4625, 0x100, "compx");
    t.check(added && added->brand == "Custom Labs" &&
            CatalogHidAdapter(merged, compx_mouse).matches(descriptor(4625, 0x100)), "Custom VID/PID can select a live adapter");
    t.check(!merged.find(0x046d, 0xc094, "logitech") && merged.find(0x046d, 0xc094, "identify") &&
            !CatalogHidAdapter(merged, logitech).matches(descriptor(0x046d, 0xc094, 0xff43, 0x0202)),
            "Protocol replacement also suppresses the old HID++ route");
    t.check(merged.stats().custom_entry_count == 3 && merged.stats().device_entry_count == base.device_entry_count + 1 &&
            merged.stats().brand_count == base.brand_count + 1, "Catalog stats count live accepted identities and rules");
    pr_core_request_scan(core.get(), true);
    for (int i = 0; i < 100 && reported.custom_entry_count != 3; ++i) {
        Sleep(10);
        pr_core_get_catalog_stats(core.get(), &reported);
    }
    t.check(reported.custom_entry_count == 3 && reported.device_entry_count == base.device_entry_count + 1,
            "C ABI refresh sees custom changes in the resolved data directory");

    const Path sources = Path(__FILE__).parent_path().parent_path().parent_path();
    if (const auto document = read_file(sources / L"native" / L"data" / L"devices.json")) {
        std::string embedded;
        for (const auto chunk : embedded_device_chunks) embedded.append(chunk);
        auto normalized = *document;
        normalized.erase(std::remove(normalized.begin(), normalized.end(), '\r'), normalized.end());
        t.check(embedded == normalized, "The embedded catalog matches data/devices.json");
    }
    if (const auto legacy = read_file(sources / L"DeviceCatalog.json")) {
        auto json = json::parse(*legacy);
        if (!json && legacy->starts_with("\xef\xbb\xbf")) json = json::parse(std::string_view(*legacy).substr(3));
        t.check(json && json->array().size() == 182, "Legacy parity fixture contains all 182 rules");
        if (json) for (const auto& entry : json->array()) {
            const auto* actual = catalog.find(static_cast<uint16_t>(entry["Vendor"].integer()),
                                              static_cast<uint16_t>(entry["Product"].integer()), entry["Protocol"].string());
            t.check(actual && actual->name == entry["Name"].string() && actual->parameter == entry["Parameter"].integer() &&
                    actual->interface_number == entry["Interface"].integer(-1) && actual->report == entry["Report"].integer() &&
                    actual->report_size == entry["ReportSize"].integer(65) && actual->offset == entry["Offset"].integer(4) &&
                    actual->scale == entry["Scale"].integer(1) && actual->charge_offset == entry["ChargeOffset"].integer(9) &&
                    actual->marker == entry["Marker"].string(), "Embedded catalog preserves legacy identity and wire parameters");
        }
    }
    std::printf("Catalog: %d brands, %d device/protocol entries, %d OEM platforms, %d custom entries\n",
                base.brand_count, base.device_entry_count, base.oem_platform_count, base.custom_entry_count);
}
} // namespace

void run_protocol_tests(Tests& t) {
    t.section("OEM battery parsers", legacy_oem_parsing);
    t.section("Keyboard and headset parsers", keyboard_and_headset_frames);
    t.section("Native vendor battery parsers", brand_frames);
    t.section("Legacy HID sessions", legacy_sessions);
    t.section("V9 receiver timing and sibling selection", v9_sessions);
    t.section("Additional HID sessions", extended_sessions);
    t.section("Declarative catalog", catalog_checks);
}
