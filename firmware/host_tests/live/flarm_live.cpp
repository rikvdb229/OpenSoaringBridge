// flarm_live — PC-side FLARM client that uses the same bincom/flarm_session code
// the firmware will use. Purpose: validate the C++ port against the Python CLI
// byte-for-byte before flashing any ESP32 hardware, and provide a probe tool
// that documents which $PFLAC keys a particular device supports.
//
// Usage:
//   flarm_live -p COM11 list
//   flarm_live -p COM11 download <idx> [-o flight.igc]
//   flarm_live -p COM11 probe [-o compat.md] [--label "Classic FLARM"]
//   flarm_live -p COM11 get <KEY>
//   flarm_live -p COM11 set <KEY> <VALUE>
//   flarm_live -p COM11 declare --pilot "Pilot" --glider "LS-4" --gid "OO-XYZ"
//                               --task "Local"
//                               --wp NAME,LAT,LON [--wp ...]
//   flarm_live -p COM11 nmea-filter --port-num 2 --mode traffic+gps --set-baud 19200
//
// Exit codes: 0 on success, 1 on argument error, 2 on hardware/session failure.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "flarm_session/coord.hpp"
#include "flarm_session/declaration.hpp"
#include "flarm_session/pflac.hpp"
#include "flarm_session/session.hpp"
#include "host_serial_transport.hpp"

namespace {

struct Args {
    std::string port;
    int         baud    = 19200;
    std::string command;
    int         index   = -1;
    std::string output;
    bool        verbose = false;

    // get / set
    std::string key;
    std::string value;

    // probe
    std::string label;

    // declare
    flarm_session::Declaration decl;

    // nmea-filter
    int         port_num = -1;
    std::string mode;
    int         filter_baud = -1;
};

void usage() {
    std::fprintf(stderr,
                 "Usage:\n"
                 "  flarm_live -p <port> [-b <baud>] [-v] list\n"
                 "  flarm_live -p <port> [-b <baud>] [-v] download <idx> [-o <file>]\n"
                 "  flarm_live -p <port> [-b <baud>] [-v] probe [-o <file>] [--label <str>]\n"
                 "  flarm_live -p <port> [-b <baud>] [-v] get <KEY>\n"
                 "  flarm_live -p <port> [-b <baud>] [-v] set <KEY> <VALUE>\n"
                 "  flarm_live -p <port> [-b <baud>] [-v] declare\n"
                 "      --pilot <s> [--copilot <s>] --glider <type> --gid <reg>\n"
                 "      [--compid <s>] [--compclass <s>] --task <name>\n"
                 "      --wp NAME,LAT,LON [--wp ...]\n"
                 "  flarm_live -p <port> [-b <baud>] [-v] nmea-filter\n"
                 "      --port-num <1|2> --mode <off|traffic|gps|traffic+gps> [--set-baud <n>]\n");
}

bool parse_waypoint(std::string_view arg, flarm_session::DeclarationWaypoint& out) {
    // Format: NAME,LAT,LON — name may contain spaces but no commas.
    const auto c1 = arg.find(',');
    if (c1 == std::string_view::npos) return false;
    const auto c2 = arg.find(',', c1 + 1);
    if (c2 == std::string_view::npos) return false;
    out.name = std::string(arg.substr(0, c1));
    try {
        out.lat_deg = std::stod(std::string(arg.substr(c1 + 1, c2 - c1 - 1)));
        out.lon_deg = std::stod(std::string(arg.substr(c2 + 1)));
    } catch (...) {
        return false;
    }
    return true;
}

bool parse_args(int argc, char** argv, Args& out) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&](const char* flag) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "Missing value for %s\n", flag);
                return nullptr;
            }
            return argv[++i];
        };

        if (a == "-p" || a == "--port") {
            const char* v = next("-p"); if (!v) return false; out.port = v;
        } else if (a == "-b" || a == "--baud") {
            const char* v = next("-b"); if (!v) return false; out.baud = std::atoi(v);
        } else if (a == "-o" || a == "--output") {
            const char* v = next("-o"); if (!v) return false; out.output = v;
        } else if (a == "-v" || a == "--verbose") {
            out.verbose = true;
        } else if (a == "--label") {
            const char* v = next("--label"); if (!v) return false; out.label = v;
        } else if (a == "--pilot") {
            const char* v = next("--pilot"); if (!v) return false; out.decl.pilot = v;
        } else if (a == "--copilot") {
            const char* v = next("--copilot"); if (!v) return false; out.decl.copilot = v;
        } else if (a == "--glider") {
            const char* v = next("--glider"); if (!v) return false; out.decl.glider_type = v;
        } else if (a == "--gid") {
            const char* v = next("--gid"); if (!v) return false; out.decl.glider_id = v;
        } else if (a == "--compid") {
            const char* v = next("--compid"); if (!v) return false; out.decl.comp_id = v;
        } else if (a == "--compclass") {
            const char* v = next("--compclass"); if (!v) return false; out.decl.comp_class = v;
        } else if (a == "--task") {
            const char* v = next("--task"); if (!v) return false; out.decl.task_name = v;
        } else if (a == "--wp") {
            const char* v = next("--wp"); if (!v) return false;
            flarm_session::DeclarationWaypoint wp;
            if (!parse_waypoint(v, wp)) {
                std::fprintf(stderr, "Bad waypoint '%s' — expected NAME,LAT,LON\n", v);
                return false;
            }
            out.decl.waypoints.push_back(std::move(wp));
        } else if (a == "--port-num") {
            const char* v = next("--port-num"); if (!v) return false; out.port_num = std::atoi(v);
        } else if (a == "--mode") {
            const char* v = next("--mode"); if (!v) return false; out.mode = v;
        } else if (a == "--set-baud") {
            const char* v = next("--set-baud"); if (!v) return false;
            out.filter_baud = std::atoi(v);
        } else if (a == "list" || a == "download" || a == "probe" ||
                   a == "get"  || a == "set"      || a == "declare" ||
                   a == "nmea-filter") {
            out.command = a;
        } else if (!out.command.empty() && out.command == "download" && out.index < 0 &&
                   !a.empty() && a[0] != '-') {
            out.index = std::atoi(a.c_str());
        } else if (!out.command.empty() && (out.command == "get" || out.command == "set") &&
                   out.key.empty() && !a.empty() && a[0] != '-') {
            out.key = a;
        } else if (!out.command.empty() && out.command == "set" &&
                   !out.key.empty() && out.value.empty() && !a.empty()) {
            out.value = a;
        } else {
            std::fprintf(stderr, "Unknown argument: %s\n", a.c_str());
            return false;
        }
    }
    if (out.port.empty() || out.command.empty()) return false;
    if (out.command == "download" && out.index < 0) return false;
    if (out.command == "get" && out.key.empty()) return false;
    if (out.command == "set" && (out.key.empty() || out.value.empty())) return false;
    if (out.command == "declare" && (out.decl.pilot.empty() || out.decl.task_name.empty() ||
                                     out.decl.waypoints.empty())) {
        std::fprintf(stderr, "declare requires --pilot, --task, and at least one --wp\n");
        return false;
    }
    if (out.command == "nmea-filter" && (out.port_num < 1 || out.port_num > 2 || out.mode.empty())) {
        std::fprintf(stderr, "nmea-filter requires --port-num 1|2 and --mode\n");
        return false;
    }
    return true;
}

void log_sink(const char* level, const char* msg) {
    std::fprintf(stderr, "[%s] %s\n", level, msg);
}

int run_list(flarm_session::FlarmDevice& dev) {
    if (!dev.enter_binary_mode()) {
        std::fprintf(stderr, "enter_binary_mode failed\n");
        return 2;
    }
    const auto flights = dev.list_flights();
    dev.exit_binary_mode();

    std::printf("%-4s %-12s %-10s %-10s\n", "#", "Date", "Start", "Duration");
    for (const auto& f : flights) {
        std::printf("%-4d %-12s %-10s %-10s\n",
                    f.index, f.date.c_str(), f.start_time.c_str(), f.duration.c_str());
    }
    return 0;
}

int run_download(flarm_session::FlarmDevice& dev, int index, std::string out_path) {
    if (out_path.empty()) {
        char name[64];
        std::snprintf(name, sizeof(name), "flight_%03d.igc", index);
        out_path = name;
    }
    if (!dev.enter_binary_mode()) {
        std::fprintf(stderr, "enter_binary_mode failed\n");
        return 2;
    }
    auto bytes = dev.download_flight(index);
    dev.exit_binary_mode();
    if (!bytes) {
        std::fprintf(stderr, "download_flight(%d) failed\n", index);
        return 2;
    }
    std::ofstream ofs(out_path, std::ios::binary);
    if (!ofs) {
        std::fprintf(stderr, "open %s failed\n", out_path.c_str());
        return 2;
    }
    ofs.write(reinterpret_cast<const char*>(bytes->data()),
              static_cast<std::streamsize>(bytes->size()));
    std::fprintf(stderr, "wrote %zu bytes to %s\n", bytes->size(), out_path.c_str());
    return 0;
}

int run_probe(flarm_session::Transport& t, const std::string& label_in,
              const std::string& out_path) {
    flarm_session::PflacProbeReport report;
    std::fprintf(stderr, "probing $PFLAC keys (this takes a few seconds)...\n");
    flarm_session::pflac_probe(t, report, /*per_key_timeout_ms=*/1500);

    const std::string label = label_in.empty() ? "device" : label_in;
    const auto md = flarm_session::format_probe_markdown(report, label);
    if (out_path.empty()) {
        std::fwrite(md.data(), 1, md.size(), stdout);
    } else {
        std::ofstream ofs(out_path, std::ios::binary);
        if (!ofs) {
            std::fprintf(stderr, "open %s failed\n", out_path.c_str());
            return 2;
        }
        ofs.write(md.data(), static_cast<std::streamsize>(md.size()));
        std::fprintf(stderr, "wrote %zu bytes to %s\n", md.size(), out_path.c_str());
    }
    return 0;
}

int run_get(flarm_session::Transport& t, const std::string& key) {
    std::string err;
    auto val = flarm_session::pflac_get(t, key, 1500, &err);
    if (!val) {
        std::fprintf(stderr, "get %s FAILED: %s\n", key.c_str(),
                     err.empty() ? "(no reason)" : err.c_str());
        return 2;
    }
    std::printf("%s=%s\n", key.c_str(), val->c_str());
    return 0;
}

int run_set(flarm_session::Transport& t, const std::string& key, const std::string& value) {
    std::string err;
    if (!flarm_session::pflac_set(t, key, value, 1500, &err)) {
        std::fprintf(stderr, "set %s FAILED: %s\n", key.c_str(),
                     err.empty() ? "(no reason)" : err.c_str());
        return 2;
    }
    // Read it back for verification.
    std::string err2;
    auto readback = flarm_session::pflac_get(t, key, 1500, &err2);
    if (!readback) {
        std::fprintf(stderr, "set %s wrote ok, but readback failed: %s\n",
                     key.c_str(), err2.c_str());
        return 2;
    }
    std::printf("%s=%s (readback)\n", key.c_str(), readback->c_str());
    if (*readback != value) {
        std::fprintf(stderr, "warning: wrote '%s' but readback is '%s'\n",
                     value.c_str(), readback->c_str());
    }
    return 0;
}

int run_declare(flarm_session::Transport& t, const flarm_session::Declaration& decl) {
    const auto bodies = flarm_session::build_declaration_nmea(decl);
    if (bodies.empty()) {
        std::fprintf(stderr, "declaration build failed (bad coordinates?)\n");
        return 1;
    }
    int rc = 0;
    for (const auto& body : bodies) {
        // Each body starts with "PFLAC,S,<KEY>,...". Extract the KEY for
        // pflac_set so the ack matcher tracks the right response.
        const std::string_view sv(body);
        const auto c1 = sv.find(',');
        const auto c2 = sv.find(',', c1 + 1);
        const auto c3 = sv.find(',', c2 + 1);
        if (c3 == std::string_view::npos) { std::fprintf(stderr, "malformed: %s\n", body.c_str()); rc = 2; continue; }
        const auto key = sv.substr(c2 + 1, c3 - c2 - 1);
        const auto val = sv.substr(c3 + 1);
        std::fprintf(stderr, "-> %s ... ", body.c_str());
        std::string err;
        if (flarm_session::pflac_set(t, key, val, 2000, &err)) {
            std::fprintf(stderr, "ok\n");
        } else {
            std::fprintf(stderr, "FAILED (%s)\n", err.empty() ? "no reason" : err.c_str());
            rc = 2;
        }
    }
    return rc;
}

int run_nmea_filter(flarm_session::Transport& t, int port_num,
                    const std::string& mode, int baud) {
    // Map friendly mode names to NMEAOUTn integer values per FLARM spec.
    //   0 = off, 1 = traffic+gps, 2 = gps only, 3 = traffic only.
    int nmeaout_val = -1;
    if      (mode == "off")          nmeaout_val = 0;
    else if (mode == "traffic+gps" || mode == "both") nmeaout_val = 1;
    else if (mode == "gps")          nmeaout_val = 2;
    else if (mode == "traffic")      nmeaout_val = 3;
    else {
        std::fprintf(stderr, "unknown mode '%s' (try off/traffic/gps/traffic+gps)\n",
                     mode.c_str());
        return 1;
    }
    const std::string nmea_key = (port_num == 1) ? "NMEAOUT1" : "NMEAOUT2";
    const std::string baud_key = (port_num == 1) ? "BAUD1"    : "BAUD2";

    std::string err;
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%d", nmeaout_val);
    if (!flarm_session::pflac_set(t, nmea_key, buf, 1500, &err)) {
        std::fprintf(stderr, "%s=%d FAILED: %s\n", nmea_key.c_str(), nmeaout_val,
                     err.empty() ? "(no reason)" : err.c_str());
        return 2;
    }
    std::fprintf(stderr, "%s=%d ok\n", nmea_key.c_str(), nmeaout_val);

    if (baud > 0) {
        std::snprintf(buf, sizeof(buf), "%d", baud);
        if (!flarm_session::pflac_set(t, baud_key, buf, 1500, &err)) {
            std::fprintf(stderr, "%s=%d FAILED: %s\n", baud_key.c_str(), baud,
                         err.empty() ? "(no reason)" : err.c_str());
            return 2;
        }
        std::fprintf(stderr, "%s=%d ok\n", baud_key.c_str(), baud);
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    Args args;
    if (!parse_args(argc, argv, args)) {
        usage();
        return 1;
    }
    if (args.verbose) {
        flarm_session::set_log_sink(&log_sink);
    }

    try {
        HostSerialTransport transport(args.port, args.baud);

        if (args.command == "list" || args.command == "download") {
            flarm_session::FlarmDevice device(transport);
            if (args.command == "list")     return run_list(device);
            if (args.command == "download") return run_download(device, args.index, args.output);
        }
        if (args.command == "probe")   return run_probe(transport, args.label, args.output);
        if (args.command == "get")     return run_get(transport, args.key);
        if (args.command == "set")     return run_set(transport, args.key, args.value);
        if (args.command == "declare") return run_declare(transport, args.decl);
        if (args.command == "nmea-filter") {
            return run_nmea_filter(transport, args.port_num, args.mode, args.filter_baud);
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 2;
    }

    usage();
    return 1;
}
